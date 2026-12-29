#pragma once
#include "formula.hpp"

namespace liukai::formula {

// A numeral is exempt only as the whole written form. A root with the
// same key inside another glyph still requires ordinary completion.
inline std::string primary(char32_t form, std::string_view roots,
                           char declared, char component, char stroke, bool frame) {
    constexpr std::u32string_view numbers = U"〇一二三四五六七八九十";
    constexpr std::string_view keys = "oersfwlcbkj";
    static_assert(numbers.size() == keys.size());
    const auto pos = numbers.find(form);
    if (pos != numbers.npos) return std::string(1, keys[pos]);

    // Closing a frame is a shape, not just its final horizontal stroke.
    // An invalid annotation cannot suppress valid, independent evidence.
    if (roots.size() >= 3) return compose(roots, 0);
    if (frame) return compose(roots, 'o');
    constexpr std::string_view endings = "aeijklnopxy";
    for (char tail : {declared, component, stroke})
        if (endings.find(tail) != endings.npos) return compose(roots, tail);
    return {};
}

} // namespace liukai::formula
