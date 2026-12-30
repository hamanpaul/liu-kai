#pragma once

#include "conversion.hpp"
#include "inputs.hpp"

namespace liukai::engine {

inline std::set<char32_t> common_big5(const fs::path& path) {
    std::ifstream input(path);
    require(input.is_open(), "missing Unihan_OtherMappings.txt");
    std::set<char32_t> common;
    std::string line;
    while (std::getline(input, line)) {
        if (line.empty() || line[0] == '#' || line.find("\tkBigFive\t") == line.npos) continue;
        if (line.back() == '\r') line.pop_back();
        const auto row = fields(line);
        require(row.size() == 3 && row[1] == "kBigFive", "invalid kBigFive row");
        const auto form = conversion_detail::codepoint(row[0]);
        std::string_view value = row[2];
        if (!value.empty() && value.back() == '\'') value.remove_suffix(1);
        require(value.size() == 4, "invalid Big5 code");
        const auto code = unsigned_number(value, 16);
        if (code >= 0xa440 && code <= 0xc67e) common.insert(form);
    }
    require(input.eof() && !input.bad() && !common.empty(), "incomplete Big5 data");
    return common;
}

// One hop within one native inventory. Snapshot only structural
// primaries so an alias, shortcut or exception can never become a donor.
inline void append_variant_readings(Derivations& rows, const Scope& scope, const fs::path& inputs,
                                    const std::set<char32_t>& common, Section mode = Section::traditional) {
    const auto variants = conversion_detail::read_simplified_variants(inputs / "Unihan_Variants.txt");
    std::map<char32_t, std::string> primary;
    for (const auto& d : rows)
        if (d.section == mode && d.kind == Kind::primary && d.origin == Origin::native &&
            d.rule_id == "full.structure" && scope.count({mode, d.text}))
            primary.emplace(d.text, d.code);
    for (const auto& [form, forms] : variants) {
        if (!common.count(form) || !scope.count({mode, form})) continue;
        for (const auto donor : forms) {
            const auto key = primary.find(donor);
            if (common.count(donor) || key == primary.end()) continue;
            rows.push_back({mode, key->second, form, mode, form, Kind::alternate, Origin::native,
                            "alt.variant." + std::to_string(static_cast<unsigned>(donor))});
        }
    }
}

// The conversion table is directional. For reading a related character we
// accept either direction of an attested edge, but never compute its closure.
inline std::set<std::pair<char32_t, char32_t>> variant_edges(const fs::path& inputs) {
    std::ifstream input(inputs / "Unihan_Variants.txt");
    require(input.is_open(), "missing Unihan_Variants.txt");
    std::set<std::pair<char32_t, char32_t>> edges;
    std::string line;
    while (std::getline(input, line)) {
        if (line.empty() || line.front() == '#') continue;
        const auto row = fields(line);
        require(row.size() == 3, "invalid Unihan variant");
        const auto& type = row[1];
        if (type != "kTraditionalVariant" && type != "kSimplifiedVariant" &&
            type != "kSemanticVariant" && type != "kSpecializedSemanticVariant" &&
            type != "kZVariant") continue;
        const auto source = conversion_detail::codepoint(row[0]);
        std::istringstream targets(row[2]);
        for (std::string token; targets >> token;) {
            const auto target = conversion_detail::codepoint(token.substr(0, token.find('<')));
            if (source != target) edges.emplace(std::minmax(source, target));
        }
    }
    require(input.eof() && !input.bad(), "incomplete Unihan variants");
    // Some Japanese fields contain a publication year without a related
    // scalar. Only explicit U+ references are edges.
    for (const auto name : {"Unihan_OtherMappings.txt", "Unihan_IRGSources.txt"}) {
        std::ifstream stream(inputs / name);
        require(stream.is_open(), "missing Unihan mapping file");
        while (std::getline(stream, line)) {
            if (line.find("\tkJinmeiyoKanji\t") == line.npos &&
                line.find("\tkJoyoKanji\t") == line.npos &&
                line.find("\tkCompatibilityVariant\t") == line.npos) continue;
            const auto row = fields(line);
            require(row.size() == 3, "invalid Unihan mapping");
            const auto offset = row[2].find("U+");
            if (offset == row[2].npos) continue;
            const auto source = conversion_detail::codepoint(row[0]);
            const auto target = conversion_detail::codepoint(row[2].substr(offset));
            if (source != target) edges.emplace(std::minmax(source, target));
        }
        require(stream.eof() && !stream.bad(), "incomplete Unihan mappings");
    }
    return edges;
}

// Snapshot before any links or literals are appended. Preserve the supplying
// region and scalar in the rule id, including when conversion changes the text.
inline void append_linked_readings(const fs::path& file, const fs::path& inputs, const Scope& scope,
                                   const std::array<Derivations*, 4>& sections_out) {
    if (!fs::exists(file)) return;
    const auto edges = variant_edges(inputs);
    std::map<char32_t, std::set<std::pair<Section, std::string>>> snapshot;
    for (const auto* group : sections_out)
        for (const auto& row : *group)
            if (row.origin == Origin::native && row.section != Section::tw_simplified &&
                (row.kind == Kind::primary || row.kind == Kind::alternate || row.kind == Kind::shortcut) &&
                row.rule_id.rfind("alt.variant.", 0) != 0 && row.rule_id.rfind("alt.link.", 0) != 0 &&
                row.rule_id.rfind("alt.region.", 0) != 0 && row.rule_id.rfind("shortcut.recover.", 0) != 0)
                snapshot[row.text].emplace(row.section, row.code);
    std::set<std::tuple<Section, char32_t, char32_t>> seen;
    read_tsv(file, "section\ttext\tdonor\tsource", [&](const auto& row) {
        const auto target = section_of(row[0]);
        const auto form = scalar(row[1]), donor = scalar(row[2]);
        const bool regional = row[3] == "region";
        require((form == donor) == regional && scope.count({target, form}) && snapshot.count(donor),
                "invalid variant link");
        require(regional || row[3] == "reviewed" || (row[3] == "unihan" && edges.count(std::minmax(form, donor))),
                "unverified variant link");
        require(seen.emplace(target, form, donor).second, "duplicate variant link");
        auto& output = *sections_out.at(static_cast<unsigned>(target));
        const auto start = output.size();
        for (const auto& [region, code] : snapshot.at(donor)) {
            if (regional && region == target) continue;
            const auto id = "alt.link." + std::string(sections.at(static_cast<unsigned>(region))) + "." +
                            std::to_string(static_cast<unsigned>(donor));
            output.push_back({target, code, form, target, form, Kind::alternate, Origin::native, id});
        }
        require(output.size() != start, "no independent donor reading");
    });
}

} // namespace liukai::engine
