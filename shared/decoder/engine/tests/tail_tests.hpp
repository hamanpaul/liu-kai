#pragma once

#include "../tail.hpp"

inline bool test_tail(unsigned id) {
    using namespace liukai::engine;
    RuleData data;
    data.roots = {{U'A', 'r'}, {U'B', 't'}, {U'C', 'k'}, {U'D', 'q'}, {U'E', 'u'}};
    data.endings = {{U'A', 'e'}, {U'B', 'n'}, {U'C', 'o'}};
    data.numerals.insert(U'A');
    const RuleSet off{id};
    if (id == 2) {
        // Only positions omitted by the whole-glyph cut may be unresolved.
        return full_code(data, {}, U'F', U"ABCDE", 0) == "rtku" &&
               full_code(data, off, U'F', U"ABCDE", 0).empty() &&
               full_code(data, {}, U'F', U"ABC??E", 0) == "rtku" &&
               full_code(data, {}, U'F', U"AB?DE", 0).empty() &&
               full_code(data, {}, U'F', U"ABCD?", 0).empty() &&
               full_code(data, off, U'F', U"ABCD", 0) == "rtkq" &&
               full_code(data, off, U'F', U"AB", 0) == "rtn";
    }
    if (id != 3) return false;

    // A writing-order terminal can differ from the last root in reading order.
    const std::vector<liukai::formula::Point> path{{0, 80}, {0, 0}, {60, 0}};
    return full_code(data, {}, U'F', U"B", 0) == "tn" &&
           full_code(data, off, U'F', U"B", 0).empty() &&
           full_code(data, {}, U'F', U"BA", 0) == "tre" &&
           full_code(data, off, U'F', U"BA", 0).empty() &&
           full_code(data, {}, U'A', U"A", 0) == "r" &&
           full_code(data, off, U'A', U"A", 0).empty() &&
           full_code(data, {}, U'F', U"CB", U'C', path, 'x') == "kto" &&
           full_code(data, {}, U'F', U"CB", 0, path, 'o') == "ktn" &&
           full_code(data, {}, U'F', U"D", 0, path) == "ql" &&
           full_code(data, {}, U'F', U"D", 0, path, 'j') == "qj" &&
           full_code(data, {}, U'F', U"D", 0).empty() &&
           full_code(data, {}, U'F', U"?B", 0).empty() &&
           full_code(data, {}, U'F', U"", 0).empty() &&
           full_code(data, off, U'F', U"ABC", U'B') == "rtk" &&
           full_code(data, off, U'F', U"ABCDE", 0) == "rtku";
}
