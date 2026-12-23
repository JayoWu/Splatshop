#include "Session.h"

namespace assistant {
Session::Session(splat_mcp::Registry tools)
    : registry(std::move(tools)), catalog(registry.catalog().at("tools")) {}

void Session::start(Json request) {
    if (active) return;
    if (request.at("action") == "chat") {
        request["tools"] = catalog;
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
    active = approved = false;
    pending = nullptr;
    status = std::move(message);
    if (error) transcript.push_back({"error", status});
}

void Session::cancel() {
    runner.stop();
    finish("Stopped. Previous operations are kept.");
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
    Json params = {{"name",name},{"arguments",pending.at("arguments")}};
    auto response = registry.handle({{"jsonrpc","2.0"},{"id",id},{"method","tools/call"},{"params",params}});
    auto& result = response.at("result");
    result.erase("structuredContent"); // the MCP text block already contains the same data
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
        if (kind == "tool") {
            pending = std::move(*event);
            for (const auto& tool : catalog) {
                if (tool.at("name") != pending.at("name")) continue;
                if (tool.at("annotations").value("readOnlyHint",false) && tool.at("name") != "viewport_capture")
                    dispatch();
                else
                    status = "Waiting for your approval";
                return;
            }
            throw std::invalid_argument("Unknown tool");
        } else if (kind == "connected") {
            models = event->at("models").get<std::vector<std::string>>();
            finish(event->at("status").get<std::string>());
        } else if (kind == "answer") {
            transcript.push_back({"assistant", event->at("text").get<std::string>()});
            finish("Ready");
        } else if (kind == "progress") {
            status = event->at("text").get<std::string>();
        } else if (kind == "error") {
            finish(event->at("text").get<std::string>(), true);
        } else throw std::invalid_argument("Unknown event");
    } catch (...) {
        runner.stop();
        finish("Could not process an assistant request.", true);
    }
}
} // namespace assistant
