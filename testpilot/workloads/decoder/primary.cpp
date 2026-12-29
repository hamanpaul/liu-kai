// One spelling for each written form. No candidate lists or reference codes.
#include "primary.hpp"
#include <iostream>
#include <sstream>

int main() {
    unsigned form;
    std::string roots;
    char whole, component, stroke;
    unsigned frame;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream input(line);
        if (!(input >> form >> roots >> whole >> component >> stroke >> frame) || frame > 2) return 2;
        std::vector<liukai::formula::Point> path;
        char observed = '?', confirmed = '?';
        if (input >> std::ws && !input.eof()) {
            if (!(input >> observed >> confirmed)) return 2;
            do {
                liukai::formula::Point point;
                if (!(input >> point.x >> point.y)) return 2;
                path.push_back(point);
            } while (input >> std::ws && !input.eof());
        }
        // B23 accepted a geometric outline (1) as a structural frame (2).
        using liukai::formula::primary;
        // Only this column suppresses the written form and component labels.
        // A missing trace is distinct from a trace that yields no answer.
        const auto proof = path.empty() ? "-" : primary(form, roots, '?', '?', observed, false, path);
        std::cout << primary(form, roots, whole, component, stroke, frame != 0) << '\t'
                  << primary(form, roots, whole, component, stroke, frame == 2) << '\t'
                  << primary(form, roots, whole, component, stroke, frame == 2, path, observed) << '\t'
                  << proof << '\t'
                  << primary(form, roots, whole, component, stroke, frame == 2, path, confirmed) << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
