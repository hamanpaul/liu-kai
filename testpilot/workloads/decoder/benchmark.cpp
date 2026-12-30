// Verify against independent rows first. No keys or candidates in the reports.
#include "index.hpp"
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <random>
#include <tuple>
#include <vector>
using namespace liukai;
using namespace std;

namespace {
using Clock = chrono::steady_clock;
using Codes = vector<string>;
using Forward = map<string, u32string>;
struct Job { unsigned mode; string key; char32_t ch = 0; };
using Jobs = vector<Job>;
struct Work { Jobs exact, stroke, reverse, next; };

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

using Prefixes = map<string,pair<Row,Row>>;
size_t probe(const Section& s, const Forward& table, const Prefixes& prefixes, string& key) {
    size_t count=0;
    if (!key.empty()) {
        auto found=table.find(key);
        auto r=s.exact(key);
        check(found==table.end() ? r.empty() : values(s,r)==found->second, "forward");
        ++count;
    }
    if (key.size()==4) return count;
    auto prefix=prefixes.find(key);
    check(s.next(key)==(prefix==prefixes.end()?0:prefix->second.second),"mask on every prefix");
    for (char next:alphabet) {
        key.push_back(next);
        count+=probe(s,table,prefixes,key);
        key.pop_back();
    }
    return count;
}

Work verify(const Index& index, const string& filename, ofstream& stats) {
    array<Forward,4> tables;
    array<map<char32_t,Codes>,4> back;
    array<Prefixes,4> prefixes;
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
        probes+=probe(s,table,prefixes[m],query);
        for (const auto& [prefix,expected]:prefixes[m]) {
            if (expected.second) work.next.push_back({m,prefix});
            auto range=s.prefix(prefix);
            check(range.size()==expected.first,"prefix");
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

// A request opens an independent results list only at the last keystroke.
// Eager probes discard unrequested rows. Consume their ranges to force real work.
enum Policy { MainOnly, OnDemand, Eager };
struct Key { string code; bool request; };
struct Batch {
    uint64_t primary=0, expanded=0, fetched=0;
    size_t reads=0;
};
template<Policy P>
Batch replay(const Section& main, const Section& extra, const vector<Key>& trace) {
    Batch batch;
    for (const auto& key:trace) {
        auto r=main.typed(key.code);
        batch.primary=batch.primary*31+r.size();
        for (auto i=r.first;i<r.end;++i) batch.primary=batch.primary*31+main.text(i);
        if (P==MainOnly || (P==OnDemand && !key.request)) continue;
        auto more=extra.exact(key.code);
        ++batch.reads;
        batch.fetched=batch.fetched*31+more.size();
        if (key.request) {
            check(!more.empty(),"missing requested expansion");
            for (auto i=more.first;i<more.end;++i) batch.expanded=batch.expanded*31+extra.text(i);
        }
    }
    return batch;
}

void demand(const Section& main, const Section& extra, const Work& base, const Work& extension, ofstream& out) {
    vector<string> codes, added;
    for (const auto& job:base.exact) if (!job.mode) codes.push_back(job.key);
    for (const auto& job:extension.exact) if (!job.mode) added.push_back(job.key);
    check(!codes.empty() && !added.empty(),"missing traditional codes");
    mt19937 rng(46);
    shuffle(codes.begin(),codes.end(),rng);
    shuffle(added.begin(),added.end(),rng);
    const array<const char*,3> labels={"main","demand","eager"};
    const array<decltype(&replay<MainOnly>),3> policies={replay<MainOnly>,replay<OnDemand>,replay<Eager>};
    out<<"percent,requests,keys,policy,round,batch,reads,primary,expanded,fetched,ns\n";
    for (unsigned percent:{0,1,10,100}) {
        const auto requests=codes.size()*percent/100;
        vector<Key> segments, trace;
        for (size_t i=0;i<codes.size();++i)
            segments.push_back({i<requests?added[i%added.size()]:codes[i],i<requests});
        shuffle(segments.begin(),segments.end(),rng);
        for (const auto& item:segments)
            for (size_t n=1;n<=item.code.size();++n)
                trace.push_back({item.code.substr(0,n),item.request && n==item.code.size()});
        const auto primary=replay<MainOnly>(main,extra,trace);
        const auto full=replay<Eager>(main,extra,trace);
        for (int round=0;round<9;++round) for (int turn=0;turn<3;++turn) {
            int p=(round+turn)%3;
            for (int batch=-1;batch<9;++batch) {
                const auto start=Clock::now();
                auto a=policies[p](main,extra,trace);
                auto ns=chrono::duration<double,nano>(Clock::now()-start).count()/trace.size();
                check(a.primary==primary.primary && a.expanded==(p==MainOnly?0:full.expanded),"policy outputs");
                check(a.reads==(p==MainOnly?0:p==OnDemand?requests:trace.size()),"unexpected extension read");
                if (batch>=0)
                    out<<percent<<','<<requests<<','<<trace.size()<<','<<labels[p]<<','<<round<<','
                       <<batch<<','<<a.reads<<','<<a.primary<<','<<a.expanded<<','<<a.fetched<<','<<ns<<'\n';
            }
        }
    }
}

enum Kind { Exact, Stroke, Reverse, Next };
template<Kind K> auto answer(const Section& section, const Job& job) {
    if constexpr (K==Reverse) return codes(section,job.ch);
    else if constexpr (K==Next) return section.next(job.key);
    else return values(section,K==Exact ? section.exact(job.key) : section.typed(job.key));
}
template<Kind K> void measure(Jobs jobs, const Index& a, const Index& b, const char* kind, ofstream& out, char** labels) {
    jobs.erase(remove_if(jobs.begin(),jobs.end(),[&](const Job& j) {
        auto one=answer<K>(a[j.mode],j);
        if constexpr (K==Next) return !one || one!=answer<K>(b[j.mode],j);
        else return one.empty() || one!=answer<K>(b[j.mode],j);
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
            if constexpr (K==Next) {
                digest=digest*31+s.next(j.key);
            } else if constexpr (K==Reverse) {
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
        if (round>=0) out<<kind<<','<<round<<','<<labels[which]<<','<<jobs.size()<<','<<digest<<','<<ns<<'\n';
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
    check(argc==9,"arguments");
    auto first=read(argv[1]), second=read(argv[3]);
    const Index a(first), b(second);
    ofstream stats(argv[5]), speed(argv[6]);
    stats<<"pairs,keys,reverse,probes,assists\n";
    speed<<fixed<<setprecision(4);
    auto work=verify(a,argv[2],stats);
    auto extension=verify(b,argv[4],stats);
    if (string_view(argv[8])=="extension") {
        demand(a[0],b[0],work,extension,speed);
        return 0;
    }
    speed<<"scenario,round,index,count,checksum,ns\n";
    measure<Stroke>(move(work.stroke),a,b,"stroke",speed,argv+7);
    measure<Exact>(move(work.exact),a,b,"exact",speed,argv+7);
    measure<Reverse>(move(work.reverse),a,b,"reverse",speed,argv+7);
    measure<Next>(move(work.next),a,b,"next",speed,argv+7);
    return 0;
} catch (const exception& error) {
    cerr<<error.what()<<'\n';
    return 1;
}
