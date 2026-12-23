#ifndef BOSHIAMY_CP950_HPP
#define BOSHIAMY_CP950_HPP
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "utf8.hpp"
#include <bitset>
#include <memory>

namespace boshiamy {
// Text whose every character survives UTF-16 -> CP950 -> UTF-16 unchanged.
// Only characters CP950 can decode to qualify, so one bulk decode finds them.
inline bool cp950_roundtrips(std::string_view text) {
    static const auto eligible = [] {
        auto set = std::make_unique<std::bitset<0x10000>>();
        const auto check = [&](const char* bytes, int size) {
            wchar_t decoded[2], again[2];
            char encoded[4];
            BOOL replaced = FALSE;
            const int units = MultiByteToWideChar(950, MB_ERR_INVALID_CHARS, bytes, size, decoded, 2);
            if (units != 1) return;
            const int length = WideCharToMultiByte(950, WC_NO_BEST_FIT_CHARS, decoded, 1, encoded, 4, nullptr, &replaced);
            if (length > 0 && !replaced &&
                MultiByteToWideChar(950, MB_ERR_INVALID_CHARS, encoded, length, again, 2) == 1 && again[0] == decoded[0])
                set->set(decoded[0]);
        };
        for (int lead = 0; lead < 256; ++lead) {
            const char single = static_cast<char>(lead);
            check(&single, 1);
            if (IsDBCSLeadByteEx(950, static_cast<BYTE>(lead)))
                for (int trail = 0x40; trail < 0xff; ++trail) {
                    const char pair[2] = {single, static_cast<char>(trail)};
                    check(pair, 2);
                }
        }
        return set;
    }();
    char32_t scalar = 0;
    for (std::size_t at = 0; at < text.size();)
        if (!decode_utf8_scalar(text, at, scalar) || scalar > 0xffff || !eligible->test(scalar)) return false;
    return !text.empty();
}
} // namespace boshiamy
#endif
