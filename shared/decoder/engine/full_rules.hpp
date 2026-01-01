#pragma once

#include "shortcuts.hpp"
#include "recoveries.hpp"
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

using PrimaryCodes = std::map<char32_t, std::string>;

using ReviewedCodes = std::map<char32_t, std::set<std::string>>;

// Local keys are bracketed roots for reviewed readings only. They must not
// change the primary inventory, segmentation, or ordinary fragment IDs.
inline ReviewedCodes load_reviewed(RuleData& data, const fs::path& dir, char region,
                                   ShortcutRules* rules = nullptr) {
    ReviewedCodes alternate;
    const auto file = dir / "components-reviewed.tsv";
    if (!fs::exists(file)) return alternate;
    RuleData local;
    local.roots = data.roots;
    local.endings = data.endings;
    local.fragments = data.fragments;
    local.numerals = data.numerals;
    read_tsv(file, "component\tparts\tmodes\tuse", [&](const auto& row) {
        const auto& modes = row[2];
        require(modes == "T" || modes == "G" || modes == "J" || modes == "TG" ||
                modes == "TJ" || modes == "GJ" || modes == "TGJ", "invalid reviewed modes");
        if (modes.find(region) == modes.npos) return;
        if (row[3] == "key") {
            const auto shape = decode_utf8(row[0]);
            const auto id = static_cast<char32_t>(0x110000 + local.fragments.size());
            require(!shape.empty() && shape.find_first_of(U"[]") == shape.npos &&
                    row[1].size() == 1 && row[1][0] >= 'a' && row[1][0] <= 'z' &&
                    local.fragments.emplace(shape, id).second &&
                    local.roots.emplace(id, row[1][0]).second, "invalid reviewed key");
            return;
        }
        if (row[3] == "span") {
            const auto from = root_sequence(data, row[0]);
            const auto parts = root_sequence(local, row[1]);
            require(parts.size() > 1 && parts != from, "invalid reviewed span");
            if (!rules) return;
            std::string keys, id = parts.size() < from.size() ? "shortcut.span" : "alt.span";
            for (auto part : from) id += "." + std::to_string(static_cast<unsigned>(part));
            for (auto part : parts) keys += local.roots.at(part);
            const auto kind = parts.size() < from.size() ? Kind::shortcut : Kind::alternate;
            const auto ending = tail::lookup(local.endings, parts.back());
            rules->by_first[from.front()].push_back({from, keys, id, kind, ending, "any", {},
                Big5Class::all, 0, Application::independent, {}});
            return;
        }
        if (row[3] == "subtree") {
            const auto tree = decode_utf8(row[0]);
            const auto node = structure::parse(tree);
            const auto parts = root_sequence(data, row[1]);
            require(node && !node->leaf() && parts.size() > 1 &&
                    data.subtree_cuts.emplace(tree, parts).second, "invalid reviewed subtree");
            return;
        }
        const auto c = scalar(row[0]);
        const auto parts = root_sequence(row[3] == "alternate" ? local : data, row[1], c);
        require(han_form(c) && parts.size() > 1, "invalid reviewed component");
        if (row[3] == "alternate") {
            // A second reading has no stroke trace of its own. Use the
            // declared root endings, before refining the primary reading.
            const auto code = full_code(local, {}, c, parts, 0);
            require(valid_code(code) && alternate[c].insert(code).second, "invalid reviewed alternative");
        } else {
            require(row[3] == "part" && !data.roots.count(c) && data.components.emplace(c, parts).second,
                    "invalid or duplicate reviewed component");
        }
    });
    return alternate;
}

// Native generation and extension evidence must resolve the same primary.
inline auto prepare_native(RuleData& data, const fs::path& dir, char region, const geo::Strokes& strokes,
                           ShortcutRules* rules = nullptr) {
    auto alternatives = load_reviewed(data, dir, region, rules);
    refine_endings(data, strokes);
    load_regional_roots(data, dir, region);
    return alternatives;
}

// A donor reads only structural primaries, never another region's alternatives.
// Each call releases its stroke data and structure cache before the next region.
inline PrimaryCodes read_primaries(const Scope& scope, const fs::path& directory, const fs::path& inputs,
                                   Section target, Derivations* output = nullptr, bool with_shortcuts = false,
                                   Derivations* overflow = nullptr, const recovery::Plan* recoveries = nullptr) {
    require(output || !with_shortcuts, "shortcuts require output");
    require(output || !recoveries, "recoveries require output");
    if (output && !with_shortcuts && target != Section::traditional)
        require(!fs::exists(directory / "readings.tsv"), "readings.tsv requires mappings.tsv");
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
    auto rules = with_shortcuts ? load_shortcuts(directory, data, scope, target) : ShortcutRules{};
    const auto common = with_shortcuts ? common_big5(inputs / "Unihan_OtherMappings.txt") : std::set<char32_t>{};
    // The standalone S3 probe must match its isolated shared inventory even
    // when invoked directly on a directory containing native supplements.
    const bool native = with_shortcuts || !output || target != Section::traditional;
    const auto reviewed = native ? prepare_native(data, directory, region, strokes, &rules) : ReviewedCodes{};
    if (!native) refine_endings(data, strokes);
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
    PrimaryCodes codes;
    std::size_t styled = 0, listed = 0, alternatives = 0;
    std::size_t recovered = 0;
    for (const auto& entry : scope) {
        const auto section = entry.first;
        const auto form = entry.second;
        if (section != target || ((with_shortcuts || target != Section::traditional) && !han_form(form))) continue;
        const auto reading = reader.read(form);
        const auto found = strokes.find(form);
        const auto observed = found == strokes.end() ? '?' :
            geo::whole_relation(found->second.original, geo::tail(found->second.sampled));
        const auto compose = [&](std::u32string_view parts) {
            if (found == strokes.end()) return full_code(data, {}, form, parts, reading.terminal);
            return full_code(data, {}, form, parts, reading.terminal, found->second.original.back(), observed);
        };
        const auto code = compose(reading.parts);
        if (recoveries) {
            const auto selected = recoveries->local.find(entry);
            if (selected != recoveries->local.end()) {
                for (const auto& [destination, method] : selected->second) {
                    auto candidate = recovery::code(data, reader, reading, recoveries->mandarin, form, code, method);
                    require(!candidate.empty(), "recovery method does not match form");
                    const bool self = destination == Section::tw_simplified;
                    output->push_back({destination, std::move(candidate), form, section, form, Kind::shortcut,
                                       self ? Origin::self : Origin::native,
                                       (self ? "shortcut.recover.tw-self." : "shortcut.recover.") + method});
                }
                ++recovered;
            }
        }
        if (code.empty()) continue;
        if (!output || (with_shortcuts && target != Section::traditional)) codes.emplace(form, code);
        if (!output) continue;
        auto& rows = *output;
        rows.push_back({section, code, form, section, form, Kind::primary, Origin::native, "full.structure"});
        if (auto alt = reviewed.find(form); alt != reviewed.end()) {
            for (const auto& extra : alt->second) {
                require(extra != code, "redundant reviewed alternative");
                rows.push_back({section, extra, form, section, form, Kind::alternate, Origin::native,
                                "alt.reviewed." + std::to_string(static_cast<unsigned>(form))});
            }
            ++alternatives;
        }
        if (with_shortcuts) {
            const auto parts = data.numerals.count(form) ? std::u32string_view(&form, 1)
                                                         : std::u32string_view(reading.parts);
            const auto last = compose(parts.substr(parts.size() - 1));
            append_shortcuts(rows, rules, data, form, parts, code, last.size() == 2 ? last.back() : '?',
                             common.count(form) != 0, reading.used_components, overflow);
            append_projections(rows, rules, data, reader, form, reading, code);
            append_root_cut(overflow, rules, data, reader, form, reading, code);
            styled += rules.styles.count(form);
            listed += rules.readings.count(form) + rules.projections.count(form);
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
    require(!output || alternatives == reviewed.size(), "reviewed alternative without primary reading");
    require(listed == rules.readings.size() + rules.projections.size(), "reading without primary reading");
    if (recoveries)
        require(recovered == static_cast<std::size_t>(std::count_if(recoveries->local.begin(), recoveries->local.end(),
                [target](const auto& entry) { return entry.first.first == target; })), "recovery without Han reading");
    if (with_shortcuts && target != Section::simplified)
        append_variant_readings(*output, scope, inputs, common, target);
    return codes;
}

inline Derivations full_rules(const Scope& scope, const fs::path& directory, const fs::path& inputs,
                              Section target = Section::traditional, bool with_shortcuts = false,
                              Derivations* overflow = nullptr, const recovery::Plan* recoveries = nullptr) {
    Derivations rows;
    const auto local = read_primaries(scope, directory, inputs, target, &rows, with_shortcuts, overflow, recoveries);
    if (!with_shortcuts || target == Section::traditional) return rows;

    const auto donor = [&](Section region) {
        Scope shared;
        for (const auto& [mode, form] : scope)
            if (mode == target && han_form(form) && scope.count({region, form})) shared.emplace(region, form);
        return shared.empty() ? PrimaryCodes{} : read_primaries(shared, directory, inputs, region);
    };
    const auto traditional = donor(Section::traditional);
    const auto simplified = target == Section::japanese ? donor(Section::simplified) : PrimaryCodes{};
    for (const auto& entry : scope) {
        if (entry.first != target) continue;
        const auto form = entry.second;
        const auto get = [form](const PrimaryCodes& codes) -> std::string_view {
            const auto it = codes.find(form);
            return it == codes.end() ? std::string_view{} : std::string_view(it->second);
        };
        const auto own = get(local), t = get(traditional), g = get(simplified);
        const auto add = [&](std::string_view code, const char* rule) {
            if (!code.empty() && code != own)
                rows.push_back({target, std::string(code), form, target, form,
                                Kind::alternate, Origin::native, rule});
        };
        if (target == Section::simplified) {
            add(t, "alt.region.T");
            continue;
        }
        // For Japanese, a final-key-only difference needs agreement from both readers.
        const auto differs = [own](std::string_view code) {
            return !code.empty() && (own.empty() || own.substr(0, own.size() - 1) != code.substr(0, code.size() - 1));
        };
        if (differs(t)) add(t, "alt.region.T");
        if (differs(g)) add(g, "alt.region.G");
        if (t == g && !differs(t)) add(t, "alt.region.TG");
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
