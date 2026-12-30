#pragma once

#include "conversion.hpp"
#include "full_rules.hpp"
#include <iterator>

namespace liukai::engine {

inline void collect_excluded(Derivations& overflow, const Derivations& rows, const Exceptions& exclusions) {
    for (const auto& row : rows)
        if (han_form(row.text) && exclusions.count(row_key(row))) overflow.push_back(row);
}

inline void filter_overflow(Derivations& overflow, const Derivations& rows) {
    std::set<Key> first_layer;
    std::map<std::pair<Section, std::string>, std::size_t> counts;
    for (const auto& row : rows)
        if (first_layer.emplace(row_key(row)).second) ++counts[{row.section, row.code}];
    overflow.erase(std::remove_if(overflow.begin(), overflow.end(), [&](const Derivation& row) {
        if (first_layer.count(row_key(row))) return true;
        if (row.code.size() < 2 || counts.count({row.section, row.code})) return false;
        const auto assist = std::string_view("vrsfwlcb").find(row.code.back());
        if (assist == std::string_view::npos) return false;
        const auto base = counts.find({row.section, row.code.substr(0, row.code.size() - 1)});
        return base != counts.end() && base->second > assist + 1;
    }), overflow.end());
}

inline Derivations append_release(Derivations& rows, const Scope& scope, const fs::path& data,
                                  const fs::path& inputs, const Exceptions& exclusions, const Exceptions& literals) {
    Derivations extra_traditional, extra_simplified, overflow;
    const auto native_han = [&](Section section, Derivations& extra) {
        auto result = full_rules(scope, data, inputs, section,
                                 section == Section::traditional || fs::exists(data / "mappings.tsv"), &extra);
        const auto han_only = [section](const Exceptions& entries) {
            Exceptions filtered;
            for (const auto& entry : entries)
                if (std::get<0>(entry.first) == section && han_form(std::get<2>(entry.first)))
                    filtered.insert(entry);
            return filtered;
        };
        const auto excluded = han_only(exclusions);
        collect_excluded(extra, result, excluded);
        finalize(result, scope, excluded, han_only(literals));
        return result;
    };
    auto traditional = native_han(Section::traditional, extra_traditional);
    auto simplified = native_han(Section::simplified, extra_simplified);
    auto japanese = native_han(Section::japanese, overflow);
    const auto variants = inputs / "Unihan_Variants.txt";
    auto converted = generate_tw_simplified(traditional, simplified, scope, variants);
    const auto remaining = [](const Exceptions& entries, bool han) {
        Exceptions filtered;
        for (const auto& entry : entries) {
            const auto& [section, code, form] = entry.first;
            if (han_form(form) == han && (!han || section == Section::tw_simplified))
                filtered.insert(entry);
        }
        return filtered;
    };
    finalize(rows, scope, remaining(exclusions, false), remaining(literals, false));
    const auto excluded_converted = remaining(exclusions, true);
    collect_excluded(overflow, converted, excluded_converted);
    finalize(converted, scope, excluded_converted, remaining(literals, true));

    // Convert with both donor layers, keeping new donor sources only.
    // A native selection key does not reserve the same spelling in another mode.
    auto wide_traditional = traditional;
    auto wide_simplified = simplified;
    std::set<Key> extra_keys;
    for (const auto& row : extra_traditional) extra_keys.emplace(row_key(row));
    for (const auto& row : extra_simplified) extra_keys.emplace(row_key(row));
    wide_traditional.insert(wide_traditional.end(), extra_traditional.begin(), extra_traditional.end());
    wide_simplified.insert(wide_simplified.end(), extra_simplified.begin(), extra_simplified.end());
    auto wide_converted = generate_tw_simplified(wide_traditional, wide_simplified, scope, variants);
    for (auto& row : wide_converted)
        if (extra_keys.count({row.input_section, row.code, row.input_form}))
            overflow.push_back(std::move(row));
    for (auto* mode : {&extra_traditional, &extra_simplified})
        overflow.insert(overflow.end(), std::make_move_iterator(mode->begin()), std::make_move_iterator(mode->end()));

    for (auto* mode : {&traditional, &simplified, &converted, &japanese})
        rows.insert(rows.end(), std::make_move_iterator(mode->begin()), std::make_move_iterator(mode->end()));
    finalize(rows, scope, {}, {});
    filter_overflow(overflow, rows);
    finalize(overflow, scope, {}, {});
    return overflow;
}

} // namespace liukai::engine
