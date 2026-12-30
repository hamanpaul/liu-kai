#pragma once

#include "../terminal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace liukai::engine::geo {

using Point = formula::Point;
using Path = std::vector<Point>;
using Paths = std::vector<Path>;

// Keep original vertices for terminal hooks and whole-stroke checks. Samples
// describe the same ordered strokes, each with five equally spaced points.
struct Glyph { Paths original, sampled; };
using Strokes = std::map<char32_t, Glyph>;

inline Point delta(Point a, Point b) { return {b.x - a.x, b.y - a.y}; }
inline double length(Point v) { return std::hypot(v.x, v.y); }
inline double cross(Point u, Point v) { return u.x * v.y - u.y * v.x; }
inline double dot(Point u, Point v) { return u.x * v.x + u.y * v.y; }
inline Point along(Point p, Point v, double t) { return {p.x + v.x * t, p.y + v.y * t}; }

inline double arc_length(const Path& path) {
    double total = 0;
    for (std::size_t i = 1; i < path.size(); ++i)
        total += length(delta(path[i - 1], path[i]));
    return total;
}

inline Path resample(const Path& path) {
    if (path.empty()) return {};
    const double total = arc_length(path);
    if (total == 0) return Path(5, path.front());
    Path out{path.front()};
    for (int k = 1; k < 4; ++k) {
        double distance = total * k / 4;
        for (std::size_t i = 1; i < path.size(); ++i) {
            Point v = delta(path[i - 1], path[i]);
            double size = length(v);
            if (size == 0) continue;
            if (distance <= size) {
                out.push_back(along(path[i - 1], v, distance / size));
                break;
            }
            distance -= size;
        }
    }
    out.push_back(path.back());
    return out;
}

inline char direction(Point a, Point b) {
    auto [x, y] = delta(a, b);
    if (std::abs(x) > 2 * std::abs(y)) return 'h';
    if (std::abs(y) > 2 * std::abs(x)) return 'v';
    return x < 0 ? 'p' : 'n';
}

inline char direction(const Path& path) {
    return path.empty() ? '?' : direction(path.front(), path.back());
}

inline std::string signature(const Paths& paths) {
    std::string out;
    for (const auto& path : paths) out += direction(path);
    return out;
}

inline bool orthogonal(char a, char b) {
    return (a == 'h' && b == 'v') || (a == 'v' && b == 'h');
}

// The two fractions locate the same point on their respective segments.
inline std::optional<std::pair<double, double>> intersection(Point a, Point u, Point b, Point v) {
    double determinant = cross(u, v);
    if (!determinant || std::abs(determinant) < .42 * length(u) * length(v)) return {};
    Point offset = delta(a, b);
    double t = cross(offset, v) / determinant, s = cross(offset, u) / determinant;
    if (t < 0 || t > 1 || s < 0 || s > 1) return {};
    return std::pair{t, s};
}

inline bool near_end(Point hit, const Path& a, const Path& b, double margin) {
    for (Point end : {a.front(), a.back(), b.front(), b.back()})
        if (length(delta(hit, end)) < margin) return true;
    return false;
}

inline char crossing(const Path& a, const Path& b, double margin = 38) {
    for (std::size_t i = 1; i < a.size(); ++i) {
        Point p = a[i - 1], u = delta(p, a[i]);
        for (std::size_t j = 1; j < b.size(); ++j) {
            Point q = b[j - 1], v = delta(q, b[j]);
            auto hit = intersection(p, u, q, v);
            if (!hit || near_end(along(p, u, hit->first), a, b, margin)) continue;
            return orthogonal(direction(p, a[i]), direction(q, b[j])) ? 'j' : 'x';
        }
    }
    return '?';
}

// Coordinates increase upwards. A frame opens with a descending side and
// a bend that reaches the top right, and closes with the last horizontal.
inline bool frame(const Path& left, const Path& bend, const Path& base) {
    if (direction(base) != 'h' || direction(left) != 'v' || bend.empty()) return false;
    Point a = base.front(), b = base.back();
    double width = b.x - a.x, height = left.front().y - a.y;
    if (width <= 0 || height <= 0) return false;
    double slack = std::max(28., .24 * std::min(width, height));
    if (std::abs(left.front().x - a.x) > slack || length(delta(left.back(), a)) > slack ||
        length(delta(left.front(), bend.front())) > slack ||
        length(delta(bend.back(), b)) > slack) return false;
    return std::any_of(bend.begin(), bend.end(), [&](Point p) {
        return p.x > a.x + .6 * width && p.y > b.y + .6 * height;
    });
}

inline bool full_frame(const Paths& paths) {
    return paths.size() > 3 && frame(paths[0], paths[1], paths.back());
}

inline char tail(const Paths& paths) {
    if (paths.empty() || paths.back().empty()) return '?';
    const Path& last = paths.back();
    if (direction(last) == 'h') {
        for (std::size_t i = 0; i + 2 < paths.size(); ++i)
            for (std::size_t j = i + 1; j + 1 < paths.size(); ++j)
                if (frame(paths[i], paths[j], last)) return 'o';
    }
    for (auto other = paths.rbegin() + 1; other != paths.rend(); ++other) {
        char hit = crossing(last, *other);
        if (hit != '?') return hit;
    }
    double drop = last.front().y - last.back().y;
    for (std::size_t i = 1; i + 2 < last.size(); ++i) {
        Point a = last[i], b = last[i + 1];
        if (drop > 0 && last.front().y - a.y > .2 * drop && b.y - last.back().y > .2 * drop &&
            b.x - a.x > .2 * drop && direction(a, b) == 'h') return 'k';
    }
    double size = length(delta(last.front(), last.back()));
    if (arc_length(last) > 1.38 * size) {
        char first = direction(last.front(), last[1]);
        char end = direction(last[last.size() - 2], last.back());
        if (first == 'v' && end == 'h') return 'l';
        if (end == 'v' || end == 'p') {
            if (first == 'h') return 'y';
            if (first == 'v') return 'i';
        }
        return '?';
    }
    switch (direction(last)) {
        case 'h': return 'e';
        case 'v': return 'i';
        case 'p': return 'p';
        default: return size < 240 ? 'a' : 'n';
    }
}

// Only call this on an existing run of dots, before reordering components.
inline std::u32string dots(const Paths& paths) {
    const auto n = paths.size();
    if (n < 2 || n > 4 || paths.front().empty()) return {};
    double low = n == 4 ? paths.front().front().y : paths.front().front().x;
    double high = low;
    for (std::size_t i = 0; i < n; ++i) {
        const Path& p = paths[i];
        if (p.empty()) return {};
        auto [x, y] = delta(p.front(), p.back());
        if (std::max(std::abs(x), std::abs(y)) > 240) return {};
        double coord = n == 4 ? p.front().y : p.front().x;
        low = std::min(low, coord);
        high = std::max(high, coord);
        if (i) {
            Point d = delta(paths[i - 1].front(), p.front());
            if ((n == 4 ? d.x : -d.y) <= 50) return {};
        }
    }
    if (n == 4) return high - low < 100 ? U"灬" : U"";
    auto [dx, dy] = delta(paths.back().front(), paths.back().back());
    if (high - low >= 160 || dx <= 0 || dy <= 0) return {};
    return n == 2 ? U"冫" : U"氵";
}

inline double edge_y(Point a, Point b, double x) {
    return a.y + (b.y - a.y) * (x - a.x) / (b.x - a.x);
}

inline std::u32string grid(const Paths& paths, bool projected = false) {
    if (paths.size() != 5) return {};
    for (const auto& p : paths) if (p.size() < 2) return {};
    const auto& left = paths[0];
    const auto& bend = paths[1];
    const Path* stem = nullptr;
    const Path* base = nullptr;
    const Path* middle = nullptr;
    for (std::size_t i = 2; i < paths.size(); ++i) {
        auto d = direction(paths[i]);
        if (d == 'v' && !stem) stem = &paths[i];
        else if (d == 'h' && !base) base = &paths[i];
        else if (d == 'h' && !middle) middle = &paths[i];
        else return {};
    }
    if (base->front().y > middle->front().y) std::swap(base, middle);
    auto a = base->front(), b = base->back(), start = stem->front(), end = stem->back();
    double top = left.front().y, bottom = a.y;
    if (projected) {
        // A tilted frame needs local heights measured at the two stem ends.
        auto corner = *std::max_element(bend.begin(), bend.end(), [](Point u, Point v) {
            return std::tie(u.x, u.y) < std::tie(v.x, v.y);
        });
        double height = top - bottom;
        double scale = std::min(corner.x - bend.front().x, height);
        double slack = scale / 4;
        if (scale <= 0 || direction(left) != 'v' || top <= left.back().y ||
            corner.y - bend.back().y < height / 2 ||
            length(delta(left.front(), bend.front())) > slack ||
            middle->front().x < std::min(left.front().x, a.x) ||
            middle->front().x >= middle->back().x || middle->back().x > corner.x ||
            !(bend.front().x < start.x && start.x < corner.x && a.x < end.x && end.x < b.x))
            return {};
        for (Point v : {delta(left.back(), a), delta(bend.back(), b)})
            if (std::abs(v.x) > slack || v.y < -slack || v.y > 2 * slack) return {};
        top = edge_y(bend.front(), corner, start.x);
        bottom = edge_y(a, b, end.x);
        if (crossing(*stem, *middle, 38 * scale / 512) != 'j') return {};
    } else if (!frame(left, bend, *base) || crossing(*stem, *middle) != 'j' ||
               !(a.x < start.x && start.x < b.x)) return {};
    double margin = (top - bottom) / 8;
    if (margin <= 0 || start.y < top - margin || end.y > bottom + margin) return {};
    for (Point p : *middle) {
        if (p.y <= bottom + margin || p.y >= top - margin) return {};
        if (!projected) break;
    }
    std::u32string roots;
    if (start.y > top + margin) roots += U'丨';
    roots += U'田';
    if (end.y < bottom - margin) roots += U'丨';
    return roots;
}

// A bent or reversing stroke may have the same endpoints as a straight one.
inline bool straight(const Path& path, bool stationary = false) {
    if (path.size() < 2) return false;
    Point chord = delta(path.front(), path.back());
    double square = dot(chord, chord);
    if (square == 0) return false;
    for (std::size_t i = 1; i < path.size(); ++i) {
        Point step = delta(path[i - 1], path[i]);
        if (stationary && !step.x && !step.y) continue;
        if (dot(chord, step) <= 0 ||
            std::abs(cross(chord, delta(path.front(), path[i]))) > .08 * square) return false;
    }
    return true;
}

// A descending stroke through two bars differs from one starting at the top bar.
inline char classify_bars(const Paths& paths) {
    if (paths.size() != 3) return '?';
    const Path* upper = nullptr;
    const Path* lower = nullptr;
    const Path* stem = nullptr;
    for (const auto& p : paths) {
        if (!straight(p)) return '?';
        auto [x, y] = delta(p.front(), p.back());
        if (x > 0 && std::abs(y) <= .2 * x) {
            if (!upper) upper = &p;
            else if (!lower) lower = &p;
            else return '?';
        } else if (!stem && y < 0 && x >= 1.5 * y && x <= -.06 * y) stem = &p;
        else return '?';
    }
    if (upper->front().y < lower->front().y) std::swap(upper, lower);
    auto by_y = [](Point a, Point b) { return a.y < b.y; };
    if (std::min_element(upper->begin(), upper->end(), by_y)->y <=
        std::max_element(lower->begin(), lower->end(), by_y)->y) return '?';
    Point start = stem->front(), fall = delta(start, stem->back());
    double hits[2];
    int i = 0;
    for (auto bar : {upper, lower}) {
        Point a = bar->front(), edge = delta(a, bar->back());
        double angle = -cross(edge, fall);
        if (angle < .55 * length(edge) * length(fall) ||
            -fall.y < .2 * edge.x || -fall.y > 5 * edge.x) return '?';
        double t = cross(edge, delta(a, start)) / angle;
        double x = (start.x + std::max(0., t) * fall.x - a.x) / edge.x;
        if (x < .09 || x > .91) return '?';
        hits[i++] = t;
    }
    auto [top, bottom] = std::minmax(hits[0], hits[1]);
    if (bottom < .1 || bottom > .9 || bottom - top < .12) return '?';
    if (top >= .1) return 'q';
    return top >= -.08 && top <= .02 ? 'g' : '?';
}

// A contact on one arm of a folded stroke cannot confirm a competing ending.
inline char whole_relation(const Paths& paths, char observed) {
    if (observed != 'x' && observed != 'j') return observed;
    if (paths.empty() || !straight(paths.back(), true)) return '?';
    const Path& last = paths.back();
    bool confirmed = false;
    for (std::size_t i = 0; i + 1 < paths.size(); ++i) {
        if (!straight(paths[i], true)) continue;
        char hit = crossing(last, paths[i]);
        if (hit == '?') continue;
        if (hit != observed || (hit == 'j') != orthogonal(direction(last), direction(paths[i])))
            return '?';
        confirmed = true;
    }
    return confirmed ? observed : '?';
}

// A shared vertex is a crossing only if its two neighbors lie on opposite
// sides. A turn that touches the other stroke stays on the same side.
inline bool passes(const Path& path, std::size_t i, double t, Point v) {
    if (t != 0 && t != 1) return true;
    i += static_cast<std::size_t>(t);
    if (!i || i + 1 == path.size()) return false;
    return cross(v, delta(path[i], path[i - 1])) * cross(v, delta(path[i], path[i + 1])) < 0;
}

inline char through_tail(const Paths& paths) {
    if (paths.size() < 2) return '?';
    for (const auto& p : paths) if (p.size() < 2) return '?';
    const Path& last = paths.back();
    Point chord = delta(last.front(), last.back());
    double span = length(chord);
    if (!span || arc_length(last) > 1.18 * span) return '?';
    std::optional<Point> previous;
    for (std::size_t i = 1; i < last.size(); ++i) {
        Point v = delta(last[i - 1], last[i]);
        if (!v.x && !v.y) continue;
        if (dot(v, chord) < 0 || (previous && dot(*previous, v) <= 0)) return '?';
        previous = v;
    }
    auto axis = [](Point v) {
        double x = std::abs(v.x), y = std::abs(v.y);
        return x >= 4 * y ? 'h' : y >= 4 * x ? 'v' : 's';
    };
    char result = '?';
    for (std::size_t k = 0; k + 1 < paths.size(); ++k) {
        const Path& other = paths[k];
        for (std::size_t i = 0; i + 1 < last.size(); ++i) {
            Point u = delta(last[i], last[i + 1]);
            for (std::size_t j = 0; j + 1 < other.size(); ++j) {
                Point v = delta(other[j], other[j + 1]);
                auto hit = intersection(last[i], u, other[j], v);
                if (!hit || !passes(last, i, hit->first, v) || !passes(other, j, hit->second, u) ||
                    near_end(along(last[i], u, hit->first), last, other, .08 * span)) continue;
                char key = orthogonal(axis(chord), axis(v)) ? 'j' : 'x';
                if (result != '?' && result != key) return '?';
                result = key;
            }
        }
    }
    return result;
}

// Resolve a bar and a falling-left stroke in context. Only the part of each
// neighbor inside the horizontal span of the bar can obstruct its underside.
inline char classify(const Paths& paths, std::size_t i, std::size_t j) {
    if (i >= paths.size() || j >= paths.size() || i == j) return '?';
    for (const auto& p : paths) if (p.size() < 2) return '?';
    if (direction(paths[j]) == 'h') std::swap(i, j);
    const Path& bar = paths[i];
    const Path& slash = paths[j];
    auto [width, rise] = delta(bar.front(), bar.back());
    auto [run, drop] = delta(slash.back(), slash.front());
    if (direction(bar) != 'h' || width <= 0 || drop <= 0 || run < .25 * drop || run > 2 * drop ||
        !straight(bar) || !straight(slash) || crossing(bar, slash) == '?') return '?';

    double margin = .08 * std::min(width, drop), slope = rise / width;
    double left = bar.front().x + margin, right = bar.back().x - margin;
    auto height = [&](Point p) { return p.y - bar.front().y - slope * (p.x - bar.front().x); };
    double tip = height(slash.front());
    bool below = false, uncertain = false;
    for (std::size_t k = 0; k < paths.size(); ++k) {
        if (k == i || k == j) continue;
        const auto& path = paths[k];
        if (crossing(bar, path) != '?' || crossing(slash, path) != '?') return 'x';
        double low = std::numeric_limits<double>::infinity(), high = -low;
        for (std::size_t n = 1; n < path.size(); ++n) {
            Point a = path[n - 1], b = path[n];
            if (a.x > b.x) std::swap(a, b);
            if (a.x > right || b.x < left) continue;
            if (a.x != b.x) {
                double l = std::max(left, a.x), r = std::min(right, b.x);
                auto l_y = edge_y(a, b, l), r_y = edge_y(a, b, r);
                a = {l, l_y};
                b = {r, r_y};
            }
            low = std::min({low, height(a), height(b)});
            high = std::max({high, height(a), height(b)});
        }
        if (low > tip + margin) continue;
        if (high > margin) return 'x';
        if (low < -margin) below = true;
        else uncertain = true;
    }
    if (uncertain) return '?';
    return below ? 'j' : 'x';
}

} // namespace liukai::engine::geo
