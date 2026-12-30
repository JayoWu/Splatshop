#pragma once

inline constexpr int INVERSPHERE_NATURAL = 0;
inline constexpr int INVERSPHERE_GLASS = 1;
inline constexpr int INVERSPHERE_CRYSTAL = 2;

// Shared by the editor and the NVRTC renderer. All lengths are world-space.
struct SphereInversionSettings {
    float centerX = 0.0f;
    float centerY = 0.0f;
    float centerZ = 0.0f;
    float radius = 1.0f;
    float farDistance = 0.0f;  // Zero places the far boundary at infinity.
    float compression = 10.0f;
    float amount = 1.0f;
    float glass = 0.65f;
    int style = INVERSPHERE_NATURAL;
    float floaterFilter = 0.5f;
    float stretchLimit = 0.6f;
    float ior = 1.38f;
    float dispersion = 0.22f;
    int environment = 0; // 0 studio, 1 dark
    bool selectionOnly = false; // Crystal preview mask. Never edit flags.
};

#ifndef __CUDACC_RTC__
#include <math.h>
#endif
#ifdef __CUDACC__
#define SPLATSHOP_SPHERE_HD __host__ __device__
#else
#define SPLATSHOP_SPHERE_HD
#endif

namespace sphere_inversion {

inline constexpr float largest = 3.402823466e38f;

// For radial mapping y = C + g(r) n the same tangential eigenvalue g(r)/r
// scales the center displacement. The other eigenvalue is g'(r).
struct Profile {
    float tangential = 1.0f;
    float radial = 1.0f;
    float opacity = 1.0f;
};

SPLATSHOP_SPHERE_HD inline bool evaluate(
    const SphereInversionSettings& settings, float r, Profile& out)
{
    out = Profile{};
    const float t = settings.amount;
    if (!(r >= 0.0f && r <= largest && t >= 0.0f && t <= 1.0f)) return false;
    if (t == 0.0f) return true;

    const float R = settings.radius;
    const float D = settings.farDistance;
    const float mu = settings.compression;
    if (!(R > 0.0f && R <= largest)) return false;
    if (settings.style == INVERSPHERE_CRYSTAL) {
        // Clip original world-space centers only, including the pole. The
        // source geometry, differential and view direction stay untouched.
        if (r <= R) return true;
        out.opacity = (1.0f - t) * (1.0f - t) * (1.0f + 2.0f * t);
        return t < 1.0f;
    }
    if (!(mu >= 0.0f && mu <= largest &&
          (D == 0.0f || (D > R && D <= largest)))) return false;
    if (settings.style != INVERSPHERE_NATURAL && settings.style != INVERSPHERE_GLASS)
        return false;
    // Natural inversion maps the near field outside the reference sphere.
    // Only the pole needs a guard. Glass retains its bounded interior.
    const float inner = settings.style == INVERSPHERE_GLASS ? R : R * 1e-4f;
    if (r == 0.0f || r < inner || (D > 0.0f && r > D)) {
        // Never invert points at or near the pole. Fade the excluded region
        // in place until the transform is complete.
        out.opacity = (1.0f - t) * (1.0f - t) * (1.0f + 2.0f * t);
        return t < 1.0f;
    }

    const float q = R / r;
    const float span = D == 0.0f ? 1.0f : (D - R) / D;
    // Equivalent to (R/r - R/D)/(1 - R/D), stable close to D.
    const float v = D == 0.0f ? q : q * ((D - r) / (D - R));
    const float logScale = mu > 0.0f ? log1pf(mu) : 1.0f;
    const float h = mu > 0.0f ? log1pf(mu * v) / logScale : v;
    const float dh = mu > 0.0f ? (mu / logScale) / (1.0f + mu * v) : 1.0f;
    out.tangential = (1.0f - t) + t * q * h;
    out.radial = (1.0f - t) - t * q * q * dh / span;
    return out.tangential >= 0.0f && out.tangential <= largest &&
           out.radial >= -largest && out.radial <= largest;
}

// J = s I + (g' - s) nn^T. Apply column-wise to avoid forming another matrix.
template<class Vec3>
SPLATSHOP_SPHERE_HD inline Vec3 differential(const Profile& p, const Vec3& n, const Vec3& v)
{
    const float dotProduct = n.x * v.x + n.y * v.y + n.z * v.z;
    return v * p.tangential + n * ((p.radial - p.tangential) * dotProduct);
}

// Pull a ray back through J. Multiplying J^-1 by s * |g'| before normalizing
// avoids division by either eigenvalue and preserves the reflection sign.
// Through a fold the true inverse jumps between opposite directions. Fade
// only directional SH to zero as the condition number grows beyond 16.
template<class Vec3>
SPLATSHOP_SPHERE_HD inline Vec3 inverseDirection(
    const Profile& p, const Vec3& n, const Vec3& ray, float& shWeight)
{
    shWeight = 0.0f;
    const Vec3 zero{0.0f, 0.0f, 0.0f};
    const float a = fabsf(p.radial);
    const float s = p.tangential;
    if (!(a > 0.0f && a <= largest && s > 0.0f && s <= largest)) return zero;
    const float scale = fmaxf(a, s);
    const float tangent = a / scale;
    const float radial = (p.radial < 0.0f ? -s : s) / scale;
    const float projection = n.x * ray.x + n.y * ray.y + n.z * ray.z;
    const Vec3 source = ray * tangent + n * ((radial - tangent) * projection);
    const float norm2 = source.x * source.x + source.y * source.y + source.z * source.z;
    if (!(norm2 > 0.0f && norm2 <= largest)) return zero;
    const float fade = fminf(1.0f, 16.0f * (fminf(a, s) / scale));
    shWeight = fade * fade * (3.0f - 2.0f * fade);
    return source * (1.0f / sqrtf(norm2));
}

} // namespace sphere_inversion

#undef SPLATSHOP_SPHERE_HD
