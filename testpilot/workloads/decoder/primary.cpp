// One spelling for each written form. No candidate lists or reference codes.
#include "primary.hpp"
#include <iostream>

int main() {
    unsigned form;
    std::string roots;
    char whole, component, stroke;
    bool frame;
    while (std::cin >> form >> roots >> whole >> component >> stroke >> frame)
        std::cout << liukai::formula::primary(form, roots, whole, component, stroke, frame) << '\n';
    return std::cin.eof() && std::cout ? 0 : 1;
}
