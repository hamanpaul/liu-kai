#ifndef LIUKAI_DICTIONARY_HPP
#define LIUKAI_DICTIONARY_HPP
#include "engine.hpp"

namespace boshiamy {
struct Dictionary {
    Engine::Sections sections;
    std::size_t entries = 0;
    Engine make_engine() const { return Engine(sections); }
};

inline std::string read_image(const ByteSource& source, std::uint64_t file_size, std::size_t limit) {
    if (file_size > limit) throw std::runtime_error("A2 too large");
    std::string bytes;
    bytes.reserve(static_cast<std::size_t>(file_size));
    std::array<char, 16384> chunk;
    while (const auto n = source(chunk.data(), chunk.size())) {
        if (n > chunk.size() || n > limit - bytes.size()) throw std::runtime_error("A2 too large");
        bytes.append(chunk.data(), n);
    }
    return bytes;
}

// Keep both images immutable, without holding installer files open.
inline Dictionary load_indexed_dictionary(const ByteSource& source, std::uint64_t file_size = 0,
                                           std::string extra = {}, bool* extra_loaded = nullptr) {
    auto image = std::make_shared<const liukai::Image>(read_image(source,file_size,3*1024*1024),std::move(extra));
    if (extra_loaded) *extra_loaded=image->overflow.has_value();
    Dictionary result;
    if (!image->index[0].size()) return result;
    for (std::size_t at = 0; at < section_count; ++at) {
        result.entries += image->index[at].size();
        if (image->overflow) result.entries += (*image->overflow)[at].size();
        result.sections[at] = LazyTable<CodeTable>(CodeTable(image, at));
    }
    return result;
}

// With `only`, other sections stay empty and unchecked, and reading stops
// once that section ends (the rows of a section are contiguous).
inline Dictionary load_dictionary(const ByteSource& source, std::optional<std::size_t> only = {}) {
    static constexpr std::string_view header[] = {"section", "code", "text", "freq", "order"};
    const auto number = [](std::string_view value) {
        bool digits = !value.empty() && value.size() < 20;
        for (const char c : value) digits &= c >= '0' && c <= '9';
        return digits;
    };
    std::array<CodeTable, section_count> tables;
    std::array<std::size_t, section_count> rows{};
    std::size_t line = 0, section = 0;
    bool done = false;
    const auto unread = [&](char* data, std::size_t size) { return done ? 0 : source(data, size); };
    each_tsv_row<5>(unread, [&](std::string_view* fields, std::size_t count) {
        if (done) return; // What is left of the last block may end inside a row.
        ++line;
        const auto invalid = [&] { throw std::runtime_error("invalid dictionary row " + std::to_string(line)); };
        if (count == 5) fields[4] = without_cr(fields[4]);
        if (line == 1) {
            if (count != 5 || !std::equal(fields, fields + 5, header))
                throw std::runtime_error("unsupported dictionary TSV header");
            return;
        }
        if (fields[0] != section_names[section]) section = section_named(fields[0]);
        if (section == section_count) invalid();
        if (only && section != *only) {
            done = rows[*only] != 0;
            return;
        }
        if (count != 5 || fields[1].empty() || fields[2].empty() || !number(fields[3]) || !number(fields[4])) invalid();
        if (fields[1][0] == '"' || fields[2][0] == '"') invalid(); // Quoted fields are not part of the format.
        auto& table = tables[section];
        // Fits the shipped sections.
        if (!rows[section]++) table.reserve(section ? 15000 : 30000, section ? 100000 : 200000);
        table.push(fields[1], fields[2]);
    });
    if (!line) throw std::runtime_error("unsupported dictionary TSV header");
    Dictionary result;
    for (std::size_t at = 0; at < section_count; ++at) {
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
