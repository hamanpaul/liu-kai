#include "baseline.hpp"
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
    require(target == "pipeline" || target == "nonhan", "target not implemented");
    require(target == "nonhan" || options.count("--inputs"), "missing --inputs");
    const fs::path data = fs::u8path(options.at("--data"));
    const auto scope = load_scope(data / "scope.tsv");
    auto rows = target == "nonhan" ? generate_nonhan(scope)
                                   : baseline(scope, data, fs::u8path(options.at("--inputs")));
    finalize(rows, scope, read_exceptions(data / "exclude.tsv", scope),
             read_exceptions(data / "literal.tsv", scope));
    write_tables(fs::u8path(options.at("--out")), rows);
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
