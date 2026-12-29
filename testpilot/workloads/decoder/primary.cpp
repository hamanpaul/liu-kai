// One spelling for each written form. No candidate lists or reference codes.
#include "primary.hpp"
#include <iostream>

int main() {
    unsigned form;
    std::string roots;
    char whole, component, stroke;
    unsigned frame;
    while (std::cin >> form >> roots >> whole >> component >> stroke >> frame) {
        if (frame > 2) return 2;
        // B23 accepted a geometric outline (1) as a structural frame (2).
        using liukai::formula::primary;
        std::cout << primary(form, roots, whole, component, stroke, frame != 0) << '\t'
                  << primary(form, roots, whole, component, stroke, frame == 2) << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
