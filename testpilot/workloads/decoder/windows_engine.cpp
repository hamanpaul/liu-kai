// Build once per release against its own engine, loader and dictionary headers.
// Only synthetic replay data or the approved compatibility corpus enter this process.
#include "engine_loader.hpp"
#include <psapi.h>
#include <fstream>
#include <iostream>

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
    std::string code;
    unsigned mode;
    while (script >> mode >> code) {
        input->set_mode(static_cast<Mode>(mode));
        for (char c : code + " ") {
            const auto before = ticks();
            const auto out = c == ' ' ? input->key(Key::Space, false, true) : input->key(c, false, false, true);
            times.push_back(ticks()-before);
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
    std::cout << '\n';
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
