#ifndef BOSHIAMY_READINGS_HPP
#define BOSHIAMY_READINGS_HPP
#include "text_rows.hpp"
#include "utf8.hpp"
#include <atomic>
#include <chrono>
#include <optional>

namespace boshiamy {
// A table loaded on first use and then shared by every copy. It stays empty
// while it cannot be loaded, e.g. until an upgrade has put the new files in
// place, and is tried again at most once a second.
template<class Data>
class LazyTable {
    using Clock = std::chrono::steady_clock;
    struct State {
        std::atomic<bool> ready{false};
        std::mutex mutex;
        Clock::time_point retry_at{};
        std::function<Data()> load;
        Data data;
    };
    std::shared_ptr<State> state_;

public:
    LazyTable() = default;
    explicit LazyTable(std::function<Data()> load) : state_(std::make_shared<State>()) {
        state_->load = std::move(load);
    }
    explicit LazyTable(Data data) : state_(std::make_shared<State>()) {
        state_->data = std::move(data);
        state_->ready = true;
    }
    const Data& get() const {
        static const Data empty{};
        if (!state_) return empty;
        State& state = *state_;
        if (state.ready.load(std::memory_order_acquire)) return state.data;
        const std::lock_guard<std::mutex> lock(state.mutex);
        if (state.ready.load(std::memory_order_relaxed)) return state.data;
        if (Clock::now() < state.retry_at) return empty;
        try {
            state.data = state.load();
        } catch (...) {
            state.retry_at = Clock::now() + std::chrono::seconds(1);
            return empty;
        }
        state.load = nullptr;
        state.ready.store(true, std::memory_order_release);
        return state.data;
    }
};

// A table parsed from its source when first needed; parse() reads the source
// at once and reports what is wrong with it.
template<class Self, class Data>
class ParsedTable {
protected:
    LazyTable<Data> table_;

public:
    ParsedTable() = default;
    explicit ParsedTable(std::function<ByteSource()> open)
        : table_([open = std::move(open)] { return Data(open()); }) {}
    static Self parse(std::istream& input) {
        Self result;
        result.table_ = LazyTable<Data>(Data(source_of(input)));
        return result;
    }
};

struct ReadingRows {
    struct ByPrimary {
        static std::string_view field(const TextRows& rows, std::uint32_t row) {
            const auto value = rows.value(row);
            return value.substr(0, value.find_first_of(" \t"));
        }
        static bool before(const TextRows& rows, std::uint32_t a, std::uint32_t b) {
            const auto x = rows.key(a), y = rows.key(b);
            return x != y ? x < y : a < b;
        }
    };
    TextRows rows; // key: character, value: "reading [reading...][\tgrade]"
    RowIndex<ByKey> by_text;
    RowIndex<ByPrimary> by_primary;
    bool repeated = false;

    ReadingRows() = default;
    explicit ReadingRows(const ByteSource& source) {
        bool first = true;
        each_tsv_row<3>(source, [&](std::string_view* fields, std::size_t count) {
            if (std::exchange(first, false) && fields[0].substr(0, 3) == "\xef\xbb\xbf") fields[0].remove_prefix(3);
            if (count < 2 || fields[0].substr(0, 1) == "#" || !one_utf8_scalar(fields[0])) return;
            auto value = without_cr(fields[1]);
            value.remove_prefix((std::min)(value.find_first_not_of(' '), value.size()));
            if (value.empty() || !valid_utf8(value)) return;
            if (count == 2) rows.push(fields[0], value);
            else rows.push(fields[0], std::string(value).append(1, '\t').append(without_cr(fields[2])));
        });
        rows.shrink();
        const auto& order = by_text.build(rows);
        const auto same = [&](std::uint32_t a, std::uint32_t b) { return rows.key(a) == rows.key(b); };
        repeated = std::adjacent_find(order.begin(), order.end(), same) != order.end();
        by_primary.build(rows);
    }
    std::string_view primary(std::uint32_t row) const { return ByPrimary::field(rows, row); }
    // A repeated character is defined by its last row.
    std::optional<std::uint32_t> row_of(std::string_view text) const {
        const auto found = by_text.find(rows, text);
        return found.empty() ? std::nullopt : std::optional<std::uint32_t>(found.last[-1]);
    }
};

// Character -> Zhuyin readings; the first one is the primary reading.
class Readings : public ParsedTable<Readings, ReadingRows> {
    static int grade(std::string_view value) {
        const auto tab = value.find('\t');
        const auto digits = tab == std::string_view::npos ? tab : value.find_first_not_of(' ', tab + 1);
        if (digits == std::string_view::npos) return (std::numeric_limits<int>::max)();
        int result = 0;
        std::size_t at = digits;
        for (; at < value.size() && value[at] >= '0' && value[at] <= '9' && result < 100000000; ++at)
            result = result * 10 + (value[at] - '0');
        return at > digits && value.find_first_not_of(' ', at) == std::string_view::npos
            ? result : (std::numeric_limits<int>::max)();
    }

public:
    using ParsedTable::ParsedTable;

    // match(character, grade); ungraded characters report the largest int.
    template<class Match>
    void each_with_primary(std::string_view reading, Match match) const {
        const auto& data = table_.get();
        for (const auto row : data.by_primary.find(data.rows, reading)) {
            const auto text = data.rows.key(row);
            if (!data.repeated || data.row_of(text) == row) match(text, grade(data.rows.value(row)));
        }
    }
    std::string primary_of(std::string_view text) const {
        const auto& data = table_.get();
        const auto row = data.row_of(text);
        return row ? std::string(data.primary(*row)) : std::string{};
    }
    // The largest int when the character is missing or ungraded.
    int grade_of(std::string_view text) const {
        const auto& data = table_.get();
        const auto row = data.row_of(text);
        return row ? grade(data.rows.value(*row)) : (std::numeric_limits<int>::max)();
    }
    std::vector<std::string> of(std::string_view text) const {
        const auto& data = table_.get();
        std::vector<std::string> result;
        const auto row = data.row_of(text);
        if (!row) return result;
        auto value = data.rows.value(*row);
        value = value.substr(0, value.find('\t'));
        while (!value.empty()) {
            const auto end = (std::min)(value.find(' '), value.size());
            if (end) result.emplace_back(value.substr(0, end));
            value.remove_prefix((std::min)(end + 1, value.size()));
        }
        return result;
    }
    std::vector<std::string> matches_primary_reading(std::string_view reading) const {
        std::vector<std::string> result;
        each_with_primary(reading, [&](std::string_view text, int) { result.emplace_back(text); });
        return result;
    }
    std::vector<std::string> primary_matches(std::string_view seed) const {
        const auto reading = primary_of(seed);
        return reading.empty() ? std::vector<std::string>{} : matches_primary_reading(reading);
    }
    bool empty() const { return table_.get().rows.size() == 0; }
};
} // namespace boshiamy
#endif
