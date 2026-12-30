#include "../shortcuts.hpp"
#include "../full_rules.hpp"
#include "../variants.hpp"

#include <iostream>

using namespace liukai::engine;

namespace {
void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}

template<class F> void invalid(F f) {
    try { f(); } catch (const std::exception&) { return; }
    throw std::runtime_error("expected invalid input");
}

void reviewed_tests() {
    RuleData data;
    data.roots = {{U'木','t'}, {U'人','b'}, {U'八','b'}, {U'口','o'}};
    data.endings[U'人'] = 'n';
    data.ids[U'甲'] = {U"⿰人⿱木④"};
    data.ids[U'乙'] = {U"⿰口⿱八④"};
    data.ids[U'丙'] = {U"⿱丁口"};
    const fs::path dir("reviewed-test");
    check(fs::create_directory(dir), "fresh reviewed test");
    auto load = [&](const std::string& rows) {
        std::ofstream(dir / "components-reviewed.tsv")
            << "component\tparts\tmodes\tuse\n" << rows;
        RuleData local = data;
        return load_reviewed(local, dir, 'T');
    };
    const std::string spec = "⿱木④\t木八\tTG\tsubtree\n丁\t人人\tT\tpart\n"
                             "丁\t木木\tJ\tpart\n丙\t木人\tT\talternate\n";
    load(spec);
    const auto reviewed = prepare_native(data, dir, 'T', {});
    StructureReader reader(data);
    check(reader.read(U'甲').parts == U"人木八", "an exact masked subtree");
    check(reader.read(U'乙').parts.find(U'?') != std::u32string::npos, "no wildcard match");
    check(reader.read(U'丙').parts == U"人人口" && reviewed.at(U'丙') == std::set<std::string>{"tbn"},
          "native cut reused, alternate stays local");
    invalid([&] { load("甲\t木人\tT\tpart\n甲\t木八\tT\tpart\n"); });
    invalid([&] { load("木\t木人\tT\tpart\n"); });
    invalid([&] { load("甲\t木人\tTT\tpart\n"); });
    invalid([&] { load("甲\ttb\tT\talternate\n"); });
    invalid([&] { load("甲\t木人\tT\tunknown\n"); });
    invalid([&] { load("④\t木人\tT\tsubtree\n"); });
    invalid([&] { load("木\tab\tT\tkey\n"); });
    invalid([&] { load("木\t[木]人\tT\tspan\n"); });
    invalid([&] { load("木\ta\tT\tkey\n甲\t[木]人\tT\tpart\n"); });
    auto more = load("木\ta\tT\tkey\n丙\t[木]人\tT\talternate\n丙\t人木口\tT\talternate\n");
    check(more.at(U'丙') == std::set<std::string>{"abn","bto"}, "independent alternative cuts");
    load("木\ta\tT\tkey\n木人\t[木]人\tT\tspan\n");
    ShortcutRules rules;
    load_reviewed(data, dir, 'T', &rules);
    Derivations variants;
    append_shortcuts(variants, rules, data, U'甲', U"口木人", "otb", 'n', false, {});
    check(variants.size() == 1 && variants[0].code == "oab" && data.roots.at(U'木') == 't',
          "a shared cut preserves its surrounding roots and primary key");
    std::ofstream(dir / "roots-GJ.tsv") << "root\tkey\tending\n人\tb\ti\n";
    std::ofstream(dir / "roots-T.tsv") << "root\tkey\tending\n人\tb\te\n";
    load_regional_roots(data, dir, 'T');
    check(data.endings.at(U'人') == 'e', "traditional does not inherit GJ overrides");
    load_regional_roots(data, dir, 'J');
    check(data.endings.at(U'人') == 'i', "GJ does not inherit traditional overrides");
}

void linked_tests() {
    const fs::path dir("link-test");
    check(fs::create_directory(dir), "fresh link tests");
    std::ofstream(dir / "Unihan_OtherMappings.txt")
        << "U+7532\tkJoyoKanji\t2010\nU+4E01\tkJinmeiyoKanji\t2010:U+7532\n";
    std::ofstream(dir / "Unihan_IRGSources.txt")
        << "U+4E01\tkCompatibilityVariant\tU+4E59\n";
    std::ofstream(dir / "Unihan_Variants.txt")
        << "U+7532\tkSemanticVariant\tU+4E59<kSource U+7532\n"
        << "U+4E59\tkTraditionalVariant\tU+4E19\n"
        << "U+7532\tkSpoofingVariant\tU+4E19\n";
    const auto t = Section::traditional, g = Section::simplified, j = Section::japanese;
    const Scope scope{{t,U'甲'},{g,U'乙'},{j,U'丙'},{t,U'丁'},{j,U'乙'}};
    const auto links = dir / "variant-links.tsv";
    const auto run = [&](std::string_view entries) {
        std::ofstream(links) << "section\ttext\tdonor\tsource\n" << entries;
        std::array<Derivations, 4> groups;
        groups[0] = {{t,"ta",U'甲',t,U'甲',Kind::primary,Origin::native,"full.structure"},
                     {t,"tk",U'丁',t,U'丁',Kind::literal,Origin::native,"literal.test"}};
        groups[1] = {{g,"gb",U'乙',g,U'乙',Kind::shortcut,Origin::native,"shortcut.test"},
                     {g,"gc",U'乙',g,U'乙',Kind::alternate,Origin::native,"alt.variant.1"},
                     {g,"gl",U'乙',g,U'乙',Kind::literal,Origin::native,"literal.test"}};
        groups[3] = {{j,"jc",U'丙',j,U'丙',Kind::alternate,Origin::native,"alt.test"},
                     {j,"jt",U'乙',j,U'乙',Kind::alternate,Origin::native,"alt.region.T"}};
        append_linked_readings(links, dir, scope, {&groups[0], &groups[1], &groups[2], &groups[3]});
        return groups;
    };
    const auto rows = run("SIMPLIFIED\t乙\t甲\tunihan\nTRADITIONAL\t甲\t乙\tunihan\n"
                          "JAPANESE\t丙\t乙\tunihan\n");
    check(rows[1].size() == 4 && rows[1].back().code == "ta", "reverse annotated edge");
    check(rows[0].size() == 3 && rows[0].back().code == "gb", "no literal or variant donor");
    check(rows[3].size() == 3 && rows[3].back().code == "gb", "no second hop");
    const auto regional = run("JAPANESE\t乙\t乙\tregion\n");
    check(regional[3].size() == 3 && regional[3].back().code == "gb", "same glyph from another region");
    const auto public_links = run("TRADITIONAL\t丁\t甲\tunihan\nTRADITIONAL\t丁\t乙\tunihan\n");
    check(public_links[0].size() == 4, "Japanese and compatibility scalar mappings");
    invalid([&] { run("TRADITIONAL\t甲\t甲\tregion\n"); });
    invalid([&] { run("TRADITIONAL\t甲\t乙\tregion\n"); });
    invalid([&] { run("TRADITIONAL\t甲\t丙\tunihan\n"); }); // spoofing only
    invalid([&] { run("TRADITIONAL\t甲\t丁\treviewed\n"); }); // literal only
    invalid([&] { run("TRADITIONAL\t甲\t甲\treviewed\n"); });
    invalid([&] { run("TRADITIONAL\t甲\t乙\tunihan\nTRADITIONAL\t甲\t乙\tunihan\n"); });
}

void test() {
    linked_tests();
    reviewed_tests();
    const auto section = Section::traditional;
    const auto directory = fs::path("synthetic-rules");
    check(fs::create_directory(directory), "expected a fresh test directory");
    Scope scope{{section, U'例'}};
    RuleData data;
    const char32_t id = 0x110000;
    data.roots = {{U'木','t'}, {U'口','o'}, {U'人','b'}, {U'八','b'}, {id,'x'}};
    data.fragments[U"⿻木口"] = id;
    const std::string header = "rule_id\troots\tkeys\ttail\tposition\tmodes\n";
    const auto load = [&](const std::string& lines, std::string_view modes = "T") {
        std::ofstream file(directory / "mappings.tsv", std::ios::binary);
        file << header;
        for (char c : lines) {
            if (c == '\n') file << '\t' << modes;
            file << c;
        }
        file.close();
        return load_shortcuts(directory, data, scope);
    };
    const std::string rule = "fast.1\t木人\th\ta\tany\n";
    invalid([&] { load(rule, "JT"); });
    invalid([&] { load(rule, "TT"); });
    check(load(rule, "GJ").by_first.empty(), "regional rules isolated");
    check(load(rule, "TJ").by_first.size() == 1, "shared mapping");
    auto rules = load(rule + "alt.2\t人\tv\t-\tinner\nalt.3\t[⿻木口]\tr\t-\tany\n");
    const auto apply = [&](std::u32string_view parts, const std::string& full, char tail,
                           bool common = false, const std::set<char32_t>& used = {}) {
        Derivations out;
        append_shortcuts(out, rules, data, U'例', parts, full, tail, common, used);
        return out;
    };
    auto a = apply(U"木人", "tbn", 'n');
    check(a.size() == 2 && a[0].kind == Kind::shortcut && a[0].code == "ha" && a[0].rule_id == "shortcut.fast.1" &&
          a[1].kind == Kind::alternate && a[1].code == "tvn", "tail override");
    check(apply(U"木八","tbn",'n').empty(), "same key, different root");
    check(apply(U"人木","btn",'n').empty(), "noninitial only");
    auto nonterminal = apply(U"木人口","tbo",'o');
    check(!nonterminal.empty() && nonterminal.front().code == "hoo", "nonterminal uses original tail");
    Derivations b, pairs;
    for (const auto& row : apply(U"木人木人口","tbto",'o')) {
        (row.rule_id.find(".pair.") == std::string::npos ? b : pairs).push_back(row);
    }
    check(b.size() == 3 && b[0].code == "htbo" && b[2].code == "tbho", "replace once before truncation");
    check(pairs.size() == 2 && pairs[0].code == "hho" && pairs[1].code == "tvho" &&
          pairs[1].rule_id == "shortcut.pair.alt.2--shortcut.fast.1", "two disjoint original spans");
    const auto joined = apply(U"木人口木人","tbot",'n');
    check(std::any_of(joined.begin(), joined.end(), [](const auto& row) {
        return row.code == "hoh" && row.rule_id == "shortcut.pair.shortcut.fast.1--shortcut.fast.1";
    }), "preserve intervening roots");
    const auto both = apply(U"木人木人","tbtb",'n');
    check(std::any_of(both.begin(), both.end(), [](const auto& row) {
        return row.code == "hha" && row.kind == Kind::shortcut;
    }), "only the last replacement supplies the ending");
    auto last = apply(U"木木木人","tttb",'n');
    check(!last.empty() && last.back().code == "tttv", "visible tail after third root");
    auto fragment = apply(std::u32string{U'口',id},"oxo",'o');
    check(fragment.size() == 1 && fragment.front().rule_id == "alt.3", "fragment");
    check(apply(U"木人","tbn",'?').size() == 1, "unresolved ending");
    auto gap = apply(U"木人口?八","tbob",'n');
    check(gap.size() == 1 && gap.front().code == "tvob", "shortening exposes an unknown root");
    invalid([&] { load(rule + rule); });
    invalid([&] { load(rule + "fast.4\t木人\th\ta\tany\n"); });
    invalid([&] { load("fast.4\t木人\tb\t-\tfirst\n"); });
    invalid([&] { load("alt.4\t[⿻口木]\tx\t-\tany\n"); });
    invalid([&] { load("fast.5\t木\tb\t-\tany\n"); });
    invalid([&] { load("fast.1\t木人\th\t-\tany!\n"); });
    invalid([&] { load("fast.1\t木人\th\t-\tany!口口\n"); });
    invalid([&] { load("fast.1\t木人\th\t-\tcommon.\n"); });
    invalid([&] { load("fast.1\t木人\th\t-\tunknown.any\n"); });
    invalid([&] { load("fast.1\t@林\th\t-\tany\n"); });
    data.components[U'林'] = U"木木";
    rules = load("fast.1\t@林\th\t-\toutside.visible\n");
    check(apply(U"木木","ttn",'n').empty() && apply(U"木木","ttn",'n',false,{U'林'}).size() == 1 &&
          apply(U"木人","tbn",'n',false,{U'林'}).empty(), "require both a named cut and matching roots");
    rules = load("fast.1\t木人\th\t-\toutside.any\n");
    check(apply(U"木人","tbn",'n').size() == 1 && apply(U"木人","tbn",'n',true).empty(),
          "outside the common Big5 interval");
    rules = load("fast.1\t木人\th\t-\tcommon.end\n");
    check(apply(U"木人","tbn",'n').empty() && apply(U"木人","tbn",'n',true).size() == 1 &&
          apply(U"木人口","tbo",'o',true).empty(), "common class and position must both match");
    rules = load("fast.1\t木人\th\t-\tcommon.any\nalt.2\t木\tab\t-\tany\nalt.3\t口\tx\t-\tany\n");
    const auto restricted = apply(U"木人口","tbo",'o',true);
    check(restricted.size() == 3 && std::none_of(restricted.begin(), restricted.end(), [](const auto& row) {
        return row.rule_id.find(".pair.") != std::string::npos;
    }), "conditional and expanding prefixes stay single");
    rules = load("fast.1\t木人\th\t-\tbefore!口八\n");
    check(apply(U"木人", "tbn", 'n').empty() && apply(U"木人口", "tbo", 'o').empty() &&
          apply(U"木人八", "tbb", 'n').empty() && apply(U"木人人", "tbb", 'n').size() == 1,
          "test following root identity, not its key");
    for (auto [pos, expected] : std::map<std::string,std::string>{
             {"start","10001"}, {"end","00111"}, {"inner-end","00110"},
             {"second","01000"}, {"visible","11101"}, {"near-end","01111"}, {"short","01101"}}) {
        rules = load("fast.1\t木人\th\ta\t" + pos + "\n");
        const auto& mapping = rules.by_first.at(U'木').front();
        std::string actual;
        for (auto parts : {U"木人口口口", U"口木人八", U"口口木人", U"口口口木人", U"木人"}) {
            actual += mapping.applies(parts, std::u32string_view(parts).find(U"木人")) ? '1' : '0';
        }
        check(actual == expected, "mapping position");
    }
    for (auto [style, expected] : std::map<std::string, std::string>{
            {"ht","ad"}, {"htv","adv"}, {"124","abd"}, {"123","abc"},
            {"134","acd"}, {"12b","abn"}, {"1tb","adn"}})
        check(style_code("style." + style, "abcxd", "abcd", 'n') == expected, "listed style");
    check(style_code("style.drop","ab","abn",'n') == "ab", "drop ending");
    invalid([&] { style_code("style.12b","abcd","abcd",'?'); });
    invalid([&] { style_code("style.ht","ab","abe",'e'); });
    invalid([&] { style_code("style.rank","abc","abc",'e'); });
    invalid([&] { load("style.1\t木人\tstyle.rank\t-\tany\n"); });
    invalid([&] { load("style.1\t木人\tstyle.ht\ta\tany\n"); });
    rules = load("style.1\t木人\tstyle.12b\t-\tend\nstyle.2\t木人\tstyle.ht\t-\tpenultimate\n");
    check(apply(U"木人", "tbn", 'n').empty(), "short reading cannot supply four-key style");
    auto conditional = apply(U"口八木人", "obtb", 'n');
    check(conditional.size() == 1 && conditional.front().code == "obn" &&
          conditional.front().rule_id == "shortcut.style.1", "whole-reading conditional style");
    auto middle = apply(U"八木人口", "btbo", 'o');
    check(middle.size() == 1 && middle.front().code == "bo", "penultimate span licenses first and last");
    std::ofstream(directory / "shortcuts.tsv") << "section\ttext\tstyle\nTRADITIONAL\t例\tstyle.ht\n";
    rules = load(rule);
    auto listed = apply(U"口木八", "otb", 'n');
    check(listed.size() == 1 && listed.front().code == "ob" &&
          listed.front().rule_id == "shortcut.style.ht", "opt-in style");
    std::ofstream(directory / "shortcuts.tsv") << "section\ttext\tstyle\nTRADITIONAL\t木\tstyle.ht\n";
    invalid([&] { load(rule); });

    // Only the selected subtree supplies keys. No truncation of the parent
    // and no inherited completion stroke from the other side.
    std::ofstream(directory / "shortcuts.tsv") << "section\ttext\tstyle\n";
    auto select = [&](std::string id) {
        std::ofstream(directory / "readings.tsv")
            << "section\ttext\trule_id\nTRADITIONAL\t例\t" << id << '\n';
        rules = load(rule);
        StructureReader reader(data);
        Derivations rows;
        const auto reading = reader.read(U'例');
        append_projections(rows, rules, data, reader, U'例', reading,
                           full_code(data, {}, U'例', reading.parts, reading.terminal));
        const bool fast = id.find("fast.") == 0;
        check(rows.size() == 1 && rows.front().rule_id == (fast ? "shortcut." + id : id) &&
              rows.front().kind == (fast ? Kind::shortcut : Kind::alternate), "projection source");
        return rows.front().code;
    };
    data.ids[U'例'] = {U"⿰木⿳口人八"};
    data.endings[U'木'] = 'n';
    check(select("fast.opt.side.last.raw") == "obb", "whole side");
    check(select("fast.opt.side.last.head") == "o", "head of last side");
    check(select("fast.opt.side.last.ht") == "ob", "ends of last side");
    check(select("fast.opt.side.first.full") == "tn", "side ending");
    invalid([&] { select("fast.opt.side.first.ht"); });
    invalid([&] { select("fast.opt.side.last.end"); });
    data.ids[U'例'].push_back(U"⿰木人");
    invalid([&] { select("fast.opt.side.last.raw"); });
    data.ids.erase(U'例');
    data.components[U'例'] = U"木人";
    check(select("fast.opt.side.first.raw") == "t", "explicit component boundary");
    data.components.erase(U'例');
    invalid([&] { select("fast.opt.side.root"); });
    data.roots[U'例'] = 'x';
    check(select("fast.opt.side.root") == "x", "single root with no ending");
    data.ids[U'例'] = {U"⿲木人口"};
    check(select("alt.opt.cut.direct") == "tbo", "open an atomic root at its own seam");
    invalid([&] { select("alt.opt.outer.edges"); }); // A new cut is not a permutation.
    data.roots.erase(U'例');
    check(select("alt.opt.outer.edges") == "tob", "two edges before centre");
    data.ids[U'林'] = {U"⿰木木"};
    data.ids[U'例'] = {U"⿱林口"};
    check(select("alt.opt.outer.level") == "ott", "shallow root before nested children");
    data.ids[U'例'] = {U"⿴林口"};
    invalid([&] { select("alt.opt.outer.level"); }); // Never move contents ahead of a frame.
    data.roots[U'林'] = 'l';
    data.ids[U'例'] = {U"⿱林人"};
    check(select("alt.opt.cut.first") == "ttb", "expand only first root");
    data.ids[U'例'] = {U"⿱人林"};
    check(select("alt.opt.cut.last") == "btt", "expand only last root");
    data.ids[U'例'] = {U"⿱口⿻木口"};
    data.components[U'例'] = U"木木";
    data.endings[id] = 'a';
    check(select("alt.opt.cut.tree") == "oxa", "preserve a recognised fragment");
    data.ids[U'例'] = {U"⿰⿲口木人⿱鬼八"};
    invalid([&] { select("alt.opt.cut.tree"); }); // Missing root hidden by truncation.
    data.ids[U'例'] = {U"⿰口例"};
    invalid([&] { select("alt.opt.cut.tree"); }); // Cyclic named subtree.
    invalid([&] { load("alt.opt.outer.edges\t木人\thx\t-\tany\n"); });

    std::ofstream(directory / "Unihan_OtherMappings.txt")
        << "U+7532\tkBigFive\tA440\nU+4E59\tkBigFive\tC67E\nU+4E19\tkBigFive\tC940\n";
    std::ofstream(directory / "Unihan_Variants.txt")
        << "U+7532\tkSimplifiedVariant\tU+4E59 U+4E19 U+4E01 U+620A\n"
        << "U+4E19\tkSimplifiedVariant\tU+4E01\nU+4E59\tkTraditionalVariant\tU+4E19\n";
    Scope forms{{section,U'甲'}, {section,U'乙'}, {section,U'丙'}, {section,U'丁'}};
    Derivations readings;
    for (auto x : std::u32string_view(U"乙丙戊"))
        readings.push_back({section,"abc",x,section,x,Kind::primary,Origin::native,"full.structure"});
    readings.push_back({section,"d",U'丁',section,U'丁',Kind::shortcut,Origin::native,"shortcut.test"});
    const auto common = common_big5(directory / "Unihan_OtherMappings.txt");
    check(common == std::set<char32_t>{U'甲', U'乙'}, "Big5 interval");
    append_variant_readings(readings, forms, directory, common);
    const auto& added = readings.back();
    check(readings.size() == 5 && added.kind == Kind::alternate && added.text == U'甲' &&
          added.input_form == U'甲' && added.code == "abc" && added.rule_id == "alt.variant.19993",
          "only in-scope primary of uncommon direct variant");
    std::ofstream(directory / "Unihan_OtherMappings.txt") << "U+7532\tkBigFive\tinvalid\n";
    invalid([&] { common_big5(directory / "Unihan_OtherMappings.txt"); });
}
}

int main() {
    try { test(); }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
