#pragma once

// One deterministic reservoir per lane, shared across visible layers. Inspect
// every live point so even a selection of one survives. A selected point always
// outranks unselected points. Preserve the exact selected bounds separately.
extern "C" __global__
void kernel_inversphereSamples(GaussianData model, float4* slots, unsigned capacity, unsigned seed) {
    const unsigned lane = blockIdx.x * blockDim.x + threadIdx.x;
    if (lane >= capacity || lane >= model.count) return;
    float4 best = slots[lane];
    float4 lo = slots[capacity + lane];
    float4 hi = slots[2 * capacity + lane];
    for (unsigned long long i = lane; i < model.count; i += capacity) {
        const unsigned flags = model.flags[i];
        if (flags & FLAGS_DELETED) continue;
        const bool selected = (flags & FLAGS_SELECTED) != 0;
        const float alpha = model.tsogOpacity ? model.tsogOpacity[i] : float(model.color[i].a) / 65535.0f;
        if (!(alpha >= (selected ? 1.0f/255.0f : 0.08f) && isfinite(alpha))) continue;
        unsigned hash = unsigned(i) + seed;
        hash ^= hash >> 16; hash *= 0x7feb352du;
        hash ^= hash >> 15; hash *= 0x846ca68bu;
        hash ^= hash >> 16;
        const float priority = 1.0f + float(hash >> 9) / 8388608.0f;
        if (!selected && (best.w > 0 || -best.w >= priority)) continue;
        const vec3 p = vec3(model.transform * vec4(model.position[i], 1.0f));
        if (!isfinite(p.x) || !isfinite(p.y) || !isfinite(p.z)) continue;
        if (selected) {
            if (best.w <= 0) {
                lo = hi = make_float4(p.x,p.y,p.z,0.0f);
            } else {
                lo.x=fminf(lo.x,p.x); lo.y=fminf(lo.y,p.y); lo.z=fminf(lo.z,p.z);
                hi.x=fmaxf(hi.x,p.x); hi.y=fmaxf(hi.y,p.y); hi.z=fmaxf(hi.z,p.z);
            }
            if (best.w >= priority) continue;
        }
        best = make_float4(p.x,p.y,p.z, selected ? priority : -priority);
    }
    slots[lane] = best;
    if (best.w > 0) {
        slots[capacity + lane] = lo;
        slots[2 * capacity + lane] = hi;
    }
}
