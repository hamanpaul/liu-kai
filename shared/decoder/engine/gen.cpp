#include "baseline.hpp"
#include "conversion.hpp"
#include "extensions.hpp"
#include "full_rules.hpp"
#include "nonhan.hpp"
#include "release.hpp"
#include "scope.hpp"

#include <iostream>

namespace {
using namespace liukai::engine;
constexpr std::string_view usage =
    "gen --target TARGET --data DIR --out DIR [--inputs DIR] [--extensions FILE]\n"
    "TARGET: pipeline | nonhan | full-rules | traditional | simplified | "
    "tw-simplified | japanese | release | product\n";

void generate(int argc, char** argv) {
    std::map<std::string, std::string> options;
    for (int i = 1; i < argc; i += 2) {
        std::string key = argv[i];
        require(key == "--target" || key == "--data" || key == "--out" || key == "--inputs" ||
                key == "--extensions", "unknown option");
        require(i + 1 < argc && *argv[i+1] && std::string_view(argv[i+1]).substr(0, 2) != "--", "missing argument");
        require(options.emplace(key, argv[i+1]).second, "duplicate option");
    }
    require(options.count("--target") && options.count("--data") && options.count("--out"), "missing option");
    const auto& target = options.at("--target");
    const bool native = target == "traditional" || target == "simplified" || target == "japanese";
    const bool converted = target == "tw-simplified";
    const bool emit_overflow = target == "release";
    const bool release = emit_overflow || target == "product";
    const bool complete = native || converted;
    require(complete || release || target == "pipeline" || target == "nonhan" || target == "full-rules",
            "target not implemented");
    require(target == "nonhan" || options.count("--inputs"), "missing --inputs");
    const auto extension_option = options.find("--extensions");
    require(emit_overflow || extension_option == options.end(), "--extensions requires release");
    const auto output = fs::u8path(options.at("--out"));
    fs::path extensions;
    if (extension_option != options.end()) {
        extensions = fs::u8path(extension_option->second);
        const auto table = fs::weakly_canonical(extensions);
        const auto confidence = fs::weakly_canonical(extension_confidence_path(extensions));
        require(table != confidence, "extension outputs overlap");
        for (const auto* name : {"rows.tsv", "sources.tsv", "overflow-rows.tsv", "overflow-sources.tsv"}) {
            const auto path = fs::weakly_canonical(output / name);
            require(table != path && confidence != path, "extension output overlaps release table");
        }
    }
    const fs::path data = fs::u8path(options.at("--data"));
    const auto scope = load_scope(data / "scope.tsv");
    const auto recoveries = complete || release
        ? recovery::load(data / "recoveries.tsv", fs::u8path(options.at("--inputs")), scope) : recovery::Plan{};
    // Linked readings need the same snapshot of all three native inventories
    // for an individual section as for a release. Filter only after conversion.
    const bool linked = complete && (fs::exists(data / "variant-links.tsv") ||
                                    !recoveries.local.empty() || !recoveries.cuts.empty() || !recoveries.donors.empty());
    if (target == "full-rules")
        return generate_full(scope, data, fs::u8path(options.at("--inputs")), fs::u8path(options.at("--out")));
    const auto mode = converted ? Section::tw_simplified : target == "simplified" ? Section::simplified :
                      target == "japanese" ? Section::japanese : Section::traditional;
    Scope selected;
    if (complete) {
        for (const auto& entry : scope)
            if (entry.first == mode) selected.insert(entry);
    }
    const Scope& output_scope = complete && !linked ? selected : scope;
    auto rows = generate_nonhan(output_scope);
    if (target == "pipeline") {
        const auto han = baseline(scope, data, fs::u8path(options.at("--inputs")));
        rows.insert(rows.end(), han.begin(), han.end());
    } else {
        // The CJK Symbols and Punctuation block also contains a numeral.
        // Reuse the standalone numeral inventory without loading Han data.
        for (const auto& [section, form] : output_scope) {
            if (form < 0x3000 || form > 0x303f) continue;
            const auto code = liukai::formula::primary(form, {}, '?', '?', '?', false);
            if (!code.empty())
                rows.push_back({section, code, form, section, form, Kind::primary, Origin::native, "baseline.root"});
        }
    }
    if (native && !linked) {
        const auto han = full_rules(scope, data, fs::u8path(options.at("--inputs")), mode,
                                    mode == Section::traditional || fs::exists(data / "mappings.tsv"));
        rows.insert(rows.end(), han.begin(), han.end());
    }
    const auto exceptions = [&](const char* name) {
        auto entries = read_exceptions(data / name, scope);
        // S1's baseline and S2 both generate the non-Han inventory. Only
        // the complete mode can validate exceptions against S4 Han rules.
        for (auto it = entries.begin(); it != entries.end();) {
            const auto& key = it->first;
            const bool applies = release || linked || (complete ? std::get<0>(key) == mode
                                             : !han_form(std::get<2>(key)));
            if (applies) ++it;
            else it = entries.erase(it);
        }
        return entries;
    };
    const auto exclusions = exceptions("exclude.tsv");
    const auto literals = exceptions("literal.tsv");
    if (converted && !linked) {
        const auto inputs = fs::u8path(options.at("--inputs"));
        const auto donor = [&](Section section) {
            auto codes = full_rules(scope, data, inputs, section,
                                    section == Section::traditional || fs::exists(data / "mappings.tsv"));
            const auto han_exceptions = [&](const char* name) {
                auto entries = read_exceptions(data / name, scope);
                for (auto it = entries.begin(); it != entries.end();) {
                    const auto& [mode, code, text] = it->first;
                    if (mode == section && han_form(text)) ++it;
                    else it = entries.erase(it);
                }
                return entries;
            };
            finalize(codes, scope, han_exceptions("exclude.tsv"), han_exceptions("literal.tsv"));
            return codes;
        };
        const auto han = generate_tw_simplified(donor(Section::traditional), donor(Section::simplified),
                                                scope, inputs / "Unihan_Variants.txt");
        rows.insert(rows.end(), han.begin(), han.end());
    }
    Derivations overflow;
    if (release || linked)
        overflow = append_release(rows, scope, data, fs::u8path(options.at("--inputs")), exclusions, literals,
                                  recoveries, emit_overflow);
    else
        finalize(rows, output_scope, exclusions, literals);
    if (linked)
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto& d) {
            return d.section != mode;
        }), rows.end());
    if (!extensions.empty()) write_extensions(extensions, scope, data, fs::u8path(options.at("--inputs")), rows);
    write_tables(output, rows);
    if (emit_overflow) write_tables(output, overflow, "overflow-");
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
