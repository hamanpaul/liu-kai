#pragma once

#include "rule_data.hpp"
#include "strokes.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace liukai::engine {

struct Reading {
    std::u32string parts;
    char32_t terminal = 0;  // Physical final root if it differs from the reading order.
    std::set<char32_t> used_components;
};

namespace structure {

struct Node {
    char32_t symbol;
    std::vector<Node> children;
    bool leaf() const { return children.empty(); }
    bool operator<(const Node& b) const {
        return std::tie(symbol, children) < std::tie(b.symbol, b.children);
    }
    bool operator==(const Node& b) const {
        return symbol == b.symbol && children == b.children;
    }
};

inline bool axis(char32_t op) { return op == U'⿰' || op == U'⿱'; }

// Normalize equivalent binary and ternary expressions. Named boundaries are
// still intact here. In particular, an adjacent compound is never a sibling dot.
inline void append(Node& parent, const Node& child) {
    auto& items = parent.children;
    if (axis(parent.symbol) && child.symbol == parent.symbol)
        items.insert(items.end(), child.children.begin(), child.children.end());
    else
        items.push_back(child);
}

inline std::optional<Node> parse(std::u32string_view text) {
    auto take = [&](auto&& next, unsigned depth) -> std::optional<Node> {
        if (depth > 24 || text.empty()) return {};
        const auto c = text.front();
        text.remove_prefix(1);
        if (c < 128 || (U'⿼' <= c && c <= U'⿿') || c == U'㇯' || c == U'？') return {};
        if (c < U'⿰' || c > U'⿻') return Node{c, {}};
        const bool triple = c == U'⿲' || c == U'⿳';
        Node tree{c == U'⿲' ? U'⿰' : c == U'⿳' ? U'⿱' : c, {}};
        for (int i = 0; i < (triple ? 3 : 2); ++i) {
            auto child = next(next, depth + 1);
            if (!child) return {};
            append(tree, *child);
        }
        return tree;
    };
    auto tree = take(take, 0);
    return text.empty() ? tree : std::nullopt;
}

inline void add(Reading& out, const Reading& item) {
    out.parts += item.parts;
    out.terminal = item.terminal;
    out.used_components.insert(item.used_components.begin(), item.used_components.end());
}

struct Box {
    double left, low, right, top;
};

inline Box bounds(const geo::Paths& paths, std::size_t start, std::size_t end) {
    auto [x,y] = paths[start].front();
    Box box{x,y,x,y};
    for (auto i = start; i < end; ++i) {
        for (auto p : paths[i]) {
            box.left = std::min(box.left, p.x);
            box.right = std::max(box.right, p.x);
            box.low = std::min(box.low, p.y);
            box.top = std::max(box.top, p.y);
        }
    }
    return box;
}

struct Cell { char32_t root; Box box; };
using Row = std::array<Cell, 3>;

// 5. Equal tops follow the horizontal positions, irrespective of pen order.
inline void level_row(Row& cells) {
    std::stable_sort(cells.begin(), cells.end(), [](const Cell& a, const Cell& b) {
        return a.box.left < b.box.left;
    });
}

// 6. Split off the highest level, then check the two remaining roots.
inline void raised_row(Row& cells, double top, double slack) {
    std::stable_partition(cells.begin(), cells.end(), [&](const Cell& c) {
        return top - c.box.top <= slack;
    });
    if (cells[2].box.top - cells[1].box.top > slack) std::swap(cells[1], cells[2]);
}

// 7. Clip the underlying contour to the horizontal span of the written
// final dot. Its vertical relation to a distant stem is irrelevant.
inline std::optional<bool> upper_dot(const geo::Paths& paths) {
    const auto n = paths.size() - 1;
    const auto& last = paths.back();
    const Box dot = bounds(paths, n, n + 1), root = bounds(paths, 0, n);
    if (last.back().x <= last.front().x || last.back().y >= last.front().y ||
        3*(dot.right - dot.left) > root.right - root.left ||
        3*(dot.top - dot.low) > root.top - root.low) return {};
    bool overlap = false, covered = false;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& path = paths[i];
        for (std::size_t j = 1; j < path.size(); ++j) {
            auto a = path[j-1], b = path[j];
            if (a.x > b.x) std::swap(a, b);
            if (a.x > dot.right || b.x < dot.left) continue;
            overlap = true;
            if (a.x != b.x) {
                const double slope = (b.y-a.y)/(b.x-a.x);
                b.y = a.y + slope*(std::min(b.x, dot.right)-a.x);
                a.y += slope*(std::max(a.x, dot.left)-a.x);
            }
            if (std::min(a.y,b.y) <= dot.top && std::max(a.y,b.y) >= dot.low) return {};
            if (std::min(a.y,b.y) > dot.top) covered = true;
        }
    }
    return overlap ? std::optional<bool>{!covered} : std::nullopt;
}

} // namespace structure

class StructureReader {
    using Node = structure::Node;
    const RuleData& data;
    RuleSet rules;
    const geo::Strokes* strokes;
    const geo::Segmenter* segments;
    std::map<Node, char32_t> shapes, fragments;
    std::map<Node, std::u32string> subtree_cuts;
    std::map<char32_t, Reading> cache;
    std::set<char32_t> active;

    static Reading unknown() { return {U"?", 0, {}}; }
    static Reading atom(char32_t c) { return {std::u32string(1,c), 0, {}}; }

    bool complete(std::u32string_view parts) const {
        return !parts.empty() && std::all_of(parts.begin(), parts.end(),
            [&](char32_t r) { return data.roots.count(r); });
    }

    const geo::Glyph* glyph(char32_t c) const {
        if (!strokes) return nullptr;
        auto it = strokes->find(c);
        if (it == strokes->end() || it->second.sampled.empty()) return nullptr;
        return &it->second;
    }

    unsigned width(char32_t c) const {
        auto it = data.widths.find(c);
        return it == data.widths.end() ? 0 : it->second;
    }

    unsigned total(std::u32string_view parts) const {
        unsigned sum = 0;
        for (auto r : parts) {
            const auto size = width(r);
            if (!size) return 0;
            sum += size;
        }
        return sum;
    }

    std::optional<Node> single(char32_t c) const {
        auto it = data.ids.find(c);
        if (it == data.ids.end() || it->second.size() != 1) return {};
        return structure::parse(it->second.front());
    }

    // 1. A proposed root must match this axis and each of its ordered
    // children. Validate each span individually before advancing to the
    // next one. Opposite width errors cannot compensate across a boundary.
    Reading largest(const Node& tree, const std::vector<Reading>& children) const {
        Reading result;
        const bool aligned = structure::axis(tree.symbol);
        for (std::size_t i = 0; i < children.size();) {
            Node span{tree.symbol, {}};
            std::size_t next = i + 1;
            unsigned size = 0;
            char32_t best = 0;
            for (std::size_t j = i; j < children.size(); ++j) {
                unsigned n = total(children[j].parts);
                if (!n) break;
                size += n;
                span.children.push_back(tree.children[j]);
                if (j == i || (!aligned && (i || j+1 != children.size()))) continue;
                // Flattening a row/column can turn a whole fragment into a
                // contiguous run of siblings. Match the same IDS, never keys.
                if (auto fragment = fragments.find(span); fragment != fragments.end()) {
                    best = fragment->second;
                    next = j + 1;
                    continue;
                }
                auto it = shapes.find(span);
                if (it != shapes.end() && it->second && width(it->second) == size) {
                    best = it->second;
                    next = j + 1;
                }
            }
            structure::add(result, best ? atom(best) : children[i]);
            i = next;
        }
        return result;
    }

    // A different root with the same number of strokes ties immediately.
    // Neither the remainder of the shape nor equality of keys breaks a tie.
    bool dominates(const Reading& a, const Reading& b) const {
        const unsigned size = total(a.parts);
        if (!size || size != total(b.parts)) return false;
        for (std::size_t i = 0; i < std::min(a.parts.size(), b.parts.size()); ++i)
            if (a.parts[i] != b.parts[i]) return width(a.parts[i]) > width(b.parts[i]);
        return false;
    }

    static Reading joined(const Reading& first, const Reading& last) {
        Reading result = first;
        structure::add(result, last);
        return result;
    }

    // 4. A lower frame is finished after its contents. A walking radical
    // is deferred only in its literal position at the lower left.
    Reading writing_order(const Node& node, const std::vector<Reading>& items, Reading sequence) const {
        const auto& first = node.children.front();
        if (first.leaf() && ((node.symbol == U'⿶' && data.roots.count(first.symbol)) ||
            (node.symbol == U'⿺' && data.late.count(first.symbol)))) return joined(items[1],items[0]);
        return sequence;
    }

    void row_order(std::u32string& parts, std::size_t first, structure::Row row) const {
        structure::level_row(row);
        const auto a = row[0].box, b = row[1].box, c = row[2].box;
        const double low = std::min({a.low,b.low,c.low}), top = std::max({a.top,b.top,c.top});
        if (a.right > b.left || b.right > c.left ||
            std::min({a.top,b.top,c.top}) <= std::max({a.low,b.low,c.low})) return;
        const double slack = (top-low)/10;
        if (top - std::min({a.top,b.top,c.top}) <= slack) {
            if (!rules.enabled(5)) return;
        } else {
            if (!rules.enabled(6)) return;
            structure::raised_row(row,top,slack);
        }
        for (std::size_t i = 0; i < row.size(); ++i) parts[first+i] = row[i].root;
    }

    // Verify pen directions and boundaries across the entire expression,
    // then move a dot or a group of three only within its own sibling span.
    void sibling_order(Reading& reading, const Node& tree, const geo::Paths& paths) const {
        auto ordered = reading.parts;
        std::size_t index = 0, offset = 0;
        auto check = [&](auto&& visit, const Node& node) -> bool {
            if (node.leaf()) {
                if (index == ordered.size() || ordered[index++] != node.symbol) return false;
                std::string expected;
                if (auto model = glyph(node.symbol)) expected = geo::signature(model->sampled);
                else if (data.dots.count(node.symbol)) expected = "n";
                if (expected.empty() || offset + expected.size() > paths.size()) return false;
                for (char direction : expected)
                    if (direction == '?' || geo::direction(paths[offset++]) != direction) return false;
                return true;
            }
            if (!structure::axis(node.symbol) && node.symbol != U'⿻') return false;
            auto first = index;
            structure::Row cells{};
            bool leaves = node.children.size() <= cells.size();
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                const auto& child = node.children[i];
                auto start = offset;
                if (!visit(visit,child)) return false;
                leaves = leaves && child.leaf();
                if (leaves) cells[i] = {child.symbol, structure::bounds(paths,start,offset)};
            }
            if (!leaves) return true;
            if (node.symbol == U'⿰' && index - first == 3) row_order(ordered,first,cells);
            if (rules.enabled(7) && index - first == 2 &&
                data.dots.count(cells[0].root) != data.dots.count(cells[1].root)) {
                const bool front = data.dots.count(cells[0].root) != 0;
                const auto dot = cells[front ? 0 : 1].box, root = cells[front ? 1 : 0].box;
                const bool inside = root.left <= dot.left && dot.right <= root.right &&
                                    root.low <= dot.low && dot.top <= root.top;
                if ((front && (dot.top <= root.low || inside)) || (!front && dot.low >= root.top))
                    std::swap(ordered[first],ordered[first+1]);
            }
            return true;
        };
        if (check(check,tree) && index == ordered.size() && offset == paths.size())
            reading.parts = std::move(ordered);
    }

    void dot_order(Reading& reading, const geo::Glyph& source) const {
        auto& parts = reading.parts;
        if (parts.size() != 2 || data.dots.count(parts[0]) == data.dots.count(parts[1])) return;
        const auto dot = data.dots.count(parts[0]) ? parts[0] : parts[1];
        const auto root = dot == parts[0] ? parts[1] : parts[0];
        const auto* model = glyph(root);
        const auto& paths = source.original;
        if (!model || paths.size() != model->sampled.size()+1 ||
            std::any_of(paths.begin(), paths.end(), [](const auto& p) { return p.empty(); })) return;
        for (std::size_t i = 0; i < model->sampled.size(); ++i)
            if (geo::direction(paths[i]) != geo::direction(model->sampled[i])) return;
        if (auto above = structure::upper_dot(paths)) {
            if (*above != (parts[0] == dot)) std::swap(parts[0],parts[1]);
            reading.terminal = dot;
        }
    }

    // 8. A projecting stem can distinguish a different form from the
    // underlying grid. A primitive grid cannot project beyond itself.
    std::optional<Reading> grid(char32_t c, const geo::Paths& paths) const {
        auto parts = geo::grid(paths, true);
        if (!complete(parts)) return {};
        if (data.roots.count(c) && parts.find(c) != parts.npos) return atom(c);
        return Reading{std::move(parts), 0, {}};
    }

    // 9. A three-sided frame is one outside root even if it closes last.
    Reading open_frame(const Node& node, const std::vector<Reading>& items, Reading sequence) const {
        if (node.symbol == U'⿶' && data.late.count(node.children.front().symbol)) return sequence;
        if ((node.symbol == U'⿵' || node.symbol == U'⿶' || node.symbol == U'⿷') &&
            items[0].parts.size() == 1 && items[0].parts[0] != U'?')
            return joined(items[0],items[1]);
        return sequence;
    }

    // 10. Above the sloping wall comes first. Its dot precedes the wall,
    // and the lower corner follows both. Do not reorder an ordinary neighbor.
    bool wall(const Reading& item) const {
        const auto& roots = item.parts;
        return (roots.size() == 1 || (roots.size() == 2 && data.dots.count(roots.front()))) &&
               data.walls.count(roots.back());
    }

    std::optional<Reading> special_frame(const Node& node, const std::vector<Reading>& items) {
        if (wall(items[0]) && (node.symbol == U'⿶' ||
            (node.symbol == U'⿺' && items[1].parts.size() == 1 && data.dots.count(items[1].parts[0]))))
            return joined(items[1], items[0]);
        // In an upper-right enclosure the wall can overlap a horizontal
        // pair. Verify the whole original outside before moving the pair.
        const auto& outside = node.children[0];
        if (node.symbol != U'⿹' || outside.symbol != U'⿻' || !complete(items[1].parts)) return {};
        auto barrier = visit(outside.children[0]);
        if (!wall(barrier)) return {};
        auto upper = visit(outside.children[1]);
        if (barrier.parts + upper.parts != items[0].parts || !balanced(outside.children[1], upper)) return {};
        return joined(joined(upper, barrier), items[1]);
    }

    // 11. Group adjacent dots before moving individual roots. For a closed
    // frame the first two and very last strokes belong to the same root.
    void dot_groups(Reading& reading, const geo::Paths& paths, bool enclosed) const {
        const auto& parts = reading.parts;
        if (parts.size() < 2 || data.dots.empty()) return;
        const std::size_t first = enclosed ? 1 : 0;
        std::size_t offset = enclosed ? 2 : 0;
        std::u32string result = parts.substr(0, first);
        for (std::size_t i = first; i < parts.size();) {
            if (!data.dots.count(parts[i])) {
                const unsigned n = width(parts[i]);
                if (!n) return;
                offset += n;
                result += parts[i++];
                continue;
            }
            auto start = i++;
            while (i < parts.size() && data.dots.count(parts[i])) ++i;
            const auto end = offset + i - start;
            if (end > paths.size()) return;
            const auto group = geo::dots({paths.begin()+offset, paths.begin()+end});
            result += complete(group) ? group : parts.substr(start, i-start);
            offset = end;
        }
        if (offset + (enclosed ? 1 : 0) == paths.size()) reading.parts = std::move(result);
    }

    // 12. A shared cut must account for the entire named component, with
    // the same primitive inventory as its enclosing expression.
    std::optional<Reading> independent(char32_t c) const {
        auto it = data.components.find(c);
        if (it == data.components.end() || !complete(it->second)) return {};
        return Reading{it->second, 0, {c}};
    }

    // 13. Either two equal subtrees or a shared cut into facing halves.
    // A stroke count can verify the width of the obscured half only when
    // the opposite side and the named component independently identify it.
    bool balanced(Node pair, const Reading& flanks) {
        if (!complete(flanks.parts)) return false;
        const char32_t name = pair.leaf() ? pair.symbol : 0;
        if (pair.leaf()) {
            if (data.roots.count(pair.symbol)) return false;
            auto shape = single(pair.symbol);
            if (!shape) return false;
            pair = std::move(*shape);
        }
        if (pair.symbol != U'⿰' || pair.children.size() != 2) return false;
        const auto& a = pair.children[0];
        const auto& b = pair.children[1];
        if (a == b) {
            auto side = visit(a);
            return side.parts + side.parts == flanks.parts;
        }
        if (!name || !flanks.used_components.count(name) || !a.leaf() || !b.leaf() ||
            flanks.parts.size() != 2 || flanks.parts.front() != flanks.parts.back()) return false;
        const auto root = flanks.parts.front();
        if (a.symbol != root && b.symbol != root) return false;
        const auto count = a.symbol == root ? b.symbol : a.symbol;
        return U'①' <= count && count <= U'⑳' && width(root) &&
               width(name) == width(root) + (count - U'①' + 1);
    }

    std::optional<Reading> symmetric(const Node& node, const std::vector<Reading>& items) {
        const bool around = node.symbol == U'⿴';
        const auto& centre = node.children[around ? 1 : 0];
        const auto& flanks = items[around ? 0 : 1];
        if (!centre.leaf() || !data.roots.count(centre.symbol) ||
            !balanced(node.children[around ? 0 : 1], flanks)) return {};
        if (around) {
            auto result = flanks;
            result.parts.insert(result.parts.size()/2, items[1].parts);
            return result;
        }
        auto cut = independent(centre.symbol);
        if (!cut) {
            auto shape = single(centre.symbol);
            if (!shape || shape->symbol != U'⿱' || shape->children.size() != 2 ||
                !shape->children[0].leaf() || !shape->children[1].leaf()) return {};
            cut = Reading{{shape->children[0].symbol,shape->children[1].symbol}, 0, {}};
        }
        if (cut->parts.size() != 2 || !complete(cut->parts)) return {};
        cut->parts.insert(1, flanks.parts);
        cut->used_components.insert(flanks.used_components.begin(), flanks.used_components.end());
        return cut;
    }

    // An enclosure can itself contain a pair of legs. In that use the
    // outside is a frame plus those legs, not the standalone numeral.
    std::optional<Reading> nested_frame(const Node& node, const Reading& inside) const {
        const auto& outside = node.children.front();
        if (!outside.leaf() || !data.numerals.count(outside.symbol)) return {};
        const auto shape = single(outside.symbol);
        if (!shape || shape->symbol != U'⿴') return {};
        Reading result;
        for (const auto& part : shape->children) {
            if (!part.leaf() || !data.roots.count(part.symbol)) return {};
            result.parts += part.symbol;
        }
        structure::add(result, inside);
        result.terminal = result.parts.front();
        return result;
    }

    Reading visit(const Node& node) {
        if (node.leaf()) return read(node.symbol);
        if (auto it = fragments.find(node); it != fragments.end()) return atom(it->second);
        if (auto it = subtree_cuts.find(node); it != subtree_cuts.end()) return {it->second, 0, {}};
        std::vector<Reading> items;
        Node expanded{node.symbol, {}};
        for (const auto& child : node.children) {
            auto item = visit(child);
            // Open a named seam only when the named child has one aligned
            // structure and agrees with the literal roots on both sides.
            if (rules.enabled(1) && structure::axis(node.symbol) && child.leaf() &&
                !data.roots.count(child.symbol) && !active.count(child.symbol) && item.used_components.empty()) {
                auto inside = single(child.symbol);
                if (inside && inside->symbol == node.symbol && complete(item.parts)) {
                    std::vector<Reading> group;
                    for (const auto& part : inside->children) group.push_back(visit(part));
                    // A disjoint pair may already be merged on the far
                    // side of this seam. Preserve that pair on reassembly.
                    if (largest(*inside, group).parts == item.parts) {
                        structure::append(expanded, *inside);
                        items.insert(items.end(), group.begin(), group.end());
                        continue;
                    }
                }
            }
            expanded.children.push_back(child);
            items.push_back(std::move(item));
        }
        Reading result;
        if (rules.enabled(1)) result = largest(expanded,items);
        else for (const auto& child : items) structure::add(result,child);
        if (result.parts.size() == 1) return result;
        if (rules.enabled(8) && node.symbol == U'⿴') {
            if (auto split = nested_frame(node, items[1])) return *split;
        }
        if ((node.symbol == U'⿻' || node.symbol == U'⿴') && rules.enabled(13)) {
            if (auto split = symmetric(node, items)) return *split;
        }
        if (rules.enabled(4)) result = writing_order(node, items, std::move(result));
        if (rules.enabled(9)) result = open_frame(node, items, std::move(result));
        if (rules.enabled(10)) {
            if (auto special = special_frame(node,items)) return *special;
        }
        if (rules.enabled(8) && node.symbol == U'⿴' && items[0].parts.size() == 1 && items[0].parts[0] != U'?')
            result.terminal = items[0].parts[0];
        return result;
    }

    Reading select(char32_t c, const geo::Glyph* source) {
        if (source && rules.enabled(8)) {
            if (auto projected = grid(c, source->sampled)) return *projected;
        }
        if (data.roots.count(c)) return atom(c);
        if (rules.enabled(12)) {
            if (auto cut = independent(c)) return *cut;
        }
        auto it = data.ids.find(c);
        if (it == data.ids.end()) return unknown();
        std::vector<Reading> options;
        for (const auto& expr : it->second) {
            auto tree = structure::parse(expr);
            if (!tree || (tree->leaf() && tree->symbol == c)) continue;
            options.push_back(visit(*tree));
        }
        if (options.empty()) return unknown();
        if (options.size() > 1 && rules.enabled(1)) {
            for (const auto& option : options) {
                if (std::all_of(options.begin(), options.end(), [&](const Reading& other) {
                    return option.parts == other.parts || dominates(option, other);
                })) return option;
            }
        }
        return options.front();
    }

public:
    explicit StructureReader(const RuleData& inventory, RuleSet settings = {},
                             const geo::Strokes* medians = nullptr, const geo::Segmenter* matcher = nullptr)
        : data(inventory), rules(settings), strokes(medians), segments(matcher) {
        if (!rules.enabled(1)) return;
        // A stroke sequence alone cannot identify a shape in arbitrary text.
        // Only complete IDS subtrees can match outside a declared component.
        for (const auto& [shape, root] : data.fragments) {
            if (std::all_of(shape.begin(), shape.end(), [](char32_t c) { return c >= 0x31c0 && c <= 0x31e5; }))
                continue;
            const auto node = structure::parse(shape);
            if (!node || node->leaf() || !fragments.emplace(*node, root).second)
                throw std::invalid_argument("invalid or duplicate fragment shape");
        }
        for (const auto& [expr, parts] : data.subtree_cuts) {
            const auto node = structure::parse(expr);
            if (!node || node->leaf() || fragments.count(*node) || !subtree_cuts.emplace(*node, parts).second)
                throw std::invalid_argument("invalid or duplicate reviewed subtree");
        }
        for (const auto& entry : data.roots) {
            auto node = single(entry.first);
            if (node && !node->leaf()) {
                auto inserted = shapes.emplace(*node,entry.first);
                if (!inserted.second) inserted.first->second = 0;
            }
        }
    }

    // A listed reading may inspect a unique boundary even for an atomic root.
    std::optional<Node> decomposition(char32_t c) const { return single(c); }
    Reading read_part(const Node& child) { return visit(child); }

    Reading read(char32_t c) {
        if (c >= U'①' && c <= U'⑳') return unknown();
        if (auto it = cache.find(c); it != cache.end()) return it->second;
        if (active.size() >= 12 || !active.insert(c).second) return unknown();
        const auto* source = glyph(c);
        Reading result = select(c,source);
        active.erase(c);
        if (source && !data.roots.count(c)) {
            const auto& paths = source->sampled;
            auto shape = single(c);
            const bool enclosed = rules.enabled(8) && shape && shape->symbol == U'⿴' && geo::full_frame(paths);
            const auto missing = result.parts.find(U'?');
            if (segments && missing != result.parts.npos && missing == result.parts.rfind(U'?')) {
                auto split = segments->split(paths,enclosed,false);
                // A single gap can expand to several roots. Both known
                // edges must survive the independently segmented reading.
                const auto suffix = result.parts.size() - missing - 1;
                if (complete(split) && split.size() >= result.parts.size() &&
                    split.compare(0, missing, result.parts, 0, missing) == 0 &&
                    split.compare(split.size()-suffix, suffix, result.parts, missing+1, suffix) == 0) {
                    result.parts = std::move(split);
                    if (enclosed) result.terminal = result.parts.front();
                }
            }
            if (rules.enabled(11)) dot_groups(result,paths,enclosed);
            if (shape && result.parts.size() >= 2) sibling_order(result,*shape,paths);
            if (rules.enabled(7)) dot_order(result,*source);
        }
        if (complete(result.parts)) cache.emplace(c,result);
        return result;
    }
};

} // namespace liukai::engine
