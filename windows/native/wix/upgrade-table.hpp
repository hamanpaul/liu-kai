#pragma once
#include "../code_table.hpp"

namespace liukai::upgrade {
// Pre-A2 hosts keep the traditional section in memory but open other
// sections by filename in the newly registered directory on first use.
inline std::string legacy_table(const std::shared_ptr<const Image>& image) {
    std::string result = "section\tcode\ttext\tfreq\torder\n";
    for (std::size_t mode=0; mode<boshiamy::section_count; ++mode) {
        const boshiamy::IndexedTable table(image, mode);
        const auto& section = table.section();
        std::vector<Row> rows(section.size());
        for (Row row=0; row<section.size(); ++row) rows[section.order(row)] = row;
        for (const auto row : rows) {
            result += boshiamy::section_names[mode];
            result += '\t' + section.code(row) + '\t' + table.text(row) + '\t' +
                      std::to_string(section.frequency(row)) + '\t' + std::to_string(section.order(row)) + '\n';
        }
    }
    return result;
}
} // namespace liukai::upgrade
