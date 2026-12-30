#include "SplatEditor.h"
#include "editor/EditorAccess.h"
#include "ImageLoader.h"
#include "codec/Messages.h"
#include "scene/GaussianBatch.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace splat_editor {
namespace {
const RenderTarget& singleFrame(SplatEditor& editor) {
    if (editor.settings.splatRenderer==SPLATRENDERER_INVERSPHERE)
        throw std::runtime_error("Inversphere has no source-scene depth. Switch to a regular renderer first.");
    const auto& t=editor.desktopPickTarget;
    if (!t.framebuffer || t.width<=0 || t.height<=0 || editor.ovr->isActive()
        || editor.settings.multiView || editor.cameraStudio->isOpen())
        throw std::runtime_error("Use the single desktop view with Camera Studio closed.");
    return t;
}

bool validDepth(float z) { return std::isfinite(z) && z>0 && z!=float(Infinity); }

Json pick(SplatEditor* editor,double u,double v,bool pixels) {
    const auto& t=singleFrame(*editor);
    auto pixel=[&](double value,int size) {
        if (value<0) throw std::invalid_argument("Coordinates must be nonnegative.");
        if (pixels) {
            if (value!=std::floor(value) || value>=size)
                throw std::invalid_argument("Expected an integer pixel inside the viewport.");
            return int(value);
        }
        if (value>1) throw std::invalid_argument("Normalized coordinates must be in [0,1].");
        return int(std::round(value*(size-1)));
    };
    int x=pixel(u,t.width), y=pixel(v,t.height);
    int bottom=t.height-1-y;
    size_t i=size_t(bottom)*t.width+x;
    Json result={{"hit",false},{"pixel",{x,y}},{"width",t.width},{"height",t.height},
                 {"mode",editor->launchArgs.uniforms.measurementDepthMode}};
    // Same depth order and projection convention as kernel_computeHoveredObject.
    float depth=std::numeric_limits<float>::infinity();
    if (t.measurementDepth && cuMemcpyDtoH(&depth,CUdeviceptr(t.measurementDepth+i),sizeof(depth))!=CUDA_SUCCESS)
        throw std::runtime_error("Could not read measurement depth.");
    bool fallback=!validDepth(depth);
    if (fallback) {
        uint64_t rgbaDepth=0;
        if (cuMemcpyDtoH(&rgbaDepth,CUdeviceptr(t.framebuffer+i),sizeof(rgbaDepth))!=CUDA_SUCCESS)
            throw std::runtime_error("Could not read framebuffer depth.");
        depth=std::bit_cast<float>(uint32_t(rgbaDepth>>32));
    }
    if (!validDepth(depth)) return result;
    auto view=vec4((2.f*x/t.width-1.f)*depth/t.proj[0][0],
                   (2.f*bottom/t.height-1.f)*depth/t.proj[1][1],-depth,1.f);
    auto world=glm::inverse(t.view)*view;
    result["hit"]=true;
    result["depth"]=depth;
    result["world"]=vec(world);
    result["source"]=fallback ? "framebuffer" : "measurement";
    return result;
}

Json measure(SplatEditor& e,const Json& p) {
    auto& start=p.at("start");
    auto& end=p.at("end");
    auto units=p.value("units",start.size()==3?"world":"normalized");
    auto endpoint=[&](const Json& input) {
        if (units=="world") {
            if (input.size()!=3) throw std::invalid_argument("Use two world XYZ positions.");
            return readVec(input);
        }
        if (input.size()!=2) throw std::invalid_argument("Use two screen XY points.");
        auto point=pick(&e,input.at(0),input.at(1),units=="pixels");
        if (!point.at("hit").get<bool>()) throw std::runtime_error("No depth at a measurement endpoint.");
        return readVec(point.at("world"));
    };
    auto a=endpoint(start),b=endpoint(end);
    auto delta=glm::dvec3(b)-glm::dvec3(a);
    bool annotate=p.value("annotate",false);
    if (annotate) {
        requireEditableScene(e);
        singleFrame(e);
        e.measurements.push_back({a,b});
    }
    return {{"start",vec(a)},{"end",vec(b)},{"delta",vec(delta)},{"distance",glm::length(delta)},
            {"units","world"},{"annotated",annotate}};
}

// Sample camera-space Z before encoding. Zero is reserved for missing depth.
// values is optional and bounded so clients can use exact numbers without
// decoding a visualization or transferring a full-resolution JSON array.
Json depthImage(SplatEditor& e,const Json& p) {
    const auto& t=singleFrame(e);
    bool numbers=p.value("values",false);
    int limit=p.value("maxSide",numbers?96:960);
    if (numbers && limit>128) throw std::invalid_argument("Use maxSide<=128 with values=true.");
    if (p.contains("near")!=p.contains("far"))
        throw std::invalid_argument("Specify both near and far, or neither.");
    float nearZ=p.value("near",0.f),farZ=p.value("far",0.f);
    if (p.contains("near") && !(farZ>nearZ)) throw std::invalid_argument("Expected near < far.");
    auto source=p.value("source","measurement");
    double scale=std::min(1.,double(limit)/std::max(t.width,t.height));
    int w=std::max(1,int(std::round(t.width*scale)));
    int h=std::max(1,int(std::round(t.height*scale)));
    size_t count=size_t(t.width)*t.height;
    if (count>32'000'000) throw std::runtime_error("Viewport too large for depth capture.");
    auto framebuffer=gaussian_rows::read(t.framebuffer,count);
    std::vector<float> measurement;
    if (source=="measurement" && t.measurementDepth)
        measurement=gaussian_rows::read(t.measurementDepth,count);
    std::vector<float> depths(size_t(w)*h,0);
    float lo=std::numeric_limits<float>::infinity(),hi=0.f;
    size_t hits=0;
    for (int y=0;y<h;y++) for (int x=0;x<w;x++) {
        // Choose the nearest source pixel to each output pixel center.
        int px=int((int64_t(2*x+1)*t.width)/(2*w));
        int py=t.height-1-int((int64_t(2*y+1)*t.height)/(2*h));
        size_t i=size_t(py)*t.width+px;
        float z=measurement.empty()?0.f:measurement[i];
        if (!validDepth(z)) z=std::bit_cast<float>(uint32_t(framebuffer[i]>>32));
        if (!validDepth(z)) continue;
        depths[size_t(y)*w+x]=z;
        lo=std::min(lo,z);
        hi=std::max(hi,z);
        ++hits;
    }
    if (!p.contains("near")) { nearZ=hits?lo:0; farZ=hi; }
    std::vector<uint8_t> gray(depths.size(),0);
    for (size_t i=0;i<depths.size();++i) if (depths[i]>0) {
        auto u=farZ>nearZ ? std::clamp((depths[i]-nearZ)/(farZ-nearZ),0.f,1.f) : 0.f;
        gray[i]=uint8_t(255-std::round(254.f*u));
    }
    std::string png;
    auto writer=[](void* sink,void* bytes,int n){static_cast<std::string*>(sink)->append(static_cast<char*>(bytes),n);};
    if (!stbi_write_png_to_func(writer,&png,w,h,1,gray.data(),w))
        throw std::runtime_error("Could not encode depth PNG.");
    Json result={{"width",w},{"height",h},{"sourceWidth",t.width},{"sourceHeight",t.height},
                 {"source",source},{"validPixels",hits},{"near",nearZ},{"far",farZ},
                 {"minDepth",hits?Json(lo):Json(nullptr)},{"maxDepth",hits?Json(hi):Json(nullptr)},
                 {"_image",{{"type","image"},{"mimeType","image/png"},{"data",splat_codec::base64(png)}}}};
    if (numbers) result["values"]=depths;
    return result;
}
} // namespace

void depthTool(EditorApi& r, SplatEditor* editor) {
    r.tool("depth_pick","Pick one point in the last single desktop frame with Camera Studio closed. "
        "Use x,y in [0,1] from the top left of the whole viewport (or units=pixels in native resolution). "
        "Returns camera-space depth and world coordinates, or hit=false. Does not move the cursor.",
        object({{"x",num(0,1e6)},{"y",num(0,1e6)},{"units",oneOf({"normalized","pixels"})}},
               {"x","y"}),[editor](const Json& p) {
            return pick(editor,p.at("x"),p.at("y"),p.value("units","normalized")=="pixels");
        },true);
    auto point=arrayOf(num(-1e9,1e9),2,3);
    r.tool("measure_distance","Measure Euclidean distance in world units between two world XYZ positions or "
        "two top-left screen XY depth picks (normalized by default). Optionally annotate in the editor.",
        object({{"start",point},{"end",point},{"units",oneOf({"world","pixels","normalized"})},
                {"annotate",boolean()}},{"start","end"}),[editor](const Json& p){return measure(*editor,p);});
    r.tool("depth_capture","Capture a single-view grayscale depth PNG. Near=255, far=1, missing=0. Defaults to "
        "depth_pick measurements with geometry fallback. Use framebuffer for displayed RaDe depth. Optional values=true "
        "returns camera Z in top-left row-major order, missing=0, maxSide<=128.",
        object({{"maxSide",integer(1,2048)},{"source",oneOf({"measurement","framebuffer"})},
                {"near",num(0,1e9)},{"far",num(0,1e9)},{"values",boolean()}}),
        [editor](const Json& p){return depthImage(*editor,p);},true);
}
} // namespace splat_editor
