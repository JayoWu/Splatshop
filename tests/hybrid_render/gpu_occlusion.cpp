#include <cuda.h>
#include <cuda_runtime.h>
#include <nvrtc.h>

#include <glm/glm.hpp>
#include <glm/gtc/type_precision.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using std::clamp;
using std::max;
using std::min;
constexpr float Infinity = std::numeric_limits<float>::infinity();
#include "HostDeviceInterface.h"
#include "mesh_proxy/Deformation.h"
#include "mesh_proxy/SelectionBox.h"

namespace {

void check(CUresult result) {
    if (result == CUDA_SUCCESS) return;
    const char* message = nullptr;
    cuGetErrorString(result, &message);
    throw std::runtime_error(message ? message : "CUDA driver failure");
}

void check(nvrtcResult result) {
    if (result != NVRTC_SUCCESS) throw std::runtime_error(nvrtcGetErrorString(result));
}

CUmodule compile(const std::filesystem::path& file, const std::string& architecture) {
    std::ifstream input(file);
    if (!input) throw std::runtime_error("Missing kernel source " + file.string());
    std::string code{std::istreambuf_iterator<char>(input), {}};
    nvrtcProgram program;
    check(nvrtcCreateProgram(&program, code.c_str(), file.string().c_str(), 0, nullptr, nullptr));
    std::vector<std::string> options{architecture, "--std=c++20", "-default-device", "--use_fast_math",
        "--disable-warnings", "-I.", "-Iinclude", "-I" + file.parent_path().string(),
        "-I" CUDA_INCLUDE_DIR, "-I" CUDA_INCLUDE_DIR "/cuda/std"};
    std::vector<const char*> args;
    for (const auto& option : options) args.push_back(option.c_str());
    auto compiled = nvrtcCompileProgram(program, int(args.size()), args.data());
    if (compiled != NVRTC_SUCCESS) {
        size_t size = 0;
        check(nvrtcGetProgramLogSize(program, &size));
        std::string log(size, '\0');
        check(nvrtcGetProgramLog(program, log.data()));
        std::cerr << log.c_str() << '\n';
    }
    check(compiled);
    size_t size = 0;
    check(nvrtcGetCUBINSize(program, &size));
    std::vector<char> binary(size);
    check(nvrtcGetCUBIN(program, binary.data()));
    check(nvrtcDestroyProgram(&program));
    CUmodule module;
    check(cuModuleLoadData(&module, binary.data()));
    return module;
}

void launch(CUmodule module, const char* name, int grid, int block, std::vector<void*> args) {
    CUfunction kernel;
    check(cuModuleGetFunction(&kernel, module, name));
    check(cuLaunchKernel(kernel, grid, 1, 1, block, 1, 1, 0, nullptr, args.data(), nullptr));
}

// Test allocations and modules are released together when the CUDA context is destroyed.
template<class T>
T* upload(const std::vector<T>& values) {
    CUdeviceptr address;
    check(cuMemAlloc(&address, sizeof(T) * values.size()));
    check(cuMemcpyHtoD(address, values.data(), sizeof(T) * values.size()));
    return reinterpret_cast<T*>(address);
}

constexpr int side = 128;
constexpr int center = side / 2;
const uint32_t green = 0xff00ff00;
const uint32_t blue = 0xffff0000;
constexpr uint64_t background = 0x7f800000ff000000ull;

void expectPixel(RenderTarget target, uint32_t rgb, float depth, const char* label) {
    uint64_t pixel = 0;
    check(cuMemcpyDtoH(&pixel, CUdeviceptr(target.framebuffer + center + side * center), sizeof(pixel)));
    float actualDepth = std::bit_cast<float>(uint32_t(pixel >> 32));
    bool colorMatches = true;
    for (int shift : {0, 8, 16, 24}) {
        const int actual = int((uint32_t(pixel) >> shift) & 255);
        const int expected = int((rgb >> shift) & 255);
        colorMatches &= std::abs(actual - expected) <= 1;
    }
    if (!colorMatches || !std::isfinite(actualDepth) || std::abs(actualDepth - depth) > 0.001f) {
        std::cerr << label << " expected " << std::hex << rgb << ", got " << uint32_t(pixel)
                  << std::dec << ", depth " << actualDepth << " expected " << depth << '\n';
        throw std::runtime_error(label);
    }
}

void run(CUmodule meshKernel, CUmodule pointKernel, CUmodule gaussianKernel, bool orthographic) {
    RenderTarget target{};
    target.framebuffer = upload(std::vector<uint64_t>(side * side, background));
    target.width = target.height = side;
    target.view = mat4(1);
    target.proj = mat4(1);
    if (!orthographic) {
        target.proj[2][3] = -1;
        target.proj[3][3] = 0;
    }
    target.projectionMode = orthographic ? PROJECTION_ORTHOGRAPHIC : PROJECTION_PERSPECTIVE;

    // A tilted triangle always projects to the same screen triangle. Its true Z
    // at the center is the harmonic or arithmetic mean of the vertex depths.
    auto position = [&](float x, float y, float depth) {
        float scale = orthographic ? 1.0f : depth;
        return vec3(x * scale, y * scale, -depth);
    };
    TriangleData mesh{};
    mesh.count = 1;
    mesh.position = upload<vec3>({position(-1, -1, 2), position(1, -1, 6), position(0, 1, 4)});
    TriangleMaterial material{};
    material.color = vec4(0, 1, 0, 1);
    uint32_t blocks = 32;
    auto drawMesh = [&] { launch(meshKernel, "kernel_drawTriangles", blocks, 64,
        {&mesh, &material, &target, &blocks}); };
    drawMesh();
    const float sample = 0.f;
    const float wc = (sample + 1.f) / 2.f;
    const float wb = (1.f - wc + sample) / 2.f;
    const float wa = 1.f - wb - wc;
    const float meshDepth = orthographic ? wa * 2 + wb * 6 + wc * 4 : 1.f / (wa / 2 + wb / 6 + wc / 4);
    expectPixel(target, green, meshDepth, "large tilted mesh");

    PointData points{};
    points.count = 1;
    points.position = upload<vec3>({vec3(0, 0, -8)});
    points.color = upload<uint32_t>({blue});
    points.flags = upload<uint32_t>({0});
    auto drawPoint = [&] { launch(pointKernel, "kernel_drawPoints", 1, 32, {&points, &target}); };
    drawPoint();
    expectPixel(target, green, meshDepth, "point behind mesh");
    points.transform[3][2] = 6.f; // move from Z=-8 to Z=-2
    drawPoint();
    expectPixel(target, blue, 2.f, "transformed point in front of mesh");

    CommonLaunchArgs args{};
    StageData gaussian{};
    gaussian.basisvector1_encoded = {0, 200};
    gaussian.basisvector2_encoded = {15708, 200};
    gaussian.imgPos_encoded = {center * 10, center * 10};
    gaussian.color = 0x800000ff; // half-opaque red
    auto indices = upload<uint32_t>({0});
    auto tiles = upload(std::vector<Tile>((side / 16) * (side / 16)));
    uint32_t threshold = 1000;
    auto drawGaussian = [&](float depth) {
        gaussian.depth = depth;
        auto data = upload<StageData>({gaussian});
        launch(gaussianKernel, "kernel_render_gaussians", (side / 16) * (side / 16), 256,
            {&args, &target, &tiles, &indices, &data, &threshold});
    };
    drawGaussian(3.f);
    expectPixel(target, blue, 2.f, "Gaussian behind point");
    drawGaussian(1.f);
    expectPixel(target, 0xff7e0080, 2.f, "translucent Gaussian over point");

    // Without the point the same deep Gaussian must be hidden by the mesh.
    target.framebuffer = upload(std::vector<uint64_t>(side * side, background));
    drawMesh();
    drawGaussian(8.f);
    expectPixel(target, green, meshDepth, "Gaussian behind mesh");
    drawGaussian(1.f);
    expectPixel(target, 0xff007e80, meshDepth, "translucent Gaussian over mesh");

    args.uniforms.coreTailK = 4;
    args.uniforms.coreTailCoreOpacity = 1.0f;
    auto heads = upload(std::vector<uint32_t>((side / 16) * (side / 16), 0));
    auto next = upload<uint32_t>({SORTFREE_INVALID_FRAGMENT});
    uint32_t count = 1;
    for (bool sortFree : {false, true}) {
        args.uniforms.splatRenderer = sortFree ? SPLATRENDERER_SORT_FREE : SPLATRENDERER_3DGS;
        target.framebuffer = upload(std::vector<uint64_t>(side * side, background));
        drawMesh();
        for (float depth : {8.f, 1.f}) {
            gaussian.depth = depth;
            auto data = upload<StageData>({gaussian});
            if (sortFree) {
                launch(gaussianKernel, "kernel_render_gaussians_sortfree", 64, 256,
                    {&args, &target, &heads, &next, &indices, &data, &count});
            } else {
                launch(gaussianKernel, "kernel_render_gaussians_coretail", 64, 256,
                    {&args, &target, &tiles, &indices, &data, &threshold});
            }
            float expectedDepth = sortFree && depth < meshDepth ? depth : meshDepth;
            expectPixel(target, depth < meshDepth ? 0xff007f80 : green, expectedDepth,
                sortFree ? "Sort-Free over mesh" : "Core-Tail over mesh");
        }
    }
    // Move one vertex behind the camera; a piece of this face still covers the center.
    target.framebuffer = upload(std::vector<uint64_t>(side * side, background));
    mesh.position = upload<vec3>({{-1,-1,-2}, {1,-1,-2}, {0,2,1}});
    drawMesh();
    uint64_t clippedPixel{};
    check(cuMemcpyDtoH(&clippedPixel, CUdeviceptr(target.framebuffer + center + side * center), 8));
    if (uint32_t(clippedPixel) != green) throw std::runtime_error("near-plane crossing triangle disappeared");
}
#include "../tsog/gpu_temporal.h"
#include "../mesh_proxy/gpu_proxy.h"
} // namespace

int main(int argc, char** argv) try {
    CUresult initialized = cuInit(0);
    if (initialized == CUDA_ERROR_NO_DEVICE) return 77;
    check(initialized);
    CUdevice gpu;
    check(cuDeviceGet(&gpu, 0));
    CUcontext context;
    check(cuCtxCreate(&context, 0, gpu));
    int major = 0, minor = 0;
    check(cuDeviceGetAttribute(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, gpu));
    check(cuDeviceGetAttribute(&minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, gpu));
    std::string arch = "--gpu-architecture=sm_" + std::to_string(major) + std::to_string(minor);
    if (argc == 2 && std::string_view(argv[1]) == "--mesh-proxy") {
        testMeshProxyGpu(compile("src/mesh_proxy/evaluate.cu", arch));
        check(cuCtxDestroy(context));
        return 0;
    }
    auto gaussians = compile("src/gaussians_rendering.cu", arch);
    if (argc == 2 && std::string_view(argv[1]) == "--tsog") {
        auto evaluate = compile("src/tsog/evaluate.cu", arch);
        testTemporalGpu(evaluate, gaussians);
    } else {
        auto triangles = compile("src/render/triangles.cu", arch);
        auto points = compile("src/render/points.cu", arch);
        run(triangles, points, gaussians, false);
        run(triangles, points, gaussians, true);
    }
    check(cuCtxDestroy(context));
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
