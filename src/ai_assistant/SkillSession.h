#pragma once
#include "editor/EditorApi.h"

namespace assistant {
// A user-authorized, bounded selection run on one layer. Only the host can
// identify a provisional edit for cleanup if the worker disappears.
class SkillSession {
    using Json = splat_editor::Json;
    const splat_editor::EditorApi& api;
    Json orbit, movedYaw;
    int layer = -1, review = 0, steps = 0, captures = 0, trials = 0;
    std::string mode;
    bool keeping = false;
public:
    explicit SkillSession(const splat_editor::EditorApi& editor) : api(editor) {}
    static void validate(const Json& args);
    bool active() const { return layer >= 0; }
    void begin(const Json& args);
    bool needsApproval(const std::string& name, const Json& args);
    void observe(const std::string& name, const Json& args, const Json& result);
    bool close();
};
}
