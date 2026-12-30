#pragma once

#include "../structure.hpp"

// The names here have no Unicode-specific semantics. Each comparison uses
// identical IDS, root inventory and medians, changing only the requested rule.
inline bool test_structure(unsigned id) {
    using namespace liukai::engine;
    RuleData d;
    geo::Strokes paths;
    for (auto root : std::u32string_view(U"木口人丨丶田囗匚十冫辶"))
        d.roots[root] = 'a';
    d.widths = {{U'木', 4}, {U'口', 3}, {U'人', 2}, {U'丨', 1}, {U'丶', 1}};
    d.dots.insert(U'丶');
    auto add = [&](char32_t c, geo::Paths lines) {
        auto& glyph = paths[c];
        glyph.original = lines;
        glyph.sampled.clear();
        for (const auto& line : lines) glyph.sampled.push_back(geo::resample(line));
    };
    auto read = [&](std::u32string shape, unsigned disabled = 0) {
        d.ids[U'甲'] = {std::move(shape)};
        return StructureReader(d, RuleSet{disabled}, &paths).read(U'甲');
    };
    auto pair = [&](const std::u32string& expr, const std::u32string& on, const std::u32string& off) {
        return read(expr).parts == on && read(expr, id).parts == off;
    };
    switch (id) {
    case 1: {
        // A shape without its own scalar is reusable across named hosts.
        const char32_t fragment = 0x110000;
        d.roots[fragment] = 'x';
        d.fragments[U"⿱木口"] = fragment;
        if (!pair(U"⿳人木口", std::u32string{U'人', fragment}, U"人木口") ||
            read(U"⿲人木口").parts != U"人木口") return false;
        d.fragments.clear();
        d.fragments[U"⿻十口"] = fragment;
        if (!pair(U"⿰木⿻十口", std::u32string{U'木', fragment}, U"木十口") ||
            !pair(U"⿱⿻十口人", std::u32string{fragment, U'人'}, U"十口人") ||
            read(U"⿻口十").parts != U"口十") return false;
        d.roots[U'林'] = 'a';
        d.widths[U'林'] = 8;
        d.ids[U'林'] = {U"⿰木木"};
        d.ids[U'乙'] = {U"⿰木口"};
        if (!pair(U"⿰木乙", U"林口", U"木木口") ||
            !pair(U"⿲木木口", U"林口", U"木木口") ||
            read(U"⿱木木").parts != U"木木" || read(U"⿰林木").parts != U"林木") return false;
        d.roots[U'明'] = 'e';
        d.widths[U'明'] = 5;
        d.ids[U'明'] = {U"⿰口人"};
        d.ids[U'乙'] = {U"⿲木口人"};
        if (!pair(U"⿰木乙", U"林明", U"木木口人")) return false;
        d.widths[U'林'] = 7;
        if (read(U"⿰木木").parts != U"木木") return false;
        d.widths[U'林'] = d.widths[U'森'] = 8;
        d.roots[U'森'] = 'a';
        d.ids[U'森'] = d.ids[U'林'];
        if (read(U"⿰木木").parts != U"木木") return false;
        d.ids[U'乙'] = {U"⿰木木", U"林"};
        return pair(U"⿱乙口", U"林口", U"木木口");
    }
    case 4:
        d.late.insert(U'辶');
        d.late.insert(U'凵');
        d.roots[U'凵'] = 'u';
        if (!pair(U"⿶凵木", U"木凵", U"凵木")) return false;
        return pair(U"⿺辶⿱木口", U"木口辶", U"辶木口") && read(U"⿰辶木").parts == U"辶木"
            && read(U"⿺⿰辶人口").parts == U"辶人口" && read(U"⿰木口人").parts == U"?";
    case 5:
    case 6: {
        const geo::Path upright{{0,100}, {0,0}};
        for (auto c : std::u32string_view(U"木口人")) add(c, {upright});
        add(U'甲', {{{80,100}, {80,0}}, {{10,95}, {10,0}}, {{40,100}, {40,0}}});
        if (id == 5) return pair(U"⿲木口人", U"口人木", U"木口人")
            && read(U"⿰木⿱口人").parts == U"木口人";
        add(U'甲', {{{10,35}, {10,0}}, {{40,60}, {40,0}}, {{80,90}, {80,0}}});
        if (!pair(U"⿰木⿰口人", U"人口木", U"木口人")) return false;
        add(U'甲', {{{10,35}, {10,0}}, {{40,60}, {40,0}}, {{80,90}, {20,90}}});
        return read(U"⿲木口人").parts == U"木口人";
    }
    case 7: {
        const geo::Path bar{{10,58}, {95,45}}, stem{{35,90}, {32,35}, {10,0}};
        add(U'木', {bar, stem});
        add(U'甲', {bar, stem, {{69,75},{78,61}}});
        if (!pair(U"⿱木丶", U"丶木", U"木丶") || read(U"⿱木丶").terminal != U'丶') return false;
        add(U'甲', {bar, stem, {{36,20},{44,10}}});
        if (read(U"⿱丶木").parts != U"木丶") return false;
        const geo::Path low{{0,25}, {25,20}}, dot{{50,100}, {55,95}};
        add(U'口', {low});
        add(U'甲', {low,bar,stem,dot});
        return pair(U"⿰口⿱木丶", U"口丶木", U"口木丶") && read(U"⿰口⿱丶木").parts == U"口丶木";
    }
    case 8: {
        if (read(U"⿴囗木").terminal != U'囗' || read(U"⿴囗木", id).terminal) return false;
        d.numerals.insert(U'田');
        d.ids[U'田'] = {U"⿴囗人"};
        if (!pair(U"⿴田木", U"囗人木", U"田木") || read(U"田").parts != U"田") return false;
        d.ids.erase(U'田');
        add(U'田', {{{0,600},{0,0}}, {{0,600},{600,600},{600,0}}, {{100,300},{500,300}},
                   {{300,800},{300,-200}}, {{0,0},{600,0}}});
        if (read(U"⿱木田").parts != U"木田") return false;
        paths[U'甲'] = paths[U'田'];
        return pair(U"甲", U"丨田丨", U"?");
    }
    case 9:
        d.roots[U'凵'] = 'u';
        return pair(U"⿶凵木", U"凵木", U"木凵") && read(U"⿷匚口").parts == U"匚口";
    case 10:
        d.walls.insert(U'匚');
        d.components[U'乙'] = U"丶匚";
        d.ids[U'丙'] = {U"⿰人人"};
        return pair(U"⿹⿶匚木口", U"木匚口", U"匚木口")
            && pair(U"⿹⿶乙木口", U"木丶匚口", U"丶匚木口")
            && pair(U"⿹⿺匚丶木", U"丶匚木", U"匚丶木")
            && pair(U"⿹⿻乙丙口", U"人人丶匚口", U"丶匚人人口")
            && read(U"⿰⿻乙丙口").parts == U"丶匚人人口"
            && read(U"⿹⿻乙⿱人人口").parts == U"丶匚人人口"
            && read(U"⿰匚木").parts == U"匚木" && read(U"⿶⿰人匚木").parts == U"人匚木";
    case 11:
        add(U'甲', {{{80,400},{145,330}}, {{70,100},{190,220}}});
        if (!pair(U"⿱丶丶", U"冫", U"丶丶")) return false;
        add(U'甲', {{{80,400},{145,330}}, {{70,100},{190,20}}});
        if (read(U"⿱丶丶").parts != U"丶丶") return false;
        add(U'甲', {{{0,600},{0,0}}, {{0,600},{600,600},{600,0}},
                   {{80,400},{145,330}}, {{70,100},{190,220}},{{0,0},{600,0}}});
        return pair(U"⿴囗⿱丶丶", U"囗冫", U"囗丶丶");
    case 12: {
        d.components[U'乙'] = U"口人";
        d.components[U'木'] = U"十人";
        d.ids[U'乙'] = {U"乙"};
        const auto nested = read(U"⿰乙⿱木乙");
        d.ids[U'丙'] = {U"⿰丁口"};
        d.ids[U'丁'] = {U"⿰丙口"};
        return nested.parts == U"口人木口人" && nested.used_components == std::set<char32_t>{U'乙'}
            && read(U"⿰乙木", id).parts == U"?木" && read(U"⿰木丙").parts.find(U'?') != std::u32string::npos;
    }
    case 13:
        d.components[U'木'] = U"十人";
        d.ids[U'乙'] = {U"⿰口口"};
        d.components[U'丙'] = U"十人";
        if (!pair(U"⿻木乙", U"十口口人", U"木口口")
            || read(U"⿻丙乙").parts != U"十人口口"
            || read(U"⿻木乙").used_components != std::set<char32_t>{U'木'}) return false;
        // A named mirrored pair needs a shared cut, one identified side
        // and a consistent count. An anonymous count has no root identity.
        d.ids[U'丁'] = {U"⿰②口"};
        d.widths[U'丁'] = 5;
        d.components[U'丁'] = U"口口";
        if (!pair(U"⿻木丁", U"十口口人", U"木口口") ||
            !pair(U"⿴丁人", U"口人口", U"口口人") ||
            read(U"⿴丁⿰人十").parts != U"口口人十" ||
            read(U"⿻木⿰②口").parts != U"木?口" ||
            read(U"⿻木丁").used_components != std::set<char32_t>{U'木', U'丁'}) return false;
        d.widths[U'丁'] = 4;
        if (read(U"⿴丁人").parts != U"口口人") return false;
        d.components.clear();
        d.ids[U'木'] = {U"⿱十人"};
        return pair(U"⿻木乙", U"十口口人", U"木口口")
            && read(U"⿻木⿰口人").parts == U"木口人" && read(U"⿰木乙").parts == U"木口口"
            && read(U"⿻木乙").used_components.empty();
    default:
        return false;
    }
}
