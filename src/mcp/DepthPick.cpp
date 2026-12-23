#include "SplatEditor.h"
#include "EditorAccess.h"
#include <cmath>

namespace splat_mcp {
void depthTool(Registry& r, SplatEditor* editor) {
    r.tool("depth_pick","Pick one point in the last single desktop frame with Camera Studio closed. "
        "Use x,y in [0,1] from the top left of the whole viewport (or units=pixels in native resolution). "
        "Returns camera-space depth and world coordinates, or hit=false. Does not move the cursor.",
        object({{"x",num(0,1e6)},{"y",num(0,1e6)},{"units",oneOf({"normalized","pixels"})}},
               {"x","y"}),[editor](const Json& p) {
            const auto& t=editor->desktopPickTarget;
            if (!t.framebuffer || t.width<=0 || t.height<=0 || editor->ovr->isActive()
                    || editor->settings.multiView || editor->cameraStudio->isOpen())
                throw std::runtime_error("Use the single desktop view with Camera Studio closed.");
            const bool pixels=p.value("units","normalized")=="pixels";
            auto pixel=[&](double value,int size) {
                if (pixels) {
                    if (value!=std::floor(value) || value>=size)
                        throw std::invalid_argument("Expected an integer pixel inside the viewport.");
                    return int(value);
                }
                if (value>1) throw std::invalid_argument("Normalized coordinates must be in [0,1].");
                return int(std::round(value*(size-1)));
            };
            int x=pixel(p.at("x"),t.width), y=pixel(p.at("y"),t.height);
            int bottom=t.height-1-y;
            size_t i=size_t(bottom)*t.width+x;
            Json result={{"hit",false},{"pixel",{x,y}},{"width",t.width},{"height",t.height},
                         {"mode",editor->launchArgs.uniforms.measurementDepthMode}};
            // Same depth order and projection convention as kernel_computeHoveredObject.
            float depth=std::numeric_limits<float>::infinity();
            if (t.measurementDepth && cuMemcpyDtoH(&depth,CUdeviceptr(t.measurementDepth+i),sizeof(depth))!=CUDA_SUCCESS)
                throw std::runtime_error("Could not read measurement depth.");
            bool fallback=!std::isfinite(depth);
            if (fallback) {
                uint64_t rgbaDepth=0;
                if (cuMemcpyDtoH(&rgbaDepth,CUdeviceptr(t.framebuffer+i),sizeof(rgbaDepth))!=CUDA_SUCCESS)
                    throw std::runtime_error("Could not read framebuffer depth.");
                depth=std::bit_cast<float>(uint32_t(rgbaDepth>>32));
            }
            if (!std::isfinite(depth) || depth<=0 || depth==float(Infinity)) return result;
            auto view=vec4((2.f*x/t.width-1.f)*depth/t.proj[0][0],
                           (2.f*bottom/t.height-1.f)*depth/t.proj[1][1],-depth,1.f);
            auto world=glm::inverse(t.view)*view;
            result["hit"]=true;
            result["depth"]=depth;
            result["world"]=vec(world);
            result["source"]=fallback ? "framebuffer" : "measurement";
            return result;
        },true);
}
} // namespace splat_mcp
