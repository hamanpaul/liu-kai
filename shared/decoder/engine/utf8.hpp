#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

namespace liukai::engine {

inline bool unicode_scalar(char32_t ch) {
    return ch <= 0x10ffff && !(ch >= 0xd800 && ch <= 0xdfff);
}

inline std::u32string decode_utf8(std::string_view s) {
    std::u32string out;
    for (std::size_t i = 0; i < s.size();) {
        const auto first = static_cast<unsigned char>(s[i++]);
        if (first < 0x80) { out += first; continue; }
        if (first < 0xc2 || first > 0xf4) throw std::runtime_error("invalid UTF-8 lead");
        const unsigned n = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        char32_t ch = first & (0x3f >> n);
        for (unsigned j = 0; j < n; ++j) {
            if (i == s.size() || (s[i] & 0xc0) != 0x80) throw std::runtime_error("invalid UTF-8 continuation");
            ch = (ch << 6) | (s[i++] & 0x3f);
        }
        if ((n == 2 && ch < 0x800) || (n == 3 && ch < 0x10000) || !unicode_scalar(ch))
            throw std::runtime_error("invalid UTF-8 scalar");
        out += ch;
    }
    return out;
}

inline std::string encode_utf8(char32_t ch) {
    if (!unicode_scalar(ch)) throw std::runtime_error("invalid scalar");
    if (ch < 0x80) return std::string(1, static_cast<char>(ch));
    const unsigned n = ch < 0x800 ? 1 : ch < 0x10000 ? 2 : 3;
    std::string out(n + 1, '\0');
    for (unsigned i = n; i > 0; --i) {
        out[i] = static_cast<char>(0x80 | (ch & 0x3f));
        ch >>= 6;
    }
    out[0] = static_cast<char>((n == 1 ? 0xc0 : n == 2 ? 0xe0 : 0xf0) | ch);
    return out;
}

} // namespace liukai::engine
