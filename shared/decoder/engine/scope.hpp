#pragma once

#include "types.hpp"
#include <array>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace liukai::engine {
namespace scope_detail {

inline constexpr std::array<std::string_view, 4> section_names{
    "TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE",
};

inline Section parse_section(std::string_view field) {
    for (std::size_t i = 0; i < section_names.size(); ++i) {
        if (field == section_names[i]) return static_cast<Section>(i);
    }
    throw std::runtime_error("無效的模式");
}

inline char32_t parse_scalar(std::string_view field) {
    if (field.empty()) throw std::runtime_error("文字欄空白");
    const auto first = static_cast<unsigned char>(field.front());
    std::size_t length = 1;
    char32_t scalar = first;
    char32_t minimum = 0;
    if (first >= 0xf0) {
        length = 4;
        scalar = first & 0x07;
        minimum = 0x10000;
    } else if (first >= 0xe0) {
        length = 3;
        scalar = first & 0x0f;
        minimum = 0x800;
    } else if (first >= 0xc0) {
        length = 2;
        scalar = first & 0x1f;
        minimum = 0x80;
    }
    if (field.size() != length || (first >= 0x80 && first < 0xc2) || first > 0xf4) {
        throw std::runtime_error("文字欄必須是單一 UTF-8 純量");
    }
    for (std::size_t i = 1; i < length; ++i) {
        const auto byte = static_cast<unsigned char>(field[i]);
        if ((byte & 0xc0) != 0x80) throw std::runtime_error("無效的 UTF-8 接續位元組");
        scalar = (scalar << 6) | (byte & 0x3f);
    }
    if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff) ||
        scalar == U'\0' || scalar == U'\t' || scalar == U'\r' || scalar == U'\n') {
        throw std::runtime_error("文字欄含無效或禁用的純量");
    }
    return scalar;
}

} // namespace scope_detail

inline Scope load_scope(const std::filesystem::path& scope_file) {
    std::ifstream input(scope_file, std::ios::binary);
    if (!input) throw std::runtime_error("無法開啟 scope.tsv");
    std::string line;
    if (!std::getline(input, line) || line != "section\ttext") {
        throw std::runtime_error("scope.tsv 欄名應為 section、text");
    }

    Scope scope;
    std::size_t line_number = 1;
    while (std::getline(input, line)) {
        ++line_number;
        try {
            const auto separator = line.find('\t');
            if (separator == std::string::npos) throw std::runtime_error("缺少欄間 Tab");
            const std::string_view row(line);
            const auto section = scope_detail::parse_section(row.substr(0, separator));
            const auto scalar = scope_detail::parse_scalar(row.substr(separator + 1));
            if (!scope.emplace(section, scalar).second) throw std::runtime_error("重複的模式與字形");
        } catch (const std::runtime_error& error) {
            throw std::runtime_error("scope.tsv 第 " + std::to_string(line_number) + " 列：" + error.what());
        }
    }
    if (input.bad()) throw std::runtime_error("讀取 scope.tsv 失敗");
    return scope;
}

} // namespace liukai::engine
