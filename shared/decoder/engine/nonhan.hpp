#pragma once

#include "types.hpp"
#include <string_view>

namespace liukai::engine {
namespace nonhan_detail {

// 按 Unicode 假名字母的順序列出訓令式音節。星號標示小字。
inline constexpr std::string_view kana_letters[]{
    "*a", "a", "*i", "i", "*u", "u", "*e", "e", "*o", "o",
    "ka", "ga", "ki", "gi", "ku", "gu", "ke", "ge", "ko", "go",
    "sa", "za", "si", "zi", "su", "zu", "se", "ze", "so", "zo",
    "ta", "da", "ti", "di", "*tu", "tu", "du", "te", "de", "to", "do",
    "na", "ni", "nu", "ne", "no",
    "ha", "ba", "pa", "hi", "bi", "pi", "hu", "bu", "pu", "he", "be", "pe", "ho", "bo", "po",
    "ma", "mi", "mu", "me", "mo",
    "*ya", "ya", "*yu", "yu", "*yo", "yo",
    "ra", "ri", "ru", "re", "ro",
    "*wa", "wa", "wi", "we", "wo", "n", "vu", "*ka", "*ke",
};
static_assert(sizeof(kana_letters) / sizeof(*kana_letters) == 0x3096 - 0x3041 + 1);

inline constexpr std::string_view circled_kana[]{
    "a", "i", "u", "e", "o",
    "ka", "ki", "ku", "ke", "ko", "sa", "si", "su", "se", "so", "ta", "ti", "tu", "te", "to",
    "na", "ni", "nu", "ne", "no", "ha", "hi", "hu", "he", "ho", "ma", "mi", "mu", "me", "mo",
    "ya", "yu", "yo", "ra", "ri", "ru", "re", "ro", "wa", "wi", "we", "wo",
};
static_assert(sizeof(circled_kana) / sizeof(*circled_kana) == 0x32fe - 0x32d0 + 1);

// Unicode 注音字母名的拉丁轉寫，依碼位排列。
inline constexpr std::string_view bopomofo_letters[]{
    "b", "p", "m", "f", "d", "t", "n", "l", "g", "k", "h", "j", "q", "x",
    "zh", "ch", "sh", "r", "z", "c", "s",
    "a", "o", "e", "eh", "ai", "ei", "au", "ou", "an", "en", "ang", "eng", "er",
    "i", "u", "iu", "v", "ng", "gn",
};
static_assert(sizeof(bopomofo_letters) / sizeof(*bopomofo_letters) == 0x312c - 0x3105 + 1);

inline void append(Derivations& output, Section section, char32_t scalar,
                   std::string code, Kind kind, const char* rule) {
    output.push_back({section, std::move(code), scalar, section, scalar, kind, Origin::native, rule});
}

inline void kana(Derivations& output, Section section, char32_t scalar, std::string_view entry, char suffix) {
    const bool small = entry.front() == '*';
    if (small) entry.remove_prefix(1);
    const auto emit = [&](std::string_view reading, const char* rule) {
        append(output, section, scalar, std::string(reading) + suffix, Kind::kana, rule);
    };
    if (small && entry.front() == 'k') {
        // k 行小字保留小字碼，並接受計數和地名用法的濁音。
        const auto voiced = "g" + std::string(entry.substr(1));
        emit(std::string(entry) + 'v', "kana.small");
        emit(voiced, "kana.small-k-voicing");
        emit(voiced + 'v', "kana.small-k-voicing");
        return;
    }

    emit(entry, "kana.romanization");
    constexpr std::pair<std::string_view, std::string_view> hepburn[]{
        {"si", "shi"}, {"zi", "ji"}, {"ti", "chi"}, {"tu", "tsu"}, {"hu", "fu"},
    };
    for (const auto& [systematic, reading] : hepburn) {
        if (entry == systematic) emit(reading, "kana.hepburn");
    }
    if (entry == "si") emit("ci", "kana.sibilant-alias");
    if (small) emit(std::string(entry) + 'v', "kana.small");
    if (entry == "u") {
        emit("wu", "kana.glide");
        if (small) emit("wuv", "kana.small-glide");
    }
    if (entry == "wi" || entry == "we" || entry == "wo") {
        emit(entry.substr(1), "kana.historical");
    }
    if (entry.front() == 'r') emit("l" + std::string(entry.substr(1)), "kana.lateral");

    if (entry == "di" || entry == "du") {
        // 保留 d 行的原拼法，也接受現代同音的 z 行拼法。
        const auto voiced = "z" + std::string(entry.substr(1));
        emit(voiced, "kana.voiced-homophone");
        emit(voiced + 'v', "kana.voiced-disambiguation");
        if (entry == "di") emit("ji", "kana.hepburn");
    }
    if (entry == "ha" || entry == "he") emit(entry == "ha" ? "wa" : "e", "kana.particle");
    if (entry == "n") {
        for (const auto reading : {"nn", "m", "ng", "mn"}) emit(reading, "kana.syllabic-nasal");
    }
    if (small && entry == "tu") {
        for (const auto consonant : {'k', 's', 't'}) emit(std::string(2, consonant), "kana.gemination");
        emit(std::string(1, entry.front()) + 'v', "kana.gemination-short");
    }
}

inline void bopomofo(Derivations& output, Section section, char32_t scalar, std::string_view entry) {
    const auto emit = [&](std::string_view reading, const char* rule) {
        append(output, section, scalar, "," + std::string(reading), Kind::bopomofo, rule);
    };
    emit(entry, "bopomofo.romanization");
    constexpr std::pair<std::string_view, std::string_view> pinyin[]{
        {"eh", "e"}, {"au", "ao"}, {"i", "yi"}, {"u", "wu"}, {"iu", "yu"},
    };
    for (const auto& [name, reading] : pinyin) {
        if (entry == name) emit(reading, "bopomofo.pinyin");
    }
    if (entry == "i" || entry == "u") emit(entry == "i" ? "y" : "w", "bopomofo.glide");
    if (entry == "zh" || entry == "ch" || entry == "sh" || entry == "j") {
        emit(std::string(entry) + 'i', "bopomofo.apical-transcription");
    }
    if (entry == "er") {
        emit("r", "bopomofo.rhotic");
        emit(std::string(entry.substr(0, entry.size() - 1)) + 'l', "bopomofo.lateral");
    }
    if (entry == "z" || entry == "c") emit(entry == "z" ? "tz" : "ts", "bopomofo.affricate");
}

} // namespace nonhan_detail

inline Derivations generate_nonhan(const Scope& scope) {
    using namespace nonhan_detail;
    constexpr std::string_view voiced_katakana[]{"va", "vi", "ve", "vo"};
    Derivations output;
    for (const auto& [section, scalar] : scope) {
        if (0x3041 <= scalar && scalar <= 0x3096) {
            kana(output, section, scalar, kana_letters[scalar - 0x3041], ',');
        } else if (0x30a1 <= scalar && scalar <= 0x30f6) {
            kana(output, section, scalar, kana_letters[scalar - 0x30a1], '.');
        } else if (0x30f7 <= scalar && scalar <= 0x30fa) {
            kana(output, section, scalar, voiced_katakana[scalar - 0x30f7], '.');
        } else if (0x32d0 <= scalar && scalar <= 0x32fe) {
            const auto stem = circled_kana[scalar - 0x32d0];
            append(output, section, scalar, ",o" + std::string(stem) + (stem.size() == 1 ? "." : ""),
                   Kind::kana, "kana.circled");
        } else if (0x3105 <= scalar && scalar <= 0x312c) {
            bopomofo(output, section, scalar, bopomofo_letters[scalar - 0x3105]);
        }
    }
    return output;
}

} // namespace liukai::engine
