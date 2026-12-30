#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "render/RenderBackendRegistry.h"
#include <GLFW/glfw3.h>

namespace splat_editor {
namespace {
const char* modeName(int mode) {
    switch (mode) {
        case RENDERMODE_COLOR: return "color";
        case RENDERMODE_NORMAL: return "normal";
        case RENDERMODE_DEPTH: return "depth";
        case RENDERMODE_TILES: return "tiles";
        case RENDERMODE_CORETAIL: return "core_tail";
        case RENDERMODE_HEATMAP: return "heatmap";
        default: return "other";
    }
}

Json describeBackends(int width,int height) {
    Json result=Json::array();
    for (const auto& b:splat_render::backends) {
        const char* error=b.resolutionError(width,height);
        Json entry={{"id",b.id},{"label",b.label},{"tileSize",b.tileSize},
                    {"maxTiles",b.maxTiles?Json(b.maxTiles):Json(nullptr)},{"available",error==nullptr},
                    {"supports",{
                        {"multiview",b.supports(splat_render::MultiView)},
                        {"coreTail",b.supports(splat_render::CoreTail)},
                        {"rade",b.supports(splat_render::RaDe)},
                        {"measurementDepth",b.supports(splat_render::MeasurementDepth)},
                        {"selectionEvidence",b.supports(splat_render::SelectionEvidence)},
                        {"selectorCoverage",b.supports(splat_render::SelectorCoverage)},
                        {"calibratedViews",b.supports(splat_render::CalibratedViews)},
                        {"heatmap",b.supports(splat_render::Heatmap)},
                        {"solid",b.supports(splat_render::Solid)}}}};
        if (error) entry["unavailableReason"]=error;
        result.push_back(std::move(entry));
    }
    return result;
}
} // namespace

Json renderState(SplatEditor& e) {
    auto& s=e.settings;
    const auto& sphere=s.inversphere;
    return {{"renderer",splat_render::get(s.splatRenderer).id},
            {"backends",describeBackends(GLRenderer::width,GLRenderer::height)},
            {"grid",s.showGrid},{"axes",s.showAxes},{"splatSize",s.splatSize},
            {"width",GLRenderer::width},{"height",GLRenderer::height},{"mode",modeName(s.rendermode)},
            {"inversphere",{{"style",sphere.style==INVERSPHERE_NATURAL?"natural":
                                     sphere.style==INVERSPHERE_GLASS?"glass":"crystal"},
                            {"center",Json::array({sphere.centerX,sphere.centerY,sphere.centerZ})},
                            {"radius",sphere.radius},{"farDistance",sphere.farDistance},
                            {"compression",sphere.compression},{"amount",sphere.amount},{"glass",sphere.glass},
                            {"floaterFilter",sphere.floaterFilter},{"stretchLimit",sphere.stretchLimit},
                            {"ior",sphere.ior},{"dispersion",sphere.dispersion},
                            {"selectionOnly",sphere.selectionOnly},{"environment",sphere.environment==0?"studio":"dark"}}},
            {"multiview",{{"enabled",s.multiView},{"pipeline",s.multiViewPipeline?"independent":"shared"}}},
            {"coreTail",{{"enabled",s.rendermode==RENDERMODE_CORETAIL},{"k",s.coreTailK},
                         {"alphaThreshold",s.coreTailCoreAlphaThreshold},{"opacity",s.coreTailCoreOpacity}}},
            {"rade",{{"enabled",s.enableRaDeGeometry},{"mode",s.enableRaDeGeometry?modeName(s.rendermode):"color"}}}};
}

void setRenderer(SplatEditor& e,const std::string& renderer) {
    const auto* backend=splat_render::find(renderer);
    if (!backend) throw std::invalid_argument("Unknown Gaussian renderer.");
    if (backend->code==SPLATRENDERER_INVERSPHERE) {
        ensureFree(e);
        if (e.state.currentAction)
            throw std::runtime_error("Finish the editing tool or apply/cancel the selection preview first.");
    }
    if (!splat_render::select(e.settings,*backend,GLRenderer::width,GLRenderer::height))
        throw std::invalid_argument(backend->resolutionError(GLRenderer::width,GLRenderer::height));
}

void renderTools(EditorApi& r,SplatEditor* e) {
    r.tool("render_multiview","Toggle four desktop views (perspective, front, top, side) with shared or independent "
        "submission. Enabling selects standard 3DGS and exits RaDe and Core-Tail.",
        object({{"enabled",boolean()},{"pipeline",oneOf({"shared","independent"})}},{"enabled"}),[e](const Json& p){
            requireEditableScene(*e);
            auto& s=e->settings;
            splat_render::setMultiView(s,p.at("enabled").get<bool>());
            if (p.contains("pipeline")) s.multiViewPipeline=p.at("pipeline")=="shared"?0:1;
            return renderState(*e);
        });
    r.tool("render_core_tail","Enable or tune single-view 3DGS Core-Tail. k counts exact core splats, "
        "alphaThreshold gates the core, opacity blends it. Enabling exits multiview and RaDe. Set enabled=false to stop.",
        object({{"enabled",boolean()},{"k",integer(1,64)},{"alphaThreshold",num(0,.2)},{"opacity",num(0,1)}}),
        [e](const Json& p){
            requireEditableScene(*e);
            auto& s=e->settings;
            splat_render::setCoreTail(s,p.value("enabled",true));
            s.coreTailK=p.value("k",s.coreTailK);
            s.coreTailCoreAlphaThreshold=p.value("alphaThreshold",s.coreTailCoreAlphaThreshold);
            s.coreTailCoreOpacity=p.value("opacity",s.coreTailCoreOpacity);
            return renderState(*e);
        });
    r.tool("render_rade","Show RaDe-GS color, expected depth or camera-space normals in single-view 3DGS. "
        "Enabling exits multiview, solid display and Core-Tail. Set enabled=false to return to color.",
        object({{"enabled",boolean()},{"mode",oneOf({"color","depth","normal"})}}),[e](const Json& p){
            requireEditableScene(*e);
            const auto mode=p.value("mode","color");
            splat_render::setRaDe(e->settings,p.value("enabled",true),
                mode=="depth"?RENDERMODE_DEPTH:mode=="normal"?RENDERMODE_NORMAL:RENDERMODE_COLOR);
            return renderState(*e);
        });
    r.tool("render_resolution","Resize the desktop render window. Use preset 720p, 1080p or 4k, or provide both width "
        "and height. Check actual dimensions in editor_state.render after the next frame. Does not change video settings.",
        object({{"preset",oneOf({"720p","1080p","4k"})},{"width",integer(320,4096)},{"height",integer(240,4096)}}),
        [e](const Json& p)->Json{
            requireEditableScene(*e);
            int w=0,h=0;
            if (p.contains("preset") && p.size()==1) {
                auto preset=p.at("preset");
                w=preset=="720p"?1280:preset=="1080p"?1920:3840;
                h=w*9/16;
            } else if (!p.contains("preset") && p.contains("width") && p.contains("height")) {
                w=p.at("width"); h=p.at("height");
            } else throw std::invalid_argument("Choose a preset or specify both width and height.");
            if (const auto* error=splat_render::get(e->settings.splatRenderer).resolutionError(w,h))
                throw std::invalid_argument(error);
            auto window=GLRenderer::window;
            if (glfwGetWindowAttrib(window,GLFW_MAXIMIZED)) glfwRestoreWindow(window);
            glfwSetWindowSize(window,w,h);
            int actualWidth=0,actualHeight=0;
            glfwGetWindowSize(window,&actualWidth,&actualHeight);
            return {{"width",actualWidth},{"height",actualHeight},{"requestedWidth",w},{"requestedHeight",h}};
        });
}
} // namespace splat_editor
