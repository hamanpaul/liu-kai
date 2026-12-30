// Exercise the same generator with a public glyph universe while the tools
// line owns the product scope loader. No lesson codes enter this process.
#include "../full_rules.hpp"
#include <iostream>

int main() {
    using namespace liukai::engine;
    try {
        std::string glyphs;
        std::getline(std::cin, glyphs);
        Scope scope;
        for (char32_t form : decode_utf8(glyphs)) scope.emplace(Section::traditional, form);
        generate_full(scope, "engine/data", "inputs", "result");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 2;
    }
}
