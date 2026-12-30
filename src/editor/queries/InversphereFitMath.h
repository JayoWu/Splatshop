#pragma once
#include "render/SphereInversion.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

namespace splat_editor::inversphere_fit {

struct Point {
    double x, y, z;
    Point operator+(Point p) const { return {x+p.x,y+p.y,z+p.z}; }
    Point operator-(Point p) const { return {x-p.x,y-p.y,z-p.z}; }
    Point operator*(double s) const { return {x*s,y*s,z*s}; }
    double length() const { return std::sqrt(x*x+y*y+z*z); }
    bool finite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
};

struct Bounds {
    Point lo{},hi{};
    bool initialized = false;
    bool valid() const { return initialized; }
    void include(Point p) {
        if (!initialized) { lo=hi=p; initialized=true; return; }
        lo={std::min(lo.x,p.x),std::min(lo.y,p.y),std::min(lo.z,p.z)};
        hi={std::max(hi.x,p.x),std::max(hi.y,p.y),std::max(hi.z,p.z)};
    }
};

inline double quantile(std::vector<double>& values, double fraction) {
    if (values.empty()) throw std::runtime_error("No finite samples available for fitting.");
    const auto pos = values.begin() + size_t(fraction * double(values.size()-1));
    std::nth_element(values.begin(),pos,values.end());
    return *pos;
}

inline SphereInversionSettings fit(SphereInversionSettings s, const std::vector<Point>& points,
                                    const Bounds& selected, Point eye, Point target) {
    if (points.empty()) throw std::runtime_error("No sufficiently opaque, live Gaussians to frame.");
    if (!eye.finite() || !target.finite() ||
        (selected.valid() && (!selected.lo.finite() || !selected.hi.finite())) ||
        std::any_of(points.begin(),points.end(),[](Point p) { return !p.finite(); }))
        throw std::runtime_error("Non-finite input to sphere fitting.");
    std::vector<double> values;
    values.reserve(points.size());
    auto median = [&](double Point::*axis, Point anchor, double range) {
        values.clear();
        for (Point p : points) if ((p-anchor).length() <= range) values.push_back(p.*axis);
        return quantile(values,.5);
    };
    auto medianPoint = [&](Point anchor, double range) {
        return Point{median(&Point::x,anchor,range),median(&Point::y,anchor,range),median(&Point::z,anchor,range)};
    };
    auto distance = [&](Point c, double q) {
        values.clear();
        for (Point p : points) values.push_back((p-c).length());
        return quantile(values,q);
    };
    Point center;
    double radius;
    if (selected.valid()) {
        center = (selected.lo+selected.hi)*.5;
        radius = (selected.hi-selected.lo).length()*.53;
    } else {
        // A full outdoor capture can have more distant Gaussians than foreground
        // ones. Use the current orbit target if it lies in a dense neighborhood,
        // otherwise refine the coordinate median on its nearest quartile.
        center = medianPoint({},std::numeric_limits<double>::max());
        const Point local = medianPoint(center,distance(center,.25));
        if (distance(target,.18) <= 1.16*distance(local,.18)) center=target;
        else center=local;
        // Find a radial gap after a substantial cluster (ignore isolated points).
        // Without a gap, include the main cloud but limit the influence of tails.
        values.clear();
        for (Point p : points) values.push_back((p-center).length());
        std::sort(values.begin(),values.end());
        auto q = [&](unsigned percent) { return values[(values.size()-1)*percent/100]; };
        radius = std::min(q(94)*1.05,q(25)*3.0);
        double gap = 1.45;
        for (unsigned p=18; p<=79 && points.size()>=64; ++p) {
            if (!(q(p)>0) || q(p+6) <= gap*q(p)) continue;
            gap=q(p+6)/q(p);
            radius=q(p)*1.16;
        }
        if (points.size()<16 || radius==0) radius=values.back()*1.05;
    }
    if (s.style != INVERSPHERE_CRYSTAL) {
        const double orbit = (eye-target).length();
        if (!(orbit > 0)) throw std::runtime_error("A nonzero camera orbit is required for fitting.");
        const Point ray = (eye-target)*(1/orbit);
        Point side{ray.y,-ray.x,0};
        side = side.length() > 1e-6 ? side*(1/side.length()) : Point{1,0,0};
        target=center;
        const double step = std::max(.001,std::min(orbit, radius));
        double best = -1;
        // A small lateral move can clear an obstruction on the view axis.
        // Penalize departures from the view and ignore isolated floaters.
        for (double factor : {.65, 1., 1.35, 1.75}) {
            for (double offset : {0.,-.2,.2}) {
                const Point trial = target + (ray*factor + side*offset)*step;
                const double clear = distance(trial,.02);
                const double score = std::min(clear/step,.65)-.1*std::abs(factor-1.)-.12*std::abs(offset);
                if (score > best) {
                    best=score;
                    center=trial;
                    radius=std::min(.57*factor*step,.86*clear);
                }
            }
        }
    }
    const double extent = std::max({std::abs(center.x),std::abs(center.y),std::abs(center.z),radius});
    if (!(extent <= 1e9) || !std::isfinite(center.length()+radius))
        throw std::runtime_error("Auto fit exceeded the supported scene range.");
    s.centerX=float(center.x); s.centerY=float(center.y); s.centerZ=float(center.z);
    s.radius=float(std::max(.001,radius));
    s.farDistance=0;
    return s;
}
} // namespace splat_editor::inversphere_fit
