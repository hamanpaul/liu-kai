#ifndef BOSHIAMY_LOOKUP_HPP
#define BOSHIAMY_LOOKUP_HPP
#include "dictionary.hpp"

namespace boshiamy {
struct LookupResult {
    std::string code, text;
};

// Reverse and pattern search over the dictionary. Results are ordered by
// code; texts of one code keep their source order.
class Lookup {
    const Dictionary& dictionary_;

    const CodeTable& table(Mode mode) const { return dictionary_.sections[static_cast<std::size_t>(mode)].get(); }
    // '?' matches one character of the code, '*' any number of them.
    static bool wildcard(std::string_view pattern, std::string_view code) {
        return liukai::wildcard(pattern, code);
    }

public:
    static constexpr std::size_t max_code_length = 5;
    explicit Lookup(const Dictionary& dictionary) : dictionary_(dictionary) {}
    explicit Lookup(Dictionary&&) = delete;

    std::vector<std::string> text(const std::string& value, Mode mode) const {
        auto result = table(mode).codes_of(value);
        std::sort(result.begin(), result.end());
        return result;
    }
    // Codes that produce the text only through an auxiliary suffix.
    std::vector<LookupResult> derived_text(const std::string& value, Mode mode) const {
        const auto& entries = table(mode);
        std::vector<LookupResult> result;
        for (const auto& base : text(value, mode)) {
            if (base.size() >= max_code_length) continue;
            const auto rows = entries.assist_rows(base);
            for (std::size_t at = 1; at <= 8 && at < rows.size(); ++at) {
                if (entries.text(rows.first[at]) != value) continue;
                auto code = base + "vrsfwlcb"[at - 1];
                if (entries.assist_rows(code).empty()) result.push_back({std::move(code), value});
            }
        }
        return result;
    }
    // Codes matching the whole pattern; "ab*" lists everything under "ab".
    std::vector<LookupResult> match(const std::string& pattern, Mode mode) const {
        const auto& entries = table(mode);
        std::vector<LookupResult> result;
        for (const auto row : entries.ordered())
            if (wildcard(pattern, entries.code(row)))
                result.push_back({std::string(entries.code(row)), std::string(entries.text(row))});
        return result;
    }
    // What typing the code would list.
    std::vector<LookupResult> lookup_code(const std::string& code, Mode mode) const {
        const auto& entries = table(mode);
        std::vector<LookupResult> result;
        if (code.size() <= max_code_length)
            for (const auto row : entries.typed(code, [](std::string_view) { return true; }))
                result.push_back({code, std::string(entries.text(row))});
        return result;
    }
};
} // namespace boshiamy
#endif
