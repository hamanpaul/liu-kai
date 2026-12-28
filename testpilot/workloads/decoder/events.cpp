// Drive the same Windows composition state machine with its original and binary providers.
#include "dictionary.hpp"
#include "indexed_table.hpp"
#include <fstream>
#include <sstream>

namespace {
using namespace boshiamy;
void check(bool value) {
    if (!value) throw std::runtime_error("Windows key replay mismatch");
}
bool same(const std::vector<Candidate>& a,const std::vector<Candidate>& b) {
    return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),[](auto& x,auto& y){
        return x.text==y.text && x.reverse_code==y.reverse_code;
    });
}
void compare(const Outcome& a,const Outcome& b) {
    check(std::tie(a.commit,a.composition,a.mode,a.query,a.page,a.hint,a.hint_kind,a.no_match,
        a.candidate_selection,a.candidate_page_indices,a.query_preview,a.related_stage)==
        std::tie(b.commit,b.composition,b.mode,b.query,b.page,b.hint,b.hint_kind,b.no_match,
        b.candidate_selection,b.candidate_page_indices,b.query_preview,b.related_stage));
    check(same(a.candidates,b.candidates));
    check(bool(a.layout_candidates)==bool(b.layout_candidates));
    if (a.layout_candidates) check(same(*a.layout_candidates,*b.layout_candidates));
}
template<class Input>
Outcome step(Input& engine,char event) {
    switch (event) {
    case ' ': return engine.key(Key::Space,false,true);
    case '#': return engine.key(Key::Enter);
    case '>': return engine.key(Key::PageDown);
    case '<': return engine.key(Key::PageUp);
    case '~': return engine.key(Key::Backspace);
    case '^': return engine.key(Key::Up);
    case '!': return engine.key(Key::Down);
    case '%': return engine.key(Key::Escape);
    default: return engine.key(event,false,false,true);
    }
}
}

int main(int argc,char** argv) {
    check(argc==4 || (argc==5 && std::string_view(argv[4])=="--all"));
    std::ifstream table(argv[1],std::ios::binary),bytes(argv[2],std::ios::binary);
    auto dictionary=load_dictionary(table);
    auto legacy=dictionary.make_engine();
    auto shared=indexed_engine(std::string(std::istreambuf_iterator<char>(bytes),{}));
    if (argc==5) {
        unsigned codes=0,events=0;
        for (auto mode:{Mode::Traditional,Mode::Simplified,Mode::TradToSimplified,Mode::Japanese}) {
            const auto& source=dictionary.sections[section_of(mode)].get();
            std::string previous;
            for (auto row:source.ordered()) {
                std::string code(source.code(row));
                if (code==previous) continue;
                previous=code;
                legacy.set_mode(mode);
                shared.set_mode(mode);
                for (char c:code+" ") {
                    compare(step(legacy,c),step(shared,c));
                    ++events;
                }
                ++codes;
            }
        }
        std::ofstream out(argv[3]);
        out<<"{\"codes\":"<<codes<<",\"events\":"<<events<<"}\n";
        return 0;
    }
    std::istringstream source("星\tㄇㄚ\t1\n河\tㄇㄚ\t2\n雲\tㄇㄚ\t3\n海\tㄇㄚ\t1\n");
    auto readings=Readings::parse(source);
    legacy.set_readings(readings);
    shared.set_readings(readings);
    unsigned events=0,committed=0;
    for (auto mode:{Mode::Traditional,Mode::Simplified,Mode::TradToSimplified,Mode::Japanese,Mode::Fast}) {
        for (bool extensions:{true,false}) for (auto hint:{ReverseMode::All,ReverseMode::Shortest,ReverseMode::Recommended}) {
            for (std::string_view script:{"x ", "xv ", "xr ", "xra ", "x2", "x>!< ", "x#",
                 "xx ", "xz ", "xzz~ ", "'x !^!#", "';a8 !#", "x%", "az ", ". ", "z' ", "zzzz ",
                 "abcdefghijklmnopqrstuvwxyz#", ",,c x ", ",,j a "}) {
                legacy.set_mode(mode);
                shared.set_mode(mode);
                legacy.set_show_extensions(extensions);
                shared.set_show_extensions(extensions);
                legacy.set_reverse_mode(hint);
                shared.set_reverse_mode(hint);
                for (char c:script) {
                    auto a=step(legacy,c),b=step(shared,c);
                    compare(a,b);
                    if (!a.commit.empty()) ++committed;
                    if (a.candidates.size()==3) {
                        check(legacy.set_candidate_page_indices({0,2})==shared.set_candidate_page_indices({0,2}));
                        compare(legacy.snapshot(),shared.snapshot());
                    }
                    ++events;
                }
            }
        }
    }
    check(committed>0);
    // Guard against both branches making the same error in the two important collisions.
    shared.set_mode(Mode::Traditional);
    shared.key('x');
    check(shared.key('v').candidates.at(0).text=="月");
    shared.key(Key::Escape);
    shared.key('x');
    check(shared.key('r').candidates.at(0).text=="雲");
    std::ofstream out(argv[3]);
    out<<"{\"events\":"<<events<<",\"commits\":"<<committed<<",\"verified\":1}\n";
}
