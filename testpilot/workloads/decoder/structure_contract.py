"""Synthetic IDS checks. No words, codes, ranks or source tables are read."""
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from zipfile import ZipFile


def check(decoder, job):
    structure = runpy.run_path(str(decoder / "structure.py"))
    parse = structure["parse"]
    assert parse("⿲牛羊馬") == ("⿲", "牛", "羊", "馬")
    for incomplete in ("", "⿰日", "⿳日月", "⿱木木木", "⿰木&foo;", "⿾木", "㇯王一"):
        assert parse(incomplete) is None
    families = {"佳": "⿰亻圭", "圭": "⿱土土", "林": "⿰木木", "森": "⿱木林"}
    build = structure["analyzer"]
    base = {"圭": "土土", "林": "木木", "森": "木木木"}
    roots = "亻土艹佳木林辶目口"
    forms = {"甲": "⿱艹⿰亻圭", "乙": "⿱艹⿱亻圭", "丙": "⿺辶⿰木木", "丁": "⿰口森"}
    read = build(families | forms, roots, base)
    assert read("甲") == ("艹亻土土", "艹佳", "艹佳")
    assert read("乙") == ("艹亻土土",) * 3  # Same leaves, wrong axis.
    assert read("丙") == ("木木辶", "林辶", "林辶")
    assert read("丁") == ("口木木木", "口木木木", "口木林")
    assert read("佳") == ("佳",) * 3
    # Matching the whole expression is also possible for a non-root.
    twin = build(families | {"甲": "⿰亻圭"}, roots, base)
    assert twin("甲") == ("亻土土", "佳", "佳")
    assert build(families | {"甲": "⿱亻圭"}, roots, base)("甲") == ("亻土土",) * 3
    ambiguous = build(families | forms | {"別": "⿰亻圭"}, roots + "別", base)
    assert ambiguous("甲") == ("艹亻土土",) * 3
    assert ambiguous("佳") == ("佳",) * 3
    # A circled stroke count gives no evidence of identity.
    hidden = build({"甲": "⿱艹⿰①土", "乙": "⿰①土"}, roots + "乙", {})
    assert hidden("甲") == ("艹?土",) * 3
    loop = build({"甲": "⿰乙木", "乙": "⿱甲水"}, "木水", {})
    assert loop("甲")[-1] == "?水木"

    # A shortened fire stroke must belong to a complete identified component.
    repair = structure["regional"]
    shapes = {"甲": "⿰马木", "乙": "⿰木鸟", "丙": "⿱⿰鱼马木", "丁": "⿰木乌",
              "戊": "⿰马火", "己": "⿱木一", "庚": "⿰木甲", "辛": "⿰木⿶凵土"}
    parts = {"乌": "勹一", "甲": "马木", "木": "木", "土": "土", "火": "火", "一": "一",
             "凵": "凵", "马": "马", "鸟": "鸟", "鱼": "鱼"}
    def read(char, before, mainland=True):
        return repair(char, before, shapes, parts.get, mainland)
    assert read("马", "马") == ("马灬", "马灬")
    assert read("甲", "马木") == ("马灬木",) * 2
    assert read("乙", "木鸟") == ("木鸟灬",) * 2
    assert read("丙", "鱼马木") == ("鱼灬马灬木",) * 2
    assert read("丁", "木勹一") == ("木勹灬",) * 2
    assert read("戊", "马木") == ("马木",) * 2  # Conflicting decomposition.
    assert read("己", "木一") == ("木一",) * 2
    assert read("甲", "马木", False) == ("马木",) * 2
    assert read("庚", "木马木") == ("木马灬木",) * 2
    assert read("辛", "木凵土", False) == ("木凵土", "木土凵")
    assert read("辛", "木土凵", False) == ("木土凵",) * 2
    # Preserve the last stroke when a change is internal.
    assert structure["completion"]("马木", "马灬木", "n", {}) == "n"
    assert structure["completion"]("木马", "木马灬", "e", {"灬": "a"}) == "a"
    assert structure["completion"]("凵土", "土凵", "e", {"凵": "l"}) == "l"
    assert structure["completion"]("凵土", "土凵", "e", {}) == "?"
    assert structure["completion"]("土土", "土土", "x", {"土": "e"}) == "x"
    known = runpy.run_path(str(decoder / "root_rules.py"))["known_tail"]
    assert known("p", "土", {"土": "e"}) == "p"
    assert known("?", "土", {"土": "e"}) == "e"
    assert known("?", "乙", {"乙": "z"}) == "?"
    assert known("?", "木", {}) == "?"

    # The primary spellings are the first C++ field. An optional adjacent
    # expansion after a tab must never stand in for a missing primary.
    controls = runpy.run_path(str(Path(__file__).with_name("rules.py")))
    choose = controls["preferred"]
    def emitted(**codes):
        return [(codes.get(name, "") + "\tother\n").encode() for name in controls["COLUMNS"]]
    rows = emitted(roots="r", ending="e", alternate="a", sectioned="s", recursive="t", fire="f", inside="i")
    assert choose("recovered", rows, "甲", "乙") == ("r", "甲")
    assert choose("fire", rows, "甲", "乙") == ("f", "甲")
    assert choose("inside", rows, "甲", "乙") == ("i", "甲")
    assert choose("recovered", emitted(ending="e", alternate="a"), "甲", "乙") == ("e", "甲")
    assert choose("inside", emitted(alternate="a", sectioned="s"), "甲", "乙") == ("a", "乙")
    assert choose("recovered", emitted(sectioned="s", recursive="t"), "甲", "乙") == ("s", "甲")
    assert choose("recovered", emitted(recursive="t"), "甲", "乙") == ("t", "甲")
    assert choose("recovered", emitted(), "甲", "乙") == ("", "甲")

    # Verify the real IDS columns, including their fallback on an unresolved
    # final component. A known whole-glyph ending must still win.
    here = Path(__file__).parent
    job.mkdir()
    for path in (decoder / "structure.py", decoder / "visual_order.py",
                 here / "b3/geometry.py", here / "b5_geometry.py"):
        shutil.copyfile(path, job / path.name)
    with ZipFile(job / "Unihan.zip", "w") as archive:
        archive.writestr("Unihan_Readings.txt", "")
        archive.writestr("Unihan_Variants.txt", "U+7532\tkSimplifiedVariant\tU+4E59\n")
    (job / "scope.tsv").write_text("TRADITIONAL\t甲\tT\t甲\t1\nTRADITIONAL\t乙\tT\t乙\t2\n", encoding="utf-8")
    (job / "shapes.tsv").write_text("R\tT\t木\tt\tn\t-\nR\tT\t口\to\to\t-\n"
                                  "G\tT\t甲\t0\t?\t木?\nG\tT\t乙\t0\te\t木?\n", encoding="utf-8")
    (job / "ids.txt").write_text("U+7532\t甲\t⿰木口\nU+4E59\t乙\t⿰木口\n", encoding="utf-8")
    for name in ("graphics.txt", "decompositions.tsv"):
        (job / name).touch()
    stream = subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"],
                                     cwd=job).splitlines()
    assert len(stream) == 2 * controls["STRIDE"]
    for column in controls["TREES"]:
        pos = controls["COLUMNS"].index(column)
        assert stream[pos].split()[:2] == [b"to", b"o"]
        assert stream[pos + controls["STRIDE"]].split()[:2] == [b"to", b"e"]
    assert (job / "conversion.tsv").read_text(encoding="utf-8") == "甲\t乙\n"
    assert not (job / "traditional.tsv").read_bytes()
