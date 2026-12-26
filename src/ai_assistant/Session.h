#pragma once
#include "Runner.h"
#include "SkillSession.h"
#include "TaskMonitor.h"
#include <set>
#include <vector>

namespace assistant {
inline bool isImageCapture(const Json& name) {
    return name=="viewport_capture" || name=="depth_capture";
}

// All public methods are called on the render thread. A pending call is immutable
// until the user approves exactly that request, declines it, or stops the turn.
class Session {
public:
    explicit Session(const splat_editor::EditorApi& api);
    void start(Json request);
    void cancel();
    void disconnect();
    void clear();
    void poll();
    void decide(bool allow);
    const auto& tasks() const { return monitor.history(); }
    bool canPause() const { return skill.active() && pending.is_null(); }
    bool canTakeSelection() const;
    void setPaused(bool paused);
    void takeOver(bool keepSelection=false);
    bool undoTask(int taskId) { return !active && monitor.undo(api,taskId); }
    bool busy() const { return active; }
    bool needsApproval() const { return !pending.is_null() && !approved; }
    bool hideForCapture() const { return approved && isImageCapture(pending.at("name")); }
    const Json& proposal() const { return pending; }
    std::string status;
    std::string streaming;
    std::vector<std::string> models;
    struct Line { std::string role, text; };
    std::vector<Line> transcript;
    Json labPanel; // Refreshed only by explicit local commands on the private pipe.

private:
    void dispatch();
    bool restoreOrbit();
    void finish(std::string message, bool error = false);
    const splat_editor::EditorApi& api;
    SkillSession skill;
    TaskMonitor monitor;
    Json catalog = Json::object(), names = Json::array(), pending;
    Json savedOrbit, pausedScene;
    std::set<std::string> disclosed;
    bool chatOnly = false;
    bool active = false, approved = false;
    Runner runner;
};
} // namespace assistant
