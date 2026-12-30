#include "render/SphereInversion.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>

using sphere_inversion::Profile;
using sphere_inversion::evaluate;
using sphere_inversion::inverseDirection;
static_assert(std::is_trivially_copyable<SphereInversionSettings>::value);
static_assert(sizeof(SphereInversionSettings) == 8 * sizeof(float) + sizeof(int));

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
    std::cout << "Sphere inversion profile and differential passed\n";
}
