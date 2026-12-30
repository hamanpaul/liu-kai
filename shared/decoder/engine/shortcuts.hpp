#pragma once

#include "inputs.hpp"
#include "tail.hpp"

namespace liukai::engine {

enum class Big5Class { all, common, outside };

struct RootMapping {
    std::u32string roots;
    std::string keys, id;
    Kind kind;
    char tail;
    std::string position;
    std::u32string skip_next;
    Big5Class group;
    char32_t component;

    bool applies(std::u32string_view parts, std::size_t start) const {
        const auto end = start + roots.size();
        if (end > parts.size() || (start >= 3 && end != parts.size()) ||
            parts.substr(start, roots.size()) != roots) return false;
        if (end < parts.size() && skip_next.find(parts[end]) != skip_next.npos) return false;
        const auto after = parts.size() - end;
        if (position == "start") return start == 0;
        if (position == "end") return after == 0;
        if (position == "inner-end") return start > 0 && after == 0;
        if (position == "inner") return start > 0;
        if (position == "before") return after > 0;
        if (position == "penultimate") return after == 1;
        if (position == "second") return start == 1;
        if (position == "visible") return start < 3;
        if (position == "near-end") return after < 3;
        if (position == "short") return start + keys.size() + after <= 3;
        return position == "any";
    }
};

struct ShortcutRules {
    Section mode = Section::traditional;
    std::map<char32_t, std::vector<RootMapping>> by_first;
    std::map<char32_t, std::set<std::string>> styles;
};

inline ShortcutRules load_shortcuts(const fs::path& dir, const RuleData& data, const Scope& scope,
                                     Section mode = Section::traditional) {
    ShortcutRules rules;
    rules.mode = mode;
    const char region = mode == Section::traditional ? 'T' : mode == Section::simplified ? 'G' : 'J';
    std::set<std::string> ids;
    std::set<std::tuple<std::u32string, std::string, char, std::string, std::u32string, Big5Class, char32_t>> seen;
    read_tsv(dir / "mappings.tsv", "rule_id\troots\tkeys\ttail\tposition\tmodes", [&](const auto& row) {
        const auto& id = row[0];
        const auto& modes = row[5];
        require(modes == "T" || modes == "G" || modes == "J" || modes == "TG" || modes == "TJ" ||
                modes == "GJ" || modes == "TGJ", "invalid mapping modes");
        require(ids.insert(id).second, "duplicate mapping ID");
        if (modes.find(region) == modes.npos) return;
        const char32_t component = row[1].rfind("@", 0) == 0 ? scalar(row[1].substr(1)) : 0;
        require(!component || data.components.count(component), "unknown mapped component");
        const auto roots = component ? data.components.at(component) : root_sequence(data, row[1]);
        const auto& keys = row[2];
        const bool style = keys.rfind("style.", 0) == 0;
        const bool fast = style || keys.size() < roots.size();
        require(identifier(id) && id.rfind(style ? "style." : fast ? "fast." : "alt.", 0) == 0,
                "invalid mapping ID");
        if (style) {
            require(row[3] == "-" && (keys == "style.124" || keys == "style.ht" || keys == "style.htv" ||
                    keys == "style.12b" || keys == "style.1tb"), "invalid automatic style");
        } else {
            require(!keys.empty() && keys.size() <= 3 &&
                    keys.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == keys.npos, "invalid replacement");
        }
        require(row[3] == "-" || (row[3].size() == 1 && row[3][0] >= 'a' && row[3][0] <= 'z'),
                "invalid completion key");
        const auto split = row[4].find('!');
        auto position = row[4].substr(0, split);
        auto group = Big5Class::all;
        const auto dot = position.find('.');
        if (dot != position.npos) {
            const auto prefix = position.substr(0, dot);
            require(prefix == "common" || prefix == "outside", "invalid Big5 class");
            group = prefix == "common" ? Big5Class::common : Big5Class::outside;
            position.erase(0, dot + 1);
        }
        require(position == "any" || position == "inner" || position == "before" ||
                position == "start" || position == "end" || position == "inner-end" ||
                position == "second" || position == "visible" || position == "near-end" ||
                position == "penultimate" || (position == "short" && !style), "invalid position");
        std::u32string skip;
        if (split != row[4].npos) {
            skip = root_sequence(data, row[4].substr(split + 1));
            std::sort(skip.begin(), skip.end());
            require(std::adjacent_find(skip.begin(), skip.end()) == skip.end(), "duplicate following root");
        }
        const char tail = row[3] == "-" ? 0 : row[3][0];
        require(seen.emplace(roots, keys, tail, position, skip, group, component).second, "duplicate mapping");
        rules.by_first[roots.front()].push_back(
            {roots, keys, fast ? "shortcut." + id : id, fast ? Kind::shortcut : Kind::alternate,
             tail, position, std::move(skip), group, component});
    });
    const auto list = dir / "shortcuts.tsv";
    if (fs::exists(list)) {
        read_tsv(list, "section\ttext\tstyle", [&](const auto& row) {
            const auto section = section_of(row[0]);
            const auto form = scalar(row[1]);
            require(scope.count({section, form}), "shortcut outside scope");
            if (section == mode)
                require(rules.styles[form].insert(row[2]).second, "duplicate shortcut style");
        });
    }
    return rules;
}

inline std::string style_code(std::string_view style, const std::string& keys,
                              const std::string& full, char tail, bool optional = false) {
    require(!keys.empty(), "empty shortcut input");
    const std::string ends{keys.front(), keys.back()};
    if (style == "style.ht" && keys.size() >= 3) return ends;
    if (style == "style.drop" && keys.size() == 2 && full.size() == 3) return keys;
    if (style == "style.htv" && keys.size() >= 2) return ends + 'v';
    if (full.size() == 4) {
        if (style == "style.124") return full.substr(0, 2) + full.back();
        if (style == "style.123") return full.substr(0, 3);
        if (style == "style.134") return full.front() + full.substr(2);
        if (style == "style.12b" && tail != '?') return full.substr(0, 2) + tail;
        if (style == "style.1tb" && tail != '?') return ends + tail;
    }
    if (optional) return {};
    throw std::invalid_argument("unknown or inapplicable shortcut style");
}

inline void append_shortcuts(Derivations& rows, const ShortcutRules& rules, const RuleData& data,
                             char32_t form, std::u32string_view parts, const std::string& primary,
                             char tail, bool common, const std::set<char32_t>& components) {
    const auto emit = [&](const std::string& code, Kind kind, const std::string& id) {
        rows.push_back({rules.mode, code, form, rules.mode, form, kind, Origin::native, id});
    };
    std::string keys;
    for (auto part : parts) keys += tail::lookup(data.roots, part);
    // Both spans must match the original reading. Never feed a replacement
    // back into the matcher. Compose once, after all substitutions.
    struct Match { std::size_t start, end; const RootMapping* rule; };
    std::vector<Match> earlier;
    const auto group_id = common ? Big5Class::common : Big5Class::outside;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto group = rules.by_first.find(parts[i]);
        if (group == rules.by_first.end()) continue;
        for (const auto& rule : group->second) {
            const auto end = i + rule.roots.size();
            if (rule.group != Big5Class::all && rule.group != group_id) continue;
            if (rule.component && !components.count(rule.component)) continue;
            if (!rule.applies(parts, i)) continue;
            if (rule.keys.rfind("style.", 0) == 0) {
                // The span licenses a whole-reading shortcut, never an
                // intermediate replacement or an operand of a pair.
                const auto code = style_code(rule.keys, keys, primary, tail, true);
                if (valid_code(code) && code != primary) emit(code, rule.kind, rule.id);
                continue;
            }
            const auto suffix = rule.keys + keys.substr(end);
            const auto ending = end == parts.size() && rule.tail ? rule.tail : tail;
            const auto code = formula::compose(keys.substr(0, i) + suffix, ending);
            if (!code.empty() && code != primary) emit(code, rule.kind, rule.id);
            for (const auto& left : earlier) {
                if (left.end > i) continue;
                const auto combined = keys.substr(0, left.start) + left.rule->keys +
                                      keys.substr(left.end, i - left.end) + suffix;
                const auto pair = formula::compose(combined, ending);
                if (pair.empty() || pair == primary) continue;
                const bool fast = left.rule->kind == Kind::shortcut || rule.kind == Kind::shortcut;
                emit(pair, fast ? Kind::shortcut : Kind::alternate,
                     (fast ? "shortcut.pair." : "alt.pair.") + left.rule->id + "--" + rule.id);
            }
            // Only a general, non-expanding replacement may lead a pair.
            // It cannot push the second span past the visible prefix.
            if (rule.group == Big5Class::all && rule.keys.size() <= rule.roots.size())
                earlier.push_back({i, end, &rule});
        }
    }
    const auto selected = rules.styles.find(form);
    if (selected == rules.styles.end()) return;
    for (const auto& style : selected->second) {
        const auto code = style_code(style, keys, primary, tail);
        require(valid_code(code) && code != primary, "redundant or invalid shortcut");
        emit(code, Kind::shortcut, "shortcut." + style);
    }
}

} // namespace liukai::engine
