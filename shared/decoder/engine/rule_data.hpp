#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

namespace liukai::engine {

// Disable one rule at a time for the independent behavioral probes.
struct RuleSet {
    unsigned disabled = 0;
    bool enabled(unsigned id) const { return disabled != id; }
};

struct RuleData {
    std::map<char32_t, std::vector<std::u32string>> ids;
    std::map<char32_t, char> roots, endings;
    std::map<char32_t, unsigned> widths;
    std::map<char32_t, std::u32string> components;
    std::map<std::u32string, std::u32string> subtree_cuts;
    // Interned shapes have no standalone glyph. These IDs never leave the reader.
    std::map<std::u32string, char32_t> fragments;
    std::set<char32_t> late, dots, numerals, walls, fixed_endings;
};

} // namespace liukai::engine
