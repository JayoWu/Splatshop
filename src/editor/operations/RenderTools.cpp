#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include <GLFW/glfw3.h>

namespace splat_editor {
namespace {
const char* modeName(int mode) {
    switch (mode) {
        case RENDERMODE_COLOR: return "color";
        case RENDERMODE_NORMAL: return "normal";
        case RENDERMODE_DEPTH: return "depth";
        case RENDERMODE_CORETAIL: return "core_tail";
        case RENDERMODE_HEATMAP: return "heatmap";
        default: return "other";
    }
}

// The advanced paths use different staging and output layouts. Start each one
// from the standard desktop 3DGS renderer, with the other two paths disabled.
void standardView(SplatEditor& e) {
    auto& s=e.settings;
    s.splatRenderer=SPLATRENDERER_3DGS;
    s.multiView=false;
    s.enableRaDeGeometry=false;
    s.showRaDeGeometryPanel=false;
    s.rendermode=RENDERMODE_COLOR;
}
} // namespace

Json renderState(SplatEditor& e) {
    auto& s=e.settings;
    return {{"renderer",s.splatRenderer==SPLATRENDERER_3DGS?"3dgs":
            s.splatRenderer==SPLATRENDERER_SORT_FREE?"sort_free":"perspective"},
            {"grid",s.showGrid},{"axes",s.showAxes},{"splatSize",s.splatSize},
            {"width",GLRenderer::width},{"height",GLRenderer::height},{"mode",modeName(s.rendermode)},
            {"multiview",{{"enabled",s.multiView},{"pipeline",s.multiViewPipeline?"independent":"shared"}}},
            {"coreTail",{{"enabled",s.rendermode==RENDERMODE_CORETAIL},{"k",s.coreTailK},
                         {"alphaThreshold",s.coreTailCoreAlphaThreshold},{"opacity",s.coreTailCoreOpacity}}},
            {"rade",{{"enabled",s.enableRaDeGeometry},{"mode",s.enableRaDeGeometry?modeName(s.rendermode):"color"}}}};
}

void setRenderer(SplatEditor& e,const std::string& renderer) {
    auto& s=e.settings;
    if (renderer=="perspective" && ((GLRenderer::width+7)/8)*((GLRenderer::height+7)/8)>65536)
        throw std::invalid_argument("Reduce resolution before using the 8x8 perspective renderer.");
    if (renderer!="3dgs" && (s.multiView || s.enableRaDeGeometry || s.rendermode==RENDERMODE_CORETAIL))
        standardView(e);
    s.splatRenderer=renderer=="3dgs"?SPLATRENDERER_3DGS:
        renderer=="sort_free"?SPLATRENDERER_SORT_FREE:SPLATRENDERER_PERSPECTIVE_CORRECT;
}

void renderTools(EditorApi& r,SplatEditor* e) {
    r.tool("render_multiview","Toggle four desktop views (perspective, front, top, side) with shared or independent "
        "submission. Enabling selects standard 3DGS and exits RaDe and Core-Tail.",
        object({{"enabled",boolean()},{"pipeline",oneOf({"shared","independent"})}},{"enabled"}),[e](const Json& p){
            requireEditableScene(*e);
            auto& s=e->settings;
            bool enabled=p.at("enabled");
            if (enabled) standardView(*e);
            if (p.contains("pipeline")) s.multiViewPipeline=p.at("pipeline")=="shared"?0:1;
            s.multiView=enabled;
            return renderState(*e);
        });
    r.tool("render_core_tail","Enable or tune single-view 3DGS Core-Tail. k counts exact core splats, "
        "alphaThreshold gates the core, opacity blends it. Enabling exits multiview and RaDe. Set enabled=false to stop.",
        object({{"enabled",boolean()},{"k",integer(1,64)},{"alphaThreshold",num(0,.2)},{"opacity",num(0,1)}}),
        [e](const Json& p){
            requireEditableScene(*e);
            auto& s=e->settings;
            if (p.value("enabled",true)) {
                standardView(*e);
                s.rendermode=RENDERMODE_CORETAIL;
            } else if (s.rendermode==RENDERMODE_CORETAIL) s.rendermode=RENDERMODE_COLOR;
            s.coreTailK=p.value("k",s.coreTailK);
            s.coreTailCoreAlphaThreshold=p.value("alphaThreshold",s.coreTailCoreAlphaThreshold);
            s.coreTailCoreOpacity=p.value("opacity",s.coreTailCoreOpacity);
            return renderState(*e);
        });
    r.tool("render_rade","Show RaDe-GS color, expected depth or camera-space normals in single-view 3DGS. "
        "Enabling exits multiview, solid display and Core-Tail. Set enabled=false to return to color.",
        object({{"enabled",boolean()},{"mode",oneOf({"color","depth","normal"})}}),[e](const Json& p){
            requireEditableScene(*e);
            auto& s=e->settings;
            if (p.value("enabled",true)) {
                standardView(*e);
                s.showSolid=false;
                s.enableRaDeGeometry=true;
                auto mode=p.value("mode","color");
                s.rendermode=mode=="depth"?RENDERMODE_DEPTH:mode=="normal"?RENDERMODE_NORMAL:RENDERMODE_COLOR;
            } else if (s.enableRaDeGeometry) standardView(*e);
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
            if (e->settings.splatRenderer==SPLATRENDERER_PERSPECTIVE_CORRECT && ((w+7)/8)*((h+7)/8)>65536)
                throw std::invalid_argument("Choose 3DGS or a smaller resolution for this tile count.");
            auto window=GLRenderer::window;
            if (glfwGetWindowAttrib(window,GLFW_MAXIMIZED)) glfwRestoreWindow(window);
            glfwSetWindowSize(window,w,h);
            int actualWidth=0,actualHeight=0;
            glfwGetWindowSize(window,&actualWidth,&actualHeight);
            return {{"width",actualWidth},{"height",actualHeight},{"requestedWidth",w},{"requestedHeight",h}};
        });
}
} // namespace splat_editor
