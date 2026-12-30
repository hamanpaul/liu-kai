#include "engine_loader.hpp"
#include "lookup.hpp"
#include <fstream>
#include <iostream>
#include <sstream>

using namespace boshiamy;
static void check(bool ok,const std::string& label) { if (!ok) throw std::runtime_error(label); }
int main(int argc,char** argv) {
    check(argc==3,"fixture path");
    const auto dir=std::filesystem::absolute(argv[1]);
    auto base=[&]{return source_of(dir/"dictionary.a2");};
    const auto data=load_product_dictionary(dir,base());
    const Lookup lookup(data);
    std::ifstream input(argv[2]);
    std::string line;
    std::getline(input,line);
    int count=0;
    while(std::getline(input,line)) {
        std::istringstream row(line);
        int mode;
        std::string op,key,want,got;
        check(bool(row>>mode>>op>>key>>want),"contract row");
        const auto& table=data.sections.at(mode).get();
        if (op=="base" || op=="extra") continue;
        if (op=="exact" || op=="assist") {
            for(const auto& result:lookup.lookup_code(key,static_cast<Mode>(mode))) got+=result.text;
            if(op=="exact") {
                std::string ordered;
                for(auto id:table.with_code(key)) ordered+=table.text(id);
                check(ordered==want,"ordered "+key);
            }
        } else if(op=="next") {
            const auto image=std::make_shared<const liukai::Image>(
                read_image(base(),0,3000000),read_image(source_of(dir/"overflow.a2"),0,7000000));
            const IndexedTable indexed(image,mode);
            check(indexed.layers().has_prefix(key),key);
            for(char c:liukai::alphabet)
                if(indexed.layers().next(key)&liukai::symbol_bit(c)) got+=c;
        } else if(op=="reverse") {
            for(const auto& code:table.codes_of(key)) got+=code;
            check(table.best_code(key)==want,"best code");
        } else if(op=="rank") {
            auto engine=data.make_engine();
            std::istringstream readings(u8"甲\tㄇㄚ\n河\tㄇㄚ\n字\tㄇㄚ\n");
            engine.set_readings(Readings::parse(readings));
            engine.key('\'');
            engine.key('a');
            for(const auto& hit:engine.key(Key::Space).candidates) got+=hit.text;
        }
        check(got==want,op+" "+key+" got "+got);
        ++count;
    }
    check(count>0 && lookup.derived_text(u8"霧",Mode::Traditional).empty(),"extra assist");
    for (auto bytes:{std::string{},std::string("bad")}) {
        bool loaded=true;
        auto fallback=load_indexed_dictionary(base(),0,bytes,&loaded);
        check(!loaded && fallback.sections[0].get().best_code(u8"河")=="hhh" &&
              fallback.sections[0].get().codes_of(u8"雲").empty(),"fallback");
    }
    std::cout<<"Windows contract "<<count<<" passed\n";
}
