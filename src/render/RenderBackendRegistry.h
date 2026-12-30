#pragma once

#include "RenderConstants.h"
#include <stdexcept>
#include <string_view>
#include <vector>

// The CUDA adapters live in SplatEditor_draw.h. Keep their types opaque here
// so the registry and its transitions can run in a CPU-only contract test.
struct Scene;
struct ConcurrentTarget;
using GaussianDraw = void(Scene*, std::vector<ConcurrentTarget>);
GaussianDraw drawsplats_3dgs_concurrent;
GaussianDraw drawsplats_perspectiveCorrect_concurrent;
GaussianDraw drawsplats_3dgs_concurrent_sortfree;
GaussianDraw drawsplats_inversphere;

namespace splat_render {

enum Feature : unsigned {
    MultiView = 1u << 0, CoreTail = 1u << 1, RaDe = 1u << 2,
    MeasurementDepth = 1u << 3, SelectionEvidence = 1u << 4,
    CalibratedViews = 1u << 5, SelectorCoverage = 1u << 6,
    Heatmap = 1u << 7, Solid = 1u << 8
};

struct Backend {
    int code;
    const char* id;
    const char* label;
    const char* description;
    int tileSize;
    int maxTiles; // Zero for paths without a fixed-width tile sort key.
    unsigned features;
    GaussianDraw* draw;

    constexpr bool supports(Feature feature) const { return (features & feature) != 0; }

    constexpr const char* resolutionError(int width, int height) const {
        if (width <= 0 || height <= 0) return "A positive render size is required.";
        const auto tilesX = (width + 1LL * tileSize - 1) / tileSize;
        const auto tilesY = (height + 1LL * tileSize - 1) / tileSize;
        if (maxTiles && tilesX * tilesY > maxTiles)
            return "Tile count exceeds the renderer limit. Reduce resolution or choose another renderer.";
        return nullptr;
    }
};

inline constexpr Backend backends[] = {
    {SPLATRENDERER_3DGS, "3dgs", "3DGS", "Depth-sorted Gaussian splatting.",
     TILE_SIZE_3DGS, 1 << 16,
     MultiView | CoreTail | RaDe | MeasurementDepth | SelectionEvidence | CalibratedViews |
         Heatmap | Solid
#ifdef SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR
         | SelectorCoverage
#endif
     , drawsplats_3dgs_concurrent},
    {SPLATRENDERER_PERSPECTIVE_CORRECT, "perspective", "Persp.Correct",
     "Perspective-correct hybrid transparency. Use models trained for this projection.",
     TILE_SIZE_PERSPCORRECT, 1 << 16, 0, drawsplats_perspectiveCorrect_concurrent},
    {SPLATRENDERER_SORT_FREE, "sort_free", "Sort-free",
     "Weighted-sum rasterization without depth or fragment sorting.",
     TILE_SIZE_3DGS, 0, MeasurementDepth, drawsplats_3dgs_concurrent_sortfree},
    {SPLATRENDERER_INVERSPHERE, "inversphere", "Inversphere",
     "Fold the Gaussian scene into a miniature sphere. Color preview only.",
     TILE_SIZE_3DGS, 1 << 16, 0, drawsplats_inversphere}
};

constexpr const Backend* find(std::string_view id) {
    for (const auto& backend : backends) if (backend.id == id) return &backend;
    return nullptr;
}

constexpr const Backend* find(int code) {
    for (const auto& backend : backends) if (backend.code == code) return &backend;
    return nullptr;
}

static_assert([] {
    for (const auto& b : backends)
        if (!*b.id || !*b.label || !b.draw || b.tileSize <= 0 || b.maxTiles < 0 ||
            find(b.id) != &b || find(b.code) != &b) return false;
    return true;
}(), "A render backend needs unique IDs, a label, valid tile limits and a draw callback.");

inline const Backend& get(int code) {
    if (const auto* backend = find(code)) return *backend;
    throw std::logic_error("Unknown Gaussian renderer code.");
}

// Settings is the editor's anonymous settings struct. All entry points use
// these transitions so no display path can silently override the reported ID.
template<class Settings>
bool select(Settings& s, const Backend& backend, int width, int height) {
    if (backend.resolutionError(width, height)) return false;
    if (!backend.supports(MultiView)) s.multiView = false;
    if (!backend.supports(Solid)) s.showSolid = false;
    if (!backend.supports(RaDe) && s.enableRaDeGeometry) {
        s.enableRaDeGeometry = s.showRaDeGeometryPanel = false;
        s.rendermode = RENDERMODE_COLOR;
    }
    if (backend.code == SPLATRENDERER_INVERSPHERE ||
        (!backend.supports(CoreTail) && s.rendermode == RENDERMODE_CORETAIL) ||
        (!backend.supports(Heatmap) && s.rendermode == RENDERMODE_HEATMAP) ||
        (s.rendermode == RENDERMODE_TILES && backend.code != SPLATRENDERER_3DGS))
        s.rendermode = RENDERMODE_COLOR;
    s.splatRenderer = backend.code;
    return true;
}

template<class Settings>
void setMultiView(Settings& s, bool enabled) {
    if (enabled) {
        if (!get(s.splatRenderer).supports(MultiView)) s.splatRenderer = SPLATRENDERER_3DGS;
        s.enableRaDeGeometry = s.showRaDeGeometryPanel = false;
        s.rendermode = RENDERMODE_COLOR;
    }
    s.multiView = enabled;
}

template<class Settings>
void setCoreTail(Settings& s, bool enabled) {
    if (enabled) {
        if (!get(s.splatRenderer).supports(CoreTail)) s.splatRenderer = SPLATRENDERER_3DGS;
        s.multiView = s.enableRaDeGeometry = s.showRaDeGeometryPanel = false;
        s.rendermode = RENDERMODE_CORETAIL;
    } else if (s.rendermode == RENDERMODE_CORETAIL) s.rendermode = RENDERMODE_COLOR;
}

template<class Settings>
void setRaDe(Settings& s, bool enabled, int mode = RENDERMODE_COLOR, bool openPanel = false) {
    if (enabled) {
        if (!get(s.splatRenderer).supports(RaDe)) s.splatRenderer = SPLATRENDERER_3DGS;
        s.multiView = s.showSolid = false;
        s.rendermode = mode;
    } else if (s.enableRaDeGeometry) s.rendermode = RENDERMODE_COLOR;
    s.enableRaDeGeometry = enabled;
    s.showRaDeGeometryPanel = enabled && openPanel;
}

// OS window resizes bypass render_resolution. Never submit an oversized
// target to the 16-bit sort. Prefer the regular path, then the unsorted path.
template<class Settings>
void fitViewport(Settings& s, int width, int height) {
    if (width <= 0 || height <= 0 || !get(s.splatRenderer).resolutionError(width, height)) return;
    if (!select(s, get(SPLATRENDERER_3DGS), width, height))
        select(s, get(SPLATRENDERER_SORT_FREE), width, height);
}

} // namespace splat_render
