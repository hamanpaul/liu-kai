// Build-time shortcuts. stdin: final stroke and two or three immediate IDS subtrees, or "-" to abstain.
// stdout: three independent TSV columns, with spaces between alternatives.
#include "formula.hpp"
#include <algorithm>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

static std::string edges(const std::string& part) {
    return part.size() < 3 ? part : std::string{part.front(), part.back()};
}

int main() {
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream fields(line);
        std::string tail, roots;
        if (!(fields >> tail)) return 2;
        std::vector<std::string> parts;
        for (std::string part; fields >> part;) {
            parts.push_back(part);
            roots += part;
        }
        if (tail == "-" && parts.empty()) {
            std::cout << "\t\t\n";
            continue;
        }
        if (tail.size() != 1 || parts.size() < 2 || parts.size() > 3 ||
            (tail != "?" && (tail[0] < 'a' || tail[0] > 'z')) ||
            roots.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != std::string::npos) return 2;

        // Apply truncation and completion only after reassembling the glyph.
        using liukai::formula::compose;
        const auto primary = compose(roots, tail[0]);
        auto candidate = [&](const std::string& reduced) {
            auto key = compose(reduced, tail[0]);
            return key == primary ? std::string{} : key;
        };
        std::vector<std::string> seen;
        std::size_t offset = 0;
        for (const auto& part : parts) {
            if (part.size() >= 3) {
                std::string reduced = roots;
                reduced.replace(offset, part.size(), edges(part));
                auto key = candidate(reduced);
                if (!key.empty() && std::find(seen.begin(), seen.end(), key) == seen.end()) {
                    if (!seen.empty()) std::cout << ' ';
                    std::cout << key;
                    seen.push_back(key);
                }
            }
            offset += part.size();
        }
        const auto& first = parts.front();
        const auto& last = parts.back();
        std::cout << '\t' << candidate({first.front(), last.front()})
                  << '\t' << candidate(edges(first) + edges(last)) << '\n';
    }
    return std::cin.eof() && std::cout ? 0 : 1;
}
