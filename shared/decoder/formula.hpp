#pragma once
#include <string>
#include <string_view>

namespace liukai::formula {

// A root sequence follows writing order. A '?' denotes an unresolved component.
// Only material in the omitted middle of a long sequence may remain unknown.
inline std::string compose(std::string_view roots, char last, bool numeral = false) {
    if (roots.empty()) return {};
    std::string key(roots.substr(0, 3));
    if (roots.size() > 3) key.push_back(roots.back());
    if (!numeral && key.size() < 3) key.push_back(last);
    for (char c : key) if (c < 'a' || c > 'z') return {};
    return key;
}

// Try a structural reading of exactly one component. Truncation and completion
// apply to the entire glyph, never to its individual parts.
inline std::string expand(std::string_view roots, std::size_t position,
                          std::string_view parts, char last) {
    if (position >= roots.size() || parts.size() < 2) return {};
    if (position >= 3 && position + 1 != roots.size()) return {};
    std::string rebuilt(roots);
    rebuilt.replace(position, 1, parts);
    return compose(rebuilt, last);
}

} // namespace liukai::formula
