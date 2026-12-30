#pragma once

#include "inputs.hpp"
#include "tail.hpp"

namespace liukai::engine {

// S1 keeps a deliberately narrow baseline: an atomic root or a single
// complete IDS node whose children are roots. Do not approximate missing parts.
inline std::u32string direct_parts(const RuleData& data, char32_t form) {
    if (data.roots.count(form)) return {form};
    const auto it = data.ids.find(form);
    if (it == data.ids.end()) return {};
    for (const auto& expr : it->second) {
        const auto op = expr.front();
        if (op < U'⿰' || op > U'⿻') continue;
        if (expr.size() != (op == U'⿲' || op == U'⿳' ? 4u : 3u)) continue;
        auto children = expr.substr(1);
        if (std::all_of(children.begin(), children.end(), [&](auto c) { return data.roots.count(c); }))
            return children;
    }
    return {};
}

inline Derivations baseline(const Scope& scope, const fs::path& data_dir, const fs::path& inputs) {
    Derivations rows;
    for (const char region : {'T', 'G', 'J'}) {
        RuleData data;
        load_inventory(data, data_dir, false);
        load_ids(data, inputs / "ids.txt", region);
        for (const auto& [section, form] : scope) {
            const char local = section == Section::traditional ? 'T' : section == Section::japanese ? 'J' : 'G';
            if (region != local) continue;
            auto parts = direct_parts(data, form);
            auto code = full_code(data, {}, form, parts, 0);
            if (!code.empty())
                rows.push_back({section, code, form, section, form, Kind::primary, Origin::native,
                                parts.size() == 1 ? "baseline.root" : "baseline.ids"});
        }
    }
    return rows;
}

} // namespace liukai::engine
