"""用合成字表驗證比對、補差與來源契約。"""
import hashlib
import json
from pathlib import Path
import runpy

import pytest

ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"
TRAD = "TRADITIONAL"
ROWS = "section\tcode\ttext\n"
SOURCES = "section\tcode\ttext\tinput_section\tinput_form\tkind\torigin\trule_id\n"
DICT = "section\tcode\ttext\tfreq\torder\n"


@pytest.fixture
def compare(tmp_path, monkeypatch):
    def invoke(reference, rows, sources, *args, target="pipeline", ordered=None, fixed_hash=True):
        main = runpy.run_path(str(ENGINE / "compare.py"))["main"]
        reference_file = tmp_path / "reference.tsv"
        reference_file.write_bytes((DICT + reference).encode())
        if fixed_hash:
            main.__globals__["REFERENCE_SHA256"] = hashlib.sha256(reference_file.read_bytes()).hexdigest()
        monkeypatch.setenv("LIUKAI_REFERENCE_TSV", str(reference_file))
        rows_file, sources_file = (tmp_path / name for name in ("rows.tsv", "sources.tsv"))
        rows_file.write_bytes((ROWS + rows).encode())
        sources_file.write_bytes((SOURCES + sources).encode())
        if ordered is not None:
            ordered_file = tmp_path / "ordered.tsv"
            ordered_file.write_bytes((DICT + ordered).encode())
            args += ("--ordered", str(ordered_file))
        report = tmp_path / "report"
        code = main(["--target", target, "--rows", str(rows_file), "--sources", str(sources_file),
                     "--out", str(report), *args])
        return code, report

    return invoke


def test_bridge_keeps_sources_and_counts_keys_once(compare, tmp_path):
    reference = f"{TRAD}\ta\t字\t100\t0\n{TRAD}\tb\t文\t100\t1\nSIMPLIFIED\tb\t文\t99\t0\n"
    rows = f"{TRAD}\ta\t字\n{TRAD}\tz\t \nSIMPLIFIED\tb\t文\n"
    sources = (
        f"{TRAD}\ta\t字\t{TRAD}\t字\tprimary\tnative\troot.a\n"
        f"{TRAD}\ta\t字\t{TRAD}\t字\talternate\tnative\troot.b\n"
        f"{TRAD}\ta\t字\t{TRAD}\t字\talternate\tnative\troot.c\n"
        f"{TRAD}\tz\t \t{TRAD}\t \tliteral\tnative\tliteral.space\n"
    )
    bridge = tmp_path / "bridge"
    code, output = compare(reference, rows, sources, "--bridge", str(bridge))
    assert code == 0
    report = json.loads((output / "report.json").read_bytes())
    assert report["totals"] == {"reference": 3, "generated": 3, "matched": 2, "missing": 1, "extra": 1,
                                "missing_source": 1}
    assert report["sections"][TRAD]["matched_by_kind"] == {"alternate": 1, "primary": 1}
    assert report["sections"][TRAD]["missing_by_class"] == {"unclassified": 1}
    assert report["sections"][TRAD]["extra_by_kind"] == {"literal": 1}
    assert (output / "missing.tsv").read_bytes() == (ROWS + f"{TRAD}\tb\t文\n").encode()
    assert (output / "extra.tsv").read_bytes() == (ROWS + f"{TRAD}\tz\t \n").encode()
    assert (bridge / "rows.tsv").read_bytes() == (ROWS + f"{TRAD}\ta\t字\n{TRAD}\tb\t文\nSIMPLIFIED\tb\t文\n").encode()
    assert sorted(path.name for path in bridge.iterdir()) == ["rows.tsv"]
    assert (tmp_path / "sources.tsv").read_bytes() == (SOURCES + sources).encode()


@pytest.mark.parametrize("extra_tail", [False, True])
def test_ordered_counts_field_difference_and_tail(compare, extra_tail):
    first, changed = f"{TRAD}\ta\t字\t100\t0\n", f"{TRAD}\ta\t字\t99\t0\n"
    tail = "JAPANESE\tz\t文\t100\t0\n"
    reference, ordered = (first, changed + tail) if extra_tail else (first + tail, changed)
    code, output = compare(reference, f"{TRAD}\ta\t字\n", "", ordered=ordered)
    assert code == 0
    assert json.loads((output / "report.json").read_bytes())["row_mismatch"] == 2


def test_full_rules_counts_characters_and_only_full_code_sources(compare):
    reference = f"{TRAD}\ta\t字\t100\t0\n{TRAD}\tb\t文\t100\t1\n{TRAD}\tc\t字\t100\t2\n"
    sources = (
        f"{TRAD}\ta\t字\t{TRAD}\t字\tprimary\tnative\troot.a\n"
        f"{TRAD}\tc\t字\t{TRAD}\t字\talternate\tnative\troot.c\n"
        f"{TRAD}\tb\t文\t{TRAD}\t文\tshortcut\tnative\tshortcut.s\n"
    )
    code, output = compare(reference, f"{TRAD}\ta\t字\n{TRAD}\tb\t文\n{TRAD}\tc\t字\n",
                           "", target="full-rules")
    assert code == 0
    assert json.loads((output / "report.json").read_bytes())["full_rules"]["denominator"] == 2
    code, output = compare(reference, f"{TRAD}\ta\t字\n{TRAD}\tb\t文\n{TRAD}\tc\t字\n",
                           sources, target="full-rules")
    assert code == 0
    assert json.loads((output / "report.json").read_bytes())["full_rules"] == {
        "denominator": 2, "primary_matched": 1, "any_full_matched": 1,
        "primary_ratio": 0.5, "any_full_ratio": 0.5,
    }


@pytest.mark.parametrize(("rows", "sources"), [
    (f"{TRAD}\ta\t字\n" * 2, ""),
    (f"{TRAD}\ta\t文書\n", ""),
    (f"{TRAD}\ta\t字\r\n", ""),
    (f"{TRAD}\ta\t字\n", f"{TRAD}\tb\t字\t{TRAD}\t字\tprimary\tnative\troot.a\n"),
    (f"{TRAD}\ta\t字\n{TRAD}\tb\t字\n",
     f"{TRAD}\ta\t字\t{TRAD}\t字\tprimary\tnative\troot.a\n"
     f"{TRAD}\tb\t字\t{TRAD}\t字\tprimary\tnative\troot.b\n"),
])
def test_invalid_input_never_writes_report(compare, rows, sources):
    code, output = compare("", rows, sources)
    assert code != 0
    assert not output.exists()


def test_unverified_reference_never_writes_report(compare):
    code, output = compare("", "", "", fixed_hash=False)
    assert code != 0
    assert not output.exists()
