#define NOMINMAX
#include <windows.h>
#include "Runner.h"
#include <filesystem>
#include <stdexcept>

namespace assistant {
namespace {
struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    ~Handle() { close(); }
    void close() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

void require(bool ok, const char* message = "Assistant worker connection failed.") {
    if (!ok) throw std::runtime_error(message);
}

struct Child {
    Handle input, output, group;

    void launch() {
        namespace fs = std::filesystem;
        auto script = fs::absolute("scripts/ai_assistant/worker.py");
        require(fs::is_regular_file(script), "Missing scripts/ai_assistant/worker.py. Start in the project root.");
        std::wstring python = L"python.exe";
        if (auto p = _wgetenv(L"SPLATSHOP_PYTHON"); p && *p) python = p;
        require(python.find(L'"') == std::wstring::npos, "Invalid SPLATSHOP_PYTHON path.");
        auto cmd = L"\"" + python + L"\" -B -u -E -s \"" + script.wstring() + L"\"";

        SECURITY_ATTRIBUTES attr{sizeof(attr), nullptr, TRUE};
        Handle in, out, sink;
        require(CreatePipe(&in.value, &input.value, &attr, 0) &&
                CreatePipe(&output.value, &out.value, &attr, 0) &&
                SetHandleInformation(input.value, HANDLE_FLAG_INHERIT, 0) &&
                SetHandleInformation(output.value, HANDLE_FLAG_INHERIT, 0));
        sink.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE | FILE_SHARE_READ,
                                 &attr, OPEN_EXISTING, 0, nullptr);
        require(sink.value != INVALID_HANDLE_VALUE);
        group.value = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        // Explicitly approved long-running jobs outlive this chat. Only the
        // supervisor requests breakaway. Its own worker stays in a new job.
        if (auto p = _wgetenv(L"SPLATSHOP_LAB"); p && p[0]==L'1' && !p[1])
            limits.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        require(group.value && SetInformationJobObject(group.value, JobObjectExtendedLimitInformation,
                                                         &limits, sizeof(limits)));
        STARTUPINFOEXW info{};
        info.StartupInfo.cb = sizeof(info);
        info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        info.StartupInfo.hStdInput = in.value;
        info.StartupInfo.hStdOutput = out.value;
        info.StartupInfo.hStdError = sink.value;
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> attributes(size);
        info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        require(InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size));
        HANDLE handles[]{in.value, out.value, sink.value};
        PROCESS_INFORMATION process{};
        bool launched = UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                            handles, sizeof(handles), nullptr, nullptr) &&
                        CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                            nullptr, nullptr, &info.StartupInfo, &process);
        DeleteProcThreadAttributeList(info.lpAttributeList);
        require(launched, "Cannot start Python 3.10+. Set SPLATSHOP_PYTHON to python.exe.");
        Handle proc, mainThread;
        proc.value = process.hProcess;
        mainThread.value = process.hThread;
        if (!AssignProcessToJobObject(group.value, proc.value) || ResumeThread(mainThread.value) == DWORD(-1)) {
            TerminateProcess(proc.value, 1);
            throw std::runtime_error("Cannot supervise the assistant worker.");
        }
    }

    void write(const Json& data) {
        auto line = splat_codec::encode(data) + "\n";
        size_t offset = 0;
        while (offset < line.size()) {
            DWORD written = 0;
            require(WriteFile(input.value, line.data() + offset, DWORD(line.size() - offset), &written, nullptr)
                    && written);
            offset += written;
        }
        SecureZeroMemory(line.data(), line.size());
    }
};
} // namespace

void Runner::start(Json data) {
    std::lock_guard lock(mutex);
    data["persistent"] = true;
    request = std::move(data);
    if (!thread.joinable()) {
        cancelled = false;
        thread = std::thread(&Runner::run, this);
    }
    wake.notify_one();
}

void Runner::stop() {
    {
        std::lock_guard lock(mutex);
        cancelled = true;
        if (job) TerminateJobObject(job, 1);
    }
    wake.notify_one();
    if (thread.joinable()) thread.join();
    events.clear();
    request.reset();
    reply.reset();
}

std::optional<Json> Runner::next() {
    std::lock_guard lock(mutex);
    if (events.empty()) return {};
    auto event = std::move(events.front());
    events.pop_front();
    return event;
}

void Runner::respond(Json response) {
    std::lock_guard lock(mutex);
    reply = std::move(response);
    wake.notify_one();
}

void Runner::run() {
    Child child;
    try {
        child.launch();
        {
            std::lock_guard lock(mutex);
            if (cancelled) return;
            job = child.group.value;
        }
        std::string pending;
        char buffer[8192];
        bool idle = true;
        for (;;) {
            if (idle) {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&]{ return cancelled || request.has_value(); });
                if (cancelled) break;
                auto data = std::move(*request);
                request.reset();
                lock.unlock();
                child.write(data);
                idle = false;
            }
            DWORD bytes = 0;
            require(ReadFile(child.output.value, buffer, sizeof(buffer), &bytes, nullptr) && bytes,
                    "Assistant worker exited. Check Python 3.10+ and scripts/ai_assistant.");
            pending.append(buffer, bytes);
            require(pending.size() <= 1024 * 1024, "Assistant message is too large.");
            for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
                auto event = splat_codec::parseMessage(pending.substr(0, end));
                pending.erase(0, end + 1);
                auto kind = event.at("event").get<std::string>();
                idle = kind == "answer" || kind == "error" || kind == "connected";
                std::unique_lock lock(mutex);
                // Merge chunks that arrive between frames without crossing a
                // message boundary, an approval request, or a terminal event.
                if (kind == "delta" && !event.value("reset",false) && !events.empty()
                        && events.back().at("event") == "delta") {
                    events.back().at("text").get_ref<std::string&>() += event.at("text").get_ref<const std::string&>();
                    continue;
                }
                events.push_back(std::move(event));
                if (kind == "tool" || kind == "describe" || kind == "skill_begin" ||
                    kind == "skill_progress" || kind == "skill_end" || kind == "lab_approve") {
                    wake.wait(lock, [&]{ return cancelled || reply.has_value(); });
                    if (cancelled) break;
                    auto data = std::move(*reply);
                    reply.reset();
                    lock.unlock();
                    child.write(data);
                }
                if (idle) {
                    require(pending.empty(), "Unexpected data after assistant response.");
                    break;
                }
            }
        }
    } catch (const std::runtime_error& ex) {
        std::lock_guard lock(mutex);
        events.push_back({{"event", "error"}, {"text", ex.what()}});
    } catch (...) {
        std::lock_guard lock(mutex);
        events.push_back({{"event", "error"}, {"text", "Invalid assistant worker response."}});
    }
    std::lock_guard lock(mutex);
    job = nullptr;
}
} // namespace assistant
