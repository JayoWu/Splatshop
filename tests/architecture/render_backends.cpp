#include "render/RenderBackendRegistry.h"
#include <climits>
#include <iostream>
#include <iterator>
#include <stdexcept>

// Reuse the production registration table with CPU stand-ins for the
// linked CUDA adapters. The Truck test exercises the real adapters.
struct Scene { int called = -1; };
struct ConcurrentTarget {};

void drawsplats_3dgs_concurrent(Scene* scene, std::vector<ConcurrentTarget>) {
    scene->called = SPLATRENDERER_3DGS;
}
void drawsplats_perspectiveCorrect_concurrent(Scene* scene, std::vector<ConcurrentTarget>) {
    scene->called = SPLATRENDERER_PERSPECTIVE_CORRECT;
}
void drawsplats_3dgs_concurrent_sortfree(Scene* scene, std::vector<ConcurrentTarget>) {
    scene->called = SPLATRENDERER_SORT_FREE;
}

void drawsplats_inversphere(Scene* scene, std::vector<ConcurrentTarget>) {
    scene->called = SPLATRENDERER_INVERSPHERE;
}

struct Settings {
    int splatRenderer = SPLATRENDERER_3DGS;
    int rendermode = RENDERMODE_COLOR;
    bool multiView = false, enableRaDeGeometry = false, showRaDeGeometryPanel = false, showSolid = false;
};

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

int main() {
    using namespace splat_render;
    static_assert(std::size(backends) == 4);
    static_assert(find("3dgs")->code == 0 && find("perspective")->code == 1 && find("sort_free")->code == 2);
    check(!find("unknown") && !find(-1), "unknown renderers must fail lookup");
    bool threw = false;
    try { get(4); } catch (const std::logic_error&) { threw = true; }
    check(threw, "unknown codes cannot silently select another renderer");
    for (const auto& b : backends) {
        Scene scene;
        b.draw(&scene, {{}});
        check(scene.called == b.code, "mismatched draw callback");
        check(!b.resolutionError(1920,1080), "1080p must be supported");
        check(b.resolutionError(0,1080) && b.resolutionError(1920,-1), "invalid dimensions");
    }

    const auto& regular = *find("3dgs");
    const auto& perspective = *find("perspective");
    const auto& unsorted = *find("sort_free");
    check(!regular.resolutionError(4096,4096) && regular.resolutionError(4097,4096), "16x16 tile limits");
    check(!perspective.resolutionError(2048,2048) && perspective.resolutionError(2049,2048), "8x8 tile limits");
    check(perspective.resolutionError(INT_MAX,INT_MAX), "overflow in tile count");
    check(!unsorted.resolutionError(3840,2160) && !unsorted.maxTiles, "unsorted render limit");
    check(!perspective.supports(MeasurementDepth) && unsorted.supports(MeasurementDepth), "depth capability");
    check(regular.supports(CalibratedViews) && !unsorted.supports(CalibratedViews), "row readback");
#ifdef SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR
    check(regular.supports(SelectorCoverage), "selector-enabled build");
#else
    check(!regular.supports(SelectorCoverage), "selector-disabled build");
#endif

    Settings s;
    const auto& sphere = *find("inversphere");
    check(sphere.code == 3 && !sphere.features && sphere.resolutionError(4097,4096), "preview limits");
    s.rendermode = RENDERMODE_DEPTH;
    check(select(s,sphere,1280,720) && s.rendermode == RENDERMODE_COLOR, "preview is color only");
    for (const Backend* alternate : {&perspective, &unsorted, &sphere}) {
        s.showSolid = true;
        setRaDe(s,true,RENDERMODE_NORMAL,true);
        check(s.enableRaDeGeometry && !s.showSolid && s.showRaDeGeometryPanel, "RaDe activation");
        check(!select(s,perspective,3840,2160) && s.splatRenderer == regular.code &&
              s.enableRaDeGeometry && s.rendermode == RENDERMODE_NORMAL, "invalid switch mutated settings");
        check(select(s,*alternate,1280,720) && !s.enableRaDeGeometry && !s.showRaDeGeometryPanel &&
              s.rendermode == RENDERMODE_COLOR && s.splatRenderer == alternate->code, "RaDe exit");
        setMultiView(s,true);
        check(s.splatRenderer == regular.code && s.multiView, "multiview activation");
        setCoreTail(s,true);
        check(!s.multiView && s.rendermode == RENDERMODE_CORETAIL, "Core-Tail activation");
        check(select(s,*alternate,1280,720) && s.rendermode == RENDERMODE_COLOR, "Core-Tail exit");
        setCoreTail(s,true);
        check(s.splatRenderer == regular.code, "Core-Tail backend");
        setRaDe(s,true);
        check(s.enableRaDeGeometry && s.rendermode == RENDERMODE_COLOR, "RaDe replaces Core-Tail");
        setMultiView(s,true);
        check(!s.enableRaDeGeometry && s.multiView, "multiview replaces RaDe");
        check(select(s,*alternate,1280,720) && !s.multiView, "multiview exit");
    }
    select(s,perspective,1280,720);
    fitViewport(s,0,0);
    check(s.splatRenderer == perspective.code, "minimize changed renderer");
    fitViewport(s,3840,2160);
    check(s.splatRenderer == regular.code, "4K desktop fallback");
    fitViewport(s,7680,4320);
    check(s.splatRenderer == unsorted.code, "large desktop fallback");
    std::cout << "Renderer IDs, adapters, limits and mode transitions passed.\n";
}
