#pragma once

#include "shortcuts.hpp"
#include "structure.hpp"
#include "tail.hpp"
#include "variants.hpp"

namespace liukai::engine {

// An observed crossing on a whole root applies equally when that root
// occurs at the end of a compound. Do not infer it from a partial stroke.
inline void refine_endings(RuleData& data, const geo::Strokes& strokes) {
    for (const auto& [root, glyph] : strokes) {
        // A fixed tail may deliberately leave the closing frame unmarked,
        // allowing the inside root to supply the completion key.
        if (!data.roots.count(root) || data.fixed_endings.count(root)) continue;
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

// In the complete mode, kana and punctuation belong to the non-Han
// generator even if a sign also occurs in the root inventory.
inline bool han_form(char32_t c) {
    return (0x3400 <= c && c <= 0x4dbf) || (0x4e00 <= c && c <= 0x9fff) ||
           (0xf900 <= c && c <= 0xfaff) || (0x20000 <= c && c <= 0x2ee5f) ||
           (0x2f800 <= c && c <= 0x2fa1f) || (0x30000 <= c && c <= 0x3347f);
}

inline Derivations full_rules(const Scope& scope, const fs::path& directory, const fs::path& inputs,
                              bool with_shortcuts = false) {
    RuleData data;
    load_inventory(data, directory, true);
    const auto rules = with_shortcuts ? load_shortcuts(directory, data, scope) : ShortcutRules{};
    const auto common = with_shortcuts ? common_big5(inputs / "Unihan_OtherMappings.txt") : std::set<char32_t>{};
    load_ids(data, inputs / "ids.txt", 'T');
    load_widths(data, inputs / "Unihan_IRGSources.txt", 'T');
    const auto strokes = geo::load_strokes(inputs / "animcjk-5bcfade/graphicsZhHant.txt");
    refine_endings(data, strokes);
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
    std::size_t styled = 0;
    for (const auto& entry : scope) {
        const auto section = entry.first;
        const auto form = entry.second;
        if (section != Section::traditional || (with_shortcuts && !han_form(form))) continue;
        const auto reading = reader.read(form);
        const auto found = strokes.find(form);
        const auto observed = found == strokes.end() ? '?' :
            geo::whole_relation(found->second.original, geo::tail(found->second.sampled));
        const auto compose = [&](std::u32string_view parts) {
            if (found == strokes.end()) return full_code(data, {}, form, parts, reading.terminal);
            return full_code(data, {}, form, parts, reading.terminal, found->second.original.back(), observed);
        };
        const auto code = compose(reading.parts);
        if (code.empty()) continue;
        rows.push_back({section, code, form, section, form, Kind::primary, Origin::native, "full.structure"});
        if (with_shortcuts) {
            const auto parts = data.numerals.count(form) ? std::u32string_view(&form, 1)
                                                         : std::u32string_view(reading.parts);
            const auto last = compose(parts.substr(parts.size() - 1));
            append_shortcuts(rows, rules, data, form, parts, code, last.size() == 2 ? last.back() : '?',
                             common.count(form) != 0, reading.used_components);
            styled += rules.styles.count(form);
        }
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
    require(styled == rules.styles.size(), "shortcut without primary reading");
    if (with_shortcuts) append_variant_readings(rows, scope, inputs, common);
    return rows;
}

inline void generate_full(const Scope& scope, const fs::path& directory,
                          const fs::path& inputs, const fs::path& output) {
    auto rows = full_rules(scope, directory, inputs);
    finalize(rows, scope, {}, {});
    write_tables(output, rows);
}

} // namespace liukai::engine
