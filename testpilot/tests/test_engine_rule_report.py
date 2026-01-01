"""以合成資料檢查規則差異報告的分類口徑、錯誤處理與可重現性。"""
from importlib import util
from pathlib import Path

import pytest

ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"
spec = util.spec_from_file_location("rule_report", ENGINE / "rule_report.py")
rule_report = util.module_from_spec(spec)
spec.loader.exec_module(rule_report)

T, S = "TRADITIONAL", "SIMPLIFIED"
SOURCE_HEADER = "section\tcode\ttext\tinput_section\tinput_form\tkind\torigin\trule_id\n"


def table(section, code, text, kind, rule, origin="native"):
    return f"{section}\t{code}\t{text}\t{section}\t{text}\t{kind}\t{origin}\t{rule}\n"


def make(rows, sources, exclude=()):
    row_text = "section\tcode\ttext\n" + "".join(f"{s}\t{c}\t{t}\n" for s, c, t in rows)
    exclude_text = "section\tcode\ttext\treason\n" + "".join("\t".join(e) + "\n" for e in exclude)
    return rule_report.build_report(row_text, SOURCE_HEADER + "".join(sources), exclude_text).decode()


SAMPLE_ROWS = [(T, "a", "甲"), (T, "b", "乙"), (T, "c", "，"), (T, "d", "丙"), (S, "a", "甲")]
SAMPLE_SOURCES = [
    table(T, "a", "甲", "primary", "baseline.root"),
    table(T, "b", "乙", "literal", "literal.legacy"),
    table(T, "c", "，", "literal", "literal.symbol"),
    table(T, "d", "丙", "literal", "literal.legacy"),
    table(T, "d", "丙", "alternate", "rule.x"),  # 同列兼有規則與例外來源：算規則推得
    table(S, "a", "甲", "literal", "literal.symbol"),
]
SAMPLE_EXCLUDE = [(T, "z", "丁", "generated-primary-absent-from-reference"),
                  (T, "y", "戊", "converted-literal-absent-from-reference")]


def test_classification_and_summary():
    report = make(SAMPLE_ROWS, SAMPLE_SOURCES, SAMPLE_EXCLUDE)
    lines = report.split("\n")
    assert lines[1] == ("# 繁中：字碼列數 4、規則推得 2、符號清單 1、例外 1、多產 1、"
                        "覆蓋率 50.0%、準確率 66.7%")
    assert lines[2] == ("# 簡中：字碼列數 1、規則推得 0、符號清單 1、例外 0、多產 0、"
                        "覆蓋率 0.0%、準確率 —")
    assert lines[3].startswith("# 打繁出簡：字碼列數 0、") and "覆蓋率 —、準確率 —" in lines[3]
    assert lines[5].startswith("# 合計：字碼列數 5、規則推得 2、符號清單 2、例外 1、多產 1、")


def test_diff_list_only_exceptions_and_excess():
    report = make(SAMPLE_ROWS, SAMPLE_SOURCES, SAMPLE_EXCLUDE)
    body = report.split("type\tsection\tcode\ttext\treason\n")[1]
    assert body == f"例外\t{T}\tb\t乙\tliteral.legacy\n多產\t{T}\tz\t丁\tgenerated-primary-absent-from-reference\n"


def test_literal_symbol_wins_over_other_literals():
    sources = [table(T, "a", "甲", "literal", "literal.legacy"), table(T, "a", "甲", "literal", "literal.symbol")]
    report = make([(T, "a", "甲")], sources)
    assert "符號清單 1、例外 0" in report.split("\n")[1]


def test_row_without_source_is_an_error():
    with pytest.raises(ValueError, match="沒有來源"):
        make([(T, "a", "甲"), (T, "b", "乙")], [table(T, "a", "甲", "primary", "r")])


def test_unknown_section_and_bad_header_are_errors():
    with pytest.raises(ValueError, match="區段"):
        make([("OTHER", "a", "甲")], [table("OTHER", "a", "甲", "primary", "r")])
    with pytest.raises(ValueError, match="欄名"):
        rule_report.build_report("x\n", SOURCE_HEADER, "section\tcode\ttext\treason\n")


def test_sorted_and_reproducible():
    rows = [(S, "b", "乙"), (T, "b", "乙"), (T, "a", "丙"), (T, "a", "甲")]
    sources = [table(s, c, t, "literal", "literal.legacy") for s, c, t in rows]
    exclude = [(T, "a", "乙", "r")]
    first = make(rows, sources, exclude)
    second = make(list(reversed(rows)), list(reversed(sources)), list(exclude))
    assert first == second
    body = first.split("reason\n")[1].splitlines()
    assert [line.split("\t")[:4] for line in body] == [
        ["例外", T, "a", "丙"], ["例外", T, "a", "甲"], ["例外", T, "b", "乙"],
        ["多產", T, "a", "乙"], ["例外", S, "b", "乙"],
    ]
    assert first.endswith("\n") and "\r" not in first and not first.startswith("\ufeff")


def test_crlf_inputs_match_lf_bytes():
    row_text = "section\tcode\ttext\n" + "".join(f"{s}\t{c}\t{t}\n" for s, c, t in SAMPLE_ROWS)
    exclude_text = "section\tcode\ttext\treason\n" + "".join("\t".join(e) + "\n" for e in SAMPLE_EXCLUDE)
    sources = SOURCE_HEADER + "".join(SAMPLE_SOURCES)
    lf = rule_report.build_report(row_text, sources, exclude_text)
    crlf = rule_report.build_report(*(x.replace("\n", "\r\n").encode() for x in (row_text, sources, exclude_text)))
    assert lf == crlf
    assert b"\r" not in crlf
