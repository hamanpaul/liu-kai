// Build once per release against its own engine, loader and dictionary headers.
// Only synthetic replay data or the approved compatibility corpus enter this process.
#include "engine_loader.hpp"
#include <psapi.h>
#include <fstream>
#include <iostream>
#ifdef LIUKAI_PROFILE_INDEX
#include <random>
#include "index.hpp"
#endif

using namespace boshiamy;
// MinGW steady_clock can round to microseconds, longer than most key events.
static int64_t ticks() {
    LARGE_INTEGER time;
    if (!QueryPerformanceCounter(&time)) throw std::runtime_error("performance counter");
    return time.QuadPart;
}

static PROCESS_MEMORY_COUNTERS_EX memory() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                              sizeof(counters))) throw std::runtime_error("process memory");
    return counters;
}

static std::filesystem::path registered;

int main(int argc, char** argv) try {
    if (argc != 4 && argc != 5) return 2;
    auto directory = std::filesystem::absolute(argv[1]);
    const auto base = memory();
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency)) return 2;
    const double ns = 1e9 / frequency.QuadPart;
    const auto start = ticks();
    auto input = load_engine_from(directory, [] { return registered; });
    const auto ready = ticks();
    if (!input) throw std::runtime_error("load failed");
    const auto first = input->key('a');
    const auto typed = ticks();
    const auto used = memory();
    if (first.composition.empty() && first.candidates.empty()) throw std::runtime_error("first stroke");
    input->key(Key::Escape);
    if (argc == 5) {
        // The old process already cached traditional mode. Other sections
        // must load from the newly registered directory after MSI retirement.
        registered = std::filesystem::absolute(argv[4]);
        if (directory.filename() != "upgrade-fixture" || directory.parent_path() != registered.parent_path())
            throw std::runtime_error("invalid upgrade fixture");
        std::filesystem::rename(directory / "dictionary.tsv", directory / "retired.tsv");
    }

    // Read the common script only after measuring startup. Never count file I/O
    // or serialization of outcomes in the per-event time.
    std::ifstream script(argv[2]);
    std::ofstream trace(argv[3], std::ios::binary);
    std::vector<int64_t> times;
#ifdef LIUKAI_PROFILE_LAYERS
    std::vector<int64_t> roots;
#endif
    std::string code;
    unsigned mode;
    while (script >> mode >> code) {
        input->set_mode(static_cast<Mode>(mode));
        for (char c : code + " ") {
            const auto before = ticks();
            const auto out = c == ' ' ? input->key(Key::Space, false, true) : input->key(c, false, false, true);
            times.push_back(ticks()-before);
#ifdef LIUKAI_PROFILE_LAYERS
            if (c != ' ') roots.push_back(times.back());
#endif
            trace << out.commit << '\t' << out.composition << '\t' << out.page << '\t'
                  << out.candidate_selection << '\t' << out.hint;
            for (const auto& row : out.candidates) trace << '\t' << row.text << '\t' << row.reverse_code;
            trace << '\n';
        }
    }
    trace.close();
    if (!script.eof() || !trace || times.empty()) throw std::runtime_error("invalid replay");
    std::sort(times.begin(), times.end());
    std::cout << (ready-start)*ns/1000 << ',' << (typed-ready)*ns/1000 << ','
              << int64_t(used.PrivateUsage)-int64_t(base.PrivateUsage) << ','
              << int64_t(used.WorkingSetSize)-int64_t(base.WorkingSetSize) << ',' << times.size();
    for (auto p : {50,95,99}) std::cout << ',' << times[(times.size()*p-1)/100]*ns;
#ifdef LIUKAI_PROFILE_INDEX
    // Measure the actual prefix masks separately, after the full-engine trace.
    std::ifstream file(directory / "dictionary.a2", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), {}};
    const liukai::Index index(bytes);
    script.clear();
    script.seekg(0);
    std::vector<std::pair<unsigned, std::string>> prefixes;
    while (script >> mode >> code)
        for (std::size_t n=1; n<=code.size() && n<4; ++n)
            prefixes.emplace_back(mode, code.substr(0,n));
    if (!script.eof() || prefixes.empty()) return 2;
    std::shuffle(prefixes.begin(), prefixes.end(), std::mt19937(46));
    std::uint64_t digest = 0;
    const auto begin = ticks();
    for (int round=0; round<16; ++round)
        for (const auto& job : prefixes)
            digest = digest*31 + index[job.first].next(job.second);
    const auto elapsed = (ticks()-begin)*ns/(16*prefixes.size());
    std::cout << ',' << prefixes.size() << ',' << digest << ',' << elapsed;
#else
    std::cout << ",0,0,0";
#endif
#ifdef LIUKAI_PROFILE_LAYERS
    // Additional columns for layer comparisons. Exclude confirmation keys
    // from the query distribution and report whole-process private bytes.
    if (roots.empty()) return 2;
    std::sort(roots.begin(), roots.end());
    std::cout << ',' << base.PrivateUsage << ',' << used.PrivateUsage << ',' << roots.size();
    for (auto p : {50,95,99}) std::cout << ',' << roots[(roots.size()*p-1)/100]*ns;
#endif
    std::cout << '\n';
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
