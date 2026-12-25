#include "Session.h"
#include <string_view>

namespace assistant {
namespace {
bool localCommand(std::string_view input) {
    const auto first=input.find_first_not_of(" \t\r\n");
    return first!=input.npos && input.substr(first).starts_with("/skill");
}
}
Session::Session(const splat_editor::EditorApi& editor) : api(editor), skill(editor) {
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
        request["cameraReview"] = !chatOnly;
        request["selectionRuntime"] = !chatOnly && api.has("selection_inspect") &&
            api.has("transaction_finish") && api.has("editor_transaction") &&
            api.has("depth_capture") && api.has("select_box") && api.has("selection_keep");
        auto& history = request["messages"] = Json::array();
        // Replay only complete pairs. A rejected or stopped request must not be
        // interpreted as another outstanding instruction on the next turn.
        std::string previous;
        for (const auto& line : transcript) {
            if (line.role == "user") previous = line.text;
            if (line.role == "assistant" && !previous.empty()) {
                // Local commands and their results never become chat context.
                if (localCommand(previous)) {
                    previous.clear();
                    continue;
                }
                history.push_back({{"role","user"},{"content",std::move(previous)}});
                history.push_back({{"role","assistant"},{"content",line.text}});
                previous.clear();
                if (history.size() > 10) history.erase(history.begin(),history.begin() + 2);
            }
        }
        if (localCommand(previous)) {
            history.clear();
            request.erase("key");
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

// The host owns this checkpoint. Stopping the Python process must never
// strand the user at an inspection angle.
bool Session::restoreOrbit() {
    if (savedOrbit.is_null()) return true;
    try {
        api.invoke("camera_set",savedOrbit);
        savedOrbit=nullptr;
        return true;
    } catch (...) { return false; }
}

void Session::finish(std::string message, bool error) {
    if (!skill.close()) {
        message="Review expired or camera restore failed. Check the scene and history.";
        error=true;
    }
    if (!restoreOrbit()) {
        message="Could not restore the original camera. Check the viewport.";
        error=true;
    }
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
    if (pending.at("event")=="skill_begin") {
        skill.begin(pending.at("arguments"));
        runner.respond({{"id",id},{"result",Json::object()}});
        pending=nullptr;
        approved=false;
        status="Inspecting the selection from multiple views...";
        return;
    }
    const bool restore=pending.value("restoreCamera",false);
    if (pending.value("temporaryCamera",false)) {
        auto camera=api.invoke("editor_state").at("camera");
        savedOrbit={{"target",camera.at("target")},{"radius",camera.at("radius")},
                    {"yaw",camera.at("yaw")},{"pitch",camera.at("pitch")}};
    }
    auto result = splat_codec::toolResult(api,name,restore?savedOrbit:pending.at("arguments"),skill.active());
    if (restore && !result.value("isError",false)) savedOrbit=nullptr;
    bool failed = result.value("isError",false);
    if (skill.active() && !failed) {
        skill.observe(name,pending.at("arguments"),result.at("structuredContent"));
        result.erase("structuredContent");
    }
    if (!skill.active() || failed)
        transcript.push_back({"tool", name + (failed ? "  /  failed" : "  /  done")});
    runner.respond({{"id",id},{"result",std::move(result)}});
    pending = nullptr;
    approved = false;
    status = skill.active() ? "Checking selection and depth..." : "Waiting for model...";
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
        } else if (kind == "skill_begin") {
            if (chatOnly || skill.active() || !savedOrbit.is_null()) throw std::invalid_argument("Busy");
            SkillSession::validate(event->at("arguments"));
            (*event)["name"]="selection_skill";
            pending=std::move(*event);
            status="Waiting for your approval";
        } else if (kind == "skill_end") {
            if (!skill.active() || !skill.close()) {
                finish("Could not restore the skill preview. Check the scene and history.",true);
                return;
            }
            runner.respond({{"id",event->at("id")},{"result",Json::object()}});
            status="Selection check complete";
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
            const bool temporary=event->value("temporaryCamera",false);
            const bool restore=event->value("restoreCamera",false);
            if (skill.active()) {
                if (temporary || restore) throw std::invalid_argument("Nested camera review");
                const bool ask=skill.needsApproval(name,event->at("arguments"));
                pending=std::move(*event);
                if (ask) status="Waiting for your approval";
                else if (isImageCapture(name)) approved=true; // hide the panel for the next frame
                else dispatch();
                return;
            }
            if (temporary || restore) {
                const auto& args=event->at("arguments");
                if (name!="camera_set" || !disclosed.contains("editor_state") || temporary==restore
                    || (temporary && (!savedOrbit.is_null() || args.size()!=1 || !args.contains("yaw")))
                    || (restore && (savedOrbit.is_null() || !args.is_object() || !args.empty())))
                    throw std::invalid_argument("Invalid camera review request");
                api.validate(name,args);
            }
            const auto& tool = catalog.at(name);
            // While inspecting, allow observations and the exact saved orbit only.
            if (!savedOrbit.is_null() && !restore && !tool.at("annotations").value("readOnlyHint",false))
                throw std::invalid_argument("Restore the inspection camera before editing");
            pending = std::move(*event);
            if (restore || (tool.at("annotations").value("readOnlyHint",false) && !isImageCapture(tool.at("name"))))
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
