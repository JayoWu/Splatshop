#pragma once
#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "scene/GaussianBatch.h"

namespace splat_editor {
using SplatsLayer=std::shared_ptr<SNSplats>;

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
    std::vector<Scope> result;
    for (auto& node:e.scene.world->children) {
        if (node->hidden || (p.contains("id") && p.at("id")!=node->ID)) continue;
        auto s=std::dynamic_pointer_cast<SNSplats>(node);
        if (!s || ((!inspect || !p.contains("id")) && (!s->visible || s->locked))) continue;
        if (s->splats) throw std::runtime_error("Wait for Gaussian loading to finish.");
        result.emplace_back(s);
    }
    if (result.empty() && (!inspect || p.contains("id"))) throw std::runtime_error("Expected a visible, unlocked static 3DGS layer.");
    return result;
}

struct FlagChange { SplatsLayer layer; std::vector<uint32_t> rows; };
using FlagChanges=std::vector<FlagChange>;

// Only toggle the changed bits. Other selection flags and highlights are independent.
inline void applyFlags(SplatEditor& e,const std::shared_ptr<FlagChanges>& changes,uint32_t mask) {
    if (changes->empty()) return;
    auto toggle=[&e,changes,mask] {
        for (auto& c:*changes) {
            auto& d=c.layer->dmng.data;
            auto flags=gaussian_rows::read(d.flags,d.count);
            for (auto i:c.rows) flags.at(i)^=mask;
            gaussian_rows::write(d.flags,flags);
            if (mask&FLAGS_DELETED) refresh(e,*c.layer);
        }
    };
    toggle();
    e.addAction({.undo=toggle,.redo=toggle});
}
} // namespace splat_editor
