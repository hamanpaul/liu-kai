#ifndef BOSHIAMY_KEYBOARD_MODES_HPP
#define BOSHIAMY_KEYBOARD_MODES_HPP

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace boshiamy {

// These flags are independent host-facing modes; toggling them has no effect
// on an input engine's composition or buffer.
class KeyboardModes {
public:
    bool english() const noexcept { return english_; }
    bool fullwidth() const noexcept { return fullwidth_; }

    void set_english(bool value) noexcept { english_ = value; }
    void set_fullwidth(bool value) noexcept { fullwidth_ = value; }
    void toggle_english() noexcept { english_ = !english_; }
    void toggle_fullwidth() noexcept { fullwidth_ = !fullwidth_; }

private:
    bool english_ = false;
    bool fullwidth_ = false;
};

// Interpret a virtual key using a US keyboard layout. Shift+Caps XOR controls
// letters; Shift selects the upper symbol for the number row and OEM keys.
inline std::optional<char> printable_ascii(int key, bool shift, bool caps) noexcept {
    // Windows virtual-key values, spelled out to keep this header usable by
    // portable tests and by hosts that do not include windows.h.
    struct Row {
        int first;
        std::string_view plain, shifted;
    };
    static constexpr Row rows[] = {
        {0x20, " ", " "},
        {0x30, "0123456789", ")!@#$%^&*("},
        {0x60, "0123456789*+,-./", "0123456789*+,-./"}, // Numeric keypad.
        {0xba, ";=,-./`", ":+<_>?~"},
        {0xdb, "[\\]'", "{|}\""},
        {0xe2, "<", ">"},
    };
    if (key >= 'A' && key <= 'Z') return static_cast<char>(shift != caps ? key : key + ('a' - 'A'));
    for (const auto& row : rows) {
        const auto index = static_cast<std::size_t>(key - row.first);
        if (index < row.plain.size()) return (shift ? row.shifted : row.plain)[index];
    }
    return std::nullopt;
}

// Map printable ASCII to Unicode fullwidth forms (U+3000 for space and
// U+FF01..U+FF5E for ASCII 0x21..0x7E). Unsupported keys return an empty string.
inline std::string fullwidth_utf8(int key, bool shift, bool caps) {
    const auto ascii = printable_ascii(key, shift, caps);
    if (!ascii) return {};
    const unsigned code = *ascii == ' ' ? 0x3000 : 0xff01 + *ascii - 0x21;
    return {static_cast<char>(0xe0 | (code >> 12)), static_cast<char>(0x80 | ((code >> 6) & 0x3f)),
            static_cast<char>(0x80 | (code & 0x3f))};
}

} // namespace boshiamy

#endif
