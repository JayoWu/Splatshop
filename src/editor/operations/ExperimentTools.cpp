#include "editor/GaussianScope.h"
#include "editor/queries/SelectionEvidence.h"
#include "render/RenderBackendRegistry.h"
#include "camera_studio/EditorCameraStudioHost.h"
#include "ImageLoader.h"
#include <chrono>
#include <cmath>
#include <fstream>
#include <format>

// File-backed exchange. Only the editor thread owns CUDA and undo history.
// A worker sees data files, never a SceneNode pointer or an editor credential.
namespace splat_editor {
namespace {
using namespace gaussian_rows;
constexpr int header=52;
static_assert(sizeof(vec3)==12 && sizeof(vec4)==16 && sizeof(Color)==8);

Json matrix(const mat4& m) {
    Json rows=Json::array();
    for (int i=0;i<4;++i) rows.push_back({m[0][i],m[1][i],m[2][i],m[3][i]});
    return rows;
}

std::string sessionId() {
    // Prevent a candidate surviving an editor restart from matching a reused layer ID.
    static const auto instance=std::to_string(uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()));
    return instance;
}

std::string stamp(const Scope& s) {
    return std::format("{}-{}-{}-{}-{}",sessionId(),s.layer->ID,s.layer->indexEpoch,
                       s.layer->contentRevision,selectionSignature(s));
}

template<class T> void writeFile(const fs::path& path,const std::vector<T>& values) {
    std::ofstream out(path,std::ios::binary|std::ios::noreplace);
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out.write(reinterpret_cast<const char*>(values.data()),values.size()*sizeof(T));
    out.close();
}

// Little-endian local XYZ, scale, WXYZ quaternion, RGBA16, flags32 and
// coefficient-major RGB SH floats. Keep deleted rows to preserve row IDs.
void exportRows(const fs::path& path,const Scope& s) {
    const auto& d=s.layer->dmng.data;
    const size_t stride=header+4*d.numSHCoefficients;
    std::ofstream out(path,std::ios::binary|std::ios::noreplace);
    out.exceptions(std::ios::badbit|std::ios::failbit);
    for (size_t start=0;start<d.count;start+=batchSize) {
        const auto n=std::min(batchSize,size_t(d.count)-start);
        auto colors=read(d.color+start,n);
        Batch b(d,start,n);
        std::vector<char> block(stride*n);
        for (size_t i=0;i<n;++i) {
            char* row=block.data()+i*stride;
            auto f=s.flags[start+i];
            uint32_t bits=(f&FLAGS_SELECTED?1u:0u)|(f&FLAGS_DELETED?2u:0u);
            std::memcpy(row,&b.position[i],12);
            std::memcpy(row+12,&b.scale[i],12);
            std::memcpy(row+24,&b.rotation[i],16);
            std::memcpy(row+40,&colors[i],8);
            std::memcpy(row+48,&bits,4);
            if (d.numSHCoefficients) std::memcpy(row+header,b.sh.data()+i*d.numSHCoefficients,stride-header);
        }
        out.write(block.data(),block.size());
    }
    out.close();
}

Json exportViews(SplatEditor& e,const Scope& s,const Json& p,const fs::path& dir) {
    const int w=p.value("width",640), h=p.value("height",360);
    const auto offsets=p.value("yawDegrees",Json::array({0,-120,120}));
    Json views=Json::array();
    if (offsets.empty()) return views;
    if (!splat_render::get(e.settings.splatRenderer).supports(splat_render::CalibratedViews) ||
        e.settings.rendermode!=RENDERMODE_COLOR ||
        e.settings.enableRaDeGeometry || e.settings.multiView || e.settings.showSolid)
        throw std::runtime_error("Use the single color 3DGS renderer for calibrated views.");
    // draw() shares a depth scratch allocation with the desktop. Rebuild the
    // desktop frame next tick instead of letting depth_pick read another camera.
    e.desktopPickTarget={};
    EditorCameraStudioHost host(e);
    auto center=vec3(Runtime::controls->target);
    auto pose=host.camera();
    for (const auto& yaw:offsets) {
        CameraPreviewRequest req{pose,w,h,true};
        const auto half=glm::radians(yaw.get<float>())*.5f;
        const glm::quat spin(std::cos(half),0,0,std::sin(half));
        req.pose.position=center+spin*(pose.position-center);
        req.pose.orientation=spin*pose.orientation;
        LayerReadback data;
        data.layer=s.layer;
        auto frame=host.renderLayer(req,&data);
        const auto stem="view-"+std::to_string(views.size());
        std::vector<uint8_t> png,mask(data.rows.size());
        auto sink=[](void* p,void* bytes,int count) {
            auto& out=*static_cast<std::vector<uint8_t>*>(p);
            auto* first=static_cast<uint8_t*>(bytes);
            out.insert(out.end(),first,first+count);
        };
        if(!stbi_write_png_to_func(sink,&png,w,h,3,frame.rgb.data(),w*3))
            throw std::runtime_error("RGB encoding failed.");
        size_t valid=0;
        for(size_t i=0;i<data.rows.size();++i) {
            auto row=data.rows[i];
            if (row==UINT32_MAX) continue;
            if (row>=s.flags.size() || (s.flags[row]&FLAGS_DELETED))
                throw std::runtime_error("Invalid visibility buffer.");
            ++valid;
            mask[i]=(s.flags[row]&FLAGS_SELECTED)?255:0;
        }
        writeFile(dir/(stem+".png"),png);
        writeFile(dir/(stem+".depth.f32"),data.depth);
        writeFile(dir/(stem+".ids.u32"),data.rows);
        writeFile(dir/(stem+".mask.u8"),mask);
        auto cv=glm::scale(mat4(1),vec3(1,-1,-1))*data.view;
        Json k={{w*.5f*data.projection[0][0],0,(w-1)*.5f},{0,h*.5f*data.projection[1][1],(h-1)*.5f},{0,0,1}};
        views.push_back({{"stem",stem},{"yawDegrees",yaw},{"width",w},{"height",h},{"valid",valid},
                         {"K",k},{"worldToCamera",matrix(cv)},{"projectionGL",matrix(data.projection)}});
    }
    return views;
}

Json snapshot(SplatEditor& e,const Json& p) {
    requireEditableScene(e);
    auto layer=selectionLayers(e,p.at("id").get<int64_t>(),true).at(0);
    if (!layer->visible || !layer->dmng.data.count) throw std::invalid_argument("Show a loaded 3DGS layer.");
    Scope s(layer);
    auto dir=resolveFile(p,true);
    if (!fs::create_directory(dir)) throw std::runtime_error("Use a new snapshot directory.");
    auto& d=layer->dmng.data;
    Json manifest={{"format","splatshop.rows.v1"},{"id",layer->ID},{"stamp",stamp(s)},
        {"count",d.count},{"live",s.live},{"selected",s.selected},{"shDegree",d.shDegree},
        {"shFloats",d.numSHCoefficients},{"stride",header+4*d.numSHCoefficients},
        {"layerToWorld",matrix(layer->transform_global)},{"views",exportViews(e,s,p,dir)}};
    exportRows(dir/"rows.bin",s);
    // Manifest is the completion marker. Never publish one for a partial capture.
    std::ofstream out(dir/"manifest.json",std::ios::noreplace);
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out<<manifest.dump(2);
    out.close();
    return manifest;
}

Json apply(SplatEditor& e,const Json& p) {
    requireEditableScene(e);
    auto layer=selectionLayers(e,p.at("id").get<int64_t>()).at(0);
    const Scope s(layer);
    if (p.at("stamp")!=stamp(s))
        throw std::runtime_error("Experiment snapshot is stale. Capture the layer again.");
    auto path=experimentFile(p);
    const auto bytes=fs::file_size(path);
    std::ifstream in(path,std::ios::binary);
    in.exceptions(std::ios::badbit|std::ios::failbit);
    if (p.at("kind")=="selection") {
        if (bytes!=s.flags.size()) throw std::invalid_argument("Mask must contain one byte per source row.");
        std::vector<uint8_t> selected(bytes);
        in.read(reinterpret_cast<char*>(selected.data()),bytes);
        SelectionMask mask{layer};
        mask.words.resize((bytes+31)/32);
        size_t count=0,changed=0;
        for (size_t i=0;i<bytes;++i) {
            if (selected[i]>1 || (selected[i] && (s.flags[i]&FLAGS_DELETED)))
                throw std::invalid_argument("Invalid selection value or deleted row.");
            if (s.flags[i]&FLAGS_DELETED) continue;
            count+=selected[i];
            if (bool(s.flags[i]&FLAGS_SELECTED)!=bool(selected[i])) {
                mask.words[i/32]|=1u<<(i%32);
                ++changed;
            }
        }
        if (changed) commitSelectionMasks(e,std::span(&mask,1));
        return {{"selected",count},{"affected",changed}};
    }
    const auto channels=layer->dmng.data.numSHCoefficients;
    const size_t stride=header+4*channels;
    if (!bytes || bytes%stride || bytes/stride>16'000'000)
        throw std::invalid_argument("Invalid candidate row file size.");
    const size_t count=bytes/stride;
    size_t available=0,total=0;
    checkTransfer(cuMemGetInfo(&available,&total));
    if (available<count*(stride+48)+256ull*1024*1024)
        throw std::runtime_error("Insufficient GPU memory to preview this layer.");
    auto candidate=std::make_shared<SNSplats>("Experiment");
    auto& d=candidate->dmng.data;
    d.numSHCoefficients=channels;
    d.shDegree=layer->dmng.data.shDegree;
    candidate->dmng.commit(count);
    size_t live=0;
    for (size_t start=0;start<count;start+=batchSize) {
        auto n=std::min(count-start,batchSize);
        std::vector<char> block(stride*n);
        in.read(block.data(),block.size());
        Batch b;
        b.position.resize(n); b.scale.resize(n); b.rotation.resize(n); b.sh.resize(n*channels);
        std::vector<Color> colors(n);
        std::vector<uint32_t> flags(n);
        for (size_t i=0;i<n;++i) {
            auto row=block.data()+i*stride;
            std::memcpy(&b.position[i],row,12);
            std::memcpy(&b.scale[i],row+12,12);
            std::memcpy(&b.rotation[i],row+24,16);
            std::memcpy(&colors[i],row+40,8);
            uint32_t bits=0;
            std::memcpy(&bits,row+48,4);
            if (channels) std::memcpy(b.sh.data()+i*channels,row+header,stride-header);
            const float norm=glm::length(b.rotation[i]);
            if (bits>3 || !(norm>.99f && norm<1.01f)) throw std::invalid_argument("Invalid candidate flags or rotation.");
            for (int j=0;j<3;++j)
                if (!(std::abs(b.position[i][j])<=1e9f && b.scale[i][j]>0 && b.scale[i][j]<=1e6f))
                    throw std::invalid_argument("Invalid candidate coordinates or scale.");
            flags[i]=(bits&1?FLAGS_SELECTED:0u)|(bits&2?FLAGS_DELETED:0u);
            if (!(bits&2)) ++live;
        }
        for (float v:b.sh) if (!(std::abs(v)<=1e6f)) throw std::invalid_argument("Invalid SH coefficient.");
        b.upload(d,start);
        write(d.color+start,colors);
        write(d.flags+start,flags);
    }
    if (!live) throw std::invalid_argument("Candidate has no live rows.");
    d.numUploaded=d.count=uint32_t(count);
    if (channels) checkTransfer(cuMemsetD32(CUdeviceptr(d.color_resolved),0,count));
    // Swap the complete storage only after all rows pass validation. Existing
    // actions refer to the same layer object and recover its original row order.
    auto exchange=[&e,layer,candidate] {
        std::swap(layer->dmng,candidate->dmng);
        std::swap(layer->thumbnail,candidate->thumbnail);
        ++layer->indexEpoch;
        refresh(e,*layer);
    };
    e.addAction({.undo=exchange,.redo=exchange});
    exchange();
    return {{"count",count},{"live",live},{"id",layer->ID}};
}
} // namespace

void experimentTools(EditorApi& r,SplatEditor* e) {
    auto text=Json{{"type","string"}}, id=integer(0,INT_MAX);
    r.tool("experiment_session","Read this editor instance identifier before reusing a review ticket.",object(),
        [](const Json&){return Json{{"session",sessionId()},{"format","splatshop.rows.v1"}};},true);
    r.tool("experiment_snapshot","Export one layer as local Gaussian rows plus calibrated offscreen RGB, "
        "dominant contribution depth, IDs and selection masks. New directory under the output root. "
        "yawDegrees are relative to the current orbit. Empty array skips images.",
        object({{"id",id},{"path",text},{"width",integer(32,2048)},{"height",integer(32,2048)},
                {"yawDegrees",arrayOf(num(-360,360),0,12)}},{"id","path"}),
        [e](const Json& p){return snapshot(*e,p);});
    r.tool("experiment_apply","Apply a reviewed candidate .bin under the output root. Pass the original snapshot "
        "stamp. Use editor_transaction with review=true for reversible preview before accepting.",
        object({{"id",id},{"path",text},{"stamp",text},{"kind",oneOf({"selection","layer"})}},
               {"id","path","stamp","kind"}),[e](const Json& p){return apply(*e,p);},false,true);
}
} // namespace splat_editor
