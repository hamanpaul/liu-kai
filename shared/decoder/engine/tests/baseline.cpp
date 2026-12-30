#include "../baseline.hpp"
#include <cassert>
#include <iostream>

using namespace liukai::engine;

int main(int argc, char** argv) {
    const Scope scope = {{Section::traditional, U'一'}, {Section::traditional, U'林'},
                         {Section::traditional, U'！'}, {Section::japanese, U'𠀀'}};
    if (argc == 2) {
        try {
            auto rows = baseline(scope, ".", ".");
            finalize(rows, scope, read_exceptions("exclude.tsv", scope), read_exceptions("literal.tsv", scope));
            write_tables(argv[1], rows);
            return 0;
        } catch (const std::exception& e) {
            std::cerr << e.what();
            return 2;
        }
    }
    const auto t = Section::traditional;
    const auto j = Section::japanese;
    Derivation a{t, "z", U'林', t, U'林', Kind::alternate, Origin::native, "z"};
    Derivation b{t, "z", U'林', t, U'林', Kind::alternate, Origin::native, "b"};
    Derivation c{j, "a", U'𠀀', j, U'𠀀', Kind::primary, Origin::native, "c"};
    Derivations rows{a, c, b, a};
    finalize(rows, scope, {}, {});
    assert(rows.size() == 3 && rows[0].rule_id == "b" && rows[1].rule_id == "z" && rows[2].rule_id == "c");
    write_tables("dedup", rows);
    finalize(rows, scope, {{{t, "z", U'林'}, "test"}}, {});
    assert(rows.size() == 1 && rows[0].text == U'𠀀');
    for (auto ch : {U'!', U'¢', U'一', U'𠀀', U'\U0010ffff'}) assert(scalar(encode_utf8(ch)) == ch);
    for (auto invalid : {"", "xx", "\t", "\r", "\n", "\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80",
                         "\xe0\x80\x80", "\xf0\x80\x80\x80", "\xe1\x80", "\xc2!"}) {
        try { scalar(invalid); return 1; } catch (const std::runtime_error&) {}
    }
    return 0;
}
