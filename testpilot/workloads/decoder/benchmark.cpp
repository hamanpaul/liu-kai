// Verify against independent rows first. No keys or candidates in the reports.
#include "index.hpp"
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <tuple>
using namespace liukai;
using namespace std;

namespace {
using Clock = chrono::steady_clock;
using Codes = vector<string>;
using Forward = map<string, u32string>;
struct Job { unsigned mode; string key; char32_t ch = 0; };
using Jobs = vector<Job>;
struct Work { Jobs exact, stroke, reverse; };

void check(bool ok, const char* reason) {
    if (!ok) throw runtime_error(reason);
}
string read(const string& filename) {
    ifstream input(filename, ios::binary);
    check(input.good(), "missing image");
    return {istreambuf_iterator<char>(input), {}};
}
u32string values(const Section& s, Range rows) {
    u32string result;
    for (auto i=rows.first; i<rows.end; ++i) result.push_back(s.text(i));
    return result;
}
Codes codes(const Section& s, char32_t cp) {
    Codes result;
    auto rows=s.reverse(cp);
    for (auto i=rows.first; i<rows.end; ++i) result.push_back(s.code(s.reverse_row(i)));
    return result;
}

size_t probe(const Section& s, const Forward& table, string& key) {
    size_t count=0;
    if (!key.empty()) {
        auto found=table.find(key);
        auto r=s.exact(key);
        check(found==table.end() ? r.empty() : values(s,r)==found->second, "forward");
        ++count;
    }
    if (key.size()<4) for (char next:alphabet) {
        key.push_back(next);
        count+=probe(s,table,key);
        key.pop_back();
    }
    return count;
}

Work verify(const Index& index, const string& filename, ofstream& stats) {
    array<Forward,4> tables;
    array<map<char32_t,Codes>,4> back;
    array<map<string,pair<Row,Row>>,4> prefixes;
    ifstream input(filename);
    unsigned mode, scalar, freq, order;
    string key;
    size_t pairs=0, assists=0, probes=0;
    while (input>>mode>>key>>scalar>>freq>>order) {
        auto& s=index[mode];
        auto& rows=tables[mode][key];
        const auto range=s.exact(key);
        check(range.size()>rows.size(), "candidate count");
        auto row=range.first+static_cast<Row>(rows.size());
        check(s.code(row)==key && s.text(row)==scalar && s.order(row)==order &&
              s.frequency(row)==freq,"row content");
        rows.push_back(scalar);
        back[mode][scalar].push_back(key);
        for (size_t len=0;len<=key.size();++len) {
            auto& entry=prefixes[mode][key.substr(0,len)];
            ++entry.first;
            if (len<key.size()) entry.second|=symbol_bit(key[len]);
        }
        ++pairs;
    }
    check(input.eof() && pairs,"input rows");
    Work work;
    size_t total=0;
    for (unsigned m=0;m<4;++m) {
        const auto& s=index[m];
        const auto& table=tables[m];
        total+=s.size();
        string query;
        probes+=probe(s,table,query);
        for (const auto& [prefix,expected]:prefixes[m]) {
            auto range=s.prefix(prefix);
            check(range.size()==expected.first && s.next(prefix)==expected.second,"prefix or mask");
            for (auto i=range.first;i<range.end;++i)
                check(s.code(i).compare(0,prefix.size(),prefix)==0,"prefix rows");
        }
        for (const auto& [code,rows]:table) {
            work.exact.push_back({m,code});
            if (m==0) for (size_t i=1;i<=code.size();++i)
                work.stroke.push_back({m,code.substr(0,i)});
            size_t rank=1;
            for (char c:string_view("vrsfwlcb")) {
                auto typed=code+c;
                auto it=table.find(typed);
                u32string expected;
                if (it!=table.end()) expected=it->second;
                else if (rank<rows.size()) expected.push_back(rows[rank]);
                check(values(s,s.typed(typed))==expected,"assist precedence");
                ++rank;
                ++assists;
            }
        }
        for (auto& [ch,expected]:back[m]) {
            sort(expected.begin(),expected.end(),[](const string& a,const string& b) {
                return a.size()!=b.size() ? a.size()<b.size() : a<b;
            });
            check(codes(s,ch)==expected,"reverse order");
            work.reverse.push_back({m,{},ch});
        }
    }
    check(pairs==total,"image size");
    stats<<pairs<<','<<work.exact.size()<<','<<work.reverse.size()<<','<<probes<<','<<assists<<'\n';
    return work;
}

enum Kind { Exact, Stroke, Reverse };
template<Kind K> auto answer(const Section& section, const Job& job) {
    if constexpr (K==Reverse) return codes(section,job.ch);
    else return values(section,K==Exact ? section.exact(job.key) : section.typed(job.key));
}
template<Kind K> void measure(Jobs jobs, const Index& a, const Index& b, const char* kind, ofstream& out) {
    jobs.erase(remove_if(jobs.begin(),jobs.end(),[&](const Job& j) {
        auto one=answer<K>(a[j.mode],j);
        return one.empty() || one!=answer<K>(b[j.mode],j);
    }),jobs.end());
    check(!jobs.empty(),"no equal results");
    mt19937 rng(46);
    shuffle(jobs.begin(),jobs.end(),rng);
    uint64_t control=0;
    for (int round=-1;round<9;++round) for (int turn=0;turn<2;++turn) {
        const int which=(round+1+turn)%2;
        auto& index=which?b:a;
        uint64_t digest=0;
        const auto start=Clock::now();
        for (int batch=0;batch<9;++batch) for (const auto& j:jobs) {
            const auto& s=index[j.mode];
            if constexpr (K==Reverse) {
                auto r=s.reverse(j.ch);
                for (auto i=r.first;i<r.end;++i)
                    for (auto c:s.code(s.reverse_row(i))) digest=digest*31+c;
            } else {
                auto r=K==Exact ? s.exact(j.key) : s.typed(j.key);
                for (auto i=r.first;i<r.end;++i) digest=digest*31+s.text(i);
            }
        }
        const auto ns=chrono::duration<double,nano>(Clock::now()-start).count()/(9*jobs.size());
        if (round<0 && turn==0) control=digest;
        check(digest==control,"timed output mismatch");
        if (round>=0) out<<kind<<','<<round<<",B"<<which+2<<','<<jobs.size()<<','<<digest<<','<<ns<<'\n';
    }
}
} // namespace

int main(int argc,char** argv) try {
    if (argc==4) {
        auto data=read(argv[1]);
        const Index index(data);
        ofstream stats(argv[3]);
        stats<<"pairs,keys,reverse,probes,assists\n";
        verify(index,argv[2],stats);
        return 0;
    }
    check(argc==7,"arguments");
    auto first=read(argv[1]), second=read(argv[3]);
    const Index a(first), b(second);
    ofstream stats(argv[5]), speed(argv[6]);
    stats<<"pairs,keys,reverse,probes,assists\n";
    speed<<"scenario,round,index,count,checksum,ns\n"<<fixed<<setprecision(4);
    auto work=verify(a,argv[2],stats);
    verify(b,argv[4],stats);
    measure<Stroke>(move(work.stroke),a,b,"stroke",speed);
    measure<Exact>(move(work.exact),a,b,"exact",speed);
    measure<Reverse>(move(work.reverse),a,b,"reverse",speed);
    return 0;
} catch (const exception& error) {
    cerr<<error.what()<<'\n';
    return 1;
}
