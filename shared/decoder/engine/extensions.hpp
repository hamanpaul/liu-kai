#pragma once

#include "conversion.hpp"
#include "full_rules.hpp"

namespace liukai::engine {

inline fs::path extension_confidence_path(const fs::path& table) {
    auto filename = table.stem();
    filename += "-confidence.tsv";
    return table.parent_path() / filename;
}

namespace extension_detail {

using Evidence = std::map<std::pair<Section, char32_t>, std::set<std::string>>;

inline void load_extra_ids(RuleData& data, const fs::path& inputs) {
    for (char block : std::string_view("GHIJ")) {
        const auto filename = std::string("IDS-UCS-Ext-") + block + ".txt";
        std::ifstream in(inputs / "chise-705448f" / filename, std::ios::binary);
        require(in.is_open(), "missing CHISE extension IDS");
        std::string line;
        while (std::getline(in, line)) {
            if (line.compare(0, 2, "U+") != 0) continue;
            if (line.back() == '\r') line.pop_back();
            const auto row = fields(line);
            require(row.size() >= 3, "invalid CHISE IDS row");
            const auto form = scalar(row[1]);
            require(conversion_detail::codepoint(row[0]) == form, "invalid CHISE IDS scalar");
            const auto& expression = row[2];
            if (expression.empty() || expression == row[1] || expression.find('&') != expression.npos) continue;
            auto parts = decode_utf8(expression);
            if (structure::parse(parts))
                data.ids.try_emplace(form, std::vector<std::u32string>{std::move(parts)});
        }
        require(in.eof() && !in.bad(), "invalid CHISE extension IDS file");
    }
}

inline std::string code(const RuleData& data, const geo::Strokes& strokes, char32_t form,
                        const Reading& reading) {
    const auto found = strokes.find(form);
    if (found == strokes.end()) return full_code(data, {}, form, reading.parts, reading.terminal);
    const auto& glyph = found->second;
    return full_code(data, {}, form, reading.parts, reading.terminal, glyph.original.back(),
                     geo::whole_relation(glyph.original, geo::tail(glyph.sampled)));
}

inline std::set<char32_t> components(const Reading& reading) {
    auto used = reading.used_components;
    used.insert(reading.parts.begin(), reading.parts.end());
    if (reading.terminal) used.insert(reading.terminal);
    return used;
}

inline Derivations native(Section section, char region, const fs::path& graphics, const fs::path& data_dir,
                          const fs::path& inputs, const std::set<char32_t>& enrolled,
                          const Derivations& release, Evidence& evidence) {
    RuleData data, variants;
    load_inventory(data, data_dir, true, region);
    load_ids(data, inputs / "ids.txt", region, region == 'T' ? nullptr : &variants);
    load_widths(data, inputs / "Unihan_IRGSources.txt", region);
    const auto strokes = geo::load_strokes(inputs / graphics);
    reconcile_region(data, variants, strokes);
    refine_endings(data, strokes);
    load_regional_roots(data, data_dir, region);
    std::u32string roots;
    for (const auto& entry : data.roots) roots += entry.first;
    const geo::Segmenter segments(strokes, roots);
    std::set<char32_t> observed;
    {
        StructureReader reader(data, {}, &strokes, &segments);
        std::set<char32_t> checked;
        for (const auto& row : release) {
            if (row.section != section || row.kind != Kind::primary || row.rule_id != "full.structure" ||
                !checked.insert(row.text).second) continue;
            const auto reading = reader.read(row.text);
            require(code(data, strokes, row.text, reading) == row.code, "extension evidence differs from native primary");
            const auto used = components(reading);
            observed.insert(used.begin(), used.end());
        }
        // An unknown interior shape may disappear when a long code is truncated.
        observed.erase(U'?');
    }
    load_extra_ids(data, inputs);
    StructureReader reader(data, {}, &strokes, &segments);
    std::map<char32_t, std::string> fragments;
    for (const auto& [shape, id] : data.fragments) {
        std::string label = "[";
        for (auto part : shape) label += encode_utf8(part);
        fragments.emplace(id, label + "]");
    }

    Derivations rows;
    for (const auto& entry : data.ids) {
        const auto form = entry.first;
        if (!han_form(form) || enrolled.count(form)) continue;
        const auto reading = reader.read(form);
        auto candidate = code(data, strokes, form, reading);
        if (candidate.empty()) continue;
        auto& unseen = evidence[{section, form}];
        for (auto part : components(reading)) {
            if (observed.count(part)) continue;
            const auto fragment = fragments.find(part);
            unseen.insert(fragment != fragments.end() ? fragment->second : encode_utf8(part));
        }
        rows.push_back({section, std::move(candidate), form, section, form, Kind::primary, Origin::native,
                        "full.structure"});
    }
    return rows;
}

} // namespace extension_detail

inline void write_extensions(const fs::path& table, const Scope& scope, const fs::path& data,
                             const fs::path& inputs, const Derivations& release) {
    using namespace extension_detail;
    std::set<char32_t> enrolled;
    for (const auto& entry : scope) enrolled.insert(entry.second);
    Evidence evidence;
    auto traditional = native(Section::traditional, 'T', "animcjk-5bcfade/graphicsZhHant.txt",
                              data, inputs, enrolled, release, evidence);
    auto simplified = native(Section::simplified, 'G', "graphics-bddc96d.txt",
                             data, inputs, enrolled, release, evidence);
    auto japanese = native(Section::japanese, 'J', "animcjk-5bcfade/graphicsJa.txt",
                           data, inputs, enrolled, release, evidence);
    Scope converted_scope;
    for (const auto* mode : {&traditional, &simplified})
        for (const auto& row : *mode) converted_scope.emplace(Section::tw_simplified, row.text);
    const auto variants_file = inputs / "Unihan_Variants.txt";
    const auto mappings = conversion_detail::read_simplified_variants(variants_file);
    for (const auto& row : traditional) {
        const auto found = mappings.find(row.text);
        if (found == mappings.end()) continue;
        for (auto target : found->second)
            if (han_form(target) && !enrolled.count(target)) converted_scope.emplace(Section::tw_simplified, target);
    }
    auto converted = generate_tw_simplified(traditional, simplified, converted_scope, variants_file);
    std::map<Key, std::set<std::string>> candidates;
    for (const auto* mode : {&traditional, &simplified, &converted, &japanese}) {
        for (const auto& row : *mode) {
            require(valid_code(row.code), "invalid extension code");
            auto& unseen = candidates[row_key(row)];
            const auto& parts = evidence.at({row.input_section, row.input_form});
            unseen.insert(parts.begin(), parts.end());
        }
    }
    if (table.has_parent_path()) fs::create_directories(table.parent_path());
    std::ofstream rows(table, std::ios::binary), confidence(extension_confidence_path(table), std::ios::binary);
    rows.exceptions(std::ios::badbit | std::ios::failbit);
    confidence.exceptions(std::ios::badbit | std::ios::failbit);
    rows << "section\tcode\ttext\n";
    confidence << "section\tcode\ttext\tconfidence\tunverified_components\n";
    for (const auto& [key, unseen] : candidates) {
        const auto& [section, code, form] = key;
        const auto prefix = std::string(sections.at(static_cast<unsigned>(section))) + '\t' + code +
                            '\t' + encode_utf8(form);
        rows << prefix << '\n';
        confidence << prefix << '\t' << (unseen.empty() ? "observed" : "unverified") << '\t';
        const char* separator = "";
        for (const auto& part : unseen) {
            confidence << separator << part;
            separator = " ";
        }
        confidence << '\n';
    }
    rows.close();
    confidence.close();
}

} // namespace liukai::engine
