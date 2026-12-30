#pragma once

#include "structure.hpp"
#include "tail.hpp"

namespace liukai::engine::projection {

inline const std::set<std::string> ids{
    "fast.opt.side.first.raw", "fast.opt.side.first.full", "fast.opt.side.first.ht",
    "fast.opt.side.last.raw", "fast.opt.side.last.full", "fast.opt.side.last.ht",
    "fast.opt.side.last.head", "fast.opt.side.root"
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

inline std::string code(const RuleData& data, StructureReader& reader, char32_t form,
                        const Reading& original, std::string_view id) {
    if (data.numerals.count(form)) return {};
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
