#pragma once

#include "structure.hpp"
#include "tail.hpp"
#include "variants.hpp"

namespace liukai::engine::recovery {

inline constexpr std::string_view local_methods[] = {
    "full-ends", "roots.12", "roots.23", "roots.13", "roots.last-two", "roots.2-last",
    "roots.repeat-head", "roots.middle-part", "letter.only", "letter.first", "letter.second", "letter.last",
    "letter.after-first", "letter.last-part-head", "sound-first.head", "sound-first.last", "sound-first.full-last",
    "sound-last.head", "shape.head-full-last", "shape.last-head",
};

using Mandarin = std::map<char32_t, std::set<std::string>>;

inline Mandarin load_mandarin(const fs::path& path) {
    std::ifstream stream(path);
    require(stream.is_open(), "missing Unihan_Readings.txt");
    Mandarin readings;
    static const std::map<char32_t, char> tones{
        {U'ā', 'a'}, {U'á', 'a'}, {U'ǎ', 'a'}, {U'à', 'a'},
        {U'ē', 'e'}, {U'é', 'e'}, {U'ě', 'e'}, {U'è', 'e'}, {U'ê', 'e'},
        {U'ī', 'i'}, {U'í', 'i'}, {U'ǐ', 'i'}, {U'ì', 'i'},
        {U'ō', 'o'}, {U'ó', 'o'}, {U'ǒ', 'o'}, {U'ò', 'o'},
        {U'ū', 'u'}, {U'ú', 'u'}, {U'ǔ', 'u'}, {U'ù', 'u'},
        {U'ü', 'v'}, {U'ǖ', 'v'}, {U'ǘ', 'v'}, {U'ǚ', 'v'}, {U'ǜ', 'v'},
    };
    std::string line;
    while (std::getline(stream, line)) {
        if (line.find("\tkMandarin\t") == line.npos) continue;
        const auto row = fields(line);
        require(row.size() == 3 && row[1] == "kMandarin", "invalid kMandarin row");
        std::istringstream values(row[2]);
        for (std::string value; values >> value;) {
            std::string syllable;
            for (const auto ch : decode_utf8(value)) {
                if (ch >= U'a' && ch <= U'z') syllable += static_cast<char>(ch);
                else if (const auto tone = tones.find(ch); tone != tones.end()) syllable += tone->second;
                else { syllable.clear(); break; }
            }
            if (!syllable.empty()) readings[conversion_detail::codepoint(row[0])].insert(syllable);
        }
    }
    require(stream.eof() && !stream.bad(), "incomplete Unihan readings");
    return readings;
}

inline char sound_key(const Mandarin& mandarin, char32_t form, bool letter_name) {
    // Monosyllabic letter-name approximations. Whole-character readings
    // require the complete syllable. Components use their Pinyin initial.
    static const std::map<std::string, char> names{
        {"ei", 'a'}, {"bi", 'b'}, {"xi", 'c'}, {"de", 'd'}, {"di", 'd'},
        {"yi", 'e'}, {"ji", 'g'}, {"ai", 'i'}, {"ou", 'o'}, {"pi", 'p'},
        {"ti", 't'}, {"you", 'u'}, {"wei", 'v'}, {"wai", 'y'}, {"zi", 'z'},
    };
    const auto found = mandarin.find(form);
    if (found == mandarin.end()) return '?';
    char key = '?';
    for (const auto& syllable : found->second) {
        const auto name = names.find(syllable);
        if (letter_name && name == names.end()) return '?';
        const char next = letter_name ? name->second : syllable.front();
        if (key != '?' && key != next) return '?';
        key = next;
    }
    return key;
}

inline std::string root_keys(const RuleData& data, std::u32string_view parts) {
    std::string keys;
    for (const auto root : parts) keys += tail::lookup(data.roots, root);
    return keys;
}

inline std::string repeated_heads(const RuleData& data, StructureReader& reader, char32_t form) {
    const auto tree = reader.decomposition(form);
    if (!tree || !structure::axis(tree->symbol)) return {};
    std::vector<structure::Node> cells;
    for (const auto& child : tree->children) {
        if (child.leaf()) cells.push_back(child);
        else if (!structure::axis(child.symbol)) return {};
        else cells.insert(cells.end(), child.children.begin(), child.children.end());
    }
    if (cells.size() < 2 || cells.size() > 3 || !cells.front().leaf() ||
        !std::all_of(cells.begin(), cells.end(), [&](const auto& part) { return part == cells.front(); })) return {};
    const auto keys = root_keys(data, reader.read_part(cells.front()).parts);
    return keys.size() >= 2 && keys.find('?') == keys.npos ? std::string(cells.size(), keys.front()) : std::string{};
}

inline std::string roots_code(const RuleData& data, StructureReader& reader, char32_t form,
                              const Reading& reading, std::string_view method) {
    if (method == "roots.repeat-head") return repeated_heads(data, reader, form);
    if (method == "roots.middle-part") {
        const auto tree = reader.decomposition(form);
        if (!tree || !structure::axis(tree->symbol) || tree->children.size() != 3) return {};
        const auto middle = root_keys(data, reader.read_part(tree->children[1]).parts);
        return middle.size() >= 2 && middle.size() <= 3 ? middle : std::string{};
    }
    const auto keys = root_keys(data, reading.parts);
    if (keys.size() < 3 || keys.find('?') != keys.npos) return {};
    if (method == "roots.12") return keys.substr(0, 2);
    if (method == "roots.23") return keys.substr(1, 2);
    if (method == "roots.13") return {keys.front(), keys[2]};
    if (method == "roots.last-two") return keys.substr(keys.size() - 2);
    if (method == "roots.2-last" && keys.size() >= 4) return {keys[1], keys.back()};
    return {};
}

inline std::string letter_code(const RuleData& data, StructureReader& reader, const Mandarin& mandarin,
                               char32_t form, std::string_view primary, std::string_view method) {
    const auto key = sound_key(mandarin, form, true);
    if (key == '?') return {};
    if (method == "letter.only") return std::string(1, key);
    if (primary.empty()) return {};
    if (method == "letter.first") return {key, primary.front()};
    if (method == "letter.second" && primary.size() >= 2) return {key, primary[1]};
    if (method == "letter.last") return {key, primary.back()};
    if (method == "letter.after-first") return {primary.front(), key};
    if (method == "letter.last-part-head") {
        const auto tree = reader.decomposition(form);
        if (tree && structure::axis(tree->symbol) && tree->children.size() == 2) {
            const auto right = reader.read_part(tree->children.back());
            if (right.parts.size() >= 2) return {key, tail::lookup(data.roots, right.parts.front())};
        }
    }
    return {};
}

inline std::string component_code(const RuleData& data, StructureReader& reader, const Mandarin& mandarin,
                                  char32_t form, std::string_view method) {
    const auto tree = reader.decomposition(form);
    if (!tree || !structure::axis(tree->symbol) || tree->children.size() < 2) return {};
    const auto& first = tree->children.front();
    const auto& last = tree->children.back();
    const auto first_part = reader.read_part(first), last_part = reader.read_part(last);
    const auto left = root_keys(data, first_part.parts), right = root_keys(data, last_part.parts);
    if (left.empty() || right.empty() || left.find('?') != left.npos || right.find('?') != right.npos) return {};
    if (method == "sound-last.head" && last.leaf() && right.size() >= 2)
        return {left.front(), sound_key(mandarin, last.symbol, false)};
    if (tree->children.size() != 2) return {};
    const auto completed = [&] {
        return full_code(data, {}, last.leaf() ? last.symbol : 0, last_part.parts, last_part.terminal);
    };
    if (method == "shape.last-head" && left.size() >= 2) return {left.back(), right.front()};
    if (method == "shape.head-full-last") {
        const auto suffix = completed();
        if (suffix.size() >= 2) return {left.front(), suffix.back()};
    }
    if (!first.leaf() || left.size() < 2) return {};
    const auto initial = sound_key(mandarin, first.symbol, false);
    if (method == "sound-first.head") return {initial, right.front()};
    if (method == "sound-first.last") return {initial, right.back()};
    if (method == "sound-first.full-last") {
        const auto suffix = completed();
        if (!suffix.empty()) return {initial, suffix.back()};
    }
    return {};
}

inline bool is_sound(std::string_view method) {
    return method.rfind("letter.", 0) == 0 || method.rfind("sound-", 0) == 0;
}

inline std::string code(const RuleData& data, StructureReader& reader, const Reading& reading,
                        const Mandarin& mandarin, char32_t form, std::string_view primary,
                        std::string_view method) {
    std::string result;
    if (data.numerals.count(form) || primary.empty()) return result;
    if (method == "full-ends") {
        if (primary.size() >= 3) result = {primary.front(), primary.back()};
    } else if (method.rfind("roots.", 0) == 0) {
        result = roots_code(data, reader, form, reading, method);
    } else if (method.rfind("letter.", 0) == 0) {
        result = letter_code(data, reader, mandarin, form, primary, method);
    } else {
        result = component_code(data, reader, mandarin, form, method);
    }
    return valid_code(result) && result != primary ? result : std::string{};
}

struct Donor {
    Section target;
    char32_t form;
    Section region;
    char32_t donor;
    std::string rule;
    std::string id;
    std::string cut;
};

struct Plan {
    std::map<std::pair<Section, char32_t>, std::set<std::pair<Section, std::string>>> local;
    std::vector<Donor> cuts;
    std::vector<Donor> donors;
    Mandarin mandarin;
};

inline bool cut_source(std::string_view rule) {
    return rule.rfind("alt.", 0) == 0 || rule.rfind("shortcut.fast.", 0) == 0;
}

inline bool valid_cut(std::string_view cut) {
    return cut == "ends" || cut == "last-two" || cut == "first-third";
}

inline std::string cut_code(std::string_view code, std::string_view cut) {
    if (code.size() < 3 || code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != code.npos) return {};
    if (cut == "ends") return {code.front(), code.back()};
    if (cut == "last-two") return std::string(code.substr(code.size() - 2));
    if (cut == "first-third") return {code[0], code[2]};
    return {};
}

inline Plan load(const fs::path& file, const fs::path& inputs, const Scope& scope) {
    Plan plan;
    if (!fs::exists(file)) return plan;
    std::set<std::tuple<Section, char32_t, std::string>> seen;
    std::optional<std::set<std::pair<char32_t, char32_t>>> edges;
    bool needs_mandarin = false;
    read_tsv(file, "section\ttext\tmethod", [&](const auto& row) {
        const auto section = section_of(row[0]);
        const auto form = scalar(row[1]);
        const auto& id = row[2];
        require(id.rfind("recover.", 0) == 0 && identifier(id) && scope.count({section, form}),
                "invalid recovery assignment");
        require(seen.emplace(section, form, id).second, "duplicate recovery assignment");
        auto method = std::string_view(id).substr(8);
        if (method.rfind("cut.", 0) == 0) {
            const auto sep = method.find('.', 4);
            require(sep != method.npos && section != Section::tw_simplified, "invalid alternate cut");
            const auto cut = method.substr(4, sep - 4), rule = method.substr(sep + 1);
            require(valid_cut(cut) && cut_source(rule), "invalid alternate cut source or method");
            plan.cuts.push_back({section, form, section, form, std::string(rule), id, std::string(cut)});
            return;
        }
        if (method.rfind("donor.", 0) != 0) {
            const bool self = method.rfind("tw-self.", 0) == 0;
            const auto region = self ? Section::simplified : section;
            if (self) method.remove_prefix(8);
            require(self == (section == Section::tw_simplified) && scope.count({region, form}) &&
                    std::find(std::begin(local_methods), std::end(local_methods), method) != std::end(local_methods),
                    "unknown or inapplicable recovery method");
            plan.local[{region, form}].emplace(section, method);
            needs_mandarin |= is_sound(method);
            return;
        }
        method.remove_prefix(6);
        const auto token = [&] {
            const auto end = method.find('.');
            require(end != method.npos, "invalid recovery donor");
            const auto part = method.substr(0, end);
            method.remove_prefix(end + 1);
            return part;
        };
        const auto evidence = token();
        const auto region = section_of(token());
        const auto donor = static_cast<char32_t>(unsigned_number(token(), 10));
        require(region != Section::tw_simplified && donor != form && scope.count({region, donor}) &&
                (evidence == "reviewed" || evidence == "unihan") &&
                (method == "full.structure" || (method.rfind("recover.", 0) == 0 &&
                                               method.rfind("recover.donor.", 0) != 0)),
                "invalid recovery donor");
        if (evidence == "unihan") {
            if (!edges) edges = variant_edges(inputs);
            require(edges->count(std::minmax(form, donor)), "unverified recovery donor");
        }
        plan.donors.push_back({section, form, region, donor, std::string(method), id, {}});
    });
    if (needs_mandarin) plan.mandarin = load_mandarin(inputs / "Unihan_Readings.txt");
    return plan;
}

inline void append_readings(const std::vector<Donor>& readings, const std::array<Derivations*, 4>& groups,
                            const Exceptions& exclusions) {
    if (readings.empty()) return;
    using DonorKey = std::tuple<Section, char32_t, std::string_view>;
    std::map<DonorKey, std::set<std::string>> snapshot;
    for (const auto& donor : readings) snapshot.try_emplace({donor.region, donor.donor, donor.rule});
    for (const auto* group : groups) {
        for (const auto& row : *group) {
            if (row.origin != Origin::native || exclusions.count(row_key(row))) continue;
            auto id = std::string_view(row.rule_id);
            if (id.rfind("shortcut.recover.", 0) == 0) id.remove_prefix(std::string_view("shortcut.").size());
            const auto found = snapshot.find({row.section, row.text, id});
            if (found != snapshot.end()) found->second.insert(row.code);
        }
    }
    for (const auto& donor : readings) {
        const auto& codes = snapshot.at({donor.region, donor.donor, donor.rule});
        require(codes.size() == 1, "missing or ambiguous recovery donor");
        auto code = donor.cut.empty() ? *codes.begin() : cut_code(*codes.begin(), donor.cut);
        require(!code.empty(), "recovery cut does not match donor reading");
        const bool cut = !donor.cut.empty();
        groups.at(static_cast<unsigned>(donor.target))->push_back(
            {donor.target, std::move(code), donor.form, donor.target, donor.form,
             cut ? Kind::shortcut : Kind::alternate, Origin::native, cut ? "shortcut." + donor.id : donor.id});
    }
}

} // namespace liukai::engine::recovery
