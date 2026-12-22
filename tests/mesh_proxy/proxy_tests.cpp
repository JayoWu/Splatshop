#include "mesh_proxy/Proxy.h"
#include <iostream>
#include <stdexcept>
#include <fstream>

using namespace mesh_proxy;
glm::quat rotation(float angle,vec3 axis) {
    return glm::quat(std::cos(angle/2),axis*std::sin(angle/2));
}
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
mat3 covariance(Splat s) {
    mat3 b=basis(s.rotation);
    for (int i=0;i<3;++i) b[i]*=s.scale[i];
    return b*glm::transpose(b);
}
float distanceTo(Triangle t,vec3 p) {
    return glm::length(p-at(t,closest(t,p)));
}
int main() try {
    Triangle t{{0,0,0},{1,0,0},{0,1,0}}, stretched{{0,0,0},{6,0,0},{1,2,0}};
    float worst=0, naive=0;
    for (int i=-10;i<=20;++i) for (int j=-10;j<=20;++j) {
        vec3 p(i*0.1f,j*0.1f,0.2f);
        auto error=[&](bool fixed) {
            vec3 q=p+displacement(t,stretched,p,fixed);
            return std::abs(distanceTo(t,p)-distanceTo(stretched,q));
        };
        worst=std::max(worst,error(true));
        naive=std::max(naive,error(false));
    }
    std::cout<<"Exterior distance max error: fixed="<<worst<<" affine="<<naive<<"\n";
    require(worst<3e-6f && naive>1,"Distance-preserving triangle map");
    std::vector<Splat> src;
    for (int x=-3;x<=3;++x) for (int y=-3;y<=3;++y) for (int z=-3;z<=3;++z) {
        glm::quat q=rotation(float(x+y),unit(vec3(1,2,3)));
        src.push_back({vec3(x,y,z)*0.2f,{0.12f,0.08f,0.02f},{q.w,q.x,q.y,q.z},
                       z==0?0.04f:0.9f,unsigned(src.size())});
    }
    auto mesh=extract(src,{32,0.3f});
    auto binding=bindControls(src,mesh);
    require(mesh.faces.size()>50 && binding.size()==src.size(),"Scaffold extraction");
    auto moved=mesh.vertices;
    mat3 rot=glm::mat3_cast(rotation(0.64f,unit(vec3(3,-1,4))));
    vec3 shift(0.21f,-0.17f,0.35f);
    for (auto& v:moved) v=rot*v+shift;
    for (size_t k=0;k<src.size();++k) {
        const auto& s=src[k];
        for (auto& links:binding[k].links) {
            float weight=0;
            for (auto link:links) weight+=link.weight;
            require(std::abs(weight-1)<1e-5f,"Weights");
        }
        for (bool rigid : {false,true}) {
            auto d=deform(s,binding[k],mesh.faces.data(),mesh.vertices.data(),
                          rigid?moved.data():mesh.vertices.data(),true);
            vec3 expected=rigid?rot*s.mean+shift:s.mean;
            require(glm::length(d.mean-expected)<1e-5f,"Mean");
            mat3 cov=covariance(s);
            if (rigid) cov=rot*cov*glm::transpose(rot);
            for (int i=0;i<3;++i) require(glm::length(covariance(d)[i]-cov[i])<1e-5f,"Covariance");
        }
    }
    auto edited=editMesh(mesh,{.bend=0.6f,.twist=0.2f,.wave=0.02f});
    auto color=illumination(mesh,edited,Light{.strength=1});
    bool shadow=false;
    auto direct=illumination(mesh,edited,Light{.strength=1,.shadows=false});
    for (size_t i=0;i<color.size();++i) {
        require(std::isfinite(norm2(color[i])) && color[i].x<=direct[i].x+1e-5f,"Lighting");
        shadow |= color[i].x<direct[i].x-0.001f;
    }
    require(shadow,"Shadow map");
    auto path=std::filesystem::current_path()/"splatshop-mesh-proxy-test.obj";
    exportObj(path,mesh,edited);
    require(importObj(path,mesh)==edited,"OBJ round trip");
    std::ofstream(path,std::ios::app)<<"f 1 2 3\n";
    bool rejected=false;
    try { importObj(path,mesh); } catch (const std::exception&) { rejected=true; }
    std::filesystem::remove(path);
    require(rejected,"Changed topology must be rejected");
    std::cout<<"Mesh proxy checks passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr<<error.what()<<"\n";
    return 1;
}
