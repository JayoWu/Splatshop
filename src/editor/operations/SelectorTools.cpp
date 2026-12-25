#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#ifdef SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR
#include "actions/GaussianSelectorAction.h"
#include "mesh_proxy/Control.h"

namespace splat_editor {
namespace {
Json inspect(SplatEditor& e) {
    auto action=std::dynamic_pointer_cast<GaussianSelectorAction>(e.state.currentAction);
    auto runtime=e.gaussianSelector;
    if (!action || !runtime) return {{"phase","Inactive"},{"ready",false}};
    auto target=action->requestTarget.lock();
    Json state={{"phase",gaussianSelectorStateName(runtime->state())},{"ready",runtime->hasPreview()},
            {"message",runtime->message()},{"scoped",runtime->scopedGaussianCount()},
            {"superpoints",runtime->superpointCount()},{"request",runtime->requestId()}};
    if (target) state["id"]=target->ID;
    if (runtime->hasPreview()) {
        state["previewSelected"]=runtime->previewCount();
        state["degradedAppearance"]=runtime->diagnostics().degradedAppearance;
    }
    return state;
}

Json preview(SplatEditor& e,const Json& params) {
    auto phase=e.meshProxy.inspect().phase;
    auto layer=std::dynamic_pointer_cast<SNSplats>(e.getSelectedNode());
    if (!layer || !layer->visible || layer->locked || layer->splats || !layer->dmng.data.count)
        throw std::runtime_error("Select a visible loaded and unlocked 3DGS layer.");
    if (e.cameraStudio->isOpen() || e.ovr->isActive() || (phase!="idle" && phase!="closed"))
        throw std::runtime_error("Use the desktop view. Finish Camera Studio and Mesh Proxy first.");
    auto action=std::dynamic_pointer_cast<GaussianSelectorAction>(e.state.currentAction);
    if (e.state.currentAction && (!action || action->drawing || action->draggingRoi))
        throw std::runtime_error("Finish the current interaction first.");
    if (!action) action=std::make_shared<GaussianSelectorAction>();
    if (!action->supportedRenderer()) throw std::runtime_error("Switch to standard single-view 3DGS.");
    const int w=GLRenderer::width, h=GLRenderer::height;
    auto pixel=[&](const Json& x, const Json& y) {
        return ImVec2(x.get<float>()*(w-1), (1-y.get<float>())*(h-1));
    };
    const auto& roi=params.at("roi");
    auto first=pixel(roi[0],roi[1]), last=pixel(roi[2],roi[3]);
    if (last.x-first.x<4 || first.y-last.y<4) throw std::invalid_argument("ROI must have positive width and height of at least 4 pixels.");
    for (auto key:{"foreground","background"}) if (params.contains(key))
        for (auto& point:params.at(key)) {
            auto p=pixel(point[0],point[1]);
            if (p.x<first.x || p.x>last.x || p.y>first.y || p.y<last.y)
                throw std::invalid_argument("Place seeds inside the ROI.");
        }
    if (!e.state.currentAction) {
        bool show=e.settings.showDevFeatures;
        e.setAction(action);
        e.settings.showDevFeatures=show;
    }
    auto runtime=e.gaussianSelector;
    action->invalidate();
    runtime->clearAllEvidence();
    action->currentView=runtime->evidenceViewKey(w,h,mat4(GLRenderer::camera->view),GLRenderer::camera->proj);
    action->canvases.erase(action->currentView);
    auto& canvas=action->canvas();
    canvas.roiStart=first;
    canvas.roiEnd=last;
    canvas.hasRoi=true;
    action->drawRoi=false;
    action->brushSize=params.value("radius",14.0f);
    auto paint=[&](const char* name,GaussianSelectorAction::StrokeMode mode) {
        if (!params.contains(name)) return;
        action->strokeMode=mode;
        action->strokeSegmentBegin=canvas.segments.size();
        for (auto& point:params.at(name)) {
            auto p=pixel(point[0],point[1]);
            action->paintLine(canvas,p,p);
        }
        action->finishStroke(canvas);
    };
    paint("background",GaussianSelectorAction::StrokeMode::Background);
    paint("foreground",GaussianSelectorAction::StrokeMode::Foreground);
    action->solve(false);
    return inspect(e);
}
} // namespace

void selectorTools(EditorApi& r,SplatEditor* e) {
    auto state=[e](const Json&){return inspect(*e);};
    r.resource("splatshop://selector/state","GaussianSelector progress and diagnostics.",state);
    r.tool("selector_state","Poll until ready or Failed, Stale, Cancelled or Inactive. previewSelected counts the green preview. scoped is the candidate count. Check viewport_capture before applying.",object(),state,true);
    auto point=arrayOf(num(0,1),2,2);
    r.tool("selector_preview","Replace current view strokes and preview GaussianSelector on a selected static layer. Use normalized viewport coordinates from top left. ROI is [left,top,right,bottom]. Foreground and background are arrays of [x,y] seed points. Radius in full viewport pixels.",
        object({{"roi",arrayOf(num(0,1),4,4)},{"foreground",arrayOf(point,1,64)},
                {"background",arrayOf(point,0,64)},{"radius",num(2,60)}},{"roi","foreground"}),
        [e](const Json& p){return preview(*e,p);},false,true);
    r.tool("selector_finish","Cancel or commit a ready GaussianSelector preview to the ordinary selection. Replace only affects the ROI domain. Applying is undoable. Pass expectedRequest from selector_state to reject a changed preview.",
        object({{"action",oneOf({"cancel","replace","add","subtract","intersect"})},{"expectedRequest",integer(0,INT_MAX)}},{"action"}),
        [e](const Json& p)->Json{
            auto action=std::dynamic_pointer_cast<GaussianSelectorAction>(e->state.currentAction);
            if (!action) throw std::runtime_error("GaussianSelector is not active.");
            auto& op=p.at("action");
            if (p.contains("expectedRequest") && p.at("expectedRequest")!=e->gaussianSelector->requestId())
                throw std::runtime_error("Preview changed. Check selector_state and inspect the new preview.");
            if (op!="cancel") {
                if (!e->gaussianSelector->hasPreview() || action->requestTarget.lock()!=action->selectedTarget())
                    throw std::runtime_error("A ready preview for the current layer is required.");
                using Mode=gaussian_selector::ApplyMode;
                auto mode=op=="add"?Mode::Add:op=="subtract"?Mode::Subtract:op=="intersect"?Mode::Intersect:Mode::Replace;
                if (!e->gaussianSelector->apply(mode)) throw std::runtime_error(e->gaussianSelector->message());
            }
            e->setAction(nullptr);
            return {{"applied",op!="cancel"},{"sceneSelected",e->getNumSelectedSplats()}};
        },false,true);
}
} // namespace splat_editor
#endif
