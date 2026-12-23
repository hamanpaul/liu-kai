#ifndef BOSHIAMY_ZHUYIN_KEYBOARD_HPP
#define BOSHIAMY_ZHUYIN_KEYBOARD_HPP
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace boshiamy::zhuyin {
// Standard layout; key N types the Nth symbol (three UTF-8 bytes each).
inline constexpr std::string_view keys = "1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-";
inline constexpr std::string_view symbols =
    "ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙㄧㄨㄩㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ";

inline char normalized(char key) { return key >= 'A' && key <= 'Z' ? static_cast<char>(key - 'A' + 'a') : key; }
inline bool is_tone(char key) { return key == '6' || key == '3' || key == '4' || key == '7'; }
inline bool has_tone(const std::string& input) { return std::any_of(input.begin(), input.end(), is_tone); }
inline bool is_symbol(char key) { return keys.find(normalized(key)) != keys.npos; }

// 0 initial, 1 medial, 2 final, 3 tone or unknown. ㄦ edits in the initial
// slot on the official keyboard; that is not a phonological claim.
inline int category(char key) {
    const auto at = keys.find(normalized(key));
    return at == keys.npos ? 3 : at < 21 || at == 36 ? 0 : at < 24 ? 1 : 2;
}
inline std::string_view symbol(char key) {
    switch (key = normalized(key)) {
    case ' ': return "ˉ";
    case '6': return "ˊ";
    case '3': return "ˇ";
    case '4': return "ˋ";
    case '7': return "˙";
    default: {
        const auto at = keys.find(key);
        return at == keys.npos ? std::string_view{} : symbols.substr(at * 3, 3);
    }
    }
}

// Keeps the editable keys in initial/medial/final/tone order; a later key of
// the same category replaces the earlier one.
inline std::string append_canonical(std::string input, char key) {
    key = normalized(key);
    if (!is_symbol(key) && !is_tone(key)) return input;
    const auto at = std::find_if(input.begin(), input.end(), [&](char old) { return category(old) >= category(key); });
    if (at != input.end() && category(*at) == category(key)) *at = key;
    else input.insert(at, key);
    return input;
}

inline std::string display(std::string input) {
    std::stable_sort(input.begin(), input.end(), [](char a, char b) { return category(a) < category(b); });
    std::string result;
    for (char key : input) result += symbol(key);
    return result;
}

inline std::optional<std::string> reading(const std::string& input) {
    std::string result;
    int previous = -1;
    bool neutral = false;
    for (char key : input) {
        if (!is_symbol(key) && !is_tone(key)) return std::nullopt;
        if (category(key) <= previous) return std::nullopt;
        previous = category(key);
        if (key == '7') neutral = true;
        else result += symbol(key);
    }
    if (input.empty() || category(input.front()) == 3) return std::nullopt;
    return neutral ? "˙" + result : result;
}
} // namespace boshiamy::zhuyin
#endif
