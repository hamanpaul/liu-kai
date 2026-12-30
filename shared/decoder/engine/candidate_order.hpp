#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>

namespace liukai::engine {
namespace candidate_order_detail {

namespace fs = std::filesystem;

template <typename Number>
inline Number number(std::string_view field, int base = 10) {
    Number value{};
    const auto result = std::from_chars(field.data(), field.data() + field.size(), value, base);
    if (result.ec != std::errc{} || result.ptr != field.data() + field.size()) {
        throw std::runtime_error("無效的整數");
    }
    return value;
}

template <typename Read>
void read_unihan(const fs::path& path, std::string_view property, Read read) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("無法開啟 " + path.filename().string());
    std::string line;
    std::set<char32_t> seen;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.compare(0, 2, "U+") != 0) continue;
        const std::string_view row(line);
        const auto first = row.find('\t');
        if (first == row.npos) throw std::runtime_error("無效的 Unihan 資料");
        const auto second = row.find('\t', first + 1);
        if (row.substr(first + 1, second - first - 1) != property) continue;
        const auto scalar = number<std::uint32_t>(row.substr(2, first - 2), 16);
        if (second == row.npos || scalar > 0x10ffff || (0xd800 <= scalar && scalar <= 0xdfff) ||
            !seen.emplace(scalar).second) {
            throw std::runtime_error("無效或重複的 Unihan 欄位");
        }
        read(scalar, row.substr(second + 1));
    }
    if (input.bad()) throw std::runtime_error(path.filename().string() + " 讀取失敗");
}

enum class Category { common, secondary, other_han, symbol, hiragana, katakana };

inline bool between(char32_t scalar, char32_t first, char32_t last) {
    return first <= scalar && scalar <= last;
}

inline Category category(char32_t scalar, const std::map<char32_t, Category>& big5) {
    const auto found = big5.find(scalar);
    if (found != big5.end()) return found->second;
    if (between(scalar, 0x3400, 0x4dbf) || between(scalar, 0x4e00, 0x9fff) ||
        between(scalar, 0xf900, 0xfaff) || between(scalar, 0x20000, 0x2fa1f) ||
        between(scalar, 0x30000, 0x33479)) {
        return Category::other_han;
    }
    if (between(scalar, 0x3041, 0x309f)) return Category::hiragana;
    if (between(scalar, 0x30a1, 0x30ff) || between(scalar, 0x31f0, 0x31ff) ||
        between(scalar, 0x32d0, 0x32fe)) {
        return Category::katakana;
    }
    return Category::symbol;
}

} // namespace candidate_order_detail

inline bool alphabetic_code(std::string_view code) {
    return code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == code.npos;
}

using CodeLengths = std::map<char32_t, std::size_t>;

inline void record_code_length(CodeLengths& longest, std::string_view code, char32_t text) {
    if (!alphabetic_code(code)) return;
    auto& length = longest[text];
    length = std::max(length, code.size());
}

class CandidateOrder {
public:
    explicit CandidateOrder(const std::filesystem::path& inputs) {
        using namespace candidate_order_detail;
        read_unihan(inputs / "Unihan_OtherMappings.txt", "kBigFive", [&](char32_t scalar, std::string_view value) {
            if (!value.empty() && value.back() == '\'') value.remove_suffix(1);
            const auto code = number<unsigned>(value, 16);
            const auto lead = code >> 8;
            if ((lead >= 0xa4 && lead <= 0xc6) || (lead >= 0xc9 && lead <= 0xf9)) {
                big5.emplace(scalar, lead <= 0xc6 ? Category::common : Category::secondary);
            }
        });

        read_unihan(inputs / "Unihan_Readings.txt", "kHanyuPinlu", [&](char32_t scalar, std::string_view value) {
            std::int64_t total = 0;
            while (!value.empty()) {
                const auto left = value.find('(');
                const auto right = value.find(')');
                if (left == value.npos || right == value.npos || right <= left + 1) {
                    throw std::runtime_error("無效的 kHanyuPinlu 字頻");
                }
                total += number<std::uint32_t>(value.substr(left + 1, right - left - 1));
                value.remove_prefix(right + 1);
                const auto next = value.find_first_not_of(' ');
                if (next == value.npos) break;
                value.remove_prefix(next);
            }
            frequencies.emplace(scalar, total);
        });
    }

    auto rank_for(std::string_view code, const CodeLengths& longest) const {
        const bool alphabetic = alphabetic_code(code);
        return [this, &longest, alphabetic, code_length = code.size()](char32_t text) {
            using namespace candidate_order_detail;
            const auto type = category(text, big5);
            const auto length = longest.find(text);
            const bool has_longer = alphabetic && type <= Category::other_han &&
                length != longest.end() && length->second > code_length;
            const auto freq = frequencies.find(text);
            return std::make_tuple(type, has_longer, freq == frequencies.end() ? 0 : -freq->second, text);
        };
    }

private:
    std::map<char32_t, candidate_order_detail::Category> big5;
    std::map<char32_t, std::int64_t> frequencies;
};

} // namespace liukai::engine
