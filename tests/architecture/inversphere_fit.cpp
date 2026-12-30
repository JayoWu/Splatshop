#include "editor/queries/InversphereFitMath.h"
#include <iostream>
#include <limits>

using namespace splat_editor::inversphere_fit;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template<typename Action>
void checkRejected(Action action, const char* message) {
    try { action(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error(message);
}

int main() {
    SphereInversionSettings s;
    s.style = INVERSPHERE_CRYSTAL;
    s.farDistance = 4;
    s.compression = 3.75f;
    s.amount = .3f;
    const Point eye{0,-8,2}, aim{0,0,0};
    std::vector<Point> points;
    for (int i=-20; i<=20; ++i)
        for (int j=-10; j<=10; ++j)
            points.push_back({i/10.0,j/10.0,0});
    points.push_back({1000,0,0});
    const auto a = fit(s,points,{},eye,aim);
    check(std::abs(a.centerX) < .15 && a.radius > 1 && a.radius < 3, "Robust crystal fit");
    check(a.style == s.style && a.compression == s.compression && a.amount == s.amount &&
          a.farDistance == 0 && s.farDistance == 4, "Preserve settings and input");
    auto displaced = fit(s,points,{},eye,{200,300,400});
    check(std::abs(displaced.centerX) < .2 && displaced.radius < 3, "Stale orbit target");
    std::vector<Point> outdoor;
    for (int i=0; i<1000; ++i) {
        const double r = i<300 ? 1 : 20;
        outdoor.push_back({r*std::cos(i*.7),r*std::sin(i*.7),0});
    }
    auto foreground = fit(s,outdoor,{},eye,aim);
    check(foreground.radius > 1 && foreground.radius < 2, "Majority distant background");
    Bounds b;
    b.include({-4,-2,-1}); b.include({4,2,1});
    const auto selected = fit(s,points,b,eye,aim);
    check(selected.centerX == 0 && selected.radius >= std::sqrt(21.), "Selected bounds");
    Bounds single;
    single.include({13,15,70});
    const auto one = fit(s,{{13,15,70}},single,eye,aim);
    check(one.centerZ == 70 && one.radius > 0 && one.radius < .01, "Selection of one");
    s.style = INVERSPHERE_NATURAL;
    auto n = fit(s,points,{},eye,aim);
    check(n.radius > 0 && n.centerY < 0 && n.farDistance == 0, "Free space center");
    s.style = INVERSPHERE_GLASS;
    const auto g = fit(s,points,{},eye,aim);
    check(g.centerY == n.centerY && g.radius == n.radius, "Shared inversion center");
    checkRejected([&]{ fit(s,{}, {},eye,aim); }, "Empty scene");
    checkRejected([&]{ fit(s,points,{},aim,aim); }, "Zero orbit");
    checkRejected([&]{ fit(s,{{std::numeric_limits<double>::quiet_NaN(),0,0}}, {},eye,aim); },
                  "Non-finite geometry");
    std::cout << "Inversphere framing passed\n";
}
