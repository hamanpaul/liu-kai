"""以合成收字測試假名與注音的規則和來源。"""
import os
from pathlib import Path
import subprocess

import pytest


ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"
PROBE = r"""
#include "nonhan.hpp"
#include "scope.hpp"

#include <iostream>

int main(int argc, char** argv) {
    using namespace liukai::engine;
    const Scope sample{
        {Section::traditional, U'\u3041'}, {Section::traditional, U'\u3057'},
        {Section::traditional, U'\u3063'}, {Section::traditional, U'\u30ab'},
        {Section::traditional, U'\u32d0'}, {Section::traditional, U'\u32db'},
        {Section::traditional, U'\u311a'}, {Section::traditional, U'\u3120'},
        {Section::traditional, U'\u3129'}, {Section::traditional, U'\u2605'},
        {Section::traditional, U'\u5b57'}, {Section::simplified, U'\u304b'},
        {Section::japanese, U'\u30f7'}, {Section::japanese, U'\u312a'},
        {Section::traditional, U'\u3093'}, {Section::traditional, U'\u30b7'},
        {Section::traditional, U'\u30f3'}, {Section::traditional, U'\u30f5'},
        {Section::traditional, U'\u30f6'}, {Section::traditional, U'\u3126'},
    };
    const auto scope = argc == 2 ? load_scope(argv[1]) : sample;
    for (const auto& entry : generate_nonhan(scope)) {
        std::cout << static_cast<int>(entry.section) << '\t' << entry.code << '\t'
                  << static_cast<unsigned>(entry.text) << '\t' << static_cast<int>(entry.input_section) << '\t'
                  << static_cast<unsigned>(entry.input_form) << '\t' << static_cast<int>(entry.kind) << '\t'
                  << static_cast<int>(entry.origin) << '\t' << entry.rule_id << '\n';
    }
}
"""


@pytest.fixture(scope="module")
def derivations(tmp_path_factory):
    folder = tmp_path_factory.mktemp("engine-nonhan")
    source = folder / "nonhan_probe.cpp"
    source.write_text(PROBE, encoding="utf-8", newline="\n")
    exe = folder / ("probe.exe" if os.name == "nt" else "probe")
    status = subprocess.run([os.environ.get("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                             "-pedantic-errors", "-I", ENGINE, source, "-o", exe], capture_output=True)
    assert status.returncode == 0, status.stderr.decode("utf-8", errors="replace")
    result = subprocess.run([exe], capture_output=True, check=True)
    return [line.split("\t") for line in result.stdout.decode("ascii").splitlines()]


def test_kana_ordinary_small_circled_and_paired_scripts(derivations):
    keys = {(int(section), code, chr(int(scalar))) for section, code, scalar, *_ in derivations}
    expected = {
        (0, "a,", "ぁ"), (0, "av,", "ぁ"), (0, "si,", "し"), (0, "shi,", "し"),
        (0, "tu,", "っ"), (0, "tuv,", "っ"), (0, "tsu,", "っ"),
        (0, "ka.", "カ"), (0, ",oa.", "㋐"), (0, ",osi", "㋛"),
        (1, "ka,", "か"), (3, "va.", "ヷ"),
    }
    assert expected <= keys
    assert (0, "ka,", "か") not in keys
    assert {glyph for _, _, glyph in keys}.isdisjoint("★字")


def test_bopomofo_generates_name_and_romanization_with_native_provenance(derivations):
    bopomofo = {(int(section), code, chr(int(scalar))) for section, code, scalar, _, _, kind, _, _ in derivations
                if int(kind) == 4}
    assert {(0, ",a", "ㄚ"), (0, ",au", "ㄠ"), (0, ",ao", "ㄠ"), (0, ",iu", "ㄩ"),
            (0, ",yu", "ㄩ"), (3, ",v", "ㄪ")} <= bopomofo
    for section, code, scalar, input_section, input_form, kind, origin, rule in derivations:
        assert (section, scalar) == (input_section, input_form)
        assert origin == "0"
        assert rule.startswith("kana." if kind == "3" else "bopomofo.")
        assert 1 <= len(code) <= 4
    assert len(derivations) == len({tuple(source) for source in derivations})


def test_shared_kana_spellings_and_small_k_row(derivations):
    codes = {}
    for _, code, scalar, *_ in derivations:
        codes.setdefault(chr(int(scalar)), set()).add(code)
    assert codes["し"] == {"si,", "shi,", "ci,"}
    assert codes["シ"] == {"si.", "shi.", "ci."}
    assert codes["ん"] == {"n,", "nn,", "m,", "ng,", "mn,"}
    assert codes["ン"] == {"n.", "nn.", "m.", "ng.", "mn."}
    assert codes["ヵ"] == {"ga.", "gav.", "kav."}
    assert codes["ヶ"] == {"ge.", "gev.", "kev."}
    assert codes["ㄦ"] == {",er", ",el", ",r"}
