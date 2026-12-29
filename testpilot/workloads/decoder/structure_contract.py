"""Synthetic IDS checks. No words, codes, ranks or source tables are read."""
import runpy


def check(decoder):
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
