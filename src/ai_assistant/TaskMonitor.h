#pragma once

#include "editor/EditorApi.h"
#include <array>
#include <deque>
#include <vector>

namespace assistant {
// No ImGui or worker ownership here. Events are consumed on the render thread.
// Only the native transaction result can issue an undo receipt.
struct TaskStage {
    struct Metrics { float yaw, projected, coverage, depth; };
    std::vector<std::string> images;
    std::vector<Metrics> metrics;
    long long selected=0, live=0;
    std::vector<std::string> reasons;
};

struct SelectionTask {
    int id=0, layer=0, attempt=0, stage=0, editId=0;
    std::string skill, mode, state="approval", phase, message;
    std::array<TaskStage,3> stages; // original, latest candidate, retained result
    bool running=true, paused=false;
    bool passed(int index) const {
        const auto& s=stages.at(index);
        return s.metrics.size()==3 && s.images.size()==3 && s.reasons.empty();
    }
};

class TaskMonitor {
    using Json = splat_editor::Json;
    std::deque<SelectionTask> tasks;
    int sequence=0;
public:
    const auto& history() const { return tasks; }
    SelectionTask* current() { return tasks.empty() || !tasks.front().running ? nullptr : &tasks.front(); }
    void clear() { tasks.clear(); }
    void begin(const Json& args);
    void progress(const Json& event);
    void observe(const std::string& name, const Json& reply);
    void end(const std::string& state, const std::string& message={});
    bool undo(const splat_editor::EditorApi& api, int taskId);
};
} // namespace assistant
