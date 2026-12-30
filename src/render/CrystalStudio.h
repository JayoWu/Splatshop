#pragma once

#include "ImageLoader.h"
#include <memory>

namespace splat_render {

// Cached once on the editor's CUDA context, like the built-in viewport textures.
// A missing resource falls back to the procedural lights in the CUDA pass.
struct CrystalStudio {
    CUdeviceptr data = 0;
    int width = 0;
    int height = 0;
};

inline CrystalStudio crystalStudio() {
    static const CrystalStudio texture = [] {
        CrystalStudio result;
        int channels = 0;
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
            stbi_load("./resources/crystal/atelier.jpg", &result.width, &result.height, &channels, 4),
            &stbi_image_free);
        if (pixels) {
            const auto size = size_t(result.width) * result.height * 4;
            result.data = CURuntime::alloc("inversphere_studio", size);
            CURuntime::check(cuMemcpyHtoD(result.data, pixels.get(), size));
        }
        return result;
    }();
    return texture;
}

} // namespace splat_render
