#include "render/SphereInversion.h"
#include "render/SphereSupport.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <vector>

using sphere_inversion::Profile;
using sphere_inversion::evaluate;
using sphere_inversion::inverseDirection;
static_assert(std::is_trivially_copyable<SphereInversionSettings>::value);
// The trailing selection mask occupies one aligned word in the CUDA argument block.
static_assert(sizeof(SphereInversionSettings) == 12 * sizeof(float) + 3 * sizeof(int));

namespace {
void check(bool result, const char* reason) {
    if (!result) throw std::runtime_error(reason);
}

void near(float value, float expected, float tolerance = 2e-6f) {
    check(std::abs(value - expected) <= tolerance, "unexpected sphere profile or differential");
}

struct Vec {
    float x, y, z;
    Vec operator*(float s) const { return {x*s, y*s, z*s}; }
    Vec operator+(Vec v) const { return {x+v.x, y+v.y, z+v.z}; }
    float length() const { return std::sqrt(x*x + y*y + z*z); }
};

void checkDifferential(SphereInversionSettings settings) {
    // The columns represent a non-axis-aligned layer transform with shear
    // and nonuniform scale. Finite differences should reproduce J * M.
    const Vec offset{2.0f, -3.0f, 1.0f};
    const Vec columns[] = {{1.5f, 0.3f, 0.0f}, {0.0f, -0.6f, 0.2f}, {1.0f, 0.0f, 2.0f}};
    const Vec axis = offset * (1.0f / offset.length());
    Profile p;
    check(evaluate(settings, offset.length(), p), "bad reference point");
    auto map = [&](Vec delta) {
        Profile sample;
        check(evaluate(settings, delta.length(), sample), "bad finite difference sample");
        return delta * sample.tangential;
    };
    for (Vec column : columns) {
        const Vec analytic = sphere_inversion::differential(p, axis, column);
        constexpr float step = 0.002f;
        const Vec plus = map(offset + column * step);
        const Vec minus = map(offset + column * -step);
        const Vec numeric = (plus + minus * -1.0f) * (0.5f / step);
        near((analytic + numeric * -1.0f).length(), 0.0f, 3e-4f);
        float weight;
        const Vec source = inverseDirection(p, axis, analytic, weight);
        near((source + column * (-1.0f / column.length())).length(), 0.0f);
        near(weight, 1.0f);
    }
}

void checkNatural() {
    SphereInversionSettings s;
    check(s.style == INVERSPHERE_NATURAL, "default style");
    s.radius = 4.0f;
    s.compression = 0.0f;
    Profile p;
    check(evaluate(s, 2.0f, p), "near field clipped");
    near(2.0f * p.tangential, 8.0f);
    near(p.radial, -4.0f);
    near(p.opacity, 1.0f);
    check(!evaluate(s, 0.0f, p) && !evaluate(s, 0.0003f, p), "unsafe pole");
    check(evaluate(s, 0.0005f, p) && std::isfinite(p.tangential), "pole guard too broad");
    check(evaluate(s, 4000.0f, p), "infinite far bound");
    checkDifferential(s);

    s.farDistance = 6.0f;
    s.compression = 10.0f;
    check(evaluate(s, 2.0f, p), "near field clipped with compression");
    near(2.0f * p.tangential, 4.0f * std::log(41.0f) / std::log(11.0f));
    check(!evaluate(s, 6.01f, p), "far cutoff ignored");
    checkDifferential(s);
    for (float t : {0.0f, 0.2f, 0.6f, 1.0f}) {
        s.amount = t;
        check(evaluate(s, 2.0f, p), "near field clipped during transition");
        near(p.opacity, 1.0f);
        near(2.0f * p.tangential, 2.0f * (1.0f-t) + t * 4.0f * std::log(41.0f) / std::log(11.0f));
    }
}

void checkCrystal() {
    SphereInversionSettings s;
    s.style = INVERSPHERE_CRYSTAL;
    s.radius = 4.0f;
    s.farDistance = 1.0f;  // Inversion-only parameters do not affect this crop.
    Profile p;
    for (float r : {0.0f, 0.0001f, 1.0f, 4.0f}) {
        check(evaluate(s, r, p), "crystal lost an interior point");
        near(p.tangential, 1.0f);
        near(p.radial, 1.0f);
        near(p.opacity, 1.0f);
    }
    checkDifferential(s);
    check(!evaluate(s, 4.01f, p), "crystal did not crop");
    using sphere_inversion::wallScale;
    near(wallScale(s, 0.0f, 0.1f), 1.0f);
    near(wallScale(s, 4.0f, 0.1f), 0.0f);
    for (float r : {3.5f, 3.7f, 3.72f, 3.75f, 3.95f}) {
        const float scale = wallScale(s, r, 0.1f);
        check(scale >= 0.0f && scale <= 1.0f && r + 2.828427f * 0.1f * scale <= 4.00001f,
              "crystal footprint crossed the wall");
    }
    s.amount = 0.5f;
    check(evaluate(s, 5.0f, p), "crystal transition clipped");
    near(p.opacity, 0.5f);
    near(wallScale(s, 4.0f, 0.1f), 0.5f);
    s.amount = 0.0f;
    check(evaluate(s, 5.0f, p), "disabled crop");
    near(p.opacity, 1.0f);
    near(wallScale(s, 4.0f, 0.1f), 1.0f);
}

void checkSupport() {
    using namespace sphere_inversion;
    static_assert(supportCells <= (1u << 20));
    SphereInversionSettings s;
    s.style = INVERSPHERE_CRYSTAL;
    Stencil sample;
    std::vector<unsigned> grid(supportCells);
    auto scatter = [&](const Stencil& st) {
        for (unsigned i = 0; i < 8; ++i) {
            check(st.index(i) < grid.size(), "support cell out of bounds");
            grid[st.index(i)] += st.deposit(st.weight(i));
        }
    };
    for (float x : {-1.0f, 1.0f}) {
        check(stencil(s, Vec{x,0,0}, 1.0f, 0.8f, sample), "boundary cell");
        scatter(sample);
        near(sample.neighbors(grid.data()), 0.0f);
    }
    const Vec offGrid{0.150f, -0.203f, 0.6f};
    check(stencil(s, offGrid, offGrid.length(), 1.0f, sample), "off-grid point");
    scatter(sample);
    near(sample.neighbors(grid.data()), 0.0f);
    scatter(sample);
    near(sample.neighbors(grid.data()), 1.0f, 0.05f);
    Stencil nearby;
    const Vec next = offGrid + Vec{0.005f, 0, 0};
    check(stencil(s, next, next.length(), 1.0f, nearby), "nearby sample");
    scatter(nearby);
    check(sample.neighbors(grid.data()) > 1.5f, "neighbor across cells missing");
    check(!stencil(s, Vec{2,0,0}, 2.0f, 1.0f, sample), "outside crystal grid");
    check(!stencil(s, Vec{0,0,0}, std::numeric_limits<float>::quiet_NaN(), 1.0f, sample),
          "invalid distance in grid");
    for (int style : {INVERSPHERE_GLASS, INVERSPHERE_NATURAL}) {
        s.style = style;
        check(stencil(s, Vec{6000,0,0}, 6000.0f, 0.4f, sample), "unbounded grid");
        check(sample.index(7) < grid.size(), "out-of-bounds far point");
        near(wallScale(s, 1.0f, 0.2f), 1.0f);
    }
}

void checkFilters() {
    using sphere_inversion::filterOpacity;
    using sphere_inversion::majorScale;
    SphereInversionSettings s;
    near(majorScale(s, .03f, 100), 1.0f);
    near(majorScale(s, .18f, 4), 1.0f);
    check(majorScale(s, .25f, 35) < .5f, "elongated major radius");
    for (int style : {INVERSPHERE_GLASS, INVERSPHERE_NATURAL, INVERSPHERE_CRYSTAL}) {
        s.style = style;
        const float mist = filterOpacity(s, 0, 0.04f, 0.5f, 0.01f, 0.01f, 2.0f);
        check(mist < 0.2f && mist > 0.0f, "isolated low-opacity point");
        near(filterOpacity(s, 10, 0.04f, 0.5f, 0.01f, 0.01f, 2.0f), 1.0f);
        near(filterOpacity(s, 10, 0.8f, 0.5f, 0.05f, 0.03f, 50.0f), 1.0f);
        check(filterOpacity(s, 10, 0.8f, 0.5f, 0.2f, 0.8f, 50.0f) < 0.1f, "huge splat");
    }
    s.stretchLimit = 0.0f;
    near(majorScale(s, .25f, 35), 1.0f);
    near(filterOpacity(s, 10, 0.8f, 0.5f, 0.2f, 0.8f, 50.0f), 1.0f);
    s.floaterFilter = 0.0f;
    near(filterOpacity(s, 0, 0.04f, 0.5f, 0.2f, 0.8f, 50.0f), 1.0f);
    s.floaterFilter = s.stretchLimit = 1.0f;
    near(majorScale(s, .30f, 100), .1f);
    near(majorScale(s, .30f, 12), .5f);
    float previous = 1.0f;
    for (float t : {0.0f, 0.1f, 0.4f, 0.8f, 1.0f}) {
        s.amount = t;
        float value = filterOpacity(s, 0, 0.04f, 0.5f, 0.2f, 0.8f, 50.0f);
        if (t == 0.0f) near(value, 1.0f);
        check(value >= 0.0f && value <= previous, "non-monotone filter transition");
        previous = value;
    }
    near(previous, 0.0f);
}

void checkDirections() {
    const Vec x{1.0f, 0.0f, 0.0f};
    const Vec ray{1.0f, 2.0f, 0.0f};
    float weight;
    // Different radial and tangential scaling requires more than a reflection.
    const Vec source = inverseDirection({2.0f, -0.5f}, x, ray, weight);
    near(weight, 1.0f);
    near(source.x, -2.0f / std::sqrt(5.0f));
    near(source.y, 1.0f / std::sqrt(5.0f));
    near(source.length(), 1.0f);
    for (Profile singular : {Profile{0.0f, 1.0f}, Profile{1.0f, 0.0f},
                             Profile{1.0f, std::numeric_limits<float>::quiet_NaN()}}) {
        near(inverseDirection(singular, x, ray, weight).length(), 0.0f);
        near(weight, 0.0f);
    }
    const Vec badRay{std::numeric_limits<float>::infinity(), 0.0f, 0.0f};
    near(inverseDirection({}, x, badRay, weight).length(), 0.0f);
    near(weight, 0.0f);

    SphereInversionSettings s;
    s.compression = 0.0f;
    // At r=R the exact radial eigenvalue flips sign at half strength.
    for (float t : {0.4999f, 0.5f, 0.5001f}) {
        s.amount = t;
        Profile p;
        check(evaluate(s, s.radius, p), "fold clipped");
        const Vec direction = inverseDirection(p, x, x, weight);
        check(weight >= 0.0f && weight < 0.0001f, "directional SH at the fold");
        check(std::abs(weight * direction.x) < 0.0001f, "nonfinite or discontinuous fold");
    }
}
} // namespace

int main() {
    checkNatural();
    checkCrystal();
    checkSupport();
    checkFilters();
    checkDirections();
    SphereInversionSettings s;
    s.style = INVERSPHERE_GLASS;
    s.radius = 2.0f;
    s.compression = 0.0f;
    Profile p;
    check(evaluate(s, 4.0f, p), "linear inversion");
    near(4.0f * p.tangential, 1.0f);
    near(p.radial, -0.25f);
    checkDifferential(s);

    s.farDistance = 6.0f;
    check(evaluate(s, s.radius, p), "near boundary excluded");
    near(p.tangential, 1.0f);
    near(p.radial, -1.5f);
    check(evaluate(s, s.farDistance, p), "far boundary excluded");
    near(p.tangential, 0.0f);
    near(p.radial, -1.0f / 6.0f);
    check(!evaluate(s, 1.99f, p) && !evaluate(s, 6.01f, p), "clipping");

    s.compression = 10.0f;
    check(evaluate(s, 4.0f, p), "log compression");
    near(4.0f * p.tangential, 2.0f * std::log(3.5f) / std::log(11.0f));
    checkDifferential(s);
    s.amount = 0.5f;
    checkDifferential(s);
    for (float r : {0.0f, 1.0f, 8.0f}) {
        check(evaluate(s, r, p), "fade");
        near(p.opacity, 0.5f);
        near(p.tangential, 1.0f);
        near(p.radial, 1.0f);
    }
    s.amount = 0.0f;
    for (float r : {0.0f, 1.0f, 3.0f, 8.0f}) {
        check(evaluate(s, r, p), "identity clipped");
        near(p.opacity, 1.0f);
        near(p.tangential, 1.0f);
        near(p.radial, 1.0f);
    }

    s.amount = 1.0f;
    s.farDistance = 0.0f;
    checkDifferential(s);
    check(!evaluate(s, 0.0f, p), "pole accepted");
    check(!evaluate(s, std::numeric_limits<float>::infinity(), p), "infinite radius accepted");
    check(!evaluate(s, std::numeric_limits<float>::quiet_NaN(), p), "NaN radius accepted");
    s.amount = std::numeric_limits<float>::quiet_NaN();
    check(!evaluate(s, 3.0f, p), "NaN amount accepted");
    s.amount = 1.0f;
    s.farDistance = std::numeric_limits<float>::infinity();
    check(!evaluate(s, 3.0f, p), "nonfinite far boundary accepted");
    s.farDistance = s.radius;
    check(!evaluate(s, 3.0f, p), "empty radial interval accepted");
    s.farDistance = 0.0f;
    s.compression = -1.0f;
    check(!evaluate(s, 3.0f, p), "negative compression accepted");
    s.compression = 0.0f;
    s.radius = 0.0f;
    check(!evaluate(s, 3.0f, p), "zero radius accepted");
    std::cout << "Sphere mapping, support, footprint and filter tests passed\n";
}
