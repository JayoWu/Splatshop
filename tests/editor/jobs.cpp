#include "editor/Jobs.h"
#include <iostream>
#include <stdexcept>

using namespace splat_editor;
namespace {
void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}
template<class F> void rejects(F run) {
    try { run(); } catch (const std::exception&) { return; }
    throw std::runtime_error("Expected rejection.");
}

const Json noArgs = {{"type","object"},{"properties",Json::object()},{"additionalProperties",false}};
const Json selector = {{"name","selector_preview"},{"arguments",Json::object()}};
const Json proxy = {{"name","mesh_proxy_build"},{"arguments",Json::object()}};

void selectionLifecycle() {
    EditorApi api;
    Jobs jobs;
    int requests = 0, finishCalls = 0;
    bool broken = false;
    Json selection = {{"phase","Inactive"}};
    api.tool("selector_preview","",noArgs,[&](const Json&) {
        selection = {{"phase","Lifting"},{"request",++requests}};
        return selection;
    });
    api.tool("selector_state","",noArgs,[&](const Json&) {
        if (broken) throw std::runtime_error("native query failed");
        return selection;
    },true);
    Json finish = {{"type","object"},{"properties",{{"action",{{"type","string"}}},
                   {"expectedRequest",{{"type","integer"},{"minimum",1},{"maximum",1000}}}}}};
    api.tool("selector_finish","",finish,[&](const Json& args) {
        ++finishCalls;
        check(args.at("action") == "cancel" && args.at("expectedRequest") == selection.at("request"),
              "selector cancellation must be scoped to the original request");
        selection = {{"phase","Inactive"}};
        return Json::object();
    });
    rejects([&] { jobs.start(api,{{"name","scene_save"},{"arguments",Json::object()}}); });
    rejects([&] { jobs.start(api,{{"name","selector_preview"},{"arguments",{{"bad",1}}}}); });
    selection["phase"] = "Solving";
    rejects([&] { jobs.start(api,selector); });
    selection["phase"] = "Inactive";
    check(requests == 0 && jobs.list()["jobs"].empty(),"invalid submit had side effects");
    auto task = jobs.start(api,selector);
    const int id = task.at("id").get<int>();
    check(task["status"] == "running" && task["result"].is_null(),"submit did not return a live job");
    rejects([&] { jobs.start(api,selector); });
    selection["phase"] = "Solving";
    jobs.poll(api);
    check(jobs.state(id)["progress"] > task["progress"],"no progress");
    selection["phase"] = "PreviewReady";
    selection["ready"] = true;
    auto done = jobs.cancel(api,id); // Completion wins over a late cancellation.
    check(done["status"] == "succeeded" && done["progress"] == 1 && done["result"] == selection,
          "selector preview completion was lost");
    auto submit = [&] { return jobs.start(api,selector).at("id").get<int>(); };
    const int next = submit();
    check(jobs.cancel(api,id) == done && finishCalls == 0,"old cancellation affected the new request");
    check(jobs.cancel(api,next)["status"] == "cancelled","cancel failed");
    jobs.poll(api);
    check(jobs.cancel(api,next)["status"] == "cancelled" && finishCalls == 1,"cancel ran twice");
    const int third = submit();
    selection["request"] = 99; // Superseded by a GUI action between frames.
    check(jobs.cancel(api,third)["status"] == "failed" && finishCalls == 1,
          "stale selector job cancelled a newer preview");
    selection["phase"] = "Inactive";
    const int fourth = submit();
    selection["phase"] = "Failed";
    selection["message"] = "bad seed";
    jobs.poll(api);
    check(jobs.state(fourth)["message"] == "bad seed","native failure was hidden");
    const int fifth = submit();
    broken = true;
    jobs.poll(api);
    check(jobs.state(fifth)["status"] == "failed","poll exception escaped or job hung");
}

void proxyLifecycle() {
    EditorApi api;
    Jobs jobs;
    int requests = 0, finishCalls = 0;
    Json mesh;
    api.tool("mesh_proxy_build","",noArgs,[&](const Json&) {
        mesh = {{"phase","building"},{"request",++requests}};
        return mesh;
    });
    api.tool("mesh_proxy_state","",noArgs,[&](const Json&) { return mesh; },true);
    Json finish = {{"type","object"},{"properties",{{"action",{{"type","string"}}}}}};
    api.tool("mesh_proxy_finish","",finish,[&](const Json& args) {
        ++finishCalls;
        check(args.at("action") == "discard","unexpected proxy finish");
        mesh["phase"] = "cancelling";
        return mesh;
    });
    rejects([&] { jobs.start(api,selector); }); // Build without GaussianSelector.
    auto submit = [&] { return jobs.start(api,proxy).at("id").get<int>(); };
    const int id = submit();
    check(jobs.cancel(api,id)["status"] == "cancelling","discard should drain the native worker");
    rejects([&] { submit(); });
    mesh["phase"] = "idle";
    jobs.poll(api);
    check(jobs.state(id)["status"] == "cancelled","proxy did not drain");
    const int other = submit();
    mesh["request"] = 100;
    check(jobs.cancel(api,other)["status"] == "failed" && finishCalls == 1,"discarded unrelated mesh");
    const int failure = submit();
    mesh["phase"] = "boxes";
    mesh["message"] = "extraction failed";
    jobs.poll(api);
    check(jobs.state(failure)["status"] == "failed","proxy failure was ignored");
    int latest = 0;
    for (int i=0; i<65; ++i) {
        latest = submit();
        mesh["phase"] = "preview";
        mesh["ready"] = true;
        jobs.poll(api);
        check(jobs.state(latest)["result"] == mesh,"proxy preview result missing");
    }
    auto history = jobs.list().at("jobs");
    check(history.size() == 64 && history.front().at("id") == latest && latest > 64,"bad bounded history");
    rejects([&] { jobs.state(id); });
    rejects([&] { jobs.cancel(api,latest+1); });
}
} // namespace

int main() try {
    selectionLifecycle();
    proxyLifecycle();
    std::cout << "Editor job completion, guards, stale requests, cancellation and retention passed.\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
