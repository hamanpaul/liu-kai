#ifndef BOSHIAMY_RECOMMENDED_CODES_HPP
#define BOSHIAMY_RECOMMENDED_CODES_HPP
#include "modes.hpp"
#include "text_rows.hpp"
#include "utf8.hpp"
#include <map>

namespace boshiamy {
class RecommendedCodes {
    using Codes = std::map<std::pair<std::string, std::string>, std::string>; // (section, text) -> code
    std::shared_ptr<const Codes> codes_;

    static bool valid_code(std::string_view code) {
        const auto root = [](char c) { return (c >= 'a' && c <= 'z') || (c && std::strchr(",.'[]", c)); };
        const auto aux = [](char c) { return (c >= '0' && c <= '9') || c == ';' || c == '/' || c == '-'; };
        return !code.empty() && code.size() <= 5 && root(code[0]) &&
            std::all_of(code.begin(), code.end(), [&](char c) { return root(c) || aux(c); });
    }
    static const char* section(Mode mode) {
        switch (mode) {
        case Mode::Simplified: return "SIMPLIFIED";
        case Mode::TradToSimplified: return "TW_SIMPLIFIED";
        case Mode::Japanese: return "JAPANESE";
        default: return "TRADITIONAL";
        }
    }

public:
    static RecommendedCodes parse(std::istream& input) { return parse(source_of(input)); }
    static RecommendedCodes parse(const ByteSource& source) {
        auto codes = std::make_shared<Codes>();
        each_tsv_row<3>(source, [&](std::string_view* fields, std::size_t count) {
            if (count != 3) return;
            std::string code(fields[2]);
            if (!code.empty() && code.back() == '\r') code.pop_back();
            for (char& c : code) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            const auto known = {Mode::Traditional, Mode::Simplified, Mode::TradToSimplified, Mode::Japanese};
            if (std::none_of(known.begin(), known.end(), [&](Mode mode) { return fields[0] == section(mode); }) ||
                !one_utf8_scalar(fields[1]) || !valid_code(code)) return;
            (*codes)[{std::string(fields[0]), std::string(fields[1])}] = std::move(code);
        });
        RecommendedCodes result;
        result.codes_ = std::move(codes);
        return result;
    }
    std::string get(const std::string& text, Mode mode) const {
        if (!codes_) return {};
        const auto found = codes_->find({section(mode), text});
        return found == codes_->end() ? std::string{} : found->second;
    }
};
} // namespace boshiamy
#endif
