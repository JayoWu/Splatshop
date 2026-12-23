#include "SplatEditor.h"
#include "mesh_proxy/Control.h"
#include "Tools.h"

namespace splat_mcp {
namespace {
using namespace mesh_proxy;

Json status(SplatEditor& e) {
    auto s=e.meshProxy.inspect();
    auto boxes=Json::array();
    for (auto& b:s.selection.boxes) {
        auto m=b.matrix();
        glm::vec3 center,angles,size;
        ImGuizmo::DecomposeMatrixToComponents(&m[0][0],&center.x,&angles.x,&size.x);
        boxes.push_back({{"center",vec(b.center)},{"size",vec(b.size)},{"degrees",vec(angles)}});
    }
    Json result={{"phase",s.phase},{"message",s.message},{"ready",s.ready},
                 {"resolution",s.settings.resolution},{"opacity",s.settings.threshold},
                 {"selected",s.selected},{"boxes",boxes},{"active",s.selection.active},
                 {"highlight",s.selection.highlight}};
    if (s.phase=="preview") {
        auto& a=s.preview;
        auto& d=a.edit;
        auto& l=a.light;
        result["vertices"]=s.vertices;
        result["triangles"]=s.triangles;
        result["preview"]={{"axis",d.axis},{"bend",d.bend},{"twist",d.twist},{"wave",d.wave},
            {"stretch",d.stretch},{"alternatePlane",d.alternatePlane},{"handle",d.handle},
            {"offset",vec(d.translation)},{"falloff",d.radius},{"fixed",a.fixed},{"wireframe",a.wire},
            {"strength",l.strength},{"ambient",l.ambient},{"direction",vec(l.direction)},
            {"color",vec(l.color)},{"shadows",l.shadows},{"cast",l.cast}};
    }
    return result;
}

SelectionBox parseBox(const Json& b) {
    SelectionBox box{readVec(b.at("center")),readVec(b.at("size"))};
    if (b.contains("degrees")) {
        auto angles=readVec(b.at("degrees"));
        glm::vec3 scale(1);
        glm::mat4 matrix(1);
        ImGuizmo::RecomposeMatrixFromComponents(&box.center.x,&angles.x,&scale.x,&matrix[0][0]);
        box.setRotation(glm::mat3(matrix));
    }
    return box;
}

void updatePreview(Preview& a,const Json& p) {
    auto& d=a.edit;
    auto& l=a.light;
    d.axis=p.value("axis",d.axis);
    d.bend=p.value("bend",d.bend);
    d.twist=p.value("twist",d.twist);
    d.wave=p.value("wave",d.wave);
    d.stretch=p.value("stretch",d.stretch);
    d.alternatePlane=p.value("alternatePlane",d.alternatePlane);
    d.handle=p.value("handle",d.handle);
    d.radius=p.value("falloff",d.radius);
    if (p.contains("offset")) d.translation=readVec(p.at("offset"));
    a.fixed=p.value("fixed",a.fixed);
    a.wire=p.value("wireframe",a.wire);
    l.strength=p.value("strength",l.strength);
    l.ambient=p.value("ambient",l.ambient);
    l.shadows=p.value("shadows",l.shadows);
    l.cast=p.value("cast",l.cast);
    if (p.contains("color")) l.color=readVec(p.at("color"));
    if (p.contains("direction")) l.direction=readVec(p.at("direction"));
}
} // namespace

void proxyTools(Registry& r,SplatEditor* e) {
    using namespace mesh_proxy;
    auto inspect=[e](const Json&){return status(*e);};
    r.resource("splatshop://mesh-proxy/state","Boxes, selected Gaussians, build phase and preview settings.",inspect);
    r.tool("mesh_proxy_state","Poll phase and ready after building or editing. Read boxes before replacing them.",
           object(),inspect,true);
    auto box=object({{"center",xyz()},{"size",xyz(0.0001,1e9)},{"degrees",xyz(-36000,36000)}},{"center","size"});
    r.tool("mesh_proxy_boxes",
        "On the selected static Gaussian layer, replace the union of 1-16 world boxes. Supply center, full local size and XYZ degrees. Omit boxes to retain them or start at the camera target. Active index is zero-based.",
        object({{"boxes",arrayOf(box,1,16)},{"active",integer(0,15)},{"highlight",boolean()}}),
        [e](const Json& p) {
            auto selection=e->meshProxy.inspect().selection;
            if (p.contains("boxes")) {
                selection.boxes.clear();
                for (const auto& b:p.at("boxes")) selection.boxes.push_back(parseBox(b));
                selection.active=0;
            }
            selection.active=p.value("active",selection.active);
            selection.highlight=p.value("highlight",selection.highlight);
            e->meshProxy.selectBoxes(*e,std::move(selection));
            return status(*e);
        });
    auto resolution=integer(32,128);
    resolution["enum"]={32,64,128};
    r.tool("mesh_proxy_build","Begin asynchronous mesh extraction and binding. Defaults to current boxes. Poll mesh_proxy_state for phase preview or failure.",
        object({{"source",oneOf({"boxes","selection","layer"})},{"resolution",resolution},{"opacity",num(0.02,0.95)}}),
        [e](const Json& p){
            auto s=e->meshProxy.inspect().settings;
            s.resolution=p.value("resolution",s.resolution);
            s.threshold=p.value("opacity",s.threshold);
            auto scope=p.value("source","boxes");
            e->meshProxy.build(*e,scope=="boxes"?Source::Boxes:scope=="selection"?Source::Selection:Source::Layer,s);
            return status(*e);
        });
    r.tool("mesh_proxy_preview","Patch live deformation, light and shadow settings. Axis 0/1/2 = X/Y/Z. Bend and twist in radians. Handle is a zero-based vertex index or -1. Check ready on next frame.",
        object({{"axis",integer(0,2)},{"bend",num(-1.8,1.8)},{"twist",num(-3.14,3.14)},
            {"wave",num(-0.15,0.15)},{"stretch",num(-0.65,1)},{"alternatePlane",boolean()},
            {"handle",integer(-1,100000000)},{"offset",xyz(-0.3,0.3)},{"falloff",num(0.02,0.7)},
            {"fixed",boolean()},{"wireframe",boolean()},{"strength",num(0,1)},{"ambient",num(0,1)},
            {"direction",xyz(-1,1)},{"color",xyz(0,1)},{"shadows",boolean()},{"cast",boolean()}}),
        [e](const Json& p) {
            auto preview=e->meshProxy.inspect().preview;
            updatePreview(preview,p);
            e->meshProxy.applyPreview(*e,preview);
            return status(*e);
        });
    r.tool("mesh_proxy_finish","Reset deformation, discard, return to edit_boxes, or keep as an undoable new layer (hides source). No file is written.",
        object({{"action",oneOf({"reset","edit_boxes","discard","keep"})}},{"action"}),
        [e](const Json& p){
            const auto& a=p.at("action");
            e->meshProxy.finish(*e,a=="discard"?Finish::Discard:a=="keep"?Finish::Keep:
                a=="edit_boxes"?Finish::EditBoxes:Finish::Reset);
            return status(*e);
        },false,true);
}
} // namespace splat_mcp
