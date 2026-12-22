#include "Proxy.h"
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace mesh_proxy {
bool Edit::active() const {
    return bend || stretch || twist || wave || (handle>=0 && norm2(translation)>0);
}

std::vector<vec3> editMesh(const Mesh& mesh, const Edit& edit) {
    auto result=mesh.vertices;
    if (!edit.active()) return result;
    if (edit.axis<0 || edit.axis>2 || edit.handle>=int(result.size()) || edit.radius<=0)
        throw std::invalid_argument("Invalid edit handle, radius or axis");
    int u=edit.axis, v=(u+1)%3, w=(u+2)%3;
    if (edit.alternatePlane) std::swap(v,w);
    for (auto& p : result) {
        vec3 local=(p-mesh.center)/mesh.span;
        float t=local[u];
        float c=std::cos(edit.twist*t), s=std::sin(edit.twist*t);
        vec3 q=local;
        q[u]=t*(1+edit.stretch);
        q[v]=c*local[v]-s*local[w];
        q[w]=s*local[v]+c*local[w]+edit.wave*std::sin(12.5663706f*t);
        if (std::abs(edit.bend)>1e-4f) {
            float phi=edit.bend*q[u];
            float r=1.0f/edit.bend-q[w];
            q[u]=std::sin(phi)*r;
            q[w]+=r*(1-std::cos(phi));
        }
        if (edit.handle>=0) {
            float dist=glm::length(p-mesh.vertices[edit.handle])/(mesh.span*edit.radius);
            float a=std::max(0.0f,1.0f-dist);
            q+=edit.translation*(a*a*(3-2*a));
        }
        p=mesh.center+mesh.span*q;
    }
    return result;
}

void exportObj(const std::filesystem::path& path,const Mesh& mesh,const std::vector<vec3>& positions) {
    std::ofstream out(path);
    if (!out) throw std::runtime_error("Cannot write proxy OBJ");
    out << std::setprecision(9);
    for (auto v : positions) out << "v " << v.x << ' ' << v.y << ' ' << v.z << '\n';
    for (auto f : mesh.faces) out << "f " << f.x+1 << ' ' << f.y+1 << ' ' << f.z+1 << '\n';
    out.close();
    if (!out) throw std::runtime_error("Failed writing proxy OBJ");
}

std::vector<vec3> importObj(const std::filesystem::path& path,const Mesh& mesh) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot read edited OBJ");
    std::string line, tag;
    std::vector<vec3> result;
    size_t count=0;
    while (std::getline(in,line)) {
        std::istringstream row(line);
        if (!(row>>tag)) continue;
        if (tag=="v") {
            vec3 v;
            if (!(row>>v.x>>v.y>>v.z) || !std::isfinite(norm2(v)) || result.size()>=mesh.vertices.size())
                throw std::runtime_error("Invalid OBJ vertex or changed vertex count");
            result.push_back(v);
        } else if (tag=="f") {
            for (int i=0;i<3;++i) {
                std::string token;
                if (count>=mesh.faces.size() || !(row>>token) ||
                    std::stoul(token.substr(0,token.find('/')))!=mesh.faces[count][i]+1)
                    throw std::runtime_error("Keep vertex and triangle order unchanged when exporting OBJ");
            }
            if (row>>tag && !tag.starts_with('#')) throw std::runtime_error("Expected triangular OBJ faces");
            ++count;
        }
    }
    if (result.size()!=mesh.vertices.size() || count!=mesh.faces.size())
        throw std::runtime_error("Proxy topology mismatch");
    for (auto f : mesh.faces)
        if (norm2(normal(triangle(result.data(),f)))<0.5f)
            throw std::runtime_error("Degenerate triangle in edited OBJ");
    return result;
}

// Orthographic light-space depth buffer. It is rebuilt only on edit/light
// changes. Sample it on the deformed scaffold, then interpolate to the splats.
std::vector<vec3> illumination(const Mesh& mesh,const std::vector<vec3>& positions,const Light& light,ShadowMap* shadow) {
    std::vector<vec3> colors(positions.size(),vec3(1));
    if (!light.strength) return colors;
    vec3 dir=unit(light.direction);
    if (norm2(dir)<0.5f) throw std::invalid_argument("Light direction cannot be zero");
    vec3 x=unit(glm::cross(dir,std::abs(dir.z)<0.9f?vec3(0,0,1):vec3(0,1,0)));
    vec3 y=glm::cross(dir,x);
    mat3 view=glm::transpose(mat3(x,y,dir));
    std::vector<vec3> uv, normals(positions.size(),vec3(0));
    vec3 lo(1e30f),hi(-1e30f);
    for (auto p:positions) {
        auto v=view*(p-mesh.center);
        uv.push_back(v);
        lo=glm::min(lo,v); hi=glm::max(hi,v);
    }
    constexpr int side=shadowSide;
    const float step=std::max(hi.x-lo.x,hi.y-lo.y)/(side-3);
    if (!(step>0 && std::isfinite(step))) throw std::invalid_argument("Degenerate light volume");
    for (auto& p:uv) p=(p-lo)/step+vec3(1);
    std::vector<float> depth(side*side,-1e30f);
    for (auto f:mesh.faces) {
        auto [a,b,c]=triangle(positions.data(),f);
        vec3 n=glm::cross(b-a,c-a);
        for (int i=0;i<3;++i) normals[f[i]]+=n;
        if (!light.shadows && !light.cast) continue;
        auto [p,q,r]=triangle(uv.data(),f);
        vec3 minp=glm::min(p,glm::min(q,r)), maxp=glm::max(p,glm::max(q,r));
        auto cross2=[](vec3 u,vec3 v) {return u.x*v.y-u.y*v.x;};
        float area=cross2(q-p,r-p);
        if (std::abs(area)<1e-7f) continue;
        for (int j=int(minp.y);j<=int(maxp.y);++j) for (int i=int(minp.x);i<=int(maxp.x);++i) {
            vec3 delta=vec3(i,j,0)-p;
            float u=cross2(delta,r-p)/area, v=cross2(q-p,delta)/area;
            if (u<0 || v<0 || u+v>1) continue;
            auto& d=depth[i+side*j];
            d=std::max(d,p.z+u*(q.z-p.z)+v*(r.z-p.z));
        }
    }
    for (size_t i=0;i<positions.size();++i) {
        vec3 p=uv[i];
        float lit=std::max(0.0f,glm::dot(unit(normals[i]),dir));
        float direct=light.shadows?visibility(depth.data(),p):1.0f;
        vec3 gain=vec3(light.ambient)+light.color*(1.2f*lit*direct);
        colors[i]=glm::mix(vec3(1),gain,light.strength);
    }
    if (shadow && light.cast) {
        shadow->transform=view*(1.0f/step);
        shadow->offset=vec3(1)-(lo+view*mesh.center)/step;
        shadow->depth=std::move(depth);
    }
    return colors;
}
} // namespace mesh_proxy
