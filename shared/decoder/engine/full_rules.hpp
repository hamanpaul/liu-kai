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

inline Derivations full_rules(const Scope& scope, const fs::path& directory, const fs::path& inputs,
                              Section target = Section::traditional) {
    require(target != Section::tw_simplified, "expected native section");
    const char region = target == Section::traditional ? 'T' : target == Section::simplified ? 'G' : 'J';
    const auto graphics = region == 'T' ? "animcjk-5bcfade/graphicsZhHant.txt"
                        : region == 'G' ? "graphics-bddc96d.txt" : "animcjk-5bcfade/graphicsJa.txt";
    RuleData data;
    load_inventory(data, directory, true, region);
    load_ids(data, inputs / "ids.txt", region);
    load_widths(data, inputs / "Unihan_IRGSources.txt", region);
    const auto strokes = geo::load_strokes(inputs / graphics);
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
