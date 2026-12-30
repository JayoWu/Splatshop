#include "editor/queries/InversphereFit.h"
#include "SplatEditor.h"
#include "tsog/TsogSceneNode.h"
#include "scene/GaussianBatch.h"
#include "editor/queries/InversphereFitMath.h"

namespace splat_editor {
SphereInversionSettings fitInversphere(SplatEditor& editor, const SphereInversionSettings& settings) {
    using namespace inversphere_fit;
    using gaussian_rows::checkTransfer;
    constexpr unsigned capacity = 32768;
    constexpr size_t bytes = 3 * capacity * sizeof(float4);
    struct Scratch {
        CUdeviceptr ptr = 0;
        ~Scratch() { if (ptr) cuMemFree(ptr); }
    } scratch;
    std::vector<GaussianData> layers;
    forEachRenderableSplat(editor.scene, [&](SNSplats* node) {
        if (!node->visible || node->hidden) return;
        if (node->splats) throw std::runtime_error("Wait for Gaussian loading before fitting the sphere.");
        auto model = node->dmng.data;
        if (!model.count) return;
        if (!model.position || !model.flags || !(model.tsogOpacity || model.color))
            throw std::runtime_error("Gaussian data unavailable for fitting.");
        model.transform = node->transform_global;
        layers.push_back(model);
    });
    if (layers.empty()) throw std::runtime_error("Auto fit needs a visible Gaussian layer.");

    checkTransfer(cuMemAlloc(&scratch.ptr, bytes));
    checkTransfer(cuMemsetD8Async(scratch.ptr, 0, bytes, editor.mainstream));
    unsigned stride = capacity;
    unsigned seed = 0;
    for (auto& model : layers) {
        editor.prog_gaussians_rendering->launch("kernel_inversphereSamples",
            {&model, &scratch.ptr, &stride, &seed}, int(capacity), editor.mainstream);
        seed += 0x9e3779b9u;
    }
    checkTransfer(cuStreamSynchronize(editor.mainstream));
    std::vector<float4> rows(3 * capacity);
    checkTransfer(cuMemcpyDtoH(rows.data(), scratch.ptr, bytes));
    std::vector<Point> points;
    points.reserve(capacity);
    Bounds selected;
    for (unsigned i = 0; i < capacity; ++i) {
        const auto& p = rows[i];
        if (p.w == 0) continue;
        if (p.w > 0) {
            if (!selected.valid()) points.clear();
            const auto& lo = rows[capacity + i];
            const auto& hi = rows[2 * capacity + i];
            selected.include({lo.x,lo.y,lo.z});
            selected.include({hi.x,hi.y,hi.z});
        } else if (selected.valid()) continue;
        points.push_back({p.x,p.y,p.z});
    }
    auto orbit = *Runtime::controls;
    orbit.update();
    const auto& eye = orbit.world[3];
    const auto& aim = orbit.target;
    return fit(settings, points, selected, {eye.x,eye.y,eye.z}, {aim.x,aim.y,aim.z});
}
} // namespace splat_editor
