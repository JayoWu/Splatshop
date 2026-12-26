#include "Session.h"
#include <string_view>

namespace assistant {
namespace {
bool localCommand(std::string_view input) {
    const auto first=input.find_first_not_of(" \t\r\n");
    return first!=input.npos && (input.substr(first).starts_with("/skill") || input.substr(first).starts_with("/lab"));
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
        request["taskPanel"] = !chatOnly;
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
    pausedScene = nullptr;
    if (auto* t=monitor.current())
        monitor.end(t->state=="declined" ? "declined" : error ? "failed" : "stopped",message);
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

void Session::setPaused(bool pause) {
    auto* task=monitor.current();
    if (!task || !canPause() || task->paused==pause) return;
    try {
        auto scene=api.invoke("editor_state");
        if (!pause && scene!=pausedScene) {
            finish("Scene changed while paused. Run a fresh review.",true);
            return;
        }
        pausedScene=pause ? std::move(scene) : Json(nullptr);
        task->paused=pause;
        status=pause ? "Paused. Resume or take over in Tasks." : "Resuming review...";
    } catch (const std::exception& e) {
        finish(e.what(),true);
    }
}

bool Session::canTakeSelection() const {
    return skill.active() && needsApproval() && pending.at("name")=="editor_transaction" &&
        pending.at("arguments").at("commands").size()>1 && tasks().front().passed(1);
}

void Session::takeOver(bool keepSelection) {
    auto* task=monitor.current();
    if (!task || (keepSelection && !canTakeSelection())) return;
    runner.stop();
    // Taking over an isolate approval can commit just the reviewed boxes.
    // Drop selection_keep, recheck the signature and discard on any mismatch.
    try {
        if (keepSelection) {
            auto args=pending.at("arguments");
            auto& commands=args.at("commands");
            const auto keep=commands.back().at("arguments");
            commands.erase(commands.end()-1);
            args["label"]="Take over foreground selection";
            auto result=api.invoke("editor_transaction",args);
            skill.observe("editor_transaction",args,result);
            auto actual=api.invoke("selection_inspect",{{"id",task->layer}});
            if (actual.at("signature")!=keep.at("expectedSignature") ||
                actual.at("live")!=keep.at("expectedLive") || actual.at("selected")!=keep.at("expectedSelected"))
                throw std::runtime_error("Selection changed. Review again.");
            if (result.at("changed")==true) {
                Json accept={{"reviewId",result.at("reviewId")},{"action","accept"}};
                auto receipt=api.invoke("transaction_finish",accept);
                skill.observe("transaction_finish",accept,receipt);
                if (receipt.at("accepted")==true) task->editId=receipt.at("reviewId").get<int>();
            }
        }
        if (!skill.close()) {
            finish("Could not restore the review. Check the scene and history.",true);
            return;
        }
        const char* message=keepSelection ? "Selection ready for manual editing. Background kept."
                                          : "Manual control restored. Completed edits are kept.";
        monitor.end("taken over",message);
        finish(message);
        transcript.push_back({"partial",message});
    } catch (const std::exception& e) {
        finish(e.what(),true);
    }
}

void Session::disconnect() {
    if (active) cancel();
    else runner.stop();
}

void Session::clear() {
    disconnect();
    monitor.clear();
    labPanel=nullptr;
    transcript.clear();
    status.clear();
}

void Session::decide(bool allow) {
    if (!needsApproval()) return;
    if (allow) {
        if (auto* t=monitor.current()) t->state="running";
        approved = true;
        return;
    }
    runner.respond({{"id",pending.at("id")},{"denied",true}});
    if (auto* t=monitor.current()) t->state="declined";
    pending = nullptr;
    status = "Declined";
}

void Session::dispatch() {
    auto name = pending.at("name").get<std::string>();
    auto id = pending.at("id");
    if (pending.at("event")=="lab_approve") {
        runner.respond({{"id",id},{"result",{{"approved",true}}}});
        pending=nullptr;
        approved=false;
        status="Preparing experiment...";
        return;
    }
    if (pending.at("event")=="skill_begin") {
        skill.begin(pending.at("arguments"));
        monitor.current()->state="running";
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
        monitor.observe(name,result);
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
    if (!active || !pausedScene.is_null()) return;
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
        } else if (kind=="lab_approve") {
            if (chatOnly || skill.active() || !savedOrbit.is_null() || !api.has("experiment_snapshot") ||
                !event->at("arguments").is_object() || !event->at("arguments").at("operation").is_string())
                throw std::invalid_argument("Experiment unavailable");
            (*event)["name"]="local_experiment";
            pending=std::move(*event);
            status="Waiting for experiment approval";
        } else if (kind == "skill_begin") {
            if (chatOnly || skill.active() || !savedOrbit.is_null()) throw std::invalid_argument("Busy");
            SkillSession::validate(event->at("arguments"));
            monitor.begin(event->at("arguments"));
            (*event)["name"]="selection_skill";
            pending=std::move(*event);
            status="Waiting for your approval";
        } else if (kind == "skill_progress") {
            if (!skill.active() || !monitor.current()) throw std::invalid_argument("No active review.");
            monitor.progress(event->at("arguments"));
            runner.respond({{"id",event->at("id")},{"result",Json::object()}});
        } else if (kind == "skill_end") {
            if (!skill.active() || !skill.close()) {
                finish("Could not restore the skill preview. Check the scene and history.",true);
                return;
            }
            const auto& args=event->at("arguments");
            monitor.end(monitor.current()->state=="declined" ? "declined" : args.value("status","finished"),
                        args.value("message",""));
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
                if (ask) {
                    monitor.current()->state="approval";
                    status="Waiting for your approval";
                }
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
            if (event->contains("labPanel")) labPanel=std::move(event->at("labPanel"));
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
