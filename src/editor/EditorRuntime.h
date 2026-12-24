#pragma once
#include "EditorApi.h"
#include "Jobs.h"

struct SplatEditor;
namespace splat_editor {
// Owned by the editor, independent of assistant sessions and HTTP restarts.
// A null editor is only for --mcp-catalog, which never executes operations.
class EditorRuntime {
public:
    explicit EditorRuntime(SplatEditor* editor);
    const EditorApi& api() const { return operations; }
    void poll() { jobs.poll(operations); }
private:
    EditorApi operations;
    Jobs jobs;
};
} // namespace splat_editor
