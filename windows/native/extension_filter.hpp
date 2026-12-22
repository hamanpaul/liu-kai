#ifndef BOSHIAMY_EXTENSION_FILTER_HPP
#define BOSHIAMY_EXTENSION_FILTER_HPP
#include "utf8.hpp"

namespace boshiamy::extension_filter {
// CJK Unified Ideographs Extensions A to D. Malformed bytes are skipped singly.
inline bool contains_extension_han(std::string_view text) {
    for (std::size_t at = 0; at < text.size();) {
        std::size_t next = at;
        char32_t cp = 0;
        if (!decode_utf8_scalar(text, next, cp)) { ++at; continue; }
        if ((cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x20000 && cp <= 0x2A6DF) ||
            (cp >= 0x2A700 && cp <= 0x2B81F)) return true;
        at = next;
    }
    return false;
}
} // namespace boshiamy::extension_filter
#endif
