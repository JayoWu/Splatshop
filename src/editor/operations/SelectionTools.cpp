#include "editor/GaussianScope.h"
#include "BoxArguments.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace splat_editor {
namespace {
using namespace gaussian_rows;

struct Bounds {
    vec3 lo{std::numeric_limits<float>::max()},hi{std::numeric_limits<float>::lowest()};
    glm::dvec3 sum{0};
    size_t count=0;
    void add(vec3 point) {
        lo=glm::min(lo,point);
        hi=glm::max(hi,point);
        sum+=glm::dvec3(point);
        ++count;
    }
    Json result() const {
        Json state={{"selected",count},{"bounds",nullptr},{"center",nullptr},{"centroid",nullptr}};
        if (count) {
            state["bounds"]={{"min",vec(lo)},{"max",vec(hi)}};
            state["center"]=vec(.5f*lo+.5f*hi);
            state["centroid"]=vec(sum/double(count));
        }
        return state;
    }
};

template<class Visit> void visitPositions(const Scope& layer,Visit visit) {
    auto& d=layer.layer->dmng.data;
    for (size_t start=0;start<d.count;start+=batchSize) {
        auto positions=read(d.position+start,std::min(batchSize,size_t(d.count)-start));
        for (size_t i=0;i<positions.size();++i) {
            auto flags=layer.flags[start+i];
            if (flags&FLAGS_DELETED) continue;
            auto point=vec3(layer.layer->transform_global*vec4(positions[i],1.f));
            visit(uint32_t(start+i),bool(flags&FLAGS_SELECTED),point);
        }
    }
}

Json selectionState(SplatEditor& e,const Json& p) {
    Bounds total;
    size_t deleted=0,live=0;
    Json layers=Json::array();
    for (auto& s:scope(e,p,true)) {
        Bounds bounds;
        if (s.selected) visitPositions(s,[&](uint32_t,bool selected,vec3 point) {
            if (selected) { bounds.add(point); total.add(point); }
        });
        auto info=bounds.result();
        info["id"]=s.layer->ID;
        info["live"]=s.live;
        info["deleted"]=s.flags.size()-s.live;
        live+=s.live;
        deleted+=s.flags.size()-s.live;
        layers.push_back(std::move(info));
    }
    Json result=total.result();
    result["layers"]=std::move(layers);
    result["live"]=live;
    result["deleted"]=deleted;
    return result;
}

SpatialMode selectionMode(const Json& p) {
    const auto name=p.value("mode","replace");
    return name=="add" ? SpatialMode::Add : name=="subtract" ? SpatialMode::Subtract :
           name=="intersect" ? SpatialMode::Intersect : SpatialMode::Replace;
}

template<class Inside> Json selectWhere(SplatEditor& e,const Json& p,Inside inside) {
    const auto mode=selectionMode(p);
    std::vector<SelectionMask> changes;
    size_t selected=0,affected=0;
    for (auto& s:scope(e,p)) {
        SelectionMask mask{s.layer};
        const auto before=affected;
        visitPositions(s,[&](uint32_t i,bool old,vec3 point) {
            const bool next=selectedAfter(mode,old,inside(point));
            if (next!=old) {
                if (mask.words.empty()) mask.words.resize((s.flags.size()+31)/32);
                mask.words[i/32]|=1u<<(i%32);
                ++affected;
            }
            if (next) ++selected;
        });
        if (affected!=before) changes.push_back(std::move(mask));
    }
    commitSelectionMasks(e,changes);
    return {{"selected",selected},{"affected",affected}};
}

Json spatial(SplatEditor& e,const Json& p,ShapeKind kind) {
    requireEditableScene(e);
    SpatialShape shape;
    shape.kind=kind;
    if (kind==ShapeKind::Sphere) {
        const auto center=readVec(p.at("center"));
        shape.centerX=center.x;
        shape.centerY=center.y;
        shape.centerZ=center.z;
        shape.radius=p.at("radius");
    } else {
        // Reject before converting normalized points against the unavailable pick target.
        if (e.settings.splatRenderer==SPLATRENDERER_INVERSPHERE)
            throw std::runtime_error("Screen selection is unavailable in Inversphere. Switch to a regular renderer first.");
        const auto& t=e.desktopPickTarget;
        const bool pixels=p.value("units","normalized")=="pixels";
        auto point=[&](float x,float y) -> ScreenPoint {
            if (pixels ? (x>t.width || y>t.height) : (x>1 || y>1))
                throw std::invalid_argument("Screen point outside viewport.");
            return pixels ? ScreenPoint{x,y} : ScreenPoint{x*t.width,y*t.height};
        };
        shape.border=p.value("intersection","center")=="border";
        if (kind==ShapeKind::Rectangle) {
            const auto& v=p.at("rect");
            shape.points[0]=point(v.at(0),v.at(1));
            shape.points[1]=point(v.at(2),v.at(3));
            shape.count=2;
            if (shape.points[0].x>=shape.points[1].x || shape.points[0].y>=shape.points[1].y)
                throw std::invalid_argument("Expected left < right and top < bottom.");
        } else {
            shape.radius=p.at("radiusPx");
            shape.minSplatSizePx=p.value("minSplatSizePx",0.f);
            if (p.at("points").size()>SpatialShape::maxPoints)
                throw std::invalid_argument("Too many brush samples.");
            for (const auto& v:p.at("points")) shape.points[shape.count++]=point(v.at(0),v.at(1));
        }
    }
    LayerId id;
    if (p.contains("id")) id=p.at("id").get<int64_t>();
    SpatialStroke stroke(e,selectionMode(p),id);
    stroke.sample(shape,false);
    const auto result=stroke.commit();
    return {{"selected",result.selected},{"affected",result.affected}};
}

// Store one packed color per changed row. Exchange makes undo and redo exact
// without assuming that a nonlinear correction can be inverted.
struct ColorChange {
    SplatsLayer layer;
    struct Row { uint32_t index; Color value; };
    std::vector<Row> rows;
    void exchange() {
        auto& d=layer->dmng.data;
        size_t j=0;
        while (j<rows.size()) {
            size_t first=rows[j].index, n=std::min(batchSize,size_t(d.count)-first);
            auto colors=read(d.color+first,n);
            while (j<rows.size() && rows[j].index<first+n) {
                auto& row=rows[j++];
                std::swap(row.value,colors.at(row.index-first));
            }
            write(d.color+first,colors);
            if (d.shDegree) checkTransfer(cuMemsetD32(CUdeviceptr(d.color_resolved+first),0,n));
        }
        layer->contentRevision++;
        layer->dirty=true;
    }
};

template<class Paint> Json editColors(SplatEditor& e,const Json& p,Paint paint) {
    const bool onlySelected=p.value("selectedOnly",true);
    if (!onlySelected && !p.contains("id"))
        throw std::invalid_argument("Specify id for whole-layer correction.");
    auto changes=std::make_shared<std::vector<ColorChange>>();
    size_t count=0;
    bool matched=false;
    for (auto& s:scope(e,p)) {
        if (onlySelected && !s.selected) continue;
        auto& d=s.layer->dmng.data;
        ColorChange change{s.layer};
        for (size_t first=0;first<d.count;first+=batchSize) {
            auto colors=read(d.color+first,std::min(batchSize,size_t(d.count)-first));
            for (size_t i=0;i<colors.size();++i) {
                auto flags=s.flags[first+i];
                if ((flags&FLAGS_DELETED) || (onlySelected && !(flags&FLAGS_SELECTED))) continue;
                matched=true;
                auto result=Color::fromNormalized(paint(colors[i].normalized()));
                if (result.r==colors[i].r && result.g==colors[i].g && result.b==colors[i].b) continue;
                result.a=colors[i].a;
                change.rows.push_back({uint32_t(first+i),result});
            }
        }
        count+=change.rows.size();
        if (!change.rows.empty()) changes->push_back(std::move(change));
    }
    if (!matched) throw std::runtime_error("No matching Gaussians to paint.");
    if (!count) return {{"affected",0}};
    auto toggle=[changes]{for(auto& change:*changes) change.exchange();};
    toggle();
    e.addAction({.undo=toggle,.redo=toggle});
    return {{"affected",count}};
}

mat4 alignmentFrame(const Json& points) {
    auto a=readVec(points.at(0)),b=readVec(points.at(1)),c=readVec(points.at(2));
    auto edge=b-a, other=c-a, normal=glm::cross(other,edge);
    if (!(glm::length(edge)>1e-6f && glm::length(other)>1e-6f &&
          glm::length(normal)>1e-5f*glm::length(edge)*glm::length(other)))
        throw std::invalid_argument("Choose three distinct, non-collinear world points.");
    // Same centroid and axes as ThreePointAlignAction, without adding a unit
    // normal to a potentially large world coordinate.
    auto center=(a+b+c)/3.f;
    return glm::lookAt(vec3(0),glm::normalize(normal),glm::normalize(edge))*glm::translate(mat4(1),-center);
}
} // namespace

void selectionTools(EditorApi& r,SplatEditor* e) {
    auto id=integer(0,INT_MAX);
    auto mode=oneOf({"replace","add","subtract","intersect"});
    auto units=oneOf({"normalized","pixels"});
    auto coord=num(0,1e6);
    r.tool("selection_state","Inspect ordinary Gaussian selection in world space. Returns selected/live/deleted counts, "
        "bounds, bounds center and centroid. Defaults to visible unlocked layers. Explicit id also inspects locked or hidden layers.",
        object({{"id",id}}),[e](const Json& p){return selectionState(*e,p);},true);
    const auto intersection=oneOf({"center","border"});
    r.tool("select_brush","Select through occluders along a continuous stroke of [x,y] points. Top left origin, normalized "
        "by default. radiusPx is always native pixels. One point makes a disk. Test centers by default or use "
        "intersection=border for projected ellipses. minSplatSizePx filters by projected major radius. Default mode replace.",
        object({{"id",id},{"mode",mode},{"units",units},{"points",arrayOf(arrayOf(coord,2,2),1,SpatialShape::maxPoints)},
                {"radiusPx",num(.1,4096)},{"intersection",intersection},{"minSplatSizePx",num(0,1000)}},
                {"points","radiusPx"}),[e](const Json& p){return spatial(*e,p,ShapeKind::Brush);});
    r.tool("select_rectangle","Select through occluders inside rect [left,top,right,bottom]. Top left origin, normalized "
        "by default. Test centers by default or use intersection=border for projected ellipses. Default mode replace.",
        object({{"id",id},{"mode",mode},{"units",units},{"rect",arrayOf(coord,4,4)},{"intersection",intersection}},
               {"rect"}),[e](const Json& p){return spatial(*e,p,ShapeKind::Rectangle);});
    r.tool("select_sphere","Select Gaussian centers inside a world-space sphere. Optional layer id and mode (default replace).",
        object({{"id",id},{"mode",mode},{"center",xyz()},{"radius",num(1e-6,1e9)}},{"center","radius"}),
        [e](const Json& p){return spatial(*e,p,ShapeKind::Sphere);});
    r.tool("select_box","Select ordinary Gaussian centers in a world-space box, independent of Mesh Proxy. "
        "Full XYZ size and optional XYZ rotation in degrees. Optional layer id and mode (default replace).",
        object({{"id",id},{"mode",mode},{"center",xyz()},{"size",xyz(.0001,1e9)},
                {"degrees",xyz(-36000,36000)}},{"center","size"}),[e](const Json& p){
            auto region=parseBox(p).region();
            return selectWhere(*e,p,[&](vec3 point){return region.contains(point);});
        });
    r.tool("paint_color","Blend the selected Gaussians' base RGB toward color [r,g,b] in [0,1]. "
        "Strength defaults to 1. Opacity and directional SH are unchanged. Undoable.",
        object({{"id",id},{"color",xyz(0,1)},{"strength",num(0,1)}},{"color"}),[e](const Json& p){
            auto color=readVec(p.at("color"));
            float strength=p.value("strength",1.f);
            return editColors(*e,p,[&](vec4 old){return vec4(glm::mix(vec3(old),color,strength),old.a);});
        });
    r.tool("color_correction","Apply editor color correction to selected Gaussians, preserving opacity and higher SH. "
        "Hue in degrees. To affect a full layer pass its id and selectedOnly=false. Undoable.",
        object({{"id",id},{"selectedOnly",boolean()},{"brightness",num(-150,150)},{"contrast",num(-100,100)},
                {"gamma",num(.01,3)},{"hue",num(-160,160)},{"saturation",num(-1,1)},{"lightness",num(-1,1)}}),
        [e](const Json& p){
            ColorCorrection c;
            c.brightness=p.value("brightness",0.f); c.contrast=p.value("contrast",0.f);
            c.gamma=p.value("gamma",1.f); c.hue=p.value("hue",0.f);
            c.saturation=p.value("saturation",0.f); c.lightness=p.value("lightness",0.f);
            if (!c.brightness && !c.contrast && c.gamma==1 && !c.hue && !c.saturation && !c.lightness)
                throw std::invalid_argument("Specify a non-neutral correction.");
            return editColors(*e,p,[&](vec4 value){return applyColorCorrection(value,c);});
        });
    auto triangle=arrayOf(xyz(),3,3);
    r.tool("align_three_points","Align a layer from three ordered world points. By default center their plane at the origin "
        "and level it like the editor. Supply targetPoints to rigidly align the two triangle frames by centroid and axes.",
        object({{"id",id},{"points",triangle},{"targetPoints",triangle}},{"id","points"}),[e](const Json& p){
            requireEditableScene(*e);
            auto node=layerById(*e,p);
            if (auto g=std::dynamic_pointer_cast<SNSplats>(node); g && g->splats)
                throw std::runtime_error("Wait for the layer to finish loading.");
            mat4 mapping=alignmentFrame(p.at("points"));
            if (p.contains("targetPoints")) mapping=glm::inverse(alignmentFrame(p.at("targetPoints")))*mapping;
            auto parent=e->scene.world->transform_global;
            setLayerTransform(*e,node,glm::inverse(parent)*mapping*parent*node->transform);
            return layerState(*node);
        });
}
} // namespace splat_editor
