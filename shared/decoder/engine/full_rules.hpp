#pragma once

#include "inputs.hpp"
#include "structure.hpp"
#include "tail.hpp"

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

inline Derivations full_rules(const Scope& scope, const fs::path& directory, const fs::path& inputs) {
    RuleData data;
    load_inventory(data, directory, true);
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
    for (const auto& [section, form] : scope) {
        if (section != Section::traditional) continue;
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
