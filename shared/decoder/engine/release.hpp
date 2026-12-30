#pragma once

#include "conversion.hpp"
#include "full_rules.hpp"
#include <iterator>

namespace liukai::engine {

inline void append_release(Derivations& rows, const Scope& scope, const fs::path& data,
                           const fs::path& inputs, const Exceptions& exclusions, const Exceptions& literals) {
    const auto native_han = [&](Section section) {
        auto result = full_rules(scope, data, inputs, section,
                                 section == Section::traditional || fs::exists(data / "mappings.tsv"));
        const auto han_only = [section](const Exceptions& entries) {
            Exceptions filtered;
            for (const auto& entry : entries)
                if (std::get<0>(entry.first) == section && han_form(std::get<2>(entry.first)))
                    filtered.insert(entry);
            return filtered;
        };
        finalize(result, scope, han_only(exclusions), han_only(literals));
        return result;
    };
    auto traditional = native_han(Section::traditional);
    auto simplified = native_han(Section::simplified);
    auto japanese = native_han(Section::japanese);
    auto converted = generate_tw_simplified(traditional, simplified, scope, inputs / "Unihan_Variants.txt");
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
    finalize(converted, scope, remaining(exclusions, true), remaining(literals, true));
    for (auto* mode : {&traditional, &simplified, &converted, &japanese})
        rows.insert(rows.end(), std::make_move_iterator(mode->begin()), std::make_move_iterator(mode->end()));
    finalize(rows, scope, {}, {});
}

} // namespace liukai::engine
