// A module counts only when its own enabled and disabled controls pass.
#include "../structure.hpp"
#include "../tail.hpp"
#include "structure_tests.hpp"
#include "tail_tests.hpp"
#include <iostream>

int main() {
    for (unsigned id = 1; id <= 13; ++id) {
        const bool passed = id == 2 || id == 3 ? test_tail(id) : test_structure(id);
        if (passed) std::cout << id << '\n';
    }
}
