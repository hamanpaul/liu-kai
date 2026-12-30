#pragma once

#include "types.hpp"
#include "utf8.hpp"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <tuple>

namespace liukai::engine {

namespace fs = std::filesystem;
inline constexpr std::array<std::string_view, 4> sections{
    "TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE"};
inline constexpr std::array<std::string_view, 6> kinds{
    "primary", "alternate", "shortcut", "kana", "bopomofo", "literal"};
inline constexpr std::array<std::string_view, 3> origins{"native", "converted", "self"};

inline void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

inline Section section_of(std::string_view name) {
    const auto it = std::find(sections.begin(), sections.end(), name);
    require(it != sections.end(), "invalid section");
    return static_cast<Section>(it - sections.begin());
}

inline char32_t scalar(std::string_view field) {
    auto chars = decode_utf8(field);
    require(chars.size() == 1 && chars[0] && chars[0] != U'\t' &&
            chars[0] != U'\r' && chars[0] != U'\n', "invalid text");
    return chars[0];
}

inline bool valid_code(std::string_view s) {
    return !s.empty() && s.size() <= 4 && s.find_first_not_of("',.[]abcdefghijklmnopqrstuvwxyz") == s.npos;
}

inline bool identifier(std::string_view s) {
    return !s.empty() && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == s.npos;
}

inline std::vector<std::string> fields(const std::string& row) {
    std::vector<std::string> result;
    std::size_t pos = 0;
    for (;;) {
        auto end = row.find('\t', pos);
        result.push_back(row.substr(pos, end - pos));
        if (end == row.npos) return result;
        pos = end + 1;
    }
}

template<class Consumer>
void read_tsv(const fs::path& file, std::string_view header, Consumer consume) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    const auto count = 1u + std::count(header.begin(), header.end(), '\t');
    std::size_t number = 0;
    try {
        require(in.is_open(), "cannot open file");
        while (std::getline(in, line)) {
            ++number;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (number == 1) { require(line == header, "wrong header"); continue; }
            auto values = fields(line);
            require(values.size() == static_cast<std::size_t>(count), "wrong field count");
            consume(values);
        }
        require(number && in.eof() && !in.bad(), "incomplete file");
    } catch (const std::exception& e) {
        throw std::runtime_error(file.filename().string() + ":" + std::to_string(number) + ": " + e.what());
    }
}

using Key = std::tuple<Section, std::string, char32_t>;
using Exceptions = std::map<Key, std::string>;

inline Exceptions read_exceptions(const fs::path& file, const Scope& scope) {
    Exceptions result;
    if (!fs::exists(file)) return result;  // No user-approved list for this stage yet.
    read_tsv(file, "section\tcode\ttext\treason", [&](const auto& row) {
        auto section = section_of(row[0]);
        auto text = scalar(row[2]);
        require(scope.count({section, text}), "exception outside scope");
        require(valid_code(row[1]) && identifier(row[3]), "invalid exception");
        require(result.emplace(Key{section, row[1], text}, row[3]).second, "duplicate exception");
    });
    return result;
}

inline auto row_key(const Derivation& d) {
    return std::tie(d.section, d.code, d.text);
}

inline auto source_key(const Derivation& d) {
    return std::tie(d.section, d.code, d.text, d.input_section, d.input_form, d.kind, d.origin, d.rule_id);
}

inline void finalize(Derivations& rows, const Scope& scope, const Exceptions& exclude,
                     const Exceptions& literal) {
    std::set<Key> generated;
    std::map<std::pair<Section, char32_t>, std::string> primary;
    for (const auto& d : rows) {
        require(scope.count({d.section, d.text}), "candidate outside scope");
        require(valid_code(d.code) && identifier(d.rule_id), "invalid derivation");
        if (d.origin == Origin::native)
            require(d.section == d.input_section && d.text == d.input_form, "invalid native source");
        if (d.kind == Kind::primary) {
            auto it = primary.emplace(std::make_pair(d.input_section, d.input_form), d.code).first;
            require(it->second == d.code, "multiple primary codes");
        }
        generated.emplace(row_key(d));
    }
    for (const auto& entry : exclude) {
        require(!literal.count(entry.first), "conflicting exception lists");
        require(generated.count(entry.first), "stale exclusion");
    }
    rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto& d) {
        return exclude.count(row_key(d));
    }), rows.end());
    for (const auto& [key, reason] : literal) {
        require(!generated.count(key), "redundant literal");
        const auto& [section, code, text] = key;
        rows.push_back({section, code, text, section, text, Kind::literal, Origin::native, "literal." + reason});
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return source_key(a) < source_key(b); });
    rows.erase(std::unique(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return source_key(a) == source_key(b);
    }), rows.end());
}

inline void write_tables(const fs::path& output, const Derivations& rows, const std::string& prefix = {}) {
    fs::create_directories(output);
    std::ofstream table(output / (prefix + "rows.tsv"), std::ios::binary);
    std::ofstream sources(output / (prefix + "sources.tsv"), std::ios::binary);
    table.exceptions(std::ios::badbit | std::ios::failbit);
    sources.exceptions(std::ios::badbit | std::ios::failbit);
    table << "section\tcode\ttext\n";
    sources << "section\tcode\ttext\tinput_section\tinput_form\tkind\torigin\trule_id\n";
    const Derivation* previous = nullptr;
    for (const auto& d : rows) {
        auto key = std::string(sections.at(static_cast<unsigned>(d.section))) + '\t' + d.code + '\t' + encode_utf8(d.text);
        if (!previous || row_key(*previous) != row_key(d)) table << key << '\n';
        sources << key << '\t' << sections.at(static_cast<unsigned>(d.input_section)) << '\t'
                << encode_utf8(d.input_form) << '\t' << kinds.at(static_cast<unsigned>(d.kind)) << '\t'
                << origins.at(static_cast<unsigned>(d.origin)) << '\t' << d.rule_id << '\n';
        previous = &d;
    }
    sources.close();
    table.close();
}

} // namespace liukai::engine
