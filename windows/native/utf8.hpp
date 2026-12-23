#ifndef BOSHIAMY_UTF8_HPP
#define BOSHIAMY_UTF8_HPP
#include <cstddef>
#include <string_view>

namespace boshiamy {
// Strict decoder: overlong forms, surrogates and values past U+10FFFF fail.
inline bool decode_utf8_scalar(std::string_view text, std::size_t& at, char32_t& scalar) {
    if (at >= text.size()) return false;
    const auto lead = static_cast<unsigned char>(text[at++]);
    if (lead <= 0x7f) { scalar = lead; return true; }
    if (lead < 0xc2 || lead > 0xf4) return false;
    const std::size_t continuation = lead <= 0xdf ? 1 : lead <= 0xef ? 2 : 3;
    if (continuation > text.size() - at) return false;
    scalar = lead & (0x3f >> continuation);
    for (std::size_t index = 0; index < continuation; ++index) {
        const auto next = static_cast<unsigned char>(text[at++]);
        if ((next & 0xc0) != 0x80) return false;
        if (index == 0 && ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next > 0x9f) ||
                           (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next > 0x8f)))
            return false;
        scalar = (scalar << 6) | (next & 0x3f);
    }
    return true;
}

inline bool valid_utf8(std::string_view text) {
    char32_t scalar = 0;
    for (std::size_t at = 0; at < text.size();)
        if (!decode_utf8_scalar(text, at, scalar)) return false;
    return true;
}

inline bool one_utf8_scalar(std::string_view text) {
    std::size_t at = 0;
    char32_t scalar = 0;
    return decode_utf8_scalar(text, at, scalar) && at == text.size();
}
} // namespace boshiamy
#endif
