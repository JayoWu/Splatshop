#include "SplatEditor.h"
#include "ImageLoader.h"
#include "Demo.h"
#include "json/json.hpp"
#include <fstream>
#include <cstring>

namespace mesh_proxy {
Demo::Demo(const std::filesystem::path& recipe) {
    std::ifstream in(recipe);
    if (!in) throw std::runtime_error("Cannot open mesh proxy demo recipe");
    auto config=nlohmann::json::parse(in);
    auto vector3=[&](const char* key) {
        auto a=config.at(key).get<std::array<float,3>>();
        return vec3(a[0],a[1],a[2]);
    };
    for (int i=0;i<3;++i) for (int j=0;j<4;++j)
        world[j][i]=config.at("worldRows").at(i).at(j).get<float>();
    lo=vector3("min");
    hi=vector3("max");
    if (config.contains("includeBoxes")) for (auto& item:config.at("includeBoxes")) {
        auto a=item.get<std::array<float,6>>();
        Box box{{a[0],a[1],a[2]},{a[3],a[4],a[5]}};
        if (glm::any(glm::lessThanEqual(box.max,box.min))) throw std::runtime_error("Invalid selection box");
        extra.push_back(box);
    }
    target=vector3("target");
    yaw=config.at("yaw"); pitch=config.at("pitch"); radius=config.at("radius");
    settings.resolution=config.at("resolution");
    settings.threshold=config.at("threshold");
    edit.alternatePlane=config.at("alternatePlane");
    edit.bend=config.at("bend");
    edit.twist=config.at("twist");
    light.direction=vector3("lightDirection");
    light.color=vector3("lightColor");
    light.strength=config.at("strength");
    light.cast=config.value("castShadows",false);
    if (light.strength<0 || light.strength>1 || !(radius>0) || glm::any(glm::lessThanEqual(hi,lo)))
        throw std::runtime_error("Invalid demo parameters");
    directory="build/mesh-proxy/results";
    std::filesystem::create_directories(directory);
}

void Demo::setup(SplatEditor& editor,SNSplats& source) {
    source.transform=world;
    editor.scene.updateTransformations();
    editor.settings.showGrid=editor.settings.showAxes=false;
    Runtime::controls->target=target;
    Runtime::controls->radius=radius;
    Runtime::controls->yaw=yaw;
    Runtime::controls->pitch=pitch;
    stage=0;
}

bool Demo::includes(vec3 p) const {
    vec3 q=vec3(world*vec4(p,1));
    auto inside=[&](vec3 a,vec3 b) {
        return glm::all(glm::greaterThanEqual(q,a)) && glm::all(glm::lessThanEqual(q,b));
    };
    if (inside(lo,hi)) return true;
    for (const auto& box:extra) if (inside(box.min,box.max)) return true;
    return false;
}

void Demo::capture(SplatEditor&,const char* name) {
    auto fb=GLRenderer::view.framebuffer;
    int w=fb->width,h=fb->height;
    std::vector<unsigned char> pixels(size_t(w)*h*4);
    glGetTextureImage(fb->colorAttachments[0]->handle,0,GL_RGBA,GL_UNSIGNED_BYTE,
                      GLsizei(pixels.size()),pixels.data());
    for (size_t i=3;i<pixels.size();i+=4) pixels[i]=255;
    auto file=directory/(std::string(name)+".png");
    if (!stbi_write_png(file.string().c_str(),w,h,4,pixels.data()+size_t(h-1)*4*w,-4*w))
        throw std::runtime_error("Cannot save Mesh Proxy framebuffer");
}

void Demo::verify(const SNSplats& source,const SNSplats& preview,const Mesh& mesh,
                  const std::vector<vec3>& current,const std::vector<Splat>& splats,
                  const std::vector<Binding>& binding) {
    const auto& a=source.dmng.data;
    const auto& b=preview.dmng.data;
    if (a.count!=b.count) throw std::runtime_error("Preview size changed");
    std::vector<unsigned char> bound(a.count);
    for (auto& s:splats) bound[s.index]=1;
    size_t changed=0, outside=0, invalid=0, selectionMismatches=0;
    float maxShift=0, maxCenterError=0, maxCovError=0;
    auto read=[&](auto* ptr) {
        using T=std::remove_pointer_t<decltype(ptr)>;
        std::vector<T> values(a.count);
        if (cuMemcpyDtoH(values.data(),reinterpret_cast<CUdeviceptr>(ptr),sizeof(T)*a.count)!=CUDA_SUCCESS)
            throw std::runtime_error("Cannot read back Mesh Proxy demo");
        return values;
    };
    auto p=read(b.position);
    auto q=read(b.quaternion);
    auto r=read(b.scale);
    {
        auto oldP=read(a.position);
        auto oldQ=read(a.quaternion);
        auto oldR=read(a.scale);
        auto oldC=read(a.color);
        auto oldFlags=read(a.flags);
        auto c=read(b.color);
        for (size_t i=0;i<a.count;++i) {
            // Independent reference: the original recipe used direct CPU
            // min/max tests. Compare every row, not just the population.
            bool expected=!(oldFlags[i]&FLAGS_DELETED) && includes(oldP[i]);
            selectionMismatches+=expected!=bool(bound[i]);
            if (!bound[i]) {
                outside+=p[i]!=oldP[i] || q[i]!=oldQ[i] || r[i]!=oldR[i] ||
                         std::memcmp(&c[i],&oldC[i],sizeof(Color))!=0;
                continue;
            }
            float delta=glm::length(p[i]-oldP[i]);
            maxShift=std::max(maxShift,delta);
            changed+=delta>1e-5f*mesh.span;
            invalid+=!std::isfinite(delta+norm2(r[i])+glm::dot(q[i],q[i])) ||
                     std::abs(glm::dot(q[i],q[i])-1)>0.001f || glm::any(glm::lessThanEqual(r[i],vec3(0))) ||
                     c[i].a!=oldC[i].a;
        }
    }
    auto covariance=[](vec3 scale,vec4 rotation) {
        mat3 m=basis(rotation);
        for (int i=0;i<3;++i) m[i]*=scale[i];
        return m*glm::transpose(m);
    };
    size_t samples=0;
    double fixedError=0, affineError=0;
    size_t exterior=0;
    for (size_t k=0;k<splats.size();k+=std::max(size_t(1),splats.size()/4096)) {
        const auto& src=splats[k];
        for (int j=0;j<4;++j) {
            vec3 point=src.mean+controlOffset(src,basis(src.rotation),contour(src),j);
            for (auto link:binding[k].links[j]) {
                auto f=mesh.faces[link.face];
                auto a0=triangle(mesh.vertices.data(),f), a1=triangle(current.data(),f);
                vec3 anchor=closest(a0,point);
                if (anchor.x>0 && anchor.y>0 && anchor.z>0) continue;
                float distance=glm::length(point-at(a0,anchor));
                auto error=[&](bool fixed) {
                    vec3 moved=point+displacement(a0,a1,point,fixed);
                    return std::abs(glm::length(moved-at(a1,closest(a1,moved)))-distance);
                };
                fixedError+=error(true);
                affineError+=error(false);
                ++exterior;
            }
        }
        auto expected=deform(splats[k],binding[k],mesh.faces.data(),mesh.vertices.data(),current.data(),true);
        unsigned i=expected.index;
        ++samples;
        maxCenterError=std::max(maxCenterError,glm::length(expected.mean-p[i]));
        mat3 diff=covariance(expected.scale,expected.rotation)-covariance(r[i],q[i]);
        for (int j=0;j<3;++j) maxCovError=std::max(maxCovError,glm::length(diff[j]));
    }
    nlohmann::json report{
        {"total",a.count},{"bound",splats.size()},{"moved",changed},{"invalid",invalid},
        {"outsideChanged",outside},{"boxSelectionMismatches",selectionMismatches},
        {"vertices",mesh.vertices.size()},{"faces",mesh.faces.size()},
        {"maxDisplacement",maxShift},{"cpuGpuSamples",samples},{"maxCenterError",maxCenterError},
        {"maxCovarianceColumnError",maxCovError},{"sampledExteriorLinks",exterior},
        {"meanFixedDistanceError",fixedError/std::max(size_t(1),exterior)},
        {"meanAffineDistanceError",affineError/std::max(size_t(1),exterior)}
    };
    std::ofstream out(directory/"validation.json");
    out.exceptions(std::ios::failbit|std::ios::badbit);
    out<<report.dump(2);
    out.close();
    if (!changed || invalid || outside || selectionMismatches || maxCenterError>mesh.span*1e-4f || maxCovError>mesh.span*mesh.span*1e-5f)
        throw std::runtime_error("Mesh Proxy numeric check failed. See validation.json.");
}

void Demo::finish(const SNSplats& source,const SNSplats& preview,const std::vector<Splat>& splats,
                  double extraction,double binding,float litMs) {
    const auto& a=source.dmng.data;
    const auto& b=preview.dmng.data;
    std::vector<Color> initial(a.count),lit(a.count);
    if (cuMemcpyDtoH(initial.data(),CUdeviceptr(a.color),sizeof(Color)*a.count)!=CUDA_SUCCESS ||
        cuMemcpyDtoH(lit.data(),CUdeviceptr(b.color),sizeof(Color)*a.count)!=CUDA_SUCCESS)
        throw std::runtime_error("Cannot read back lighting");
    std::vector<unsigned char> bound(a.count);
    for (const auto& s:splats) bound[s.index]=1;
    size_t shaded=0,receivers=0,opacityChanges=0;
    for (size_t i=0;i<a.count;++i) {
        auto u=initial[i],v=lit[i];
        opacityChanges+=u.a!=v.a;
        if (u.r!=v.r || u.g!=v.g || u.b!=v.b) {
            if (bound[i]) ++shaded;
            else ++receivers;
        }
    }
    auto file=directory/"validation.json";
    auto report=nlohmann::json::parse(std::ifstream(file));
    report["lighting"]={{"boundRgbChanged",shaded},{"receiverRgbChanged",receivers},{"alphaChanged",opacityChanges}};
    report["timingMs"]={{"extraction",extraction*1000},{"binding",binding*1000},
                          {"fixedUpdate",fixedMs},{"litUpdate",litMs}};
    std::ofstream out(file);
    out.exceptions(std::ios::failbit|std::ios::badbit);
    out<<report.dump(2);
    out.close();
    if (opacityChanges || (!light.cast && receivers) || (light.strength>0 && !shaded))
        throw std::runtime_error("Mesh Proxy light check failed. See validation.json.");
}
} // namespace mesh_proxy
