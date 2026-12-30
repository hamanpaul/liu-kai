#pragma once

#include "rule_data.hpp"
#include "table.hpp"
#include <charconv>

namespace liukai::engine {

// Named roots and bracketed fragments have the same identity in component
// cuts and sequence substitutions. Never match by the root's key alone.
inline std::u32string root_sequence(const RuleData& data, std::string_view input, char32_t parent = 0) {
    const auto text = decode_utf8(input);
    std::u32string parts;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != U'[') {
            require(data.roots.count(text[i]) && text[i] != parent, "unknown or recursive root");
            parts += text[i];
            continue;
        }
        const auto end = text.find(U']', i + 1);
        require(end != text.npos, "unclosed fragment");
        const auto it = data.fragments.find(text.substr(i + 1, end - i - 1));
        require(it != data.fragments.end() && it->first.find(parent) == it->first.npos,
                "unknown or recursive fragment");
        parts += it->second;
        i = end;
    }
    require(!parts.empty(), "empty root sequence");
    return parts;
}

inline void load_inventory(RuleData& data, const fs::path& directory, bool components) {
    read_tsv(directory / "roots.tsv", "root\tkey\tending\trole", [&](const auto& row) {
        char32_t form;
        if (row[3] == "fragment") {
            if (!components) return;
            const auto shape = decode_utf8(row[0]);
            require(shape.size() > 1 && shape.find_first_of(U"[]") == shape.npos, "invalid fragment");
            // Stay disjoint from every Unicode scalar, including user-defined glyphs.
            form = static_cast<char32_t>(0x110000 + data.fragments.size());
            require(data.fragments.emplace(shape, form).second, "duplicate fragment");
        } else form = scalar(row[0]);
        require(row[1].size() == 1 && row[1][0] >= 'a' && row[1][0] <= 'z', "invalid root key");
        require(data.roots.emplace(form, row[1][0]).second, "duplicate root");
        if (row[2] != "?") {
            require(row[2].size() == 1 && std::string_view("aeijklnopxy").find(row[2][0]) != row[2].npos,
                    "invalid terminal class");
            data.endings.emplace(form, row[2][0]);
        }
        if (row[3] == "numeral") data.numerals.insert(form);
        else if (row[3] == "fixed-tail") data.fixed_endings.insert(form);
        else if (row[3] == "late") data.late.insert(form);
        else if (row[3] == "dot") data.dots.insert(form);
        else if (row[3] == "wall") data.walls.insert(form);
        else require(row[3] == "-" || row[3] == "fragment", "invalid root role");
    });
    require(!data.roots.empty(), "empty inventory");
    if (components) {
        read_tsv(directory / "components.tsv", "component\tparts", [&](const auto& row) {
            const auto shape = scalar(row[0]);
            auto parts = root_sequence(data, row[1], shape);
            require(parts.size() > 1, "invalid component cut");
            require(data.components.emplace(shape, std::move(parts)).second, "duplicate component");
        });
    }
}

inline unsigned unsigned_number(std::string_view value, int base) {
    unsigned number = 0;
    auto end = value.data() + value.size();
    auto result = std::from_chars(value.data(), end, number, base);
    require(result.ec == std::errc{} && result.ptr == end, "invalid integer");
    return number;
}

// kTotalStrokes lists the G count first, then the T count when they differ.
inline void load_widths(RuleData& data, const fs::path& file, char region) {
    std::ifstream in(file);
    require(in.is_open(), "missing Unihan_IRGSources.txt");
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#' || line.find("\tkTotalStrokes\t") == line.npos) continue;
        auto row = fields(line);
        require(row.size() == 3 && row[0].compare(0, 2, "U+") == 0, "invalid Unihan row");
        const auto form = unsigned_number(std::string_view(row[0]).substr(2), 16);
        auto count = std::string_view(row[2]);
        auto space = count.find(' ');
        if (space != count.npos) count = region == 'T' ? count.substr(space + 1) : count.substr(0, space);
        auto width = unsigned_number(count, 10);
        require(unicode_scalar(form) && width && data.widths.emplace(form, width).second, "invalid stroke count");
    }
    require(in.eof() && !in.bad() && !data.widths.empty(), "invalid Unihan file");
}

// Use explicit local expressions in preference to untagged ones. Other
// regional shapes must never be combined into a candidate union.
inline void load_ids(RuleData& data, const fs::path& file, char region) {
    std::ifstream in(file);
    require(in.is_open(), "missing ids.txt");
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        const auto row = fields(line);
        require(row.size() >= 3, "invalid IDS row");
        const auto form = scalar(row[1]);
        std::vector<std::u32string> local, common;
        for (std::size_t i = 2; i < row.size(); ++i) {
            const auto& expr = row[i];
            auto tag = expr.find('[');
            if (tag != expr.npos && expr.find(region, tag) == expr.npos) continue;
            auto parts = decode_utf8(std::string_view(expr).substr(0, tag));
            if (parts.empty() || (parts.size() == 1 && parts.front() == form)) continue;
            (tag == expr.npos ? common : local).push_back(std::move(parts));
        }
        auto& choices = local.empty() ? common : local;
        if (!choices.empty()) data.ids.emplace(form, std::move(choices));
    }
    require(in.eof() && !in.bad(), "invalid IDS file");
}

} // namespace liukai::engine
