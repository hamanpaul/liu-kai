#pragma once
#include "formula.hpp"
#include "terminal.hpp"

namespace liukai::formula {

// A numeral is exempt only as the whole written form. A root with the
// same key inside another glyph still requires ordinary completion.
inline std::string primary(char32_t form, std::string_view roots,
                           char declared, char component, char stroke, bool enclosing_root,
                           const std::vector<Point>& last_path = {}, char observed = '?') {
    constexpr std::u32string_view numbers = U"〇一二三四五六七八九十";
    constexpr std::string_view keys = "oersfwlcbkj";
    static_assert(numbers.size() == keys.size());
    const auto pos = numbers.find(form);
    if (pos != numbers.npos) return std::string(1, keys[pos]);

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

} // namespace liukai::formula
