#pragma once

#include "inputs.hpp"
#include "structure.hpp"
#include "tail.hpp"

namespace liukai::engine {

// An observed crossing on a whole root applies equally when that root
// occurs at the end of a compound. Do not infer it from a partial stroke.
inline void refine_endings(RuleData& data, const geo::Strokes& strokes) {
    for (const auto& [root, glyph] : strokes) {
        if (!data.roots.count(root)) continue;
        const auto& paths = glyph.original;
        char ending = geo::whole_relation(paths, geo::tail(glyph.sampled));
        if (ending != 'o') {
            const char through = geo::through_tail(paths);
            if (through != '?') ending = through;
        }
        if (ending == 'x' || ending == 'j' || ending == 'o') data.endings[root] = ending;
        else if (ending != '?') data.endings.emplace(root, ending);
    }
}

// 用當地筆跡驗證整棵左右或上下結構。每個子部件必須依序覆蓋自己的
// 筆段，且相鄰部件的中心沿軸排列。無法驗證的交疊、包圍形不推測。
inline bool regional_match(const structure::Node& node, const geo::Strokes& strokes,
                           const geo::Paths& paths, std::size_t& offset) {
    if (node.leaf()) {
        const auto it = strokes.find(node.symbol);
        if (it == strokes.end()) return false;
        for (const auto& stroke : it->second.sampled) {
            const char direction = geo::direction(stroke);
            if (direction == '?' || offset == paths.size() || geo::direction(paths[offset++]) != direction)
                return false;
        }
        return true;
    }
    if (!structure::axis(node.symbol)) return false;
    std::optional<double> previous;
    for (const auto& child : node.children) {
        const auto start = offset;
        if (!regional_match(child, strokes, paths, offset) || start == offset) return false;
        const auto box = structure::bounds(paths, start, offset);
        const double position = node.symbol == U'⿰' ? box.left + box.right : -(box.low + box.top);
        if (previous && *previous >= position) return false;
        previous = position;
    }
    return true;
}

inline void reconcile_region(RuleData& data, const RuleData& variants, const geo::Strokes& strokes) {
    for (const auto& [form, expressions] : variants.ids) {
        const auto glyph = strokes.find(form);
        if (glyph == strokes.end() || data.roots.count(form) || data.components.count(form)) continue;
        const auto& paths = glyph->second.sampled;
        auto matches = [&](const std::optional<structure::Node>& tree) {
            std::size_t offset = 0;
            return tree && !tree->leaf() && regional_match(*tree, strokes, paths, offset) && offset == paths.size();
        };
        const auto local = data.ids.find(form);
        if (local != data.ids.end() && std::any_of(local->second.begin(), local->second.end(),
                [&](const auto& expr) { return matches(structure::parse(expr)); }))
            continue;
        std::map<structure::Node, std::u32string> choices;
        for (const auto& expr : expressions) {
            auto tree = structure::parse(expr);
            if (matches(tree)) choices.emplace(std::move(*tree), expr);
        }
        if (choices.size() == 1) data.ids[form] = {choices.begin()->second};
    }
}

inline Derivations full_rules(const Scope& scope, const fs::path& directory, const fs::path& inputs,
                              Section target = Section::traditional) {
    require(target != Section::tw_simplified, "expected native section");
    const char region = target == Section::traditional ? 'T' : target == Section::simplified ? 'G' : 'J';
    const auto graphics = region == 'T' ? "animcjk-5bcfade/graphicsZhHant.txt"
                        : region == 'G' ? "graphics-bddc96d.txt" : "animcjk-5bcfade/graphicsJa.txt";
    RuleData data, variants;
    load_inventory(data, directory, true, region);
    load_ids(data, inputs / "ids.txt", region, region == 'T' ? nullptr : &variants);
    load_widths(data, inputs / "Unihan_IRGSources.txt", region);
    const auto strokes = geo::load_strokes(inputs / graphics);
    reconcile_region(data, variants, strokes);
    refine_endings(data, strokes);
    load_regional_roots(data, directory, region);
    std::u32string roots;
    for (const auto& entry : data.roots) roots += entry.first;
    const geo::Segmenter segments(strokes, roots);
    StructureReader reader(data, {}, &strokes, &segments);
    // Derive stable provenance from the shape, never from its in-memory ID.
    std::map<char32_t, std::string> fragment_ids;
    for (const auto& [shape, id] : data.fragments) {
        std::string name = "fragment";
        for (auto part : shape) name += "." + std::to_string(static_cast<unsigned>(part));
        fragment_ids.emplace(id, std::move(name));
    }
    Derivations rows;
    for (const auto& [section, form] : scope) {
        if (section != target) continue;
        // 假名等符號也可能是部件。地區模式交回非漢字產生器，保留獨立數字。
        if (target != Section::traditional && form < 0x3400 && !data.numerals.count(form)) continue;
        const auto reading = reader.read(form);
        const auto found = strokes.find(form);
        const auto code = found == strokes.end()
            ? full_code(data, {}, form, reading.parts, reading.terminal)
            : full_code(data, {}, form, reading.parts, reading.terminal, found->second.original.back(),
                        geo::whole_relation(found->second.original, geo::tail(found->second.sampled)));
        if (code.empty()) continue;
        rows.push_back({section, code, form, section, form, Kind::primary, Origin::native, "full.structure"});
        for (auto part : reading.parts) {
            auto it = fragment_ids.find(part);
            if (it != fragment_ids.end())
                rows.push_back({section, code, form, section, form, Kind::primary, Origin::native, it->second});
        }
        for (auto component : reading.used_components) {
            rows.push_back({section, code, form, section, form, Kind::primary, Origin::native,
                            "component." + std::to_string(static_cast<unsigned>(component))});
        }
    }
    return rows;
}

inline void generate_full(const Scope& scope, const fs::path& directory,
                          const fs::path& inputs, const fs::path& output) {
    auto rows = full_rules(scope, directory, inputs);
    finalize(rows, scope, {}, {});
    write_tables(output, rows);
}

} // namespace liukai::engine
