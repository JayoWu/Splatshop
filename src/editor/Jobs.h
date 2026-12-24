#pragma once
#include "editor/EditorApi.h"
#include <cstdint>
#include <deque>
#include <string>

namespace splat_editor {
// One render-thread owner. The native selector and mesh proxy run their own
// workers. Each has a single live preview, so we never queue stale scene edits.
class Jobs {
public:
    Json start(const EditorApi& api, const Json& params);
    Json state(int id) const;
    Json list() const;
    Json cancel(const EditorApi& api, int id);
    void poll(const EditorApi& api);

private:
    struct Job {
        int id;
        std::string name;
        std::uint64_t request;
        std::string status = "running", phase, message;
        double progress = 0;
        Json result;

        bool selector() const { return name == "selector_preview"; }
        bool active() const { return status == "running" || status == "cancelling"; }
        Json snapshot() const;
        void observe(const Json& native);
    };
    std::deque<Job> jobs;
    std::uint64_t nextId = 1;
};
} // namespace splat_editor
