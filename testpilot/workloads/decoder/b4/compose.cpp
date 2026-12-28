// Stream of root features only. No key list, dictionary or file paths.
#include "formula.hpp"
#include <iostream>
#include <string>
using namespace liukai::formula;

int main() {
    std::string roots, split;
    char last, component;
    bool numeral;
    while (std::cin >> roots >> last >> component >> numeral) {
        std::cout << compose(roots, last, numeral) << '\t';
        if (!numeral && roots.size() < 3 && component != last)
            std::cout << compose(roots, component);
        for (std::size_t i = 0; i < roots.size(); ++i) {
            if (!(std::cin >> split)) return 2;
            if (numeral || split == "-") continue;
            auto key = expand(roots, i, split, last);
            if (!key.empty()) std::cout << '\t' << key;
        }
        std::cout << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
