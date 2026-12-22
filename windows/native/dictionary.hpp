#ifndef LIUKAI_DICTIONARY_HPP
#define LIUKAI_DICTIONARY_HPP
#include "engine.hpp"

namespace boshiamy {
struct Dictionary {
    Engine::Sections sections;
    std::size_t entries = 0;
    Engine make_engine() const { return Engine(sections); }
};

// With `only`, other sections stay empty and unchecked, and reading stops
// once that section ends (the rows of a section are contiguous).
inline Dictionary load_dictionary(const ByteSource& source, std::optional<std::size_t> only = {}) {
    static constexpr std::string_view names[] = {"TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE"};
    static constexpr std::string_view header[] = {"section", "code", "text", "freq", "order"};
    const auto number = [](std::string_view value) {
        bool digits = !value.empty() && value.size() < 20;
        for (const char c : value) digits &= c >= '0' && c <= '9';
        return digits;
    };
    std::array<CodeTable, 4> tables;
    std::array<std::size_t, 4> rows{};
    std::size_t line = 0, section = 0;
    bool done = false;
    const auto unread = [&](char* data, std::size_t size) { return done ? 0 : source(data, size); };
    each_tsv_row<5>(unread, [&](std::string_view* fields, std::size_t count) {
        if (done) return; // What is left of the last block may end inside a row.
        ++line;
        const auto invalid = [&] { throw std::runtime_error("invalid dictionary row " + std::to_string(line)); };
        if (count == 5 && !fields[4].empty() && fields[4].back() == '\r') fields[4].remove_suffix(1);
        if (line == 1) {
            if (count != 5 || !std::equal(fields, fields + 5, header))
                throw std::runtime_error("unsupported dictionary TSV header");
            return;
        }
        if (fields[0] != names[section]) {
            section = static_cast<std::size_t>(std::find(names, names + 4, fields[0]) - names);
            if (section == 4) invalid();
        }
        if (only && section != *only) {
            done = rows[*only] != 0;
            return;
        }
        if (count != 5 || fields[1].empty() || fields[2].empty() || !number(fields[3]) || !number(fields[4])) invalid();
        if (fields[1][0] == '"' || fields[2][0] == '"') invalid(); // Quoted fields are not part of the format.
        auto& table = tables[section];
        if (!rows[section]++) table.reserve(section ? 15000 : 30000, section ? 100000 : 200000); // Fits the shipped sections.
        table.push(fields[1], fields[2]);
    });
    if (!line) throw std::runtime_error("unsupported dictionary TSV header");
    Dictionary result;
    for (std::size_t at = 0; at < 4; ++at) {
        result.entries += rows[at];
        result.sections[at] = LazyTable<CodeTable>(std::move(tables[at]));
    }
    return result;
}
inline Dictionary load_dictionary(std::istream& input) {
    return load_dictionary(source_of(input));
}
} // namespace boshiamy
#endif
