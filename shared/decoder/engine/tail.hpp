#pragma once

#include "../primary.hpp"
#include "rule_data.hpp"

namespace liukai::engine {

namespace tail {

inline char lookup(const std::map<char32_t, char>& table, char32_t root) {
    const auto it = table.find(root);
    return it == table.end() ? '?' : it->second;
}

// Rule 2. Leave unknowns in place until compose selects the required roots.
inline std::string truncate(RuleSet rules, std::string_view keys) {
    if (keys.size() > 4 && !rules.enabled(2)) return {};
    return formula::compose(keys, 0);
}

// Rule 3. Only a whole numeral is exempt. A structural terminal (e.g. a
// closing frame) takes precedence over the last root and stroke geometry.
inline std::string complete(const RuleData& data, RuleSet rules, std::string_view keys,
                            bool numeral, char32_t terminal, char32_t last_root,
                            const std::vector<formula::Point>& last_path, char observed) {
    if (!rules.enabled(3)) return {};
    if (numeral) return formula::compose(keys, 0, true);
    return formula::primary(keys, lookup(data.endings, terminal), lookup(data.endings, last_root),
                            observed, false, last_path);
}

} // namespace tail

inline std::string full_code(const RuleData& data, RuleSet rules, char32_t form,
                             std::u32string_view parts, char32_t terminal,
                             const std::vector<formula::Point>& last_path = {}, char observed = '?') {
    const bool numeral = data.numerals.count(form) != 0;
    if (numeral) parts = std::u32string_view(&form, 1);
    if (parts.empty()) return {};
    std::string keys;
    keys.reserve(parts.size());
    for (char32_t part : parts) keys += tail::lookup(data.roots, part);
    if (keys.size() >= 3) return tail::truncate(rules, keys);
    return tail::complete(data, rules, keys, numeral, terminal, parts.back(), last_path, observed);
}

} // namespace liukai::engine
