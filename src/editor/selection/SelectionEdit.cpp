#include "SelectionEdit.h"
#include "editor/GaussianScope.h"
#include "editor/queries/SelectionEvidence.h"
#include <algorithm>
#include <stdexcept>

namespace splat_editor {
std::vector<SplatsLayer> selectionLayers(SplatEditor& editor, LayerId id, bool inspect) {
    std::vector<SplatsLayer> layers;
    for (const auto& node:editor.scene.world->children) {
        if (node->hidden || (id && node->ID!=*id)) continue;
        auto layer=std::dynamic_pointer_cast<SNSplats>(node);
        if (!layer || ((!inspect || !id) && (!layer->visible || layer->locked))) continue;
        if (layer->splats) throw std::runtime_error("Wait for Gaussian loading to finish.");
        layers.push_back(std::move(layer));
    }
    if (layers.empty() && (!inspect || id))
        throw std::runtime_error("Expected a visible, unlocked static 3DGS layer.");
    return layers;
}

namespace {
void checked(CUresult status) {
    if (status==CUDA_SUCCESS) return;
    const char* message=nullptr;
    cuGetErrorString(status,&message);
    throw std::runtime_error(std::string("Selection edit failed. ")+(message ? message : "CUDA error."));
}

// Recoverable editor commands must return launch errors to the caller instead
// of terminating the application. Always use a whole number of warps.
void launch(SplatEditor& editor,const char* name,uint32_t count,void** args) {
    auto* program=editor.prog_gaussians_editing;
    if (!program || !program->kernels.contains(name))
        throw std::runtime_error("Selection kernels unavailable. Check the CUDA build log.");
    checked(cuLaunchKernel(program->kernels.at(name),1+(count-1)/256,1,1,256,1,1,0,nullptr,args,nullptr));
}

struct LayerDelta {
    SplatsLayer layer;
    uint32_t count,bits;
    // Merge undo restores the original allocation and row order even though
    // indexEpoch advances. Physical compaction clears the history first.
    std::weak_ptr<CudaVirtualMemory> allocation;
    CUdeviceptr storage=0;
    size_t bytes() const { return (2+(size_t(count)+31)/32)*sizeof(uint32_t); }
    explicit LayerDelta(const SplatsLayer& s,uint32_t toggle=FLAGS_SELECTED):
        layer(s),count(s->dmng.data.count),bits(toggle),allocation(s->dmng.vm_flags) {
        checked(cuMemAlloc(&storage,bytes()));
    }
    LayerDelta(const LayerDelta&)=delete;
    LayerDelta& operator=(const LayerDelta&)=delete;
    ~LayerDelta() { if (storage) cuMemFree(storage); }

    // The two counters precede a one-bit-per-row mask. Only eight bytes
    // come back to the host for a standard selection command.
    SelectionResult counts() const {
        uint32_t totals[2]{};
        checked(cuMemcpyDtoH(totals,storage,sizeof(totals)));
        return {totals[0],totals[1]};
    }
    SelectionResult plan(SplatEditor& e,SelectionOp op) {
        checked(cuMemsetD32(storage,0,2));
        void* args[]={&layer->dmng.data.flags,&count,&op,&bits,&storage};
        launch(e,"kernel_plan_selection",count,args);
        return counts();
    }
    bool valid() const {
        return count==layer->dmng.data.count && allocation.lock()==layer->dmng.vm_flags;
    }
    void toggle(SplatEditor& e) {
        auto words=storage+2*sizeof(uint32_t);
        void* args[]={&layer->dmng.data.flags,&count,&words,&bits};
        launch(e,"kernel_apply_selection",count,args);
        if (bits&FLAGS_DELETED) refresh(e,*layer);
    }
};

// The same immutable mask is used for apply, undo and redo. Re-evaluating
// "delete current selection" during redo could delete a different set.
struct SelectionAction final:Action {
    SplatEditor& editor;
    std::vector<std::unique_ptr<LayerDelta>> changes;
    explicit SelectionAction(SplatEditor& e):editor(e) {}
    int64_t byteSize() override {
        int64_t total=0;
        for (const auto& change:changes) total+=change->bytes();
        return total;
    }
    void undo() override { toggle(); }
    void redo() override { toggle(); }
    void toggle() {
        for (const auto& c:changes)
            if (!c->valid())
                throw std::runtime_error("Selection history no longer matches the layer.");
        size_t done=0;
        try {
            for (const auto& c:changes) {
                c->toggle(editor);
                ++done;
            }
        } catch (...) {
            while (done) changes[--done]->toggle(editor);
            throw;
        }
    }
};

void commitAction(SplatEditor& editor,const std::shared_ptr<SelectionAction>& action) {
    if (action->changes.empty()) return; // Preserve redo on no-op.
    if (editor.history.size()==editor.history.capacity())
        editor.history.reserve(2*editor.history.size()+1);
    action->toggle();
    editor.addAction(action);
}
} // namespace

SelectionResult editSelection(SplatEditor& editor,SelectionOp op,LayerId layer,
                              const std::optional<KeepExpectation>& expected) {
    const auto layers=selectionLayers(editor,layer);
    SelectionResult result;
    if (op==SelectionOp::Keep) {
        if (!layer || !expected) throw std::invalid_argument("Keep requires one reviewed layer.");
        const Scope s(layers.front());
        if (!s.selected || s.selected==s.live)
            throw std::runtime_error("Select part of the layer before keeping the selection.");
        if (expected->selected!=s.selected || expected->live!=s.live)
            throw std::runtime_error("Selection or live count changed. Check selection_state and preview again.");
        if (expected->signature && *expected->signature!=selectionSignature(s))
            throw std::runtime_error("Selection signature changed. Run selection_inspect and preview again.");
        result.deleted=s.flags.size()-s.selected;
    }
    const auto bits=toggleBits(op,FLAGS_SELECTED,FLAGS_DELETED);
    auto action=std::make_shared<SelectionAction>(editor);
    for (const auto& s:layers) {
        if (!s->dmng.data.count) continue;
        auto change=std::make_unique<LayerDelta>(s,bits);
        const auto counts=change->plan(editor,op);
        result.affected+=counts.affected;
        result.selected+=counts.selected;
        if (counts.affected) action->changes.push_back(std::move(change));
    }
    if (op==SelectionOp::Delete && !result.affected)
        throw std::runtime_error("No selected Gaussians.");
    commitAction(editor,action);
    return result;
}

void commitSelectionMasks(SplatEditor& editor,std::span<const SelectionMask> masks) {
    auto action=std::make_shared<SelectionAction>(editor);
    for (const auto& mask:masks) {
        const auto count=mask.layer->dmng.data.count;
        if (!count || mask.words.size()!=(size_t(count)+31)/32)
            throw std::invalid_argument("Selection mask does not match the layer.");
        auto change=std::make_unique<LayerDelta>(mask.layer);
        checked(cuMemcpyHtoD(change->storage+2*sizeof(uint32_t),mask.words.data(),
                             mask.words.size()*sizeof(uint32_t)));
        action->changes.push_back(std::move(change));
    }
    commitAction(editor,action);
}

namespace {
void checkShape(SplatEditor& e,const SpatialShape& shape) {
    if (shape.kind==ShapeKind::Sphere) return;
    const auto& t=e.desktopPickTarget;
    if (e.settings.splatRenderer==SPLATRENDERER_INVERSPHERE || e.settings.multiView ||
        !t.framebuffer || t.width<=0 || t.height<=0 || t.cameraPreview)
        throw std::runtime_error("Use a rendered single desktop view.");
    if (!shape.count || shape.count>SpatialShape::maxPoints ||
        (shape.kind==ShapeKind::Rectangle && shape.count!=2))
        throw std::invalid_argument("Invalid spatial selection point count.");
}

void sampleLayer(SplatEditor& e,SNSplats& layer,SpatialMode mode,const SpatialShape& shape,
                 CUdeviceptr mask,bool accumulate,bool preview) {
    auto data=layer.dmng.data;
    data.transform=layer.transform_global;
    void* args[]={&e.desktopPickTarget,&data,const_cast<SpatialShape*>(&shape),&e.settings.splatSize,
                  &mode,&mask,&accumulate,&preview};
    launch(e,"kernel_spatial_hits",data.count,args);
}
} // namespace

void previewSpatial(SplatEditor& e,SpatialMode mode,const SpatialShape* shape) {
    if (!shape) {
        // A layer may have been locked or hidden since the last hover.
        // Clear transient bits without requiring a new editable scope.
        for (const auto& node:e.scene.world->children) {
            const auto layer=std::dynamic_pointer_cast<SNSplats>(node);
            if (!layer || layer->splats || !layer->dmng.data.count) continue;
            auto& data=layer->dmng.data;
            void* args[]={&e.launchArgs,&data};
            launch(e,"kernel_clear_highlighting",data.count,args);
        }
        return;
    }
    checkShape(e,*shape);
    for (const auto& layer:selectionLayers(e,{},true))
        if (layer->dmng.data.count) sampleLayer(e,*layer,mode,*shape,0,false,true);
}

struct SpatialStroke::State {
    SplatEditor& editor;
    SpatialMode mode;
    LayerId id;
    std::vector<std::unique_ptr<LayerDelta>> hits;
    std::optional<ShapeKind> kind;
    State(SplatEditor& e,SpatialMode m,LayerId target):editor(e),mode(m),id(target) {
        const auto bits=m==SpatialMode::Erase || m==SpatialMode::Restore ? FLAGS_DELETED : FLAGS_SELECTED;
        for (const auto& layer:selectionLayers(e,target))
            if (layer->dmng.data.count) hits.push_back(std::make_unique<LayerDelta>(layer,bits));
    }

    // Never reuse a hit mask if a layer was hidden, locked, unloaded or
    // compacted between two desktop samples.
    void validate() const {
        if (kind && *kind!=ShapeKind::Sphere && editor.settings.splatRenderer==SPLATRENDERER_INVERSPHERE)
            throw std::runtime_error("Screen selection cancelled on entering Inversphere.");
        const auto layers=selectionLayers(editor,id);
        for (auto& c:hits)
            if (!c->valid() || std::find(layers.begin(),layers.end(),c->layer)==layers.end())
                throw std::runtime_error("Selection layers changed during the gesture.");
    }
};

SpatialStroke::SpatialStroke(SplatEditor& e,SpatialMode mode,LayerId layer):
    state(std::make_unique<State>(e,mode,layer)) {}
SpatialStroke::~SpatialStroke()=default;

void SpatialStroke::sample(const SpatialShape& shape,bool preview) {
    if (!state || (state->kind && *state->kind!=shape.kind))
        throw std::logic_error("Start a new gesture for a different selection shape.");
    auto& s=*state;
    checkShape(s.editor,shape);
    if (s.kind) s.validate();
    const bool accumulate=s.kind && shape.kind!=ShapeKind::Rectangle;
    for (const auto& c:s.hits)
        sampleLayer(s.editor,*c->layer,s.mode,shape,c->storage,accumulate,preview);
    s.kind=shape.kind;
}

SelectionResult SpatialStroke::commit() {
    auto s=std::move(state);
    if (!s || !s->kind) return {};
    s->validate();
    auto action=std::make_shared<SelectionAction>(s->editor);
    SelectionResult result;
    for (auto& c:s->hits) {
        // Restore may change two independent bits on different rows. Retain
        // both exact masks under a single undo entry, including stale bits.
        std::unique_ptr<LayerDelta> clear;
        CUdeviceptr extra=0;
        if (s->mode==SpatialMode::Restore) {
            clear=std::make_unique<LayerDelta>(c->layer);
            extra=clear->storage;
            checked(cuMemsetD32(extra,0,2));
        }
        checked(cuMemsetD32(c->storage,0,2));
        void* args[]={&c->layer->dmng.data.flags,&c->count,&s->mode,&c->bits,&c->storage,&extra};
        launch(s->editor,"kernel_plan_spatial",c->count,args);
        const auto counts=c->counts();
        result.affected+=counts.affected;
        result.selected+=counts.selected;
        if (counts.affected) action->changes.push_back(std::move(c));
        if (clear) {
            // The second counter of the optional restore mask counts rows
            // that only lost selection, excluding those already counted.
            const auto extraCounts=clear->counts();
            result.affected+=extraCounts.selected;
            if (extraCounts.affected) action->changes.push_back(std::move(clear));
        }
    }
    commitAction(s->editor,action);
    return result;
}
} // namespace splat_editor
