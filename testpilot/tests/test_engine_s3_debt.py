"""Classify compare output without inferring code styles or changing its counts."""
import json
from pathlib import Path
import runpy

import pytest

TRADITIONAL = Path(__file__).parents[1] / "workloads/decoder/engine_traditional.py"


def test_debt_reasons(tmp_path):
    classify = runpy.run_path(str(TRADITIONAL))["classify"]

    def table(name, entries):
        path = tmp_path / name
        path.write_text("section\tcode\ttext\n" + "".join(
            f"TRADITIONAL\t{code}\t{form}\n" for code, form in entries), encoding="utf-8")
        return path

    rows = table("rows.tsv", [("abc", "甲"), ("a", "乙")])
    table("missing.tsv", [("a", "甲"), ("xyz", "甲"), ("b", "乙"), ("b", "丙"),
                          ("cd", "丁"), ("f", "戊")])
    table("extra.tsv", [("a", "乙")])
    # The shared part occurs in one missing form and one already generated form.
    gaps = {"甲": "木", "丙": "木火", "丁": "土"}
    totals = {"missing": 6, "extra": 1}
    classify(tmp_path, rows, gaps, totals)
    result = json.loads((tmp_path / "debt-reasons.json").read_bytes())
    assert {k: v["count"] for k, v in result.items()} == {
        "缺規則": 3, "缺部件": 1, "單字專用部件": 1, "資料缺或異體": 1, "多產出": 1}
    assert all(item["examples"] for item in result.values())
    assert [e["text"] for e in result["缺規則"]["examples"]] == ["甲", "乙"]
    assert len((tmp_path / "debt-reasons.tsv").read_text(encoding="utf-8").splitlines()) == 8
    with pytest.raises(ValueError, match="compare"):
        classify(tmp_path, rows, gaps, {"missing": 7, "extra": 1})
