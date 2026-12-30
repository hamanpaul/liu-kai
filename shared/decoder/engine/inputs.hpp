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

// 先載入簡中與日文共用的規則，再補單一地區的規則。兩檔沿用同一份重複檢查。
template<class Consumer>
inline void read_regional_tables(const fs::path& directory, char region, const std::string& prefix,
                                 std::string_view header, Consumer consume) {
    for (const auto& suffix : {std::string("GJ"), std::string(1, region)}) {
        if (region == 'T' && suffix == "GJ") continue;
        const auto file = directory / (prefix + suffix + ".tsv");
        if (fs::exists(file)) read_tsv(file, header, consume);
    }
}

// 當地字根保留原本的角色。明列的尾類優先於筆跡推測，包含數字作部件時的尾類。
inline void load_regional_roots(RuleData& data, const fs::path& directory, char region) {
    std::set<char32_t> seen;
    read_regional_tables(directory, region, "roots-", "root\tkey\tending", [&](const auto& row) {
        const auto root = scalar(row[0]);
        require(seen.insert(root).second && data.roots.count(root), "duplicate or unknown regional root");
        require(row[1].size() == 1 && row[1][0] >= 'a' && row[1][0] <= 'z', "invalid regional key");
        require(!data.numerals.count(root) || data.roots.at(root) == row[1][0], "changed numeral key");
        require(row[2].size() == 1 && std::string_view("aeijklnopxy").find(row[2][0]) != row[2].npos,
                "invalid regional ending");
        data.roots[root] = row[1][0];
        data.endings[root] = row[2][0];
    });
}

inline void load_inventory(RuleData& data, const fs::path& directory, bool components, char region = 'T') {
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
        auto cut = [&](const auto& row) {
            const auto shape = scalar(row[0]);
            auto parts = root_sequence(data, row[1], shape);
            require(parts.size() > 1, "invalid component cut");
            require(data.components.emplace(shape, std::move(parts)).second, "duplicate component");
        };
        read_tsv(directory / "components.tsv", "component\tparts", cut);
        if (region == 'T') return;
        // 簡化形有時沿用原部件的多根讀法，優先於共用表的單根。
        std::set<char32_t> replaced;
        read_regional_tables(directory, region, "components-", "component\tparts", [&](const auto& row) {
            const auto shape = scalar(row[0]);
            require(replaced.insert(shape).second, "duplicate regional component");
            require(!data.numerals.count(shape) && !data.late.count(shape) &&
                    !data.dots.count(shape) && !data.walls.count(shape), "cannot replace special root");
            data.components.erase(shape);
            data.roots.erase(shape);
            data.endings.erase(shape);
            cut(row);
        });
        for (const auto& entry : data.components)
            for (auto part : entry.second)
                require(data.roots.count(part), "regional cut shadows a required root");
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
inline void load_ids(RuleData& data, const fs::path& file, char region, RuleData* variants = nullptr) {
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
            const bool foreign = tag != expr.npos && expr.find(region, tag) == expr.npos;
            if (foreign && (!variants || expr.find_first_of("TGJ", tag) == expr.npos)) continue;
            auto parts = decode_utf8(std::string_view(expr).substr(0, tag));
            if (parts.empty() || (parts.size() == 1 && parts.front() == form)) continue;
            if (foreign) variants->ids[form].push_back(std::move(parts));
            else (tag == expr.npos ? common : local).push_back(std::move(parts));
        }
        auto& choices = local.empty() ? common : local;
        if (!choices.empty()) data.ids.emplace(form, std::move(choices));
    }
    require(in.eof() && !in.bad(), "invalid IDS file");
}

} // namespace liukai::engine
