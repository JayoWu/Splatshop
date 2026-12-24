#include "Session.h"

namespace assistant {
Session::Session(const splat_editor::EditorApi& editor) : api(editor) {
    auto snapshot = api.catalog();
    for (auto& tool : snapshot.at("tools")) {
        auto name = tool.at("name").get<std::string>();
        names.push_back(name);
        catalog[name] = std::move(tool);
    }
}

void Session::start(Json request) {
    if (active) return;
    disclosed.clear();
    chatOnly = request.at("action") != "chat" || request.value("toolMode","auto") == "chat";
    if (request.at("action") == "chat") {
        // The local worker asks for schemas by name. Only those schemas can
        // reach the model, and only described calls may reach the editor.
        request["toolNames"] = chatOnly ? Json::array() : names;
        auto& history = request["messages"] = Json::array();
        // Replay only complete pairs. A rejected or stopped request must not be
        // interpreted as another outstanding instruction on the next turn.
        std::string previous;
        for (const auto& line : transcript) {
            if (line.role == "user") previous = line.text;
            if (line.role == "assistant" && !previous.empty()) {
                history.push_back({{"role","user"},{"content",std::move(previous)}});
                history.push_back({{"role","assistant"},{"content",line.text}});
                previous.clear();
                if (history.size() > 10) history.erase(history.begin(),history.begin() + 2);
            }
        }
        history.push_back({{"role","user"},{"content",std::move(previous)}});
        status = "Waiting for model...";
    } else {
        models.clear();
        status = "Connecting...";
    }
    active = true;
    runner.start(std::move(request));
}

void Session::finish(std::string message, bool error) {
    if (!streaming.empty()) {
        transcript.push_back({"partial",std::move(streaming)});
        streaming.clear();
    }
    active = approved = false;
    pending = nullptr;
    status = std::move(message);
    if (error) {
        runner.stop();
        transcript.push_back({"error", status});
    }
}

void Session::cancel() {
    runner.stop();
    finish("Stopped. Previous operations are kept.");
}

void Session::disconnect() {
    if (active) cancel();
    else runner.stop();
}

void Session::clear() {
    disconnect();
    transcript.clear();
    status.clear();
}

void Session::decide(bool allow) {
    if (!needsApproval()) return;
    if (allow) {
        approved = true;
        return;
    }
    runner.respond({{"id",pending.at("id")},{"denied",true}});
    pending = nullptr;
    status = "Declined";
}

void Session::dispatch() {
    auto name = pending.at("name").get<std::string>();
    auto id = pending.at("id");
    auto result = splat_mcp::toolResult(api,name,pending.at("arguments"),false);
    bool failed = result.value("isError",false);
    transcript.push_back({"tool", name + (failed ? "  /  failed" : "  /  done")});
    runner.respond({{"id",id},{"result",std::move(result)}});
    pending = nullptr;
    approved = false;
    status = "Waiting for model...";
}

void Session::poll() {
    if (!active) return;
    try {
        if (approved) {
            dispatch();
            return;
        }
        auto event = runner.next();
        if (!event) return;
        const auto& kind = event->at("event");
        if (kind == "describe") {
            const auto& requested = event->at("names");
            if (chatOnly || !requested.is_array() || requested.size() > names.size())
                throw std::invalid_argument("Invalid schema request");
            Json definitions = Json::array();
            for (const auto& item : requested) {
                auto name = item.get<std::string>();
                definitions.push_back(catalog.at(name));
                disclosed.insert(name);
            }
            runner.respond({{"definitions",std::move(definitions)}});
        } else if (kind == "tool") {
            streaming.clear();
            auto name = event->at("name").get<std::string>();
            if (!disclosed.contains(name)) throw std::invalid_argument("Tool not loaded");
            if (name == "editor_transaction" || name == "job_start") {
                const auto& args=event->at("arguments");
                api.validate(name,args);
                auto check=[&](const Json& op) {
                    auto inner=op.at("name").get<std::string>();
                    if (!disclosed.contains(inner)) throw std::invalid_argument("Operation not loaded");
                    api.validate(inner,op.at("arguments"));
                };
                if (name=="job_start") check(args);
                else for (const auto& op:args.at("commands")) check(op);
            }
            const auto& tool = catalog.at(name);
            pending = std::move(*event);
            if (tool.at("annotations").value("readOnlyHint",false) && !isImageCapture(tool.at("name")))
                dispatch();
            else
                status = "Waiting for your approval";
        } else if (kind == "connected") {
            models = event->at("models").get<std::vector<std::string>>();
            finish(event->at("status").get<std::string>());
        } else if (kind == "delta") {
            if (event->value("reset",false)) streaming.clear();
            streaming += event->at("text").get_ref<const std::string&>();
            status = "Receiving reply...";
        } else if (kind == "answer") {
            streaming.clear();
            transcript.push_back({"assistant", event->at("text").get<std::string>()});
            finish("Ready");
        } else if (kind == "progress") {
            status = event->at("text").get<std::string>();
        } else if (kind == "error") {
            finish(event->at("text").get<std::string>(), true);
        } else throw std::invalid_argument("Unknown event");
    } catch (...) {
        finish("Could not process an assistant request.", true);
    }
}
} // namespace assistant
