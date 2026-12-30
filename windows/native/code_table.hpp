#ifndef BOSHIAMY_CODE_TABLE_HPP
#define BOSHIAMY_CODE_TABLE_HPP
#include "modes.hpp"
#include "text_rows.hpp"
#include "indexed_table.hpp"
#include <cctype>
#include <numeric>
#include <optional>

namespace boshiamy {
// Section names in dictionary order; Fast shares Traditional.
inline constexpr std::string_view section_names[] = {"TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE"};
inline constexpr std::size_t section_count = std::size(section_names);
inline std::size_t section_of(Mode mode) { return mode == Mode::Fast ? 0 : static_cast<std::size_t>(mode); }
// section_count when the name is unknown.
inline std::size_t section_named(std::string_view name) {
    return static_cast<std::size_t>(std::find(section_names, std::end(section_names), name) - section_names);
}

// One language section: code -> texts in source order, text -> codes with the
// shortest (then alphabetically first) code in front.
class CodeTable {
    struct ByText : ByValue {
        static bool before(const TextRows& rows, std::uint32_t a, std::uint32_t b) {
            const auto x = rows.key(a), y = rows.key(b);
            return x.size() != y.size() ? x.size() < y.size() : x != y ? x < y : a < b;
        }
    };
    TextRows rows_;
    mutable RowIndex<ByKey> by_code_;
    mutable RowIndex<ByText> by_text_;
    std::optional<IndexedTable> index_;
    mutable std::vector<std::uint32_t> ordered_ids_;

public:
    CodeTable() = default;
    CodeTable(std::shared_ptr<const liukai::Image> image, std::size_t section)
        : index_(std::in_place, std::move(image), section) {}
    std::string code(std::uint32_t row) const {
        return index_ ? index_->layers().code(row) : std::string(rows_.key(row));
    }
    std::string text(std::uint32_t row) const {
        return index_ ? index_->text(row) : std::string(rows_.value(row));
    }
    void reserve(std::size_t rows, std::size_t bytes) { rows_.reserve(rows, bytes); }

    void push(std::string_view code, std::string_view text) {
        if (index_) throw std::logic_error("read-only A2 section");
        const auto upper = [](unsigned char c) { return c >= 'A' && c <= 'Z'; };
        if (std::any_of(code.begin(), code.end(), upper)) {
            std::string lower(code);
            for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            rows_.push(lower, text);
        } else {
            rows_.push(code, text);
        }
        by_code_.clear();
        by_text_.clear();
    }

    // Every row, ordered by code; rows of one code keep their source order.
    const std::vector<std::uint32_t>& ordered() const {
        std::lock_guard<std::mutex> lock(row_order_mutex());
        // Row ids are already sorted in A2. Only the lookup and analysis tools
        // enumerate them. The TSF input path never allocates this list.
        if (index_) {
            if (ordered_ids_.empty()) {
                ordered_ids_.resize(index_->layers().size());
                std::iota(ordered_ids_.begin(), ordered_ids_.end(), 0u);
                // Both spans are sorted. Stable merging keeps the original rows first.
                std::inplace_merge(ordered_ids_.begin(), ordered_ids_.begin()+index_->section().size(),
                                   ordered_ids_.end(),[&](auto a,auto b) { return code(a)<code(b); });
            }
            return ordered_ids_;
        }
        return by_code_.build(rows_);
    }
    RowRange with_code(std::string_view code) const {
        const auto& ids = ordered();
        if (index_) {
            const auto range=index_->layers().ordered_range(code);
            return {ids.data()+range.first, ids.data()+range.end};
        }
        return by_code_.find(rows_, code);
    }
private:
    RowRange with_text(std::string_view text) const {
        {
            std::lock_guard<std::mutex> lock(row_order_mutex());
            by_text_.build(rows_);
        }
        return by_text_.find(rows_, text);
    }
public:
    std::string best_code(std::string_view text) const {
        if (index_) return index_->best_code(text);
        const auto rows = with_text(text);
        return rows.empty() ? std::string{} : code(*rows.first);
    }
    // The rows a typed code lists. An unassigned code ending in V R S F W L C B
    // picks its base code's 2nd to 9th row instead. shown(text) filters rows.
    template<class Shown>
    std::vector<std::uint32_t> typed(std::string_view input, Shown shown) const {
        if (index_) return index_->typed(input, shown);
        std::vector<std::uint32_t> result;
        const auto exact = with_code(input);
        for (const auto row : exact)
            if (shown(text(row))) result.push_back(row);
        if (!exact.empty() || input.size() < 2) return result;
        const auto assist = std::string_view("vrsfwlcb").find(input.back());
        if (assist == std::string_view::npos) return result;
        std::size_t skip = assist + 1;
        for (const auto row : with_code(input.substr(0, input.size() - 1))) {
            if (!shown(text(row)) || skip--) continue;
            result.push_back(row);
            break;
        }
        return result;
    }
    RowRange assist_rows(std::string_view input) const {
        auto rows=with_code(input);
        if (index_) rows.last=rows.first+index_->section().exact(input).size();
        return rows;
    }
    // Every distinct code of the text, best first.
    std::vector<std::string> codes_of(std::string_view text) const {
        if (index_) return index_->codes_of(text);
        std::vector<std::string> result;
        for (const auto row : with_text(text))
            if (result.empty() || result.back() != code(row)) result.push_back(code(row));
        return result;
    }
};
} // namespace boshiamy
#endif
