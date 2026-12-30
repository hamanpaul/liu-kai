#include "conversion.hpp"
#include "nonhan.hpp"
#include "scope.hpp"

#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    constexpr std::string_view usage =
        "gen --target TARGET --data DIR --out DIR [--inputs DIR] [--extensions FILE]\n"
        "TARGET: pipeline | nonhan | full-rules | traditional | simplified | "
        "tw-simplified | japanese | release\n";
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    // An empty table could be mistaken for a measured baseline.
    std::cerr << usage << "Step 0: generation is not implemented. No output written.\n";
    return 2;
}
