#ifndef BOSHIAMY_CODE_TABLE_HPP
#define BOSHIAMY_CODE_TABLE_HPP
#include "text_rows.hpp"
#include <cctype>

namespace boshiamy {
// One language section: code -> texts in source order, text -> codes with the
// shortest (then alphabetically first) code in front.
class CodeTable {
    TextRows rows_;
    mutable RowOrder by_code_, by_text_;

    auto codes() const { return [this](std::uint32_t row) { return rows_.key(row); }; }
    auto texts() const { return [this](std::uint32_t row) { return rows_.value(row); }; }

public:
    using Range = TextRows::Range;

    std::string_view code(std::uint32_t row) const { return rows_.key(row); }
    std::string_view text(std::uint32_t row) const { return rows_.value(row); }
    void reserve(std::size_t rows, std::size_t bytes) { rows_.reserve(rows, bytes); }

    void push(std::string_view code, std::string_view text) {
        const auto upper = [](unsigned char c) { return c >= 'A' && c <= 'Z'; };
        if (std::any_of(code.begin(), code.end(), upper)) {
            std::string lower(code);
            for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            rows_.push(lower, text);
        } else rows_.push(code, text);
        if (by_code_.built()) by_code_ = {};
        if (by_text_.built()) by_text_ = {};
    }

    // Every row, ordered by code; rows of one code keep their source order.
    const std::vector<std::uint32_t>& ordered() const {
        std::lock_guard<std::mutex> lock(row_order_mutex());
        return by_code_.get(rows_.size(), codes(), [](std::uint32_t a, std::uint32_t b) { return a < b; });
    }
    Range with_code(std::string_view code) const { ordered(); return by_code_.find(code, codes()); }
    Range with_text(std::string_view text) const {
        {
            std::lock_guard<std::mutex> lock(row_order_mutex());
            by_text_.get(rows_.size(), texts(), [this](std::uint32_t a, std::uint32_t b) {
                const auto x = code(a), y = code(b);
                return x.size() != y.size() ? x.size() < y.size() : x != y ? x < y : a < b;
            });
        }
        return by_text_.find(text, texts());
    }
    std::string_view best_code(std::string_view text) const {
        const auto rows = with_text(text);
        return rows.first == rows.second ? std::string_view{} : code(*rows.first);
    }
    // The rows a typed code lists. An unassigned code ending in V R S F W L C B
    // picks its base code's 2nd to 9th row instead. shown(text) filters rows.
    template<class Shown>
    std::vector<std::uint32_t> typed(std::string_view input, Shown shown) const {
        std::vector<std::uint32_t> result;
        const auto exact = with_code(input);
        std::copy_if(exact.first, exact.second, std::back_inserter(result), [&](std::uint32_t row) { return shown(text(row)); });
        if (exact.first != exact.second || input.size() < 2) return result;
        const auto assist = std::string_view("vrsfwlcb").find(input.back());
        if (assist == std::string_view::npos) return result;
        const auto base = with_code(input.substr(0, input.size() - 1));
        std::size_t skip = assist + 1;
        for (auto row = base.first; row != base.second && result.empty(); ++row)
            if (shown(text(*row)) && !skip--) result.push_back(*row);
        return result;
    }
    // Every distinct code of the text, best first.
    std::vector<std::string_view> codes_of(std::string_view text) const {
        std::vector<std::string_view> result;
        const auto rows = with_text(text);
        for (auto row = rows.first; row != rows.second; ++row)
            if (result.empty() || result.back() != code(*row)) result.push_back(code(*row));
        return result;
    }
};
} // namespace boshiamy
#endif
