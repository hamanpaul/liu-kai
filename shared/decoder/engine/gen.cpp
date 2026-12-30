#include "baseline.hpp"
#include "full_rules.hpp"
#include "nonhan.hpp"
#include "scope.hpp"

#include <iostream>

namespace {
using namespace liukai::engine;
constexpr std::string_view usage =
    "gen --target TARGET --data DIR --out DIR [--inputs DIR] [--extensions FILE]\n"
    "TARGET: pipeline | nonhan | full-rules | traditional | simplified | "
    "tw-simplified | japanese | release\n";

void generate(int argc, char** argv) {
    std::map<std::string, std::string> options;
    for (int i = 1; i < argc; i += 2) {
        std::string key = argv[i];
        require(key == "--target" || key == "--data" || key == "--out" || key == "--inputs", "unknown option");
        require(i + 1 < argc && *argv[i+1] && std::string_view(argv[i+1]).substr(0, 2) != "--", "missing argument");
        require(options.emplace(key, argv[i+1]).second, "duplicate option");
    }
    require(options.count("--target") && options.count("--data") && options.count("--out"), "missing option");
    const auto& target = options.at("--target");
    const bool regional = target == "simplified" || target == "japanese";
    require(regional || target == "pipeline" || target == "nonhan" || target == "full-rules", "target not implemented");
    require(target == "nonhan" || options.count("--inputs"), "missing --inputs");
    const fs::path data = fs::u8path(options.at("--data"));
    const auto scope = load_scope(data / "scope.tsv");
    if (target == "full-rules")
        return generate_full(scope, data, fs::u8path(options.at("--inputs")), fs::u8path(options.at("--out")));
    if (regional) {
        const auto section = target == "simplified" ? Section::simplified : Section::japanese;
        Scope local;
        for (const auto& entry : scope)
            if (entry.first == section) local.insert(entry);
        auto rows = full_rules(local, data, fs::u8path(options.at("--inputs")), section);
        const auto nonhan = generate_nonhan(local);
        rows.insert(rows.end(), nonhan.begin(), nonhan.end());
        auto exceptions = [&](const char* name) {
            Exceptions selected;
            for (const auto& entry : read_exceptions(data / name, scope))
                if (std::get<0>(entry.first) == section) selected.insert(entry);
            return selected;
        };
        finalize(rows, local, exceptions("exclude.tsv"), exceptions("literal.tsv"));
        return write_tables(fs::u8path(options.at("--out")), rows);
    }
    auto rows = target == "nonhan" ? generate_nonhan(scope)
                                   : baseline(scope, data, fs::u8path(options.at("--inputs")));
    if (target == "nonhan") {
        // The CJK Symbols and Punctuation block also contains a numeral.
        // Reuse the standalone numeral inventory without loading Han data.
        for (const auto& [section, form] : scope) {
            if (form < 0x3000 || form > 0x303f) continue;
            const auto code = liukai::formula::primary(form, {}, '?', '?', '?', false);
            if (!code.empty())
                rows.push_back({section, code, form, section, form, Kind::primary, Origin::native, "baseline.root"});
        }
    }
    const auto exclusions = read_exceptions(data / "exclude.tsv", scope);
    const auto literals = read_exceptions(data / "literal.tsv", scope);
    finalize(rows, scope, exclusions, literals);
    write_tables(fs::u8path(options.at("--out")), rows);
    std::map<std::string, std::size_t> counts;
    for (const auto& item : exclusions) ++counts[item.second];
    for (const auto& [reason, count] : counts) std::clog << "excluded\t" << reason << '\t' << count << '\n';
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    try {
        generate(argc, argv);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "gen: " << e.what() << '\n';
        return 2;
    }
}
