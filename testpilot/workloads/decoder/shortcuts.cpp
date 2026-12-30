// Same isolated feature stream as B4. Shorten one compound root, not the whole glyph.
#include "formula.hpp"
#include <iostream>

int main() {
    std::string roots, parts;
    char last, component;
    bool numeral;
    while (std::cin >> roots >> last >> component >> numeral) {
        for (std::size_t i = 0; i < roots.size(); ++i) {
            if (!(std::cin >> parts)) return 2;
            if (numeral || roots.size() < 2 || parts.size() < 3) continue;
            const std::string ends{parts.front(), parts.back()};
            const auto key = liukai::formula::expand(roots, i, ends, last);
            if (!key.empty()) std::cout << key << ' ';
        }
        std::cout << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
