#pragma once

// The same math runs in the editor's NVRTC kernel and in CPU regression tests.
#ifdef __CUDACC_RTC__
#define GLM_FORCE_CUDA
#define CUDA_VERSION 12000
namespace std { using size_t = ::size_t; }
#include "./libs/glm/glm/glm.hpp"
#include "./libs/glm/glm/gtc/quaternion.hpp"
#else
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#endif

namespace mesh_proxy {
using glm::vec3;
using glm::vec4;
using glm::mat3;
using glm::uvec3;

struct Splat {
    vec3 mean, scale;
    vec4 rotation; // w, x, y, z as stored in GaussianData
    float alpha;
    unsigned index;
};

struct Triangle { vec3 a, b, c; };
struct Link { unsigned face; float weight; };
constexpr int neighbors = 3;
constexpr int shadowSide = 512;
struct Binding { Link links[4][neighbors]; };

inline float visibility(const float* depth, vec3 p) {
    if (!(p.x>=0 && p.x<shadowSide-1 && p.y>=0 && p.y<shadowSide-1)) return 1;
    float result=0;
    for (int dy=0;dy<=1;++dy) for (int dx=0;dx<=1;++dx)
        result+=depth[int(p.x)+dx+shadowSide*(int(p.y)+dy)]<=p.z+1.5f?0.25f:0;
    return result;
}

inline float norm2(vec3 v) { return glm::dot(v, v); }
inline vec3 unit(vec3 v) { return v / sqrtf(fmaxf(norm2(v), 1e-35f)); }
inline vec3 at(Triangle t, vec3 b) { return t.a * b.x + t.b * b.y + t.c * b.z; }
inline vec3 normal(Triangle t) { return unit(glm::cross(t.b - t.a, t.c - t.a)); }
inline Triangle triangle(const vec3* v, uvec3 f) { return {v[f.x],v[f.y],v[f.z]}; }
inline mat3 basis(vec4 q) { return glm::mat3_cast(glm::quat(q.x,q.y,q.z,q.w)); }

// Barycentrics of the nearest point on the *closed* triangle (Voronoi regions).
inline vec3 closest(Triangle t, vec3 p) {
    vec3 ab = t.b - t.a, ac = t.c - t.a;
    float d1 = glm::dot(ab,p-t.a), d2 = glm::dot(ac,p-t.a);
    if (d1 <= 0 && d2 <= 0) return {1,0,0};
    float d3 = glm::dot(ab,p-t.b), d4 = glm::dot(ac,p-t.b);
    if (d3 >= 0 && d4 <= d3) return {0,1,0};
    float vc = d1*d4 - d3*d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        float v = d1/(d1-d3);
        return {1-v,v,0};
    }
    float d5 = glm::dot(ab,p-t.c), d6 = glm::dot(ac,p-t.c);
    if (d6 >= 0 && d5 <= d6) return {0,0,1};
    float vb = d5*d2 - d1*d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        float w = d2/(d2-d6);
        return {1-w,0,w};
    }
    float va = d3*d6 - d5*d4;
    if (va <= 0 && d4 >= d3 && d5 >= d6) {
        float w = (d4-d3)/((d4-d3)+(d5-d6));
        return {0,1-w,w};
    }
    float inv = 1.0f/(va+vb+vc);
    return {va*inv,vb*inv,vc*inv};
}

// Propagate a displacement, avoiding cancellation from summing absolute positions.
// For a corner, transport the in-plane offset inside the new exterior normal
// cone. Rotating it with one edge alone can put it inside the new triangle.
inline vec3 displacement(Triangle t, Triangle d, vec3 p, bool fixedDistance) {
    vec3 n = normal(t), m = normal(d);
    if (norm2(m) < 0.5f) return ((d.a-t.a)+(d.b-t.b)+(d.c-t.c))/3.0f;
    float height = glm::dot(p-t.a,n);
    vec3 uvw;
    if (!fixedDistance) {
        vec3 x = t.b-t.a, y = t.c-t.a, s = p-t.a;
        float area = glm::dot(glm::cross(x,y),n);
        float v = glm::dot(glm::cross(s,y),n)/area;
        float w = glm::dot(glm::cross(x,s),n)/area;
        uvw = {1-v-w,v,w};
    } else {
        uvw = closest(t,p);
    }
    vec3 delta = at({d.a-t.a,d.b-t.b,d.c-t.c},uvw) + height*(m-n);
    if (!fixedDistance || (uvw.x>0 && uvw.y>0 && uvw.z>0)) return delta;

    vec3 a[3] = {t.a,t.b,t.c}, b[3] = {d.a,d.b,d.c};
    int i = uvw.x==0 ? 1 : (uvw.y==0 ? 2 : 0);
    int j = (i+1)%3;
    if (uvw[i] != 0 && uvw[j] != 0) {
        vec3 out = unit(glm::cross(a[j]-a[i],n));
        vec3 outNew = unit(glm::cross(b[j]-b[i],m));
        return delta + glm::dot(p-a[i],out)*(outNew-out);
    }
    i = uvw.x>0 ? 0 : (uvw.y>0 ? 1 : 2);
    j = (i+1)%3;
    int k = (i+2)%3;
    vec3 r = p-a[i]-height*n;
    float radius = glm::length(r);
    if (radius < 1e-12f) return delta;
    vec3 u = unit(glm::cross(a[j]-a[i],n)), v = unit(glm::cross(n,a[k]-a[i]));
    vec3 s = unit(glm::cross(b[j]-b[i],m)), z = unit(glm::cross(m,b[k]-b[i]));
    // Express direction as a positive combination of the two boundary normals.
    float x = fmaxf(0.0f,glm::dot(glm::cross(v,r),n));
    float y = fmaxf(0.0f,glm::dot(glm::cross(r,u),n));
    vec3 dir = x*s+y*z;
    return delta + radius*(norm2(dir)>1e-30f ? unit(dir) : s) - r;
}

// Absolute opacity 0.1 where it exists. For translucent splats use the
// relative 10% contour instead. The four sign vectors have unit second moment.
inline float contour(const Splat& s) {
    return sqrtf((s.alpha > 0.1001f ? logf(s.alpha/0.1f) : logf(10.0f)) * (2.0f/3.0f));
}
inline vec3 controlOffset(const Splat& s, mat3 axes, float radius, int i) {
    vec3 sign(i < 2 ? 1.0f : -1.0f, i%2 == 0 ? 1.0f : -1.0f, i==0 || i==3 ? 1.0f : -1.0f);
    return axes * (s.scale * sign * radius);
}

// Symmetric Jacobi eigenproblem. Each sweep preserves a right-handed basis.
inline void diagonalize(mat3 a, vec3& scale, vec4& rotation) {
    mat3 axes(1.0f);
    for (int sweep=0; sweep<6; ++sweep) {
        bool changed = false;
        for (int i=0; i<3; ++i) {
            int j = (i+1)%3;
            float off = a[i][j];
            if (fabsf(off) <= 1e-7f*(fabsf(a[i][i])+fabsf(a[j][j]))) continue;
            changed = true;
            float tau = (a[j][j]-a[i][i])/(2*off);
            float t = copysignf(1.0f,tau)/(fabsf(tau)+sqrtf(1+tau*tau));
            float c = 1/sqrtf(1+t*t), s = t*c;
            int k = (i+2)%3;
            float x = a[i][k], y = a[j][k];
            a[i][k] = a[k][i] = c*x-s*y;
            a[j][k] = a[k][j] = s*x+c*y;
            a[i][i] -= t*off;
            a[j][j] += t*off;
            a[i][j] = a[j][i] = 0;
            vec3 ai = axes[i], aj = axes[j];
            axes[i] = c*ai-s*aj;
            axes[j] = s*ai+c*aj;
        }
        if (!changed) break;
    }
    for (int i=0;i<3;++i) scale[i]=sqrtf(fmaxf(a[i][i],1e-20f));
    glm::quat q = glm::quat_cast(axes);
    rotation = glm::normalize(vec4(q.w,q.x,q.y,q.z));
}

inline Splat deform(const Splat& src, const Binding& binding, const uvec3* faces,
                    const vec3* rest, const vec3* current, bool fixedDistance) {
    mat3 axes = basis(src.rotation);
    float r = contour(src);
    vec3 offsets[4], mean(0);
    for (int i=0; i<4; ++i) {
        vec3 offset = controlOffset(src, axes, r, i);
        vec3 shift(0);
        for (int j=0; j<neighbors; ++j) {
            Link link = binding.links[i][j];
            if (!link.weight) continue;
            uvec3 f = faces[link.face];
            shift += link.weight * displacement(triangle(rest,f), triangle(current,f),
                                               src.mean+offset, fixedDistance);
        }
        offsets[i] = offset+shift;
        mean += 0.25f*shift;
    }
    mat3 covariance(0.0f);
    for (int i=0; i<4; ++i) {
        vec3 v = (offsets[i]-mean)*(0.5f/r);
        covariance += glm::outerProduct(v,v);
    }
    Splat out = src;
    out.mean += mean;
    diagonalize(covariance,out.scale,out.rotation);
    return out;
}
} // namespace mesh_proxy
