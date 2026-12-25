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

enum class Mode { Replace, Add, Subtract, Intersect };
template<class Inside> Json selectWhere(SplatEditor& e,const Json& p,Inside inside) {
    auto name=p.value("mode","replace");
    auto mode=name=="add" ? Mode::Add : name=="subtract" ? Mode::Subtract :
              name=="intersect" ? Mode::Intersect : Mode::Replace;
    auto changes=std::make_shared<FlagChanges>();
    size_t selected=0,affected=0;
    for (auto& s:scope(e,p)) {
        FlagChange c{s.layer};
        visitPositions(s,[&](uint32_t i,bool old,vec3 point) {
            const bool next=mode==Mode::Replace ? inside(point) : mode==Mode::Add ? old || inside(point) :
                            mode==Mode::Subtract ? old && !inside(point) : old && inside(point);
            if (next!=old) c.rows.push_back(i);
            if (next) ++selected;
        });
        affected+=c.rows.size();
        if (!c.rows.empty()) changes->push_back(std::move(c));
    }
    applyFlags(e,changes,FLAGS_SELECTED);
    return {{"selected",selected},{"affected",affected}};
}

// Both screen tools test projected centers, including occluded Gaussians.
// Brush strokes cover continuous line segments between supplied coordinates.
struct Screen {
    mat4 viewProjection;
    vec2 size;
    bool pixels;
    explicit Screen(SplatEditor& e,const Json& p) : pixels(p.value("units","normalized")=="pixels") {
        requireEditableScene(e);
        auto& t=e.desktopPickTarget;
        if (e.settings.multiView || !t.framebuffer || t.width<=0 || t.height<=0)
            throw std::runtime_error("Use a rendered single desktop view.");
        size=vec2(t.width,t.height);
        viewProjection=t.proj*t.view;
    }
    vec2 point(float x,float y) const {
        if (pixels ? (x>size.x || y>size.y) : (x>1 || y>1))
            throw std::invalid_argument("Screen point outside viewport.");
        return pixels ? vec2(x,y) : vec2(x,y)*size;
    }
    bool project(vec3 world,vec2& pixel) const {
        auto clip=viewProjection*vec4(world,1.f);
        if (!(clip.w>0 && std::abs(clip.x)<=clip.w && std::abs(clip.y)<=clip.w)) return false;
        pixel=vec2(.5f+.5f*clip.x/clip.w,.5f-.5f*clip.y/clip.w)*size;
        return true;
    }
};

Json brush(SplatEditor& e,const Json& p) {
    Screen screen(e,p);
    struct Segment { vec2 a,delta,lo,hi; float inverseLength2; };
    std::vector<Segment> stroke;
    float radius=p.at("radiusPx");
    vec2 prev(0);
    for (const auto& v:p.at("points")) {
        auto point=screen.point(v.at(0),v.at(1));
        if (stroke.empty()) prev=point;
        vec2 delta=point-prev;
        float length2=glm::dot(delta,delta);
        stroke.push_back({prev,delta,glm::min(prev,point)-radius,glm::max(prev,point)+radius,
                          length2>0 ? 1.f/length2 : 0.f});
        prev=point;
    }
    return selectWhere(e,p,[&](vec3 world){
        vec2 px;
        if (!screen.project(world,px)) return false;
        for (auto& s:stroke) {
            if (px.x<s.lo.x || px.y<s.lo.y || px.x>s.hi.x || px.y>s.hi.y) continue;
            vec2 delta=px-s.a;
            float u=std::clamp(glm::dot(delta,s.delta)*s.inverseLength2,0.f,1.f);
            auto nearest=delta-u*s.delta;
            if (glm::dot(nearest,nearest)<=radius*radius) return true;
        }
        return false;
    });
}

Json restore(SplatEditor& e,const Json& p) {
    auto changes=std::make_shared<FlagChanges>();
    size_t restored=0;
    for (auto& s:scope(e,p)) {
        FlagChange c{s.layer};
        for (size_t i=0;i<s.flags.size();++i)
            if (s.flags[i]&FLAGS_DELETED) c.rows.push_back(uint32_t(i));
        restored+=c.rows.size();
        if (!c.rows.empty()) changes->push_back(std::move(c));
    }
    applyFlags(e,changes,FLAGS_DELETED);
    return {{"affected",restored}};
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
    r.tool("select_brush","Select through the scene along a 2D stroke of [x,y] points. Top left origin, normalized by default. "
        "radiusPx is always native pixels. One point makes a disk. Optional layer id and mode (default replace).",
        object({{"id",id},{"mode",mode},{"units",units},{"points",arrayOf(arrayOf(coord,2,2),1,128)},
                {"radiusPx",num(.1,4096)}},{"points","radiusPx"}),[e](const Json& p){return brush(*e,p);});
    r.tool("select_rectangle","Select projected Gaussian centers including occluded ones inside rect [left,top,right,bottom]. "
        "Top left origin, normalized by default. Optional layer id and mode (default replace).",
        object({{"id",id},{"mode",mode},{"units",units},{"rect",arrayOf(coord,4,4)}},{"rect"}),[e](const Json& p){
            Screen screen(*e,p);
            auto& v=p.at("rect");
            auto a=screen.point(v.at(0),v.at(1)),b=screen.point(v.at(2),v.at(3));
            if (a.x>=b.x || a.y>=b.y) throw std::invalid_argument("Expected left < right and top < bottom.");
            return selectWhere(*e,p,[&](vec3 world){
                vec2 px;
                return screen.project(world,px) && px.x>=a.x && px.x<=b.x && px.y>=a.y && px.y<=b.y;
            });
        });
    r.tool("select_sphere","Select Gaussian centers inside a world-space sphere. Optional layer id and mode (default replace).",
        object({{"id",id},{"mode",mode},{"center",xyz()},{"radius",num(1e-6,1e9)}},{"center","radius"}),[e](const Json& p){
            auto center=readVec(p.at("center"));
            float radius=p.at("radius");
            return selectWhere(*e,p,[&](vec3 point){
                auto d=point-center;
                return glm::dot(d,d)<=radius*radius;
            });
        });
    r.tool("select_box","Select ordinary Gaussian centers in a world-space box, independent of Mesh Proxy. "
        "Full XYZ size and optional XYZ rotation in degrees. Optional layer id and mode (default replace).",
        object({{"id",id},{"mode",mode},{"center",xyz()},{"size",xyz(.0001,1e9)},
                {"degrees",xyz(-36000,36000)}},{"center","size"}),[e](const Json& p){
            auto region=parseBox(p).region();
            return selectWhere(*e,p,[&](vec3 point){return region.contains(point);});
        });
    r.tool("selection_restore","Restore all soft-deleted Gaussians in the visible unlocked layer(s), optionally scoped to id. "
        "Preserves current selection. Cannot recover compacted rows. Undoable.",
        object({{"id",id}}),[e](const Json& p){return restore(*e,p);});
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
