#pragma once

// The splat pass is a premultiplied interior capture. Refract it once at
// the entry surface, then trace both interfaces for the distant environment.
// All directions below are in view space until the environment lookup.
namespace inversphere_surface {
__device__ inline float smooth(float x){
    const float t = fminf(1.0f, fmaxf(0.0f, x));
    return t*t*(3.0f - 2.0f*t);
}
__device__ inline float sq(float x){ return x*x; }
__device__ inline uint32_t channel(float x){
    return uint32_t(fminf(255.0f, fmaxf(0.0f, x)) + 0.5f);
}
__device__ inline vec3 decode(uint32_t p){
    return vec3(float(p & 255), float((p>>8) & 255), float((p>>16) & 255));
}

struct Environment {
    const uint32_t* pixels;
    int width, height;
    glm::mat3 toWorld;

    __device__ vec3 sample(vec3 ray) const {
        if(!pixels) return vec3(12,13,15) + vec3(8,9,10)*sq(0.5f-0.5f*ray.y);
        const vec3 d = toWorld * ray;
        float u = (0.5f + atan2f(d.x,d.y)*0.15915494f)*width - 0.5f;
        float v = (0.5f - asinf(fminf(1.0f,fmaxf(-1.0f,d.z)))*0.31830989f)*height - 0.5f;
        if(u < 0) u += width;
        v = fminf(float(height-1), fmaxf(0.0f,v));
        const int x = int(u), y = int(v);
        const int right = x+1 < width ? x+1 : 0, bottom = min(y+1,height-1);
        const vec3 a = glm::mix(decode(pixels[y*width+x]),decode(pixels[y*width+right]),u-x);
        const vec3 b = glm::mix(decode(pixels[bottom*width+x]),decode(pixels[bottom*width+right]),u-x);
        return glm::mix(a,b,v-y);
    }

    // An angular footprint reduces flicker as environment details become
    // compressed around the silhouette. All four samples stay on the sphere.
    __device__ vec3 softSample(vec3 ray, float widthRad) const {
        if(!pixels || widthRad < 0.001f) return sample(ray);
        const vec3 axis = fabsf(ray.z) < 0.9f ? vec3(0,0,1) : vec3(0,1,0);
        const vec3 x = glm::normalize(glm::cross(ray,axis))*widthRad;
        const vec3 y = glm::cross(ray,x);
        return (sample(glm::normalize(ray+x)) + sample(glm::normalize(ray-x)) +
                sample(glm::normalize(ray+y)) + sample(glm::normalize(ray-y)))*0.25f;
    }

    __device__ vec3 reflection(vec3 ray, float footprint) const {
        // Studio strips are fixed in the world, including on the dark stage.
        const vec3 r = toWorld * ray;
        const float key = expf(-sq((r.x+0.48f)*3.7f)-sq((r.y+0.27f-0.32f*r.x)*68.0f))
            * smooth(5.0f*(r.z-0.45f));
        const float side = expf(-sq((r.x-0.89f)*36.0f)-sq((r.z-0.15f)*3.7f)) * smooth(-5.0f*r.y);
        const float base = expf(-sq((r.z+0.80f)*12.0f)-sq((r.x-0.28f)*2.1f));
        vec3 light = vec3(255,249,232)*(25.0f*key + 5.0f*side + 0.7f*base);
        if(!pixels){
            float sky = smooth((r.z-0.34f)*3.8f);
            // A long floor panel and a narrow upright softbox give an
            // unlit background a readable glass contour.
            const float floorLight = smooth((-r.z-0.16f)*4.2f)*smooth(3.0f*(r.y+0.36f));
            const float box = smooth((0.075f-fabsf(r.y-0.33f))*38.0f) *
                smooth((0.42f-fabsf(r.z-0.1f))*9.0f)*smooth(-3.0f*r.x);
            return light + vec3(40,43,50) + vec3(216,224,238)*sky +
                vec3(238,228,213)*(floorLight*2.9f + box*4.0f);
        }
        const vec3 color = softSample(ray,footprint);
        const float window = smooth((dot(color,vec3(0.3f,0.6f,0.1f))-160.0f)/92.0f);
        return light*0.60f + color*(0.96f+2.8f*window*window);
    }
};

__device__ inline vec4 tap(const RenderTarget& target, const uint64_t* capture, int x, int y){
    const int i = y*target.width + x;
    return vec4(decode(uint32_t(capture[i])), target.sphereCoverage[i]);
}

__device__ inline vec4 interior(const RenderTarget& target, const uint64_t* capture, vec3 point){
    const vec4 clip = target.proj * vec4(point,1.0f);
    const float w = fmaxf(1e-7f,clip.w);
    const float u = fminf(float(target.width-1), fmaxf(0.0f, (0.5f+0.5f*clip.x/w)*target.width-0.5f));
    const float v = fminf(float(target.height-1), fmaxf(0.0f, (0.5f+0.5f*clip.y/w)*target.height-0.5f));
    const int x = int(u), y = int(v);
    const int right = min(x+1,target.width-1), top = min(y+1,target.height-1);
    const vec4 a = glm::mix(tap(target,capture,x,y),tap(target,capture,right,y),u-x);
    const vec4 b = glm::mix(tap(target,capture,x,top),tap(target,capture,right,top),u-x);
    return glm::mix(a,b,v-y);
}

struct Interface {
    vec3 entry, normal, dir;
    float radius, cosI, sinI2;

    __device__ vec3 transmit(const RenderTarget& target, const uint64_t* capture,
                            const Environment& env, float index) const {
        const float eta = 1.0f/index;
        const float cosT = sqrtf(fmaxf(0.0f,1.0f-eta*eta*sinI2));
        const vec3 refracted = eta*dir + (eta*cosI-cosT)*normal;
        // Use a shallow proxy for the captured volume to limit magnification
        // of nearby splats. A single view has no data behind occluders.
        const vec4 layer = interior(target,capture,entry + refracted*(0.42f*radius*cosT));
        const vec3 exitNormal = normal + 2.0f*cosT*refracted;
        const vec3 outgoing = index*refracted + (cosI-index*cosT)*exitNormal;
        if(layer.w >= 1.0f) return vec3(layer);
        const float roughness = 0.0015f+0.009f*sinI2*sinI2;
        const float transmission = 1.0f-0.38f*sinI2*smooth(4.0f*(index-1.0f));
        return vec3(layer) + (1.0f-layer.w)*transmission*env.softSample(outgoing,roughness);
    }
};
} // namespace inversphere_surface

extern "C" __global__
void kernel_inversphereGlass(CommonLaunchArgs args, RenderTarget target, const uint64_t* capture,
                             const uint32_t* panorama, int panoWidth, int panoHeight){
    using namespace inversphere_surface;
    const int i = cg::this_grid().thread_rank();
    if(i >= target.width*target.height) return;
    const auto& s = args.uniforms.inversphere;
    const float u = 2.0f * ((i % target.width) + 0.5f) / target.width - 1.0f;
    const float v = 2.0f * ((i / target.width) + 0.5f) / target.height - 1.0f;
    const mat4& p = target.proj;
    vec3 dir(0.0f, 0.0f, -1.0f), origin(0.0f);
    vec3 c = vec3(target.view * vec4(s.centerX, s.centerY, s.centerZ, 1.0f));
    float pixel = 2.0f / (target.height * fabsf(p[1][1]) * s.radius);
    if(target.projectionMode == PROJECTION_ORTHOGRAPHIC){
        origin = vec3((u-p[3][0])/p[0][0], (v-p[3][1])/p[1][1], 0.0f);
        c -= origin;
    }else{
        if(dot(c,c) <= s.radius*s.radius) return;
        dir = glm::normalize(vec3((u+p[2][0])/p[0][0], (v+p[2][1])/p[1][1], -1.0f));
        pixel *= fabsf(c.z);
    }
    const float t = dot(c,dir);
    if(t <= 0.0f) return;
    const vec3 b = (dir*t-c) / s.radius;
    const float q2 = dot(b,b);
    const float edge = 1.0f - sqrtf(q2);
    const float inside = smooth(0.5f + edge / fmaxf(pixel,1e-6f));
    const uint64_t old = capture[i];
    const vec3 rgb = decode(uint32_t(old));
    vec3 background(0.0f), shell = rgb;
    if(s.glass > 0.0f){
        const Environment env{s.environment == 0 ? panorama : nullptr, panoWidth, panoHeight,
                              glm::transpose(glm::mat3(target.view))};
        const float shadow = expf(-2.9f*b.x*b.x - 72.0f*sq(b.y+1.07f));
        background = env.sample(dir)*(smooth(s.glass*3.0f)*(0.84f-0.39f*shadow));
        if(inside > 0.0f){
            const float cosI = sqrtf(fmaxf(0.0f,1.0f-q2));
            const vec3 n = glm::normalize(b-dir*cosI);
            const Interface surface{origin+dir*(t-s.radius*cosI),n,dir,s.radius,cosI,fminf(1.0f,q2)};
            const float index = 1.0f+(s.ior-1.0f)*s.glass;
            const float band = (index-1.0f)*0.036f*s.dispersion;
            vec3 through = surface.transmit(target,capture,env,index);
            if(band > 0.0f){
                through.r = surface.transmit(target,capture,env,index-band).r;
                through.b = surface.transmit(target,capture,env,index+band).b;
            }
            const float f0 = sq((index-1.0f)/(index+1.0f));
            const float fresnel = f0+(1.0f-f0)*powf(1.0f-cosI,5.0f);
            const vec3 reflected = env.reflection(dir+2.0f*cosI*n,fminf(0.025f,0.55f*pixel/fmaxf(0.02f,cosI)));
            const vec3 tint = vec3(1.0f) - vec3(0.055f,0.023f,0.012f)*cosI*s.glass;
            const float glint = expf(-sq((edge-0.006f)*155.0f))*(0.15f+0.85f*sq(n.y));
            const vec3 light = reflected*(fresnel+0.038f*s.glass*q2) + vec3(146,139,129)*glint*s.glass;
            shell = glm::mix(rgb,through*tint*(1.0f-fresnel)+light,smooth(s.glass*3.0f));
        }
    }
    const vec3 result = glm::mix(rgb,glm::mix(background,shell,inside),smooth(s.amount));
    const uint32_t color = 0xff000000u | channel(result.x) | (channel(result.y)<<8) | (channel(result.z)<<16);
    uint64_t depth = old >> 32;
    if(s.amount == 1.0f && inside == 0.0f){
        depth = Infinity;
        if(target.measurementDepth) target.measurementDepth[i] = __int_as_float(Infinity);
    }
    target.framebuffer[i] = (depth << 32) | color;
}
