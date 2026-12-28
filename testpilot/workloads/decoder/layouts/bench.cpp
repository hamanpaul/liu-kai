#include "poc.hpp"
#include <iomanip>
#include <type_traits>
#include <sstream>
using namespace poc;
using namespace std;
using Timer = chrono::steady_clock;
double ns(Timer::time_point begin) {
    return chrono::duration<double, nano>(Timer::now() - begin).count();
}
constexpr string_view assist = "vrsfwlcb";
struct Row {
    string code, text;
    unsigned freq, order;
};
struct Truth {
    array<vector<Row>, 4> rows;
    array<map<string, Result>, 4> expected, back;
    explicit Truth(const string &path) {
        ifstream f(path);
        require(f.good(), "missing dictionary");
        string l;
        getline(f, l);
        while (getline(f, l)) {
            istringstream in(l);
            string sec;
            Row r;
            require(bool(in >> sec >> r.code >> r.text >> r.freq >> r.order), "invalid row");
            size_t s = boshiamy::section_named(sec);
            require(s < 4 && r.order == rows[s].size(), "original order");
            rows[s].push_back(r);
            expected[s][r.code].put(bytes(r.text));
            back[s][r.text].put(bytes(r.code));
        }
        for (auto &mode : back)
            for (auto &[ch, items] : mode) {
                auto unpack = [](u32 x) {
                    string r;
                    while (x) {
                        r.push_back(char(x & 255));
                        x >>= 8;
                    }
                    return r;
                };
                sort(items.v.begin(), items.v.begin() + items.n, [&](auto a, auto b) {
                    string x = unpack(a), y = unpack(b);
                    return x.size() != y.size() ? x.size() < y.size() : x < y;
                });
            }
    }
};
template <Kind K> void typed(const Decoder<K> &d, int s, string_view code, Result &out) {
    d.forward(s, code, out);
    if (out.n || code.size() < 2)
        return;
    auto i = assist.find(code.back());
    if (i == string_view::npos)
        return;
    Result base;
    d.forward(s, code.substr(0, code.size() - 1), base);
    if (i + 1 < base.n)
        out.put(base.v[i + 1]);
}
template <Kind K> void verify(const Decoder<K> &d, const Truth &truth, const Decoder<Tsv> &ref) {
    u64 pairs = 0, hits = 0, reverse = 0, miss = 0, extra = 0, assistHits = 0;
    for (int s = 0; s < 4; s++) {
        if constexpr (K != Tsv) {
            const auto &t = d.section[s];
            vector<bool> seen(t.n);
            require(t.n == truth.rows[s].size(), "wrong row count");
            for (u32 i = 0; i < t.n; i++) {
                auto ord = t.ord(i);
                require(ord < t.n && !seen[ord], "wrong order");
                seen[ord] = true;
                const auto &r = truth.rows[s][ord];
                require(t.fullkey(i) == key(r.code) && t.cp(i) == scalar(r.text) &&
                            t.weight(i) == r.freq,
                        "tuple mismatch");
            }
        }
        for (auto &[code, expected] : truth.expected[s]) {
            Result out;
            d.forward(s, code, out);
            if (!(out == expected))
                throw runtime_error("candidate mismatch");
            ++hits;
            pairs += out.n;
            for (char c : assist) {
                string query = code + c;
                Result actual, origin;
                typed(d, s, query, actual);
                auto &win = *ref.section[s];
                for (auto i : win.typed(query, [](auto) { return true; }))
                    origin.put(bytes(win.text(i)));
                if (!(actual == origin))
                    throw runtime_error("assist mismatch");
                ++extra;
                if (!truth.expected[s].count(query) && origin.n)
                    ++assistHits;
            }
        }
        for (auto &[text, expected] : truth.back[s]) {
            Result out;
            d.reverse(s, text, out);
            require(out == expected, "reverse mismatch");
            ++reverse;
        }
        // Full set of valid 1..4 symbol strings, not a sample of invalid MPH inputs.
        string q;
        auto walk = [&](auto &&self) -> void {
            for (char c : alphabet) {
                q.push_back(c);
                if (!truth.expected[s].count(q)) {
                    Result out;
                    d.forward(s, q, out);
                    if (out.n)
                        throw runtime_error("false hit");
                    ++miss;
                }
                if (q.size() < 4)
                    self(self);
                q.pop_back();
            }
        };
        walk(walk);
        for (auto bad : {"", "?", "abc!", "zzzzz", "AB", "0"}) {
            Result out;
            d.forward(s, bad, out);
            require(!out.n, "malformed key");
        }
    }
    require(hits == 56620 && pairs == 71897 && reverse == 41446 && hits + miss == 3817216, "coverage");
    cout << names[K] << "," << pairs << "," << hits << "," << reverse << "," << miss << "," << extra
         << "," << assistHits << "\n";
}

struct Task {
    int s;
    string q;
};
using Work = vector<Task>;
struct Traces {
    Work all, trad, mixed, reverse, stroke;
    explicit Traces(const Truth &t) {
        mt19937 rng(78653);
        for (int s = 0; s < 4; s++) {
            for (const auto &[q, _] : t.expected[s]) {
                all.push_back({s, q});
                if (s == 0)
                    trad.push_back({s, q});
            }
            for (const auto &[q, _] : t.back[s])
                reverse.push_back({s, q});
        }
        shuffle(all.begin(), all.end(), rng);
        shuffle(trad.begin(), trad.end(), rng);
        shuffle(reverse.begin(), reverse.end(), rng);
        mixed = all;
        for (auto &[s, q] : all) {
            string neg;
            do {
                neg.clear();
                for (int i = 0; i < 4; ++i)
                    neg.push_back(alphabet[rng() % 31]);
            } while (t.expected[s].count(neg));
            mixed.push_back({s, neg});
        }
        shuffle(mixed.begin(), mixed.end(), rng);
        for (auto &[s, q] : trad)
            for (size_t i = 1; i <= q.size(); ++i)
                stroke.push_back({s, q.substr(0, i)});
    }
};
template <Kind K, int Type>
void speed(const Decoder<K> &d, const Work &tasks, string_view scenario, int rounds) {
    auto batch = [&]() {
        u64 check = 0;
        for (const auto &[s, q] : tasks) {
            Result out;
            if constexpr (Type == 1)
                d.reverse(s, q, out);
            else if constexpr (Type == 2)
                typed(d, s, q, out);
            else
                d.forward(s, q, out);
            check = check * 131 + out.digest();
        }
        return check;
    };
    // Always consume the entire candidate list. Each time sample is a full batch.
    u64 digest = batch();
    vector<double> results;
    results.reserve(rounds);
    for (int r = 0; r < rounds; ++r) {
        auto start = Timer::now();
        auto x = batch();
        auto cost = ns(start);
        require(x == digest, "unstable output");
        results.push_back(cost / tasks.size());
    }
    for (int i = 0; i < rounds; ++i)
        cout << names[K] << "," << scenario << "," << tasks.size() << "," << digest << "," << i << ","
             << results[i] << "\n";
}
PROCESS_MEMORY_COUNTERS_EX sample() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof(c);
    require(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&c),
                                 sizeof(c)),
            "memory counters");
    return c;
}
u64 resident(const Mapped &f) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    vector<PSAPI_WORKING_SET_EX_INFORMATION> p((f.length + si.dwPageSize - 1) / si.dwPageSize);
    for (size_t i = 0; i < p.size(); ++i)
        p[i].VirtualAddress = const_cast<u8 *>(f.ptr + i * si.dwPageSize);
    require(QueryWorkingSetEx(GetCurrentProcess(), p.data(), p.size() * sizeof(p[0])),
            "QueryWorkingSetEx");
    u64 bytes = 0;
    for (auto &page : p)
        if (page.VirtualAttributes.Valid)
            bytes += si.dwPageSize;
    return bytes;
}
template <Kind K> void memory(const string &path, bool trad) {
    // No oracle, trace or intermediate TSV reference in this fresh process.
    sample();
    Timer::now();
    auto before = sample();
    auto t = Timer::now();
    Decoder<K> d(path, trad);
    Result first;
    d.forward(0, "ffy", first);
    auto first_ns = ns(t);
    require(first.n == 4, "cold first");
    // Exercise all resident forward and reverse indexes for the chosen modes.
    u64 check = 0;
    for (int s = 0; s < (trad ? 1 : 4); ++s) {
        if constexpr (K == Tsv) {
            auto &tab = *d.section[s];
            for (auto i : tab.ordered()) {
                auto f = tab.with_code(tab.code(i)), r = tab.with_text(tab.text(i));
                check += u64(f.end() - f.begin()) + (r.end() - r.begin());
            }
        } else {
            auto &tab = d.section[s];
            for (u32 i = 0; i < tab.n; ++i) {
                u32 end = 0, start = tab.slot(tab.fullkey(i), end);
                require(start < end, "index bounds");
                check += start + tab.cp(readval<u16>(tab.rev + 2 * i));
            }
        }
    }
    auto after = sample();
    auto mapped = [&]() -> u64 {
        if constexpr (K != Tsv)
            return resident(d.file);
        else
            return 0;
    }();
    cout << names[K] << "," << (trad ? "trad" : "full") << "," << first_ns << "," << before.PrivateUsage
         << "," << after.PrivateUsage << "," << before.WorkingSetSize << "," << after.WorkingSetSize
         << "," << after.PeakWorkingSetSize << "," << mapped << "," << check << "\n";
}

int main(int argc, char **argv) try {
    require(argc >= 5, "mode variant tsv build [rounds]");
    // Pin this benchmark thread only. No system power or priority changes.
    DWORD_PTR allowed = 0, system = 0;
    require(GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system), "affinity");
    DWORD_PTR core = (allowed & (1ULL << 4)) ? (1ULL << 4) : allowed & (~allowed + 1);
    require(SetThreadAffinityMask(GetCurrentThread(), core) != 0, "thread affinity");
    string mode = argv[1], variant = argv[2], tsv = argv[3], dir = argv[4];
    cout << fixed << setprecision(3);
    auto run = [&](auto tag) {
        constexpr Kind K = decltype(tag)::value;
        string path = K == Tsv ? tsv : dir;
        if (mode == "full" || mode == "trad") {
            memory<K>(path, mode == "trad");
            return;
        }
        Truth t(tsv);
        Decoder<K> d(path, false);
        if (mode == "verify") {
            Decoder<Tsv> legacy(tsv, false);
            verify(d, t, legacy);
            return;
        }
        require(mode == "speed", "unknown command");
        Traces w(t);
        int r = argc > 5 ? stoi(argv[5]) : 6;
        speed<K, 0>(d, w.all, "all", r);
        speed<K, 0>(d, w.trad, "trad", r);
        speed<K, 0>(d, w.mixed, "mixed", r);
        speed<K, 2>(d, w.stroke, "stroke", r);
        speed<K, 1>(d, w.reverse, "reverse", r);
    };
    if (variant == "sorted")
        run(integral_constant<Kind, Sorted>{});
    else if (variant == "prefix")
        run(integral_constant<Kind, Prefix>{});
    else if (variant == "tight")
        run(integral_constant<Kind, Tight>{});
    else if (variant == "mph")
        run(integral_constant<Kind, Mph>{});
    else if (variant == "trie")
        run(integral_constant<Kind, Trie>{});
    else if (variant == "hint")
        run(integral_constant<Kind, Hint>{});
    else if (variant == "tsv")
        run(integral_constant<Kind, Tsv>{});
    else
        throw runtime_error("unsupported variant");
    return 0;
} catch (const exception &e) {
    cerr << e.what() << '\n';
    return 1;
}
