#ifndef BOSHIAMY_PHONETIC_CANDIDATES_HPP
#define BOSHIAMY_PHONETIC_CANDIDATES_HPP
#include "cp950.hpp"
#include "observed_primary_homophones_data.hpp"
#include "readings.hpp"

namespace boshiamy {
// Ordered homophone sources for the traditional table. nullopt means "not
// covered, ask the next source"; an empty list is an authoritative answer.
using HomophoneTexts = std::optional<std::vector<std::string>>;

// reading -> texts in official order.
class PhoneticCandidateIndex {
    struct Data {
        TextRows rows; // key: reading, value: text
        RowOrder by_reading, by_text;
    };
    LazyTable<Data> table_;

    static Data parse_rows(const ByteSource& source) {
        Data data;
        bool header = true;
        each_tsv_row<2>(source, [&](std::string_view* fields, std::size_t count) {
            if (header ? count != 2 || fields[0] != "reading" || fields[1] != "text"
                       : count != 2 || fields[0].empty() || !valid_utf8(fields[0]) || !valid_utf8(fields[1]))
                throw std::runtime_error("invalid phonetic candidate row");
            if (!header) data.rows.push(fields[0], fields[1]);
            header = false;
        });
        data.rows.shrink();
        const auto by_row = [](std::uint32_t a, std::uint32_t b) { return a < b; };
        data.by_reading.get(data.rows.size(), [&](std::uint32_t row) { return data.rows.key(row); }, by_row);
        data.by_text.get(data.rows.size(), [&](std::uint32_t row) { return data.rows.value(row); }, by_row);
        return data;
    }

public:
    PhoneticCandidateIndex() = default;
    explicit PhoneticCandidateIndex(std::function<ByteSource()> open)
        : table_([open = std::move(open)] { return parse_rows(open()); }) {}
    static PhoneticCandidateIndex parse(std::istream& input) {
        PhoneticCandidateIndex result;
        result.table_ = LazyTable<Data>(parse_rows(source_of(input)));
        return result;
    }

    // Groups holding the seed, nearest the front of its group first.
    HomophoneTexts primary_homophones(std::string_view seed) const {
        const auto& data = table_.get();
        const auto& rows = data.rows;
        const auto seeds = data.by_text.find(seed, [&](std::uint32_t row) { return rows.value(row); });
        if (seed.empty() || seeds.first == seeds.second) return std::nullopt;
        struct Group { std::ptrdiff_t position; TextRows::Range rows; };
        std::vector<Group> groups;
        for (auto row = seeds.first; row != seeds.second; ++row) {
            const auto group = data.by_reading.find(rows.key(*row), [&](std::uint32_t at) { return rows.key(at); });
            groups.push_back({std::find(group.first, group.second, *row) - group.first, group});
        }
        std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
            return a.position != b.position ? a.position < b.position : *a.rows.first < *b.rows.first;
        });
        std::vector<std::string> result;
        for (const auto& group : groups)
            for (auto row = group.rows.first; row != group.rows.second; ++row)
                if (const auto text = rows.value(*row); text != seed && cp950_roundtrips(text)) result.emplace_back(text);
        return result;
    }
};

// Exact traditional-mode lists captured from the official IME.
class ObservedPrimaryHomophoneIndex {
    struct Data {
        TextRows rows; // key: seed, value: candidate; ordinal 0 keeps an empty value
        RowOrder by_seed;
    };
    LazyTable<Data> table_;

    static Data parse_rows(const ByteSource& source) {
        Data data;
        std::size_t expected = 0;
        bool header = true;
        each_tsv_row<4>(source, [&](std::string_view* fields, std::size_t count) {
            if (count != 4) throw std::runtime_error("invalid observed homophone row");
            if (header) {
                header = false;
                if (fields[0] != "mode" || fields[1] != "seed" || fields[2] != "ordinal" || fields[3] != "candidate_text")
                    throw std::runtime_error("invalid observed homophone index header");
                return;
            }
            const auto last = data.rows.size();
            expected = last && fields[1] == data.rows.key(last - 1) ? expected + 1 : fields[3].empty() ? 0 : 1;
            if (fields[0] != "traditional" || !one_utf8_scalar(fields[1]) || !valid_utf8(fields[3]) ||
                fields[2] != std::to_string(expected) || fields[3].empty() != (expected == 0))
                throw std::runtime_error("invalid observed homophone row");
            data.rows.push(fields[1], fields[3]);
        });
        data.rows.shrink();
        data.by_seed.get(data.rows.size(), [&](std::uint32_t row) { return data.rows.key(row); },
            [](std::uint32_t a, std::uint32_t b) { return a < b; });
        return data;
    }

public:
    ObservedPrimaryHomophoneIndex() = default;
    explicit ObservedPrimaryHomophoneIndex(std::function<ByteSource()> open)
        : table_([open = std::move(open)] { return parse_rows(open()); }) {}
    static ObservedPrimaryHomophoneIndex parse(std::istream& input) {
        ObservedPrimaryHomophoneIndex result;
        result.table_ = LazyTable<Data>(parse_rows(source_of(input)));
        return result;
    }
    static const ObservedPrimaryHomophoneIndex& built_in() {
        static const ObservedPrimaryHomophoneIndex index(
            [] { return source_of(std::string_view(generated::observed_primary_homophone_tsv)); });
        return index;
    }
    HomophoneTexts lookup(std::string_view seed) const {
        const auto& data = table_.get();
        const auto rows = data.by_seed.find(seed, [&](std::uint32_t row) { return data.rows.key(row); });
        if (rows.first == rows.second) return std::nullopt;
        std::vector<std::string> result;
        for (auto row = rows.first; row != rows.second; ++row)
            if (!data.rows.value(*row).empty()) result.emplace_back(data.rows.value(*row));
        return result;
    }
};
} // namespace boshiamy
#endif
