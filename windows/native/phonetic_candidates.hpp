#ifndef BOSHIAMY_PHONETIC_CANDIDATES_HPP
#define BOSHIAMY_PHONETIC_CANDIDATES_HPP
#include "cp950.hpp"
#include "observed_primary_homophones_data.hpp"
#include "readings.hpp"

namespace boshiamy {
// Ordered homophone sources for the traditional table. nullopt means "not
// covered, ask the next source"; an empty list is an authoritative answer.
using HomophoneTexts = std::optional<std::vector<std::string>>;

struct PhoneticRows {
    TextRows rows; // key: reading, value: text
    RowIndex<ByKey> by_reading;
    RowIndex<ByValue> by_text;

    PhoneticRows() = default;
    explicit PhoneticRows(const ByteSource& source) {
        bool header = true;
        each_tsv_row<2>(source, [&](std::string_view* fields, std::size_t count) {
            const bool valid = count == 2 && (header ? fields[0] == "reading" && fields[1] == "text"
                : !fields[0].empty() && valid_utf8(fields[0]) && valid_utf8(fields[1]));
            if (!valid) throw std::runtime_error("invalid phonetic candidate row");
            if (!header) rows.push(fields[0], fields[1]);
            header = false;
        });
        rows.shrink();
        by_reading.build(rows);
        by_text.build(rows);
    }
};

// reading -> texts in official order.
class PhoneticCandidateIndex : public ParsedTable<PhoneticCandidateIndex, PhoneticRows> {
public:
    using ParsedTable::ParsedTable;

    // Groups holding the seed, nearest the front of its group first.
    HomophoneTexts primary_homophones(std::string_view seed) const {
        const auto& data = table_.get();
        const auto& rows = data.rows;
        const auto seeds = data.by_text.find(rows, seed);
        if (seed.empty() || seeds.empty()) return std::nullopt;
        struct Group {
            std::ptrdiff_t position;
            RowRange rows;
        };
        std::vector<Group> groups;
        for (const auto row : seeds) {
            const auto group = data.by_reading.find(rows, rows.key(row));
            groups.push_back({std::find(group.begin(), group.end(), row) - group.begin(), group});
        }
        std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
            return a.position != b.position ? a.position < b.position : *a.rows.first < *b.rows.first;
        });
        std::vector<std::string> result;
        for (const auto& group : groups)
            for (const auto row : group.rows) {
                const auto text = rows.value(row);
                if (text != seed && cp950_roundtrips(text)) result.emplace_back(text);
            }
        return result;
    }
};

struct ObservedHomophoneRows {
    TextRows rows; // key: seed, value: candidate; ordinal 0 keeps an empty value
    RowIndex<ByKey> by_seed;

    ObservedHomophoneRows() = default;
    explicit ObservedHomophoneRows(const ByteSource& source) {
        static constexpr std::string_view names[] = {"mode", "seed", "ordinal", "candidate_text"};
        std::size_t expected = 0;
        bool header = true;
        each_tsv_row<4>(source, [&](std::string_view* fields, std::size_t count) {
            if (count != 4) throw std::runtime_error("invalid observed homophone row");
            if (std::exchange(header, false)) {
                if (std::equal(fields, fields + 4, names)) return;
                throw std::runtime_error("invalid observed homophone index header");
            }
            const auto last = rows.size();
            expected = last && fields[1] == rows.key(last - 1) ? expected + 1 : fields[3].empty() ? 0 : 1;
            if (fields[0] != "traditional" || !one_utf8_scalar(fields[1]) || !valid_utf8(fields[3]) ||
                fields[2] != std::to_string(expected) || fields[3].empty() != (expected == 0))
                throw std::runtime_error("invalid observed homophone row");
            rows.push(fields[1], fields[3]);
        });
        rows.shrink();
        by_seed.build(rows);
    }
};

// Exact traditional-mode lists captured from the official IME.
class ObservedPrimaryHomophoneIndex : public ParsedTable<ObservedPrimaryHomophoneIndex, ObservedHomophoneRows> {
public:
    using ParsedTable::ParsedTable;

    static const ObservedPrimaryHomophoneIndex& built_in() {
        static const ObservedPrimaryHomophoneIndex index(
            [] { return source_of(std::string_view(generated::observed_primary_homophone_tsv)); });
        return index;
    }
    HomophoneTexts lookup(std::string_view seed) const {
        const auto& data = table_.get();
        const auto listed = data.by_seed.find(data.rows, seed);
        if (listed.empty()) return std::nullopt;
        std::vector<std::string> result;
        for (const auto row : listed)
            if (!data.rows.value(row).empty()) result.emplace_back(data.rows.value(row));
        return result;
    }
};
} // namespace boshiamy
#endif
