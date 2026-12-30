"""以合成資料驗證打繁出簡的轉換與來源。"""
import os
from pathlib import Path
import subprocess

import pytest


ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"
PROBE = r"""
#include "conversion.hpp"
#include "table.hpp"
#include <iostream>

int main(int argc, char** argv) {
    using namespace liukai::engine;
    const auto tw = Section::traditional;
    const auto target = Section::tw_simplified;
    const Scope scope{{target, U'\u4e02'}, {target, U'\U00020000'},
                      {target, U'\u4e03'}, {target, U'\u4e04'}, {target, U'\u4e05'},
                      {Section::simplified, U'\u4e06'}};
    Derivations traditional{
        {tw, "ab", U'\u4e00', tw, U'\u4e00', Kind::primary, Origin::native, "root.primary"},
        {tw, "ab", U'\u4e00', tw, U'\u4e00', Kind::alternate, Origin::native, "root.alternate"},
        {tw, "ab", U'\u4e01', tw, U'\u4e01', Kind::shortcut, Origin::native, "shortcut.head"},
        {tw, "c", U'\u4e03', tw, U'\u4e03', Kind::literal, Origin::native, "literal.sample"},
        {tw, "d", U'\u4e04', tw, U'\u4e04', Kind::primary, Origin::native, "root.primary"},
        {tw, "e", U'\u4e05', tw, U'\u4e05', Kind::primary, Origin::native, "root.primary"},
    };
    Derivations simplified;
    if (argc == 4) {
        simplified.push_back({Section::simplified, "f", U'\u4e02', Section::simplified, U'\u4e02',
                              Kind::primary, Origin::native, "root.primary"});
        if (std::string_view(argv[3]) == "selection") {
            traditional.push_back({tw, "xyz", U'\u4e01', tw, U'\u4e01', Kind::alternate,
                                   Origin::native, "root.alternate"});
            simplified.push_back({Section::simplified, "ab", U'\u4e02', Section::simplified, U'\u4e02',
                                  Kind::alternate, Origin::native, "root.alternate"});
            simplified.push_back({Section::simplified, "ghi", U'\u4e02', Section::simplified, U'\u4e02',
                                  Kind::literal, Origin::native, "literal.sample"});
            simplified.push_back({Section::simplified, "gh", U'\u4e02', Section::simplified, U'\u4e02',
                                  Kind::alternate, Origin::native, "root.alternate"});
            simplified.push_back({Section::simplified, "ghv", U'\u4e02', Section::simplified, U'\u4e02',
                                  Kind::shortcut, Origin::native, "shortcut.style.htv"});
            simplified.push_back({Section::simplified, "efg", U'\u4e05', Section::simplified, U'\u4e05',
                                  Kind::primary, Origin::native, "root.primary"});
            simplified.push_back({Section::simplified, "hij", U'\u4e06', Section::simplified, U'\u4e06',
                                  Kind::primary, Origin::native, "root.primary"});
        }
    }
    try {
        auto converted = generate_tw_simplified(traditional, simplified, scope, argv[1]);
        std::cout << converted.size() << '\n';
        finalize(converted, scope, {}, {});
        write_tables(argv[2], converted);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
"""


@pytest.fixture(scope="module")
def probe(tmp_path_factory):
    folder = tmp_path_factory.mktemp("engine-conversion")
    source = folder / "probe.cpp"
    source.write_text(PROBE, encoding="utf-8", newline="\n")
    exe = folder / ("probe.exe" if os.name == "nt" else "probe")
    status = subprocess.run([os.environ.get("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                             "-pedantic-errors", "-I", ENGINE, source, "-o", exe], capture_output=True)
    assert status.returncode == 0, status.stderr.decode("utf-8", errors="replace")
    return exe


def test_conversion_maps_once_filters_scope_and_preserves_sources(probe, tmp_path):
    unihan = tmp_path / "Unihan_Variants.txt"
    unihan.write_bytes(
        b"# synthetic Unihan\r\n\r\n"
        b"U+4E00\tkSimplifiedVariant\tU+4E02 U+20000 U+4E06\r\n"
        b"U+4E01\tkSimplifiedVariant\tU+4E02\r\n"
        b"U+4E02\tkSimplifiedVariant\tU+4E03\r\n"
        b"U+4E03\tkTraditionalVariant\tU+4E00\r\n"
        b"U+4E04\tkSimplifiedVariant\tU+4E06\r\n"
        b"U+4E05\tkSimplifiedVariant\tU+4E05"
    )
    output = tmp_path / "out"
    result = subprocess.run([probe, unihan, output], check=True, capture_output=True, text=True)
    assert result.stdout.strip() == "7"
    rows = (output / "rows.tsv").read_text(encoding="utf-8").splitlines()
    sources = (output / "sources.tsv").read_text(encoding="utf-8").splitlines()
    assert rows[1:] == [
        "TW_SIMPLIFIED\tab\t丂", "TW_SIMPLIFIED\tab\t𠀀",
        "TW_SIMPLIFIED\tc\t七", "TW_SIMPLIFIED\te\t丅",
    ]
    assert sources[1:] == [
        f"TW_SIMPLIFIED\t{code}\t{text}\tTRADITIONAL\t{form}\t{kind}\tconverted\t{rule}"
        for code, text, form, kind, rule in [
            ("ab", "丂", "一", "primary", "root.primary"),
            ("ab", "丂", "一", "alternate", "root.alternate"),
            ("ab", "丂", "丁", "shortcut", "shortcut.head"),
            ("ab", "𠀀", "一", "primary", "root.primary"),
            ("ab", "𠀀", "一", "alternate", "root.alternate"),
            ("c", "七", "七", "literal", "literal.sample"),
            ("e", "丅", "丅", "primary", "root.primary"),
        ]
    ]


@pytest.mark.parametrize("content", [
    None,
    "U+4E00\tkSimplifiedVariant",
    "U+4E00\tkSimplifiedVariant\t",
    "U+4E00\tkSimplifiedVariant\tU+D800",
    "U+4E00\tkSimplifiedVariant\tU+110000",
    "U+4E00\tkSimplifiedVariant\tU+4E02junk",
    "U+4E00\tkSimplifiedVariant\tU+4E02\nU+4E00\tkSimplifiedVariant\tU+4E03",
])
def test_conversion_rejects_missing_or_invalid_unihan(probe, tmp_path, content):
    unihan = tmp_path / "Unihan_Variants.txt"
    if content is not None:
        unihan.write_text(content, encoding="utf-8")
    output = tmp_path / "out"
    result = subprocess.run([probe, unihan, output], capture_output=True, text=True)
    assert result.returncode == 2
    assert "Unihan_Variants.txt" in result.stderr
    assert not output.exists()


def test_conversion_adds_scoped_self_codes_with_original_source(probe, tmp_path):
    unihan = tmp_path / "Unihan_Variants.txt"
    unihan.write_text("# synthetic Unihan\n", encoding="utf-8")
    output = tmp_path / "out"
    subprocess.run([probe, unihan, output, "with-s5"], check=True, capture_output=True)
    assert "TW_SIMPLIFIED\tf\t丂\n" in (output / "rows.tsv").read_text(encoding="utf-8")
    assert "TW_SIMPLIFIED\tf\t丂\tSIMPLIFIED\t丂\tprimary\tself\troot.primary\n" in (
        output / "sources.tsv").read_text(encoding="utf-8")


def test_short_keys_and_ambiguous_targets_use_mode_evidence(probe, tmp_path):
    unihan = tmp_path / "Unihan_Variants.txt"
    unihan.write_text("U+4E00\tkSimplifiedVariant\tU+4E02 U+20000\n"
                      "U+4E01\tkSimplifiedVariant\tU+4E02 U+20000\n", encoding="utf-8")
    output = tmp_path / "out"
    subprocess.run([probe, unihan, output, "selection"], check=True, capture_output=True)
    rows = (output / "rows.tsv").read_text(encoding="utf-8").splitlines()[1:]
    assert "TW_SIMPLIFIED\tab\t丂" in rows
    assert "TW_SIMPLIFIED\tghi\t丂" in rows
    assert "TW_SIMPLIFIED\tab\t𠀀" not in rows
    assert "TW_SIMPLIFIED\tf\t丂" not in rows
    assert "TW_SIMPLIFIED\tghv\t丂" not in rows
    assert "TW_SIMPLIFIED\te\t丅" not in rows
    assert "TW_SIMPLIFIED\tefg\t丅" in rows
    assert "TW_SIMPLIFIED\thij\t丆" not in rows
    assert "TW_SIMPLIFIED\txyz\t丂" not in rows
    assert "TW_SIMPLIFIED\txyz\t𠀀" in rows
    sources = (output / "sources.tsv").read_text(encoding="utf-8")
    assert "TW_SIMPLIFIED\tab\t丂\tSIMPLIFIED\t丂\talternate\tself\troot.alternate\n" in sources
    assert "TW_SIMPLIFIED\tab\t丂\tTRADITIONAL\t一\tprimary\tconverted\troot.primary\n" in sources
