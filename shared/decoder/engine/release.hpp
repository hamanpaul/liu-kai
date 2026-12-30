#pragma once

#include "candidate_order.hpp"
#include "conversion.hpp"
#include "full_rules.hpp"
#include <iterator>

namespace liukai::engine {

inline void collect_excluded(Derivations& overflow, const Derivations& rows, const Exceptions& exclusions) {
    for (const auto& row : rows)
        if (han_form(row.text) && exclusions.count(row_key(row))) overflow.push_back(row);
}

using CodeCounts = std::map<std::pair<Section, std::string>, std::size_t>;

inline CodeCounts filter_overflow(Derivations& overflow, const Derivations& rows) {
    std::set<Key> first_layer;
    CodeCounts counts;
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
    return counts;
}

inline Derivations limit_overflow(Derivations& overflow, const Derivations& rows, const CodeCounts& counts,
                                  const fs::path& inputs) {
    constexpr std::size_t max_candidates = 20;
    std::array<CodeLengths, sections.size()> longest;
    // Measure longer codes before trimming any group to preserve existing ranks.
    for (const auto* layer : std::array<const Derivations*, 2>{&rows, &overflow})
        for (const auto& row : *layer)
            record_code_length(longest[static_cast<std::size_t>(row.section)], row.code, row.text);

    const CandidateOrder order(inputs);
    Derivations limited;
    for (auto group = overflow.begin(); group != overflow.end();) {
        const auto section = group->section;
        const auto code = group->code;
        const auto end = std::find_if(group, overflow.end(), [&](const Derivation& row) {
            return row.section != section || row.code != code;
        });
        const auto first = counts.find({section, code});
        const auto used = first == counts.end() ? 0 : first->second;
        if (used < max_candidates) {
            const auto rank = order.rank_for(code, longest[static_cast<std::size_t>(section)]);
            std::stable_sort(group, end, [&](const Derivation& a, const Derivation& b) {
                return rank(a.text) < rank(b.text);
            });
            auto kept_end = group;
            for (std::size_t kept = used; kept < max_candidates && kept_end != end; ++kept) {
                const auto text = kept_end->text;
                kept_end = std::find_if(kept_end, end, [text](const Derivation& row) { return row.text != text; });
            }
            limited.insert(limited.end(), std::make_move_iterator(group), std::make_move_iterator(kept_end));
        }
        group = end;
    }
    return limited;
}

inline Derivations append_release(Derivations& rows, const Scope& scope, const fs::path& data,
                                  const fs::path& inputs, const Exceptions& exclusions,
                                  const Exceptions& literals, const recovery::Plan& recoveries, bool emit_overflow) {
    Derivations extra_traditional, extra_simplified, converted, overflow;
    const auto native_han = [&](Section section, Derivations& extra) {
        return full_rules(scope, data, inputs, section,
                          section == Section::traditional || fs::exists(data / "mappings.tsv"),
                          emit_overflow ? &extra : nullptr, &recoveries);
    };
    auto traditional = native_han(Section::traditional, extra_traditional);
    auto simplified = native_han(Section::simplified, extra_simplified);
    auto japanese = native_han(Section::japanese, overflow);
    // Explicit TW self readings only apply in TW. They must not affect the native merge inputs.
    const auto tw = std::stable_partition(simplified.begin(), simplified.end(), [](const auto& row) {
        return row.section == Section::simplified;
    });
    converted.insert(converted.end(), std::make_move_iterator(tw), std::make_move_iterator(simplified.end()));
    simplified.erase(tw, simplified.end());
    // Link the direct readings once, before splitting the two layers.
    // Neither unlisted alternatives nor literals may enter the donor snapshot.
    append_linked_readings(data / "variant-links.tsv", inputs, scope,
                           {&traditional, &simplified, &converted, &japanese});
    const std::array groups{&traditional, &simplified, &converted, &japanese};
    recovery::append_readings(recoveries.cuts, groups, exclusions);
    recovery::append_readings(recoveries.donors, groups, exclusions);
    const auto finish = [&](Section section, Derivations& result, Derivations& extra) {
        const auto han_only = [section](const Exceptions& entries) {
            Exceptions filtered;
            for (const auto& entry : entries)
                if (std::get<0>(entry.first) == section && han_form(std::get<2>(entry.first)))
                    filtered.insert(entry);
            return filtered;
        };
        const auto excluded = han_only(exclusions);
        if (emit_overflow) collect_excluded(extra, result, excluded);
        finalize(result, scope, excluded, han_only(literals));
    };
    finish(Section::traditional, traditional, extra_traditional);
    finish(Section::simplified, simplified, extra_simplified);
    finish(Section::japanese, japanese, overflow);
    const auto variants = inputs / "Unihan_Variants.txt";
    auto merged = generate_tw_simplified(traditional, simplified, scope, variants);
    converted.insert(converted.end(), std::make_move_iterator(merged.begin()), std::make_move_iterator(merged.end()));
    finish(Section::tw_simplified, converted, overflow);
    const auto non_han = [](const Exceptions& entries) {
        Exceptions filtered;
        for (const auto& entry : entries)
            if (!han_form(std::get<2>(entry.first))) filtered.insert(entry);
        return filtered;
    };
    finalize(rows, scope, non_han(exclusions), non_han(literals));

    if (emit_overflow) {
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
    }

    for (auto* mode : {&traditional, &simplified, &converted, &japanese})
        rows.insert(rows.end(), std::make_move_iterator(mode->begin()), std::make_move_iterator(mode->end()));
    finalize(rows, scope, {}, {});
    if (!emit_overflow) return {};
    const auto counts = filter_overflow(overflow, rows);
    finalize(overflow, scope, {}, {});
    return limit_overflow(overflow, rows, counts, inputs);
}

} // namespace liukai::engine
