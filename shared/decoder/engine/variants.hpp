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

// One hop within the traditional inventory. Snapshot only structural
// primaries so an alias, shortcut or exception can never become a donor.
inline void append_variant_readings(Derivations& rows, const Scope& scope, const fs::path& inputs) {
    constexpr auto mode = Section::traditional;
    const auto common = common_big5(inputs / "Unihan_OtherMappings.txt");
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

} // namespace liukai::engine
