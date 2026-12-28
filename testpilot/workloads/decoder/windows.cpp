// Each load sample runs in a fresh Windows process. File cache is not flushed.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include "dictionary.hpp"
#include "utf8.hpp"
#include "index.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <random>

namespace {
using Clock = std::chrono::steady_clock;
using namespace liukai;
using namespace std;

void check(bool ok, const char* why) {
    if (!ok) throw runtime_error(why);
}
PROCESS_MEMORY_COUNTERS_EX memory() {
    PROCESS_MEMORY_COUNTERS_EX info{};
    check(GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&info),sizeof(info)), "process counters unavailable");
    return info;
}
string read(const char* path) {
    ifstream source(path,ios::binary|ios::ate);
    check(source.good() && source.tellg()>0,"image open");
    string data(static_cast<size_t>(source.tellg()),0);
    source.seekg(0);
    source.read(data.data(),static_cast<streamsize>(data.size()));
    check(source.good(),"image read");
    return data;
}
boshiamy::Dictionary legacy(const char* file) {
    ifstream in(file,ios::binary);
    return boshiamy::load_dictionary(in);
}
void counters(const PROCESS_MEMORY_COUNTERS_EX& base, Clock::time_point start, size_t pairs) {
    auto elapsed=chrono::duration_cast<chrono::microseconds>(Clock::now()-start).count();
    auto used=memory();
    cout<<pairs<<','<<elapsed<<','<<int64_t(used.PrivateUsage)-int64_t(base.PrivateUsage)
        <<','<<int64_t(used.WorkingSetSize)-int64_t(base.WorkingSetSize)<<'\n';
}
char32_t scalar(string_view text) {
    size_t at=0;
    char32_t value=0;
    check(boshiamy::decode_utf8_scalar(text,at,value) && at==text.size(),"non-scalar test record");
    return value;
}
u32string original(const boshiamy::CodeTable& table,string_view key) {
    u32string result;
    for (auto row:table.typed(key,[](auto){return true;})) result.push_back(scalar(table.text(row)));
    return result;
}
u32string shared(const Section& table,string_view key) {
    auto r=table.typed(key);
    u32string result;
    for (auto i=r.first;i<r.end;++i) result.push_back(table.text(i));
    return result;
}
void compare(const char* tsv,const char* image) {
    auto dict=legacy(tsv);
    auto bytes=read(image);
    const Index index(bytes);
    size_t keys=0, pairs=0;
    vector<string> strokes;
    for (unsigned mode=0;mode<4;++mode) {
        auto& before=dict.sections[mode].get();
        auto& after=index[mode];
        auto& order=before.ordered();
        check(order.size()==after.size(),"mode size");
        for (Row row=0;row<after.size();++row) {
            auto code=before.code(order[row]), text=before.text(order[row]);
            check(code==after.code(row) && scalar(text)==after.text(row),"row order");
            auto codes=before.codes_of(text);
            const auto reverse=after.reverse(after.text(row));
            check(codes.size()==reverse.size(),"reverse size");
            for (Row i=0;i<reverse.size();++i)
                check(codes[i]==after.code(after.reverse_row(reverse.first+i)),"reverse");
            ++pairs;
            if (row && code==before.code(order[row-1])) continue;
            ++keys;
            if (!mode) for (size_t l=1;l<=code.size();++l) strokes.emplace_back(code.substr(0,l));
            check(original(before,code)==shared(after,code),"exact");
            for (auto suffix:string_view("vrsfwlcb")) {
                auto extra=string(code)+suffix;
                check(original(before,extra)==shared(after,extra),"assist");
            }
        }
    }
    auto& table=dict.sections[0].get();
    for (const auto& key:strokes) check(original(table,key)==shared(index[0],key),"stroke");
    std::mt19937 random(46);
    shuffle(strokes.begin(),strokes.end(),random);
    uint64_t expected=0;
    for (int r=-1;r<9;++r) for (int turn=0;turn<2;++turn) {
        const auto which=(r+turn+1)%2;
        uint64_t checksum=0;
        auto start=Clock::now();
        for (const auto& code:strokes) {
            auto result=which?shared(index[0],code):original(table,code);
            for (auto cp:result) checksum=31*checksum+cp;
        }
        auto ns=chrono::duration<double,nano>(Clock::now()-start).count()/strokes.size();
        if (r<0 && turn==0) expected=checksum;
        check(checksum==expected,"timed outputs");
        if (r>=0) cout<<r<<','<<which<<','<<pairs<<','<<keys<<','<<strokes.size()<<','<<ns<<'\n';
    }
}
} // namespace

int main(int argc,char** argv) try {
    check(argc==4,"arguments");
    string action=argv[1];
    const auto base=memory();
    const auto start=Clock::now();
    if (action=="tsv") {
        auto dict=legacy(argv[2]);
        for (auto& mode:dict.sections) {
            auto& section=mode.get();
            section.ordered();
            section.with_text("");
        }
        counters(base,start,dict.entries);
    } else if (action=="index") {
        auto bytes=read(argv[3]);
        const liukai::Index index(bytes);
        size_t n=0;
        for (unsigned m=0;m<4;++m) n+=index[m].size();
        counters(base,start,n);
    } else compare(argv[2],argv[3]);
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
