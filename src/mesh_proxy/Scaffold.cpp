#include "Proxy.h"
#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace mesh_proxy {
namespace {
struct Kernel {
    vec3 p;
    mat3 inverseAxes;
    vec3 support;
    float alpha;
};

// Subdivide only when an upper bound on accumulated opacity exceeds the
// threshold. Leaves are on a common lattice for crack-free surface nets.
struct Field {
    int n;
    float threshold;
    std::vector<Kernel> kernels;
    std::vector<unsigned char> solid;

    int index(int x,int y,int z) const { return x+n*(y+n*z); }

    void visit(glm::ivec3 lo, int size, const std::vector<unsigned>& candidates) {
        vec3 center = vec3(lo)+vec3(0.5f*(size-1));
        std::vector<unsigned> active;
        float transmittance = 1;
        for (auto id : candidates) {
            auto& g = kernels[id];
            vec3 delta = center-g.p;
            if (glm::any(glm::greaterThan(glm::abs(delta),g.support+0.5f*(size-1)))) continue;
            if (size == 1) {
                float r2 = norm2(g.inverseAxes*delta);
                if (r2 > 16) continue;
                transmittance *= 1-g.alpha*std::exp(-0.5f*r2);
                if (transmittance <= 1-threshold) {
                    solid[index(lo.x,lo.y,lo.z)] = 1;
                    return;
                }
            } else {
                active.push_back(id);
                transmittance *= 1-g.alpha;
            }
        }
        if (size==1 || transmittance>1-threshold) return;
        int half = size/2;
        for (int i=0;i<8;++i)
            visit(lo+half*glm::ivec3(i&1,(i>>1)&1,i>>2),half,active);
    }

    void outerHull() {
        // Reserve one exterior sample even for splats whose support reaches the box.
        for (int i=0;i<n;++i) for (int j=0;j<n;++j) for (int k : {0,n-1})
            solid[index(i,j,k)] = solid[index(j,k,i)] = solid[index(k,i,j)] = 0;
        std::vector<int> queue{0};
        solid[0] = 2;
        for (size_t h=0;h<queue.size();++h) {
            int i = queue[h];
            for (int offset : {-1,1,-n,n,-n*n,n*n}) {
                int j = i+offset;
                // Wraparound joins only exterior border samples.
                if (j>=0 && j<int(solid.size()) && solid[j]==0) {
                    solid[j]=2;
                    queue.push_back(j);
                }
            }
        }
        for (auto& x : solid) x = x!=2;
    }
};

// Local Delaunay diagonal by opposite angles, measured in the two triangles.
void quad(Mesh& mesh, unsigned a,unsigned b,unsigned c,unsigned d) {
    auto& p = mesh.vertices;
    auto cosine = [](vec3 x,vec3 y) { return glm::dot(unit(x),unit(y)); };
    float bCos = cosine(p[a]-p[b],p[c]-p[b]);
    float dCos = cosine(p[a]-p[d],p[c]-p[d]);
    if (bCos+dCos >= 0) {
        mesh.faces.emplace_back(a,b,c);
        mesh.faces.emplace_back(a,c,d);
    } else {
        mesh.faces.emplace_back(b,c,d);
        mesh.faces.emplace_back(b,d,a);
    }
}
} // namespace

Mesh extract(const std::vector<Splat>& input, Settings settings) {
    int n = settings.resolution;
    if (input.empty() || n<16 || n>128 || (n&(n-1)) ||
        !(settings.threshold>0 && settings.threshold<1))
        throw std::invalid_argument("Empty selection or invalid grid settings");
    vec3 lo = input.front().mean, hi = lo;
    for (const auto& s : input) {
        if (!std::isfinite(norm2(s.mean)+norm2(s.scale)+glm::dot(s.rotation,s.rotation)) ||
            !(s.alpha>=0 && s.alpha<=1) || glm::any(glm::lessThanEqual(s.scale,vec3(0))) ||
            std::abs(glm::dot(s.rotation,s.rotation)-1)>0.002f)
            throw std::invalid_argument("Expected finite 3DGS data with positive scales and unit rotations");
        lo = glm::min(lo,s.mean);
        hi = glm::max(hi,s.mean);
    }
    Mesh mesh;
    mesh.center = (lo+hi)*0.5f;
    vec3 extent = hi-lo;
    mesh.span = std::max({extent.x,extent.y,extent.z});
    if (mesh.span<1e-6f) throw std::invalid_argument("Need a nonzero spread of Gaussian centers");
    float step = mesh.span/(n-6);
    vec3 origin = mesh.center-vec3(step*0.5f*(n-1));
    Field field{n,settings.threshold};
    field.solid.resize(n*n*n);
    field.kernels.reserve(input.size());
    for (const auto& s : input) {
        mat3 rot = basis(s.rotation);
        // A half-voxel filter avoids missing thin, highly anisotropic splats.
        vec3 scale = glm::max(s.scale/step,vec3(0.45f));
        mat3 inv = glm::transpose(mat3(rot[0]/scale.x,rot[1]/scale.y,rot[2]/scale.z));
        mat3 axes(rot[0]*scale.x,rot[1]*scale.y,rot[2]*scale.z);
        mat3 cov = axes*glm::transpose(axes);
        field.kernels.push_back({(s.mean-origin)/step,inv,
            4.0f*glm::sqrt(vec3(cov[0][0],cov[1][1],cov[2][2])),s.alpha});
    }
    std::vector<unsigned> ids(input.size());
    std::iota(ids.begin(),ids.end(),0u);
    field.visit(glm::ivec3(0),n,ids);
    field.outerHull();
    auto& solid = field.solid;
    int stride[] = {1,n,n*n};
    std::vector<unsigned> vertex(n*n*n);
    for (int z=0;z<n-1;++z) for (int y=0;y<n-1;++y) for (int x=0;x<n-1;++x) {
        int base = field.index(x,y,z);
        vec3 avg(0);
        int crossings = 0;
        for (int corner=0;corner<8;++corner) {
            int dx=corner&1, dy=(corner>>1)&1, dz=corner>>2;
            int i = base+field.index(dx,dy,dz);
            for (int axis=0;axis<3;++axis) {
                if ((corner&(1<<axis)) || solid[i]==solid[i+stride[axis]]) continue;
                avg += vec3(dx,dy,dz);
                avg[axis] += 0.5f;
                ++crossings;
            }
        }
        if (!crossings) continue;
        unsigned a = unsigned(mesh.vertices.size());
        vertex[base] = a;
        mesh.vertices.push_back(origin+step*(vec3(x,y,z)+avg/float(crossings)));
        for (int axis=0;axis<3;++axis) {
            if (solid[base]==solid[base+stride[axis]]) continue;
            int u = stride[(axis+1)%3], v = stride[(axis+2)%3];
            if (!solid[base]) std::swap(u,v);
            quad(mesh,a,vertex[base-u],vertex[base-u-v],vertex[base-v]);
        }
    }
    if (mesh.faces.empty()) throw std::runtime_error("Empty proxy. Lower opacity threshold or select a denser region.");
    return mesh;
}
} // namespace mesh_proxy
