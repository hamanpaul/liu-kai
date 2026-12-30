#pragma once

#include "structure.hpp"
#include "tail.hpp"

namespace liukai::engine::projection {

inline const std::set<std::string> ids{
    "fast.opt.side.first.raw", "fast.opt.side.first.full", "fast.opt.side.first.ht",
    "fast.opt.side.last.raw", "fast.opt.side.last.full", "fast.opt.side.last.ht",
    "fast.opt.side.last.head", "fast.opt.side.root",
    "alt.opt.cut.direct", "alt.opt.cut.tree", "alt.opt.cut.first", "alt.opt.cut.last",
    "alt.opt.outer.edges", "alt.opt.outer.level"
};

// Preserve a two-part cut actually used by the primary reading. Otherwise
// use only one unambiguous IDS and keep the selected subtree intact.
inline Reading side(StructureReader& reader, char32_t form, const Reading& original, bool first) {
    if (original.used_components.count(form) && original.parts.size() == 2)
        return {{first ? original.parts.front() : original.parts.back()}, 0, {}};
    const auto node = reader.decomposition(form);
    if (node && !node->leaf())
        return reader.read_part(first ? node->children.front() : node->children.back());
    return {};
}

inline std::u32string direct(StructureReader& reader, char32_t form) {
    std::u32string parts;
    const auto node = reader.decomposition(form);
    if (node) for (const auto& child : node->children) parts += reader.read_part(child).parts;
    return parts;
}

enum class Order { normal, edges, level };

// Follow only unique named subtrees. Bound both depth and total work for
// cyclic references and repeated subtrees. Keep nested atomic cuts intact.
inline std::u32string traverse(StructureReader& reader, const structure::Node& node, Order order,
                               unsigned depth, unsigned& budget) {
    if (depth > 12 || !budget) return {};
    --budget;
    if (depth) {
        const auto parts = reader.read_part(node).parts;
        if (parts.size() == 1 && parts.front() != U'?') return parts;
        if (node.leaf()) {
            const auto nested = reader.decomposition(node.symbol);
            if (!nested || nested->leaf()) return parts;
            return traverse(reader, *nested, order, depth + 1, budget);
        }
    }
    // In an enclosure IDS already lists the frame first. Only axis
    // siblings can have flanks or a shallow root alongside a compound.
    const bool axis = structure::axis(node.symbol);
    std::u32string front, deferred;
    const auto n = node.children.size();
    for (std::size_t i = 0; i < n; ++i) {
        auto index = i;
        if (axis && order == Order::edges) index = i % 2 ? n - 1 - i / 2 : i / 2;
        auto child = traverse(reader, node.children[index], order, depth + 1, budget);
        if (child.empty()) return {};
        if (axis && order == Order::level && child.size() > 1) deferred += child;
        else front += child;
    }
    return front + deferred;
}

inline std::u32string cut(StructureReader& reader, char32_t form, const std::u32string& original,
                           std::string_view id) {
    if (id == "alt.opt.cut.direct") return direct(reader, form);
    if (id == "alt.opt.cut.first" || id == "alt.opt.cut.last") {
        if (original.size() < 2) return {};
        const auto index = id == "alt.opt.cut.first" ? 0 : original.size() - 1;
        auto expanded = direct(reader, original[index]);
        if (expanded.size() < 2) return {};
        return original.substr(0, index) + expanded + original.substr(index + 1);
    }
    const auto tree = reader.decomposition(form);
    if (!tree || tree->leaf()) return {};
    const auto walk = [&](Order order) {
        unsigned budget = 128;
        return traverse(reader, *tree, order, 0, budget);
    };
    auto normal = walk(Order::normal);
    if (id == "alt.opt.cut.tree") return normal;
    // Nothing except order can change for the two outer-first rules.
    if (normal != original) return {};
    return walk(id == "alt.opt.outer.edges" ? Order::edges : Order::level);
}

inline std::string code(const RuleData& data, StructureReader& reader, char32_t form,
                        const Reading& original, const std::string& id) {
    if (data.numerals.count(form) || !ids.count(id)) return {};
    if (id.rfind("alt.", 0) == 0) {
        const auto parts = cut(reader, form, original.parts, id);
        if (parts == original.parts || parts.find(U'?') != parts.npos) return {};
        return full_code(data, {}, form, parts, 0);
    }
    const bool root = id == "fast.opt.side.root";
    if (root && original.parts.size() != 1) return {};
    const auto part = root ? original : side(reader, form, original, id.find(".first.") != id.npos);
    std::string keys;
    for (auto r : part.parts) keys += tail::lookup(data.roots, r);
    if (keys.empty() || keys.find('?') != keys.npos) return {};
    if (id == "fast.opt.side.last.head") return keys.substr(0, 1);
    if (id.find(".full") != id.npos) return full_code(data, {}, 0, part.parts, part.terminal);
    if (id.find(".ht") != id.npos)
        return keys.size() >= 3 ? std::string{keys.front(), keys.back()} : std::string{};
    return formula::compose(keys, 0, true);
}

} // namespace liukai::engine::projection
