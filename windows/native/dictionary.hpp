#ifndef LIUKAI_DICTIONARY_HPP
#define LIUKAI_DICTIONARY_HPP
#include "engine.hpp"

namespace boshiamy {
struct Dictionary {
    std::array<std::shared_ptr<CodeTable>, 4> sections; // Indexed by Mode; Fast shares Traditional.
    std::size_t entries = 0;
    Engine make_engine() const { return Engine(sections); }
};

inline Dictionary load_dictionary(const ByteSource& source) {
    static constexpr std::string_view names[] = {"TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE"};
    static constexpr std::string_view header[] = {"section", "code", "text", "freq", "order"};
    const auto number = [](std::string_view value) {
        bool digits = !value.empty() && value.size() < 20;
        for (const char c : value) digits &= c >= '0' && c <= '9';
        return digits;
    };
    Dictionary result;
    std::size_t line = 0, section = 0;
    each_tsv_row<5>(source, [&](std::string_view* fields, std::size_t count) {
        ++line;
        const auto invalid = [&] { throw std::runtime_error("invalid dictionary row " + std::to_string(line)); };
        if (count != 5) invalid();
        if (!fields[4].empty() && fields[4].back() == '\r') fields[4].remove_suffix(1);
        if (line == 1) {
            if (!std::equal(fields, fields + 5, header)) throw std::runtime_error("unsupported dictionary TSV header");
            return;
        }
        if (fields[0] != names[section]) {
            section = static_cast<std::size_t>(std::find(names, names + 4, fields[0]) - names);
            if (section == 4) invalid();
        }
        if (fields[1].empty() || fields[2].empty() || !number(fields[3]) || !number(fields[4])) invalid();
        if (fields[1][0] == '"' || fields[2][0] == '"') invalid(); // Quoted fields are not part of the format.
        auto& table = result.sections[section];
        if (!table) {
            table = std::make_shared<CodeTable>();
            table->reserve(section ? 15000 : 30000, section ? 100000 : 200000); // Fits the shipped sections.
        }
        table->push(fields[1], fields[2]);
        ++result.entries;
    });
    if (!line) throw std::runtime_error("unsupported dictionary TSV header");
    return result;
}
inline Dictionary load_dictionary(std::istream& input) {
    return load_dictionary(source_of(input));
}
} // namespace boshiamy
#endif
