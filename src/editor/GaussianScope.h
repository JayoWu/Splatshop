#pragma once
#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "editor/selection/SelectionEdit.h"
#include "scene/GaussianBatch.h"

namespace splat_editor {
inline void refresh(SplatEditor& e,SNSplats& node) {
    node.dmng.data.transform=node.transform_global;
    node.contentRevision++;
    node.dirty=true;
    if (node.dmng.data.count) e.updateBoundingBox(&node);
    else node.aabb={};
}

struct Scope {
    SplatsLayer layer;
    std::vector<uint32_t> flags;
    size_t live=0,selected=0;
    explicit Scope(SplatsLayer node) : layer(std::move(node)) {
        auto& d=layer->dmng.data;
        flags=gaussian_rows::read(d.flags,d.count);
        for (auto f:flags) if (!(f&FLAGS_DELETED)) {
            ++live;
            if (f&FLAGS_SELECTED) ++selected;
        }
    }
};

// Edits operate on visible, unlocked layers. Explicit read-only queries can inspect
// a locked or hidden layer without changing the editor's active tool.
inline std::vector<Scope> scope(SplatEditor& e,const Json& p,bool inspect=false) {
    if (!inspect) requireEditableScene(e);
    LayerId id;
    if (p.contains("id")) id=p.at("id").get<int64_t>();
    std::vector<Scope> result;
    for (const auto& layer:selectionLayers(e,id,inspect)) result.emplace_back(layer);
    return result;
}
} // namespace splat_editor
