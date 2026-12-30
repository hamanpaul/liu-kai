#pragma once

#include <set>
#include <string>
#include <utility>
#include <vector>

namespace liukai::engine {

enum class Section { traditional, simplified, tw_simplified, japanese };
enum class Kind { primary, alternate, shortcut, kana, bopomofo, literal };
enum class Origin { native, converted, self };

using Scope = std::set<std::pair<Section, char32_t>>;

// One entry per derivation. Only the first three fields identify a candidate.
// Keep the source section, glyph and rule intact when changing the output.
struct Derivation {
    Section section;
    std::string code;
    char32_t text;
    Section input_section;
    char32_t input_form;
    Kind kind;
    Origin origin;
    std::string rule_id;
};

using Derivations = std::vector<Derivation>;

} // namespace liukai::engine
