#ifndef BOSHIAMY_READINGS_HPP
#define BOSHIAMY_READINGS_HPP
#include "text_rows.hpp"
#include "utf8.hpp"
#include <functional>
#include <optional>

namespace boshiamy {
// A table parsed on first use and then shared by every copy.
template<class Data>
class LazyTable {
    struct State {
        std::once_flag once;
        std::function<Data()> load;
        Data data;
    };
    std::shared_ptr<State> state_;

public:
    LazyTable() = default;
    explicit LazyTable(std::function<Data()> load) : state_(std::make_shared<State>()) { state_->load = std::move(load); }
    explicit LazyTable(Data data) : state_(std::make_shared<State>()) {
        std::call_once(state_->once, [&] { state_->data = std::move(data); });
    }
    const Data& get() const {
        static const Data empty{};
        if (!state_) return empty;
        std::call_once(state_->once, [this] {
            // An optional table that cannot load stays empty; ordinary input is unaffected.
            try { state_->data = state_->load(); } catch (...) { state_->data = Data{}; }
            state_->load = nullptr;
        });
        return state_->data;
    }
};

// Character -> Zhuyin readings; the first one is the primary reading.
class Readings {
    struct Data {
        TextRows rows; // key: character, value: "reading [reading...][\tgrade]"
        RowOrder by_text, by_primary;
        bool repeated = false;
    };
    LazyTable<Data> table_;

    static std::string_view primary(const TextRows& rows, std::uint32_t row) {
        const auto value = rows.value(row);
        return value.substr(0, value.find_first_of(" \t"));
    }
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
    static Data parse_rows(const ByteSource& source) {
        Data data;
        bool first = true;
        each_tsv_row<3>(source, [&](std::string_view* fields, std::size_t count) {
            if (std::exchange(first, false) && fields[0].substr(0, 3) == "\xef\xbb\xbf") fields[0].remove_prefix(3);
            if (count < 2 || fields[0].substr(0, 1) == "#" || !one_utf8_scalar(fields[0])) return;
            for (std::size_t at = 1; at < count && at < 3; ++at)
                if (!fields[at].empty() && fields[at].back() == '\r') fields[at].remove_suffix(1);
            fields[1].remove_prefix((std::min)(fields[1].find_first_not_of(' '), fields[1].size()));
            if (fields[1].empty() || !valid_utf8(fields[1])) return;
            if (count == 2) data.rows.push(fields[0], fields[1]);
            else data.rows.push(fields[0], std::string(fields[1]).append(1, '\t').append(fields[2]));
        });
        data.rows.shrink();
        const auto by_row = [](std::uint32_t a, std::uint32_t b) { return a < b; };
        const auto text = [&](std::uint32_t row) { return data.rows.key(row); };
        const auto& order = data.by_text.get(data.rows.size(), text, by_row);
        data.repeated = std::adjacent_find(order.begin(), order.end(),
            [&](std::uint32_t a, std::uint32_t b) { return text(a) == text(b); }) != order.end();
        data.by_primary.get(data.rows.size(), [&](std::uint32_t row) { return primary(data.rows, row); },
            [&](std::uint32_t a, std::uint32_t b) {
                const auto x = data.rows.key(a), y = data.rows.key(b);
                return x != y ? x < y : a < b;
            });
        return data;
    }
    // A repeated character is defined by its last row.
    static std::optional<std::uint32_t> row_of(const Data& data, std::string_view text) {
        const auto rows = data.by_text.find(text, [&](std::uint32_t row) { return data.rows.key(row); });
        return rows.first == rows.second ? std::nullopt : std::optional<std::uint32_t>(rows.second[-1]);
    }

public:
    Readings() = default;
    explicit Readings(std::function<ByteSource()> open) : table_([open = std::move(open)] { return parse_rows(open()); }) {}
    static Readings parse(std::istream& input) {
        Readings result;
        result.table_ = LazyTable<Data>(parse_rows(source_of(input)));
        return result;
    }

    // match(character, grade); ungraded characters report the largest int.
    template<class Match>
    void each_with_primary(std::string_view reading, Match match) const {
        const auto& data = table_.get();
        const auto rows = data.by_primary.find(reading, [&](std::uint32_t row) { return primary(data.rows, row); });
        for (auto row = rows.first; row != rows.second; ++row)
            if (!data.repeated || row_of(data, data.rows.key(*row)) == *row) match(data.rows.key(*row), grade(data.rows.value(*row)));
    }
    std::string primary_of(std::string_view text) const {
        const auto& data = table_.get();
        const auto row = row_of(data, text);
        return row ? std::string(primary(data.rows, *row)) : std::string{};
    }
    std::vector<std::string> of(std::string_view text) const {
        const auto& data = table_.get();
        std::vector<std::string> result;
        const auto row = row_of(data, text);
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
