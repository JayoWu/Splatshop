#pragma once

#include "BoxGizmo.h"
#include "GpuBuffer.h"
#include <memory>

struct SplatEditor;
struct SNSplats;
struct CudaModularProgram;

namespace mesh_proxy {
struct BoxSelection;
class BoxTool {
public:
    BoxTool(const std::shared_ptr<SNSplats>& node, std::vector<SelectionBox> initial);
    ~BoxTool();
    BoxTool(const BoxTool&) = delete;
    BoxTool& operator=(const BoxTool&) = delete;

    bool matches(const SNSplats* node) const;
    bool input(SplatEditor& editor);
    void panel(SplatEditor& editor);
    void draw() const;
    void refresh(const SNSplats& node, CudaModularProgram& program);
    const unsigned char* mask(const SNSplats* node) const;
    std::vector<unsigned char> snapshot(const SNSplats& node) const;
    BoxSelection selection() const;
    void replace(BoxSelection value);
    unsigned selectedCount() const { return dirty ? 0 : selected; }
    bool ready() const { return !dirty && selected > 0; }
    bool highlighting() const { return highlight; }
    static SelectionBox atViewTarget();
    static const char* unavailable(const SplatEditor& editor);

private:
    std::weak_ptr<SNSplats> source;
    std::vector<SelectionBox> boxes, defaults;
    int active = 0;
    BoxGizmo gizmo;
    BufferGPU membership, counter;
    glm::mat4 transform{1};
    uint64_t epoch = 0, revision = 0;
    unsigned total = 0, selected = 0;
    bool dirty = true, highlight = true;
    float lastMs = 0;
};
} // namespace mesh_proxy
