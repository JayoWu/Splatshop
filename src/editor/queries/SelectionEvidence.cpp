#include "editor/GaussianScope.h"
#include "editor/queries/SelectionEvidence.h"
#include "render/RenderBackendRegistry.h"
#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <format>

namespace splat_editor {
namespace {
constexpr int gridWidth=64,gridHeight=36;

struct Projection {
    mat4 viewProjection;
    std::vector<std::string> mask=std::vector<std::string>(gridHeight,std::string(gridWidth,'0'));
    size_t projected=0,occupied=0;
    vec2 lo{1.f},hi{0.f};

    void add(vec4 world) {
        // Match screen selection: perspective depth is clip.w, and occluded centers count.
        auto clip=viewProjection*world;
        if (!(std::isfinite(clip.w) && clip.w>0 && std::abs(clip.x)<=clip.w && std::abs(clip.y)<=clip.w)) return;
        vec2 uv(.5f+.5f*clip.x/clip.w,.5f-.5f*clip.y/clip.w);
        lo=glm::min(lo,uv);
        hi=glm::max(hi,uv);
        ++projected;
        auto& cell=mask[std::clamp(int(uv.y*gridHeight),0,gridHeight-1)]
                       [std::clamp(int(uv.x*gridWidth),0,gridWidth-1)];
        if (cell=='0') {
            ++occupied;
            cell='1';
        }
    }
};

// FNV-1a change detector. Serialize components in a fixed order, excluding
// camera, highlights, struct padding and other transient renderer state.
struct Fingerprint {
    uint64_t value=14695981039346656037ull;
    void byte(uint8_t b) { value=(value^b)*1099511628211ull; }
    void word(uint32_t v) {
        for (int shift=0;shift<32;shift+=8) byte(uint8_t(v>>shift));
    }
    void scalar(float v) { word(std::bit_cast<uint32_t>(v)); }
};

std::string scan(const Scope& s,Projection* projection) {
    const auto& transform=s.layer->transform_global;
    Fingerprint hash;
    hash.word(uint32_t(s.layer->ID));
    hash.word(uint32_t(uint64_t(s.layer->ID)>>32));
    hash.word(uint32_t(s.flags.size()));
    for (int c=0;c<4;++c) for (int r=0;r<4;++r) hash.scalar(transform[c][r]);

    for (size_t start=0;start<s.flags.size();start+=gaussian_rows::batchSize) {
        const auto n=std::min(gaussian_rows::batchSize,s.flags.size()-start);
        std::vector<vec3> positions;
        for (size_t i=0;i<n;++i) {
            auto flags=s.flags[start+i];
            if (flags&FLAGS_DELETED) { hash.byte(2); continue; }
            if (!(flags&FLAGS_SELECTED)) { hash.byte(0); continue; }
            // Copy at most one position batch, and skip batches with no selection.
            if (positions.empty()) positions=gaussian_rows::read(s.layer->dmng.data.position+start,n);
            const auto& pos=positions[i];
            hash.byte(1);
            hash.word(uint32_t(start+i));
            hash.scalar(pos.x);
            hash.scalar(pos.y);
            hash.scalar(pos.z);
            if (projection) projection->add(transform*vec4(pos,1.f));
        }
    }
    return std::format("{:016x}",hash.value);
}

Json inspectSelection(SplatEditor& e,const Json& p) {
    requireEditableScene(e);
    const auto& t=e.desktopPickTarget;
    if (e.settings.multiView || !splat_render::get(e.settings.splatRenderer).supports(splat_render::SelectionEvidence) ||
        !t.framebuffer || t.width<=0 || t.height<=0 || t.projectionMode!=PROJECTION_PERSPECTIVE || t.cameraPreview)
        throw std::runtime_error("Use a rendered single desktop view with the 3DGS renderer.");
    const auto layers=scope(e,p,true);
    const auto& s=layers.front();
    if (!s.layer->visible) throw std::runtime_error("Show this 3DGS layer before inspecting its selection.");
    Projection projection{t.proj*t.view};
    auto signature=scan(s,&projection);
    Json rect=nullptr;
    if (projection.projected) rect=Json::array({projection.lo.x,projection.lo.y,projection.hi.x,projection.hi.y});
    return {{"id",s.layer->ID},{"live",s.live},{"selected",s.selected},{"signature",signature},
            {"projected",projection.projected},{"coverage",double(projection.occupied)/(gridWidth*gridHeight)},
            {"rect",rect},{"gridWidth",gridWidth},{"gridHeight",gridHeight},{"mask",projection.mask},
            {"camera",cameraState(e)}};
}
} // namespace

std::string selectionSignature(const Scope& s) { return scan(s,nullptr); }

void selectionEvidenceTools(EditorApi& r,SplatEditor* e) {
    r.tool("selection_inspect","Inspect live selected centers on one visible static 3DGS layer in a single desktop view. "
        "Includes occluded centers. Returns projected count, 64x36 binary mask rows and occupied grid fraction, "
        "normalized top-left [left,top,right,bottom] rect or null, camera and a view-independent signature for selection_keep.",
        object({{"id",integer(0,INT_MAX)}},{"id"}),[e](const Json& p){return inspectSelection(*e,p);},true);
}
} // namespace splat_editor
