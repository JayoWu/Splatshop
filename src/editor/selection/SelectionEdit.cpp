#include "SelectionEdit.h"
#include "editor/GaussianScope.h"
#include "editor/queries/SelectionEvidence.h"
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
    uint32_t count;
    // Merge undo restores the original allocation and row order even though
    // indexEpoch advances. Physical compaction clears the history first.
    std::weak_ptr<CudaVirtualMemory> allocation;
    CUdeviceptr storage=0;
    size_t bytes() const { return (2+(size_t(count)+31)/32)*sizeof(uint32_t); }
    explicit LayerDelta(const SplatsLayer& s):layer(s),count(s->dmng.data.count),allocation(s->dmng.vm_flags) {
        checked(cuMemAlloc(&storage,bytes()));
    }
    LayerDelta(const LayerDelta&)=delete;
    LayerDelta& operator=(const LayerDelta&)=delete;
    ~LayerDelta() { if (storage) cuMemFree(storage); }

    // The two counters precede a one-bit-per-row mask. Only eight bytes
    // come back to the host for a standard selection command.
    SelectionResult plan(SplatEditor& e,SelectionOp op,uint32_t bits) {
        checked(cuMemsetD32(storage,0,2));
        void* args[]={&layer->dmng.data.flags,&count,&op,&bits,&storage};
        launch(e,"kernel_plan_selection",count,args);
        uint32_t totals[2]{};
        checked(cuMemcpyDtoH(totals,storage,sizeof(totals)));
        return {totals[0],totals[1]};
    }
    void toggle(SplatEditor& e,uint32_t bits) {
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
    uint32_t bits;
    std::vector<std::unique_ptr<LayerDelta>> changes;
    SelectionAction(SplatEditor& e,uint32_t b):editor(e),bits(b) {}
    int64_t byteSize() override {
        int64_t total=0;
        for (const auto& change:changes) total+=change->bytes();
        return total;
    }
    void undo() override { toggle(); }
    void redo() override { toggle(); }
    void toggle() {
        for (const auto& c:changes)
            if (c->count!=c->layer->dmng.data.count || c->allocation.lock()!=c->layer->dmng.vm_flags)
                throw std::runtime_error("Selection history no longer matches the layer.");
        size_t done=0;
        try {
            for (const auto& c:changes) {
                c->toggle(editor,bits);
                ++done;
            }
        } catch (...) {
            while (done) changes[--done]->toggle(editor,bits);
            throw;
        }
    }
};

void commit(SplatEditor& editor,const std::shared_ptr<SelectionAction>& action) {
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
    auto action=std::make_shared<SelectionAction>(editor,bits);
    for (const auto& s:layers) {
        if (!s->dmng.data.count) continue;
        auto change=std::make_unique<LayerDelta>(s);
        const auto counts=change->plan(editor,op,bits);
        result.affected+=counts.affected;
        result.selected+=counts.selected;
        if (counts.affected) action->changes.push_back(std::move(change));
    }
    if (op==SelectionOp::Delete && !result.affected)
        throw std::runtime_error("No selected Gaussians.");
    commit(editor,action);
    return result;
}

void commitSelectionMasks(SplatEditor& editor,std::span<const SelectionMask> masks) {
    auto action=std::make_shared<SelectionAction>(editor,FLAGS_SELECTED);
    for (const auto& mask:masks) {
        const auto count=mask.layer->dmng.data.count;
        if (!count || mask.words.size()!=(size_t(count)+31)/32)
            throw std::invalid_argument("Selection mask does not match the layer.");
        auto change=std::make_unique<LayerDelta>(mask.layer);
        checked(cuMemcpyHtoD(change->storage+2*sizeof(uint32_t),mask.words.data(),
                             mask.words.size()*sizeof(uint32_t)));
        action->changes.push_back(std::move(change));
    }
    commit(editor,action);
}
} // namespace splat_editor
