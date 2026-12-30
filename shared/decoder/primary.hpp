#pragma once
#include "formula.hpp"
#include "terminal.hpp"
#include <utility>

namespace liukai::formula {

inline std::string primary(std::string_view roots,
                           char declared, char component, char stroke, bool enclosing_root,
                           const std::vector<Point>& last_path = {}, char observed = '?') {
    // An enclosing root closes last. A box inferred only from the geometry
    // is a stroke observation and must not override a known ending.
    if (roots.size() >= 3) return compose(roots, 0);
    if (enclosing_root) return compose(roots, 'o');
    constexpr std::string_view endings = "aeijklnopxy";
    for (char tail : {declared, component})
        if (endings.find(tail) != endings.npos) return compose(roots, tail);
    const auto tail = terminal(last_path, stroke, observed);
    return endings.find(tail) == endings.npos ? std::string{} : compose(roots, tail);
}

// Keep the original entry point for the standalone decoder controls.
inline std::string primary(char32_t form, std::string_view roots,
                           char declared, char component, char stroke, bool enclosing_root,
                           const std::vector<Point>& last_path = {}, char observed = '?') {
    constexpr std::pair<char32_t, char> numerals[] = {
#include "engine/data/roots_numerals.inc"
    };
    for (const auto& [number, key] : numerals)
        if (form == number) return std::string(1, key);
    return primary(roots, declared, component, stroke, enclosing_root, last_path, observed);
}

} // namespace liukai::formula
