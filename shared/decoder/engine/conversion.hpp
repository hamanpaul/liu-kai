#pragma once

#include "table.hpp"
#include <charconv>
#include <sstream>

namespace liukai::engine {

namespace conversion_detail {

inline constexpr std::size_t short_code_limit = 2;

inline char32_t codepoint(std::string_view token) {
    require(token.size() >= 6 && token.size() <= 8 && token.substr(0, 2) == "U+",
            "invalid Unihan code point");
    unsigned value = 0;
    const auto end = token.data() + token.size();
    const auto parsed = std::from_chars(token.data() + 2, end, value, 16);
    require(parsed.ec == std::errc{} && parsed.ptr == end && value && unicode_scalar(value),
            "invalid Unihan code point");
    return value;
}

inline std::map<char32_t, std::set<char32_t>> read_simplified_variants(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::map<char32_t, std::set<char32_t>> variants;
    std::size_t line_number = 0;
    try {
        require(in.is_open(), "cannot open file");
        std::string line;
        while (std::getline(in, line)) {
            ++line_number;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line.front() == '#') continue;
            const auto row = fields(line);
            require(row.size() == 3 && !row[1].empty() && !row[2].empty(), "invalid Unihan row");
            const auto source = codepoint(row[0]);
            if (row[1] != "kSimplifiedVariant") continue;

            auto [entry, inserted] = variants.try_emplace(source);
            require(inserted, "duplicate kSimplifiedVariant row");
            std::istringstream targets(row[2]);
            for (std::string token; targets >> token;) {
                require(entry->second.insert(codepoint(token)).second, "duplicate kSimplifiedVariant target");
            }
            require(!entry->second.empty(), "missing kSimplifiedVariant target");
        }
        require(in.eof() && !in.bad(), "incomplete file");
    } catch (const std::exception& error) {
        throw std::runtime_error(path.filename().string() + ":" + std::to_string(line_number) +
                                 ": " + error.what());
    }
    return variants;
}

} // namespace conversion_detail

// 每個繁中來源只查一次映射，候選去重由 gen 統一處理。
inline Derivations generate_tw_simplified(const Derivations& traditional,
                                          const Derivations& simplified,
                                          const Scope& scope,
                                          const std::filesystem::path& unihan_variants) {
    const auto variants = conversion_detail::read_simplified_variants(unihan_variants);
    constexpr auto section = Section::tw_simplified;
    std::map<char32_t, std::set<std::string>> self_codes;
    std::map<char32_t, std::size_t> longest_self_code;
    for (const auto& source : simplified) {
        require(source.section == Section::simplified, "invalid simplified derivation");
        if (!scope.count({section, source.text})) continue;
        self_codes[source.text].insert(source.code);
        auto& length = longest_self_code[source.text];
        length = std::max(length, source.code.size());
    }
    const auto has_self_code = [&](char32_t text, const std::string& code) {
        const auto entry = self_codes.find(text);
        return entry != self_codes.end() && entry->second.count(code);
    };
    std::map<char32_t, std::set<std::string>> converted_codes;
    Derivations output;
    for (const auto& source : traditional) {
        require(source.section == Section::traditional, "invalid traditional derivation");
        const auto emit = [&](char32_t target) {
            if (!scope.count({section, target})) return;
            converted_codes[target].insert(source.code);
            const auto own = longest_self_code.find(target);
            if (own != longest_self_code.end() && !has_self_code(target, source.code)) {
                if (source.code.size() > conversion_detail::short_code_limit &&
                    own->second > conversion_detail::short_code_limit) return;
                if (source.kind == Kind::primary && own->second >= source.code.size()) return;
            }
            auto row = source;
            row.section = section;
            row.text = target;
            row.origin = Origin::converted;
            output.push_back(std::move(row));
        };
        const auto found = variants.find(source.text);
        if (found == variants.end()) {
            emit(source.text);
            continue;
        }
        std::vector<char32_t> targets;
        for (const auto target : found->second)
            if (scope.count({section, target})) targets.push_back(target);
        const bool has_preferred_target = found->second.count(source.text) ||
            std::any_of(targets.begin(), targets.end(), [&](char32_t target) {
                return has_self_code(target, source.code);
            });
        for (const auto target : targets) {
            if (targets.size() > 1 && has_preferred_target && target != source.text &&
                !has_self_code(target, source.code)) continue;
            emit(target);
        }
    }
    for (const auto& source : simplified) {
        if (!scope.count({section, source.text})) continue;
        const auto converted = converted_codes.find(source.text);
        if (converted != converted_codes.end() && !converted->second.count(source.code)) {
            if (source.code.size() <= conversion_detail::short_code_limit) continue;
            // A v extension cannot inherit a suppressed two-key self code.
            if (source.code.size() == conversion_detail::short_code_limit + 1 && source.code.back() == 'v') {
                const auto prefix = source.code.substr(0, conversion_detail::short_code_limit);
                if (has_self_code(source.text, prefix) && !converted->second.count(prefix)) continue;
            }
        }
        auto row = source;
        row.section = section;
        row.origin = Origin::self;
        output.push_back(std::move(row));
    }
    return output;
}

} // namespace liukai::engine
