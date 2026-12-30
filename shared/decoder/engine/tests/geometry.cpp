#include "../strokes.hpp"

#include <cassert>
#include <iostream>
#include <sstream>

using namespace liukai::engine::geo;

namespace {

void records() {
    auto read = [](const std::string& records) {
        std::istringstream input(records);
        return read_strokes(input, "synthetic");
    };
    const std::string a = R"({"character":"甲","medians":[[[0,0],[4,0]],[[2,2],[2,-2]]]})";
    const std::string b = R"({"medians":[[[1e2, -1.5]]],"character":"\ud840\udc00","strokes":[""]})";
    const std::string space = R"({"character":"\u3000","medians":[],"strokes":[]})";
    auto data = read("\xef\xbb\xbf" + space + "\r\n" + a + "\n" + b + "\n" + a);
    assert(data.size() == 2 && data.at(U'甲').original[1].size() == 2);
    assert(data.at(U'甲').sampled[1].size() == 5);
    assert(data.at(U'𠀀').sampled[0][3].y == -1.5);
    auto reject = [&](const std::string& bad) {
        try { read(a + "\n" + bad + "\n"); }
        catch (const std::runtime_error& e) {
            assert(std::string(e.what()).find("synthetic:2:") == 0);
            return;
        }
        throw std::runtime_error("invalid stroke data accepted");
    };
    reject(R"({"character":"甲","medians":[[[0,0],[2,0],[4,0]],[[2,2],[2,-2]]]})");
    reject(R"({"character":"甲","medians":[],"strokes":[]})");
    reject(R"({"character":"\u3000","medians":[],"strokes":["M0,0"]})");
    reject(R"({"character":"甲"})");
    reject(R"({"medians":[[[0,0]]]})");
    reject(R"({"character":"甲乙","medians":[[[0,0]]]})");
    reject(R"({"character":"\udfff","medians":[[[0,0]]]})");
    reject(a + "x");
    for (auto medians : {"[]", "[[]]", "[[[1]]]", "[[[1,2,3]]]", "[[[true,0]]]",
                         R"([[[0,"x"]]])", "[[[0,NaN]]]", "[[[0,1e9999]]]", "[[[0,+1]]]"}) {
        reject(std::string(R"({"character":"乙","medians":)") + medians + "}");
    }
}

void contacts() {
    const Path bar{{0,175},{400,175}}, stem{{200,300},{200,0}};
    const Path folded{{200,300},{200,0},{600,0},{600,140}}, slash{{350,350},{50,0}};
    assert(crossing(folded, bar) == 'j');
    assert(crossing(bar, {{200,175},{200,0}}) == '?');
    assert(whole_relation({bar, folded}, 'j') == '?');
    assert(whole_relation({folded, bar}, 'j') == '?');
    assert(whole_relation({stem, bar}, 'j') == 'j');
    assert(whole_relation({bar, slash}, 'x') == 'x');
    assert(whole_relation({bar, slash}, 'j') == '?');
    assert(whole_relation({bar, {{200,300},{200,180},{200,180},{200,0}}}, 'j') == 'j');
    assert(whole_relation({bar, {{200,300},{200,160},{200,230},{200,0}}}, 'j') == '?');
    assert(whole_relation({bar, folded}, 'o') == 'o');
    for (double k : {.25, 1., 5.}) {
        auto contact = [k](Paths paths) {
            for (auto& path : paths)
                for (auto& p : path) p = {p.x * k + 10, p.y * k - 50};
            return through_tail(paths);
        };
        Path cap{{0,200},{300,200},{285,40},{260,55}}, base{{0,0},{200,0}};
        assert(contact({cap, {{210,340},{155,134},{20,0}}}) == 'x');
        assert(contact({cap, {{188,198},{155,134},{20,0}}}) == '?');
        assert(contact({cap, stem}) == 'j' && contact({stem, bar}) == 'j');
        assert(contact({bar, folded}) == '?');
        assert(contact({stem, {{50,300},{350,0}}, bar}) == '?');
        assert(contact({{{0,100},{100,0},{200,100}}, base}) == '?');
        assert(contact({{{0,100},{100,0},{200,-100}}, base}) == 'x');
    }
    Path crossbar{{100,400},{800,400}}, fall{{580,700},{220,100}}, bottom{{470,240},{740,240}};
    assert(classify({crossbar, fall}, 0, 1) == 'x');
    assert(classify({fall, bottom, crossbar}, 2, 0) == 'j');
    assert(classify({crossbar, fall, bottom, {{160,910},{700,910}}}, 0, 1) == 'j');
    assert(classify({crossbar, fall, bottom, {{580,700},{800,700}}}, 0, 1) == 'x');
    assert(classify({crossbar, fall, {{100,240},{730,240}}}, 0, 1) == 'x');
    assert(classify({crossbar, fall, {{160,405},{250,405}}}, 0, 1) == '?');
    assert(classify({crossbar, {}}, 0, 1) == '?');
}

void segments() {
    Path h = resample({{100,300},{100,300},{200,300},{500,300}});
    assert(h.size() == 5 && h[1].x == 200 && h[2].x == 300 && h.back().x == 500);
    Path v = resample({{300,500},{300,100}}), point = resample({{800,500},{900,400}});
    Path p = resample({{500,500},{100,100}}), n = resample({{100,500},{500,100}});
    Path left = resample({{0,600},{0,0}}), base = resample({{0,0},{600,0}});
    Path bend = resample({{0,600},{600,600},{600,0}});
    Paths box{left, bend, h, v, base};
    assert(full_frame(box) && !full_frame({left,bend,base}) && !full_frame({}));
    assert(tail({point}) == 'a' && tail({h}) == 'e' && tail({v}) == 'i');
    assert(tail({h,point,point,point,point,point,v}) == 'j');
    assert(tail({resample({{0,600},{0,300},{600,300},{600,0}})}) == 'k');
    assert(tail({resample({{0,600},{0,0},{600,0}})}) == 'l');
    assert(tail({p}) == 'p' && tail({n}) == 'n' && tail({p,n}) == 'x');
    assert(tail({bend}) == 'y' && tail(box) == 'o');
    assert(signature({h,v,p,n}) == "hvpn");
    Path high{{100,600},{155,540}}, mid{{80,400},{145,330}}, rise{{70,100},{190,220}};
    assert(dots({high,mid,rise}) == U"氵" && dots({mid,rise}) == U"冫");
    assert(dots({high,mid}).empty());
    Paths fire;
    for (double x : {50,200,350,500}) fire.push_back({{x,140},{x+30,55}});
    assert(dots(fire) == U"灬");
    assert(grid(box).empty());
    const Segmenter seg({{U'十', {{}, {h,v}}}}, U"十");
    assert(seg.split(box, true) == U"囗十");
    assert(seg.split({point,h,v,point}) == U"丶十丶");
    assert(seg.split({point,point,h,v}).empty());
    assert(seg.split({point,h,v,point}, true).empty());
    assert(seg.split({h,v,resample({{900,500},{1300,500}}),resample({{1100,700},{1100,300}})}) == U"十十");
    Path top = resample({{150,650},{850,650}}), bottom = resample({{100,350},{900,350}});
    Path through = resample({{500,850},{500,100}});
    assert(classify_bars({top,bottom,through}) == 'q');
    assert(classify_bars({top,bottom,{{500,650},{500,100}}}) == 'g');
    assert(classify_bars({top,bottom,{{500,685},{500,100}}}) == '?');
    Path free = resample({{1000,700},{1100,300}});
    assert(seg.split({top,bottom,through,free}).empty());
    assert(seg.split({top,bottom,through,free}, false, true) == U"q丨");
    assert(seg.split({top,bottom,through,resample({{800,850},{150,100}})}, false, true).empty());
}

void frames() {
    Path left{{50,640},{110,570},{175,125}}, bend{{110,605},{670,655},{760,615},{685,65}};
    Path base{{185,150},{680,215}}, bar{{190,380},{655,420}};
    for (double top : {630,820}) for (double bottom : {185,-60}) {
        Path stem{{420,top},{410,bottom}};
        std::u32string roots = top == 820 ? U"丨田" : U"田";
        if (bottom < 0) roots += U'丨';
        Paths paths{left,bend,bar,base,stem};
        assert(grid(paths, true) == roots);
        assert(grid({left,bend,stem,bar,base}, true) == roots);
        for (auto& path : paths)
            for (auto& p : path) p = {p.x / 5 + 90, p.y / 5 - 60};
        assert(grid(paths, true) == roots);
    }
    assert(grid({left,bend,bar,base,{{550,630},{550,130}}}, true) == U"田丨");
    assert(grid({left,bend,bar,base,{{420,460},{420,180}}}, true).empty());
    assert(grid({left,bend,{},base,{{420,820},{410,-60}}}, true).empty());
    assert(grid({{{0,600},{0,0}},{{0,600},{600,600},{600,0}},{{300,750},{300,-150}},
                 {{100,300},{500,300}},{{0,0},{600,0}}}) == U"丨田丨");
}

} // namespace

int main() {
    records();
    contacts();
    segments();
    frames();
    std::cout << "geometry tests passed\n";
}
