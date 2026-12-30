#pragma once

#include "SphereInversion.h"

#ifdef __CUDACC__
#define SPHERE_SUPPORT_HD __host__ __device__
#else
#define SPHERE_SUPPORT_HD
#endif

namespace sphere_inversion {

SPHERE_SUPPORT_HD inline float ramp(float lo, float hi, float x) {
    const float t = fminf(1.0f, fmaxf(0.0f, (x - lo) / (hi - lo)));
    return t * t * (3.0f - 2.0f * t);
}

// Scatter and gather with the same trilinear stencil in source space.
// A regular grid keeps the result deterministic, without hash collisions.
inline constexpr unsigned supportSide = 100;
inline constexpr unsigned supportCells = supportSide * supportSide * supportSide;
inline constexpr float massUnit = 64.0f;

struct Stencil {
    unsigned base;
    float x, y, z, mass;

    SPHERE_SUPPORT_HD unsigned index(unsigned i) const {
        return base + (i & 1u) + ((i >> 1) & 1u) * supportSide
                    + (i >> 2) * supportSide * supportSide;
    }
    SPHERE_SUPPORT_HD float weight(unsigned i) const {
        return (i & 1u ? x : 1.0f-x) * (i & 2u ? y : 1.0f-y) * (i & 4u ? z : 1.0f-z);
    }
    SPHERE_SUPPORT_HD unsigned deposit(float w) const {
        return static_cast<unsigned>(mass * w + 0.5f);
    }
    SPHERE_SUPPORT_HD float neighbors(const unsigned* grid) const {
        float sum = 0.0f;
        float selfKernel = 0.0f;
        for (unsigned i = 0; i < 8; ++i) {
            const float w = weight(i);
            const unsigned count = grid[index(i)];
            const unsigned own = deposit(w);
            if (count > own) sum += w * float(count - own);
            selfKernel += w * w;
        }
        // A co-located opaque neighbor contributes one at any subcell position.
        return sum / (selfKernel * massUnit);
    }
};

template<class Vec3>
SPHERE_SUPPORT_HD inline bool stencil(const SphereInversionSettings& s, const Vec3& delta,
                                      float distance, float opacity, Stencil& out) {
    // Crystal is a bounded linear crop. Compact the unbounded exterior in
    // the other modes, so distant background samples get coarser support.
    const float span = s.style == INVERSPHERE_CRYSTAL ? s.radius : s.radius + distance;
    if (!(span > 0.0f && span <= largest && opacity >= 0.0f && opacity <= largest &&
          distance >= 0.0f && distance <= span)) return false;
    const float half = 0.5f * float(supportSide - 2);
    const float x = (1.0f + delta.x / span) * half;
    const float y = (1.0f + delta.y / span) * half;
    const float z = (1.0f + delta.z / span) * half;
    if (!(x >= 0.0f && x < supportSide-1 && y >= 0.0f && y < supportSide-1 &&
          z >= 0.0f && z < supportSide-1)) return false;
    const unsigned a = unsigned(x), b = unsigned(y), c = unsigned(z);
    out = {a + supportSide * (b + supportSide * c), x-float(a), y-float(b), z-float(c),
           massUnit * ramp(0.025f, 0.35f, opacity)};
    return true;
}

// Limit the 2*sqrt(2)-sigma footprint to the wall, rounding the transition
// to the unscaled interior with a smooth minimum. Returns a scale, not variance.
SPHERE_SUPPORT_HD inline float wallScale(const SphereInversionSettings& s, float distance, float sigma) {
    if (s.style != INVERSPHERE_CRYSTAL || !(sigma > 0.0f)) return 1.0f;
    const float x = fmaxf(0.0f, s.radius - distance) / (2.828427125f * sigma);
    const float bend = fmaxf(0.0f, 0.15f - fabsf(x - 1.0f));
    const float limit = fminf(x, 1.0f) - bend * bend / 0.6f;
    return 1.0f - s.amount * (1.0f - limit);
}

// Limit only the excess major radius. Normal-sized wires, road details and
// both axes of a circular footprint are left intact. In normalized viewport
// units even a subpixel-thin strip gets at least 3% of the short edge.
SPHERE_SUPPORT_HD inline float majorScale(const SphereInversionSettings& s, float footprint, float aspect) {
    if (!(footprint > 0.03f && aspect > 6.0f)) return 1.0f;
    const float keep = fmaxf(0.03f / footprint, 6.0f / aspect);
    const float strength = s.amount * s.stretchLimit;
    return 1.0f - strength * (2.0f - strength) * (1.0f - keep);
}

// The projected major radius is measured in fractions of the short viewport edge.
SPHERE_SUPPORT_HD inline float filterOpacity(const SphereInversionSettings& s, float neighbors,
                                             float opacity, float distance, float sigma,
                                             float footprint, float aspect) {
    const float weak = 1.0f - ramp(0.06f, 0.55f, opacity);
    const float sparse = 1.0f - ramp(0.1f, 4.0f, neighbors);
    const float pole = s.style == INVERSPHERE_NATURAL
        ? 1.0f - ramp(0.06f, 0.4f, distance / s.radius) : 0.0f;
    const float broad = ramp(0.012f, 0.08f, sigma / s.radius);
    const float suspect = fmaxf(weak, fmaxf(pole, broad * ramp(0.01f, 0.10f, footprint)));
    const float isolated = sparse * (0.15f + 0.85f * suspect);
    const float streak = ramp(6.0f, 24.0f, aspect) * ramp(0.032f, 0.13f, footprint);
    const float huge = ramp(0.18f, 0.70f, footprint);
    const float stretch = fmaxf(huge, streak * (0.45f + 0.55f * fmaxf(weak, pole)));
    // Disabled or zero-amount filters reproduce the original opacity.
    const float f = 1.0f - s.amount * s.floaterFilter * isolated;
    const float g = 1.0f - s.amount * s.stretchLimit * stretch;
    return (f * f * f) * (g * g * g);
}

} // namespace sphere_inversion

#undef SPHERE_SUPPORT_HD
