#pragma once

// Composite after depth-sorted splatting. Trace the analytic boundary in each
// target's own view, including off-axis and orthographic Camera Studio views.
// This is an optional stylized surface, independent of the spatial mapping.
namespace inversphere_surface {
__device__ inline float smooth(float value){
    const float t = fminf(1.0f, fmaxf(0.0f, value));
    return t*t*(3.0f - 2.0f*t);
}
__device__ inline float sq(float value){ return value * value; }
__device__ inline uint32_t channel(float value){
    return uint32_t(fminf(255.0f, fmaxf(0.0f, value)) + 0.5f);
}
}

extern "C" __global__
void kernel_inversphereGlass(CommonLaunchArgs args, RenderTarget target){
    using namespace inversphere_surface;
    const int i = cg::this_grid().thread_rank();
    if(i >= target.width * target.height) return;
    const auto& s = args.uniforms.inversphere;
    const float fade = smooth((s.amount - 0.8f) * 5.0f);
    if(fade == 0.0f) return;

    const float u = 2.0f * ((i % target.width) + 0.5f) / target.width - 1.0f;
    const float v = 2.0f * ((i / target.width) + 0.5f) / target.height - 1.0f;
    const mat4& p = target.proj;
    vec3 dir(0.0f, 0.0f, -1.0f);
    vec3 c = vec3(target.view * vec4(s.centerX, s.centerY, s.centerZ, 1.0f));
    float pixel = 2.0f / (target.height * fabsf(p[1][1]) * s.radius);
    if(target.projectionMode == PROJECTION_ORTHOGRAPHIC){
        c -= vec3((u-p[3][0])/p[0][0], (v-p[3][1])/p[1][1], 0.0f);
    }else{
        if(dot(c,c) <= s.radius*s.radius) return; // Orbit camera inside the shell.
        dir = glm::normalize(vec3((u+p[2][0])/p[0][0], (v+p[2][1])/p[1][1], -1.0f));
        pixel *= fabsf(c.z);
    }
    const float t = dot(c,dir);
    if(t <= 0.0f) return;
    const vec3 b = (dir*t-c) / s.radius; // closest approach in local radii
    const float q2 = dot(b,b);
    const float edge = 1.0f - sqrtf(q2);
    const float inside = smooth(0.5f + edge / fmaxf(pixel, 1e-6f));
    const uint64_t old = target.framebuffer[i];
    const vec3 rgb(float(old & 255), float((old >> 8) & 255), float((old >> 16) & 255));
    vec3 shell = rgb;
    const vec3 clear(BACKGROUND_COLOR & 255, (BACKGROUND_COLOR >> 8) & 255, (BACKGROUND_COLOR >> 16) & 255);
    vec3 background = clear;
    if(s.glass > 0.0f){
        // A soft pool of light behind the globe, with a restrained contact shadow.
        const float halo = expf(-0.72f*q2);
        const float shadow = expf(-2.5f*b.x*b.x - 95.0f*sq(b.y+1.06f));
        const vec3 studio = vec3(8,13,23) + vec3(31,54,76)*halo +
            vec3(8,10,13)*(0.5f-0.5f*v) - vec3(16,24,34)*shadow;
        background += (studio-clear) * s.glass;
        if(inside > 0.0f){
            const float cosine = sqrtf(fmaxf(0.0f, 1.0f-q2));
            const vec3 n = b-dir*cosine;
            const vec3 reflected = dir + (2.0f*cosine)*n;
            // Two elongated soft lights reflected on the sphere. Keep the
            // scene legible through the middle, even at full glass strength.
            const float key = expf(-sq((reflected.x+0.63f)*2.9f)
                -sq((reflected.y-0.69f-0.48f*(reflected.x+0.63f))*14.0f))
                * smooth(3.0f*(reflected.z+0.22f));
            const float fill = expf(-sq((reflected.x-0.88f)*14.0f)
                -sq((reflected.y+0.24f)*2.6f)) * smooth(3.5f*(reflected.z+0.3f));
            const float rim = powf(1.0f-cosine, 3.0f);
            const float gleam = expf(-55.0f*fabsf(edge-0.012f));
            const float top = 0.5f+0.5f*n.y;
            const vec3 light = vec3(0.58f,0.81f,1.0f)*(0.12f*q2 + 0.67f*rim + 0.47f*gleam)
                + vec3(1.0f,0.99f,0.94f)*(0.08f*top*top + 0.91f*key)
                + vec3(0.62f,0.85f,1.0f)*(0.48f*fill);
            shell += (vec3(255.0f)-rgb) * light * s.glass;
        }
    }
    // Also clip footprint tails outside the analytic sphere with glass off.
    const vec3 result = rgb + (background + (shell-background)*inside - rgb)*fade;
    const uint32_t color = 0xff000000u | channel(result.x) | (channel(result.y)<<8) | (channel(result.z)<<16);
    uint64_t depth = old >> 32;
    if(s.amount == 1.0f && inside == 0.0f){
        depth = Infinity;
        if(target.measurementDepth) target.measurementDepth[i] = __int_as_float(Infinity);
    }
    target.framebuffer[i] = (depth << 32) | color;
}
