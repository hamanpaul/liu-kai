#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

namespace liukai::formula {

struct Point { double x, y; };

// Inspect the original last stroke in upward-positive glyph coordinates.
// A relationship to another stroke takes precedence over its isolated shape.
inline char terminal(const std::vector<Point>& path, char fallback, char observed = '?') {
    auto linked = [](char key) { return key == 'o' || key == 'j' || key == 'x'; };
    if (linked(observed)) return observed;
    if (path.size() < 2 || linked(fallback)) return fallback;
    const auto start = path.front(), end = path.back();
    double left = start.x, right = start.x, top = start.y, bottom = start.y;
    for (auto p : path) {
        left = std::min(left, p.x);
        right = std::max(right, p.x);
        top = std::max(top, p.y);
        bottom = std::min(bottom, p.y);
    }
    const double span = std::max(right-left, top-bottom);
    if (span == 0) return fallback;
    // Keep corners more than 6% of the span away from a straight segment.
    // Only a stem, up to two folds, and a hook are in scope.
    std::vector<Point> corners{start};
    auto split = [&](auto&& recurse, std::size_t first, std::size_t last, int depth) -> bool {
        if (depth > 3 || corners.size() >= 5) return false;
        auto a = path[first], b = path[last];
        double x = b.x-a.x, y = b.y-a.y, d2 = x*x+y*y;
        double limit = .06*span;
        std::size_t pivot = first;
        for (auto i = first+1; i < last; ++i) {
            double u = path[i].x-a.x, v = path[i].y-a.y;
            double t = d2 ? std::clamp((x*u+y*v)/d2, 0., 1.) : 0.;
            double distance = std::hypot(u-t*x, v-t*y);
            if (distance > limit) { pivot = i; limit = distance; }
        }
        if (pivot == first) { corners.push_back(b); return true; }
        return recurse(recurse, first, pivot, depth+1) && recurse(recurse, pivot, last, depth+1);
    };
    if (!split(split, 0, path.size()-1, 0)) return fallback;
    const auto pre = corners[corners.size()-2];
    const bool hook = corners.size() > 2 && end.y > pre.y && std::hypot(end.x-pre.x, end.y-pre.y) <= span/3;
    if (hook) corners.pop_back();
    auto down = [](Point a, Point b) { return a.y-b.y > 2*std::abs(b.x-a.x); };
    auto bar = [](Point a, Point b) { return b.x-a.x > 3*std::abs(b.y-a.y); };
    const auto a = corners[0], b = corners[1];
    if (corners.size() == 2) {
        if (down(a,b) && (!hook || end.x <= b.x)) return 'i';
        if (!hook && b.x > a.x && b.y >= a.y && b.y-a.y <= 1.5*(b.x-a.x)) return 'e';
    } else if (corners.size() == 3) {
        auto c = corners[2];
        if (down(a,b) && bar(b,c) && c.x-b.x >= span/4) return 'l';
        if (bar(a,b) && b.y-c.y >= span/3 && c.x <= b.x + span/8) return 'y';
    } else if (corners.size() == 4 && down(a,b) && bar(b,corners[2]) && down(corners[2],corners[3])) {
        return 'k';
    }
    return fallback;
}

} // namespace liukai::formula
