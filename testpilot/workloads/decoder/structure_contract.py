"""Synthetic IDS and published examples. No dictionary or ranking files."""
import json
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from types import SimpleNamespace
from unittest.mock import Mock
from zipfile import ZipFile


def check_bars(decoder):
    geo = SimpleNamespace(**runpy.run_path(str(decoder / "geometry.py")))
    crossing = SimpleNamespace(**runpy.run_path(str(decoder / "crossing.py")))
    # A local intersection within a fold must not override a different tail.
    verify = crossing.whole_relation
    bar = [(0, 175), (400, 175)]
    stem = [(200, 300), (200, 0)]
    folded = stem + [(600, 0), (600, 140)]
    slash = [(350, 350), (50, 0)]
    assert geo.crossing(folded, bar) == "j"
    assert verify(geo, [bar, folded], "j") == ""
    assert verify(geo, [folded, bar], "j") == ""
    assert verify(geo, [bar, stem], "j") == "j"
    assert verify(geo, [stem, bar], "j") == "j"
    assert verify(geo, [bar, slash], "x") == "x"
    assert verify(geo, [bar, slash], "j") == ""
    assert verify(geo, [bar, slash + [(0, 0), (0, 80)]], "x") == ""
    assert verify(geo, [bar, [(200, 175), (200, 0)]], "j") == ""
    assert verify(geo, [bar, [(200, 300), (200, 180), (200, 180), (200, 0)]], "j") == "j"
    assert verify(geo, [bar, [(200, 300), (200, 160), (200, 230), (200, 0)]], "j") == ""
    assert verify(geo, [bar, [(200, 175)]], "j") == ""
    assert verify(geo, [bar, [(300, 300), (100, 0)], stem], "j") == ""
    assert verify(geo, [bar, folded], "o") == "o"
    assert verify(geo, [bar, folded], "n") == "n"
    # Unlike a free segment in a final hook, the top of a previous fold
    # can genuinely be pierced by the final slash (力, as opposed to 刀).
    cap = [(0, 200), (300, 200), (285, 40), (260, 55)]
    falling = [(210, 340), (155, 134), (20, 0)]
    for k in (0.25, 1, 5):
        def contact(*strokes):
            paths = [[(x*k + 10, y*k - 50) for x, y in p] for p in strokes]
            return crossing.through_tail(geo, paths)
        assert contact(cap, falling) == "x"
        assert contact(cap, [(188, 198), (155, 134), (20, 0)]) == ""
        assert contact(cap, stem) == contact(stem, bar) == "j"
        assert contact(slash, bar) == "x"
        assert not contact(bar, folded)
        assert not contact(bar, [(210, 305), (200, 140), (202, 211), (200, 0)])
        assert not contact(bar, [(200, 175), (200, 0)])
        assert not contact(stem, [(50, 300), (350, 0)], bar)
        assert not contact(stem, [(170, 150)])
        assert not contact(stem, [])
        base = [(0, 0), (200, 0)]
        assert not contact([(0, 100), (100, 0), (200, 100)], base)
        assert not contact([(0, 100), (200, 100)], [(100, 200), (100, 0), (130, 0)])
        assert contact([(0, 100), (100, 0), (200, -100)], base) == "x"
    classify = crossing.classify_bars

    def detect(*strokes, scale=1, dx=0, dy=0):
        paths = tuple(geo.resample([(x * scale + dx, y * scale + dy) for x, y in stroke])
                      for stroke in strokes)
        return classify(geo, paths)

    # Y increases upwards. Touching the upper bar at the start is not crossing it.
    top, bottom = ((150, 650), (850, 650)), ((100, 350), (900, 350))
    through = ((500, 850), (500, 100))
    assert detect(top, bottom, through) == "q"
    assert detect(top, bottom, through, scale=.5, dx=140, dy=-60) == "q"
    assert detect(top, bottom, ((500, 650), (500, 100))) == "g"
    assert detect(top, bottom, ((500, 640), (500, 100))) == "g"
    sloped = (((100, 600), (900, 680)), ((100, 300), (900, 380)))
    assert detect(*sloped, ((600, 650), (280, 100))) == "g"
    assert detect(*sloped, ((680, 850), (240, 100))) == "q"
    for other in (((500, 850), (500, 500)), ((960, 850), (960, 100)),
                  ((500, 400), (500, 100)), ((500, 685), (500, 100)),
                  ((500, 350),), ((500, 850), (500, 100), (290, 240))):
        assert detect(top, bottom, other) == ""
    assert detect(top, bottom) == detect(top, bottom, through, through) == ""
    split = runpy.run_path(str(decoder / "segmentation.py"))["split"]
    group = tuple(map(geo.resample, (top, bottom, through)))
    free = geo.resample([(1000, 700), (1100, 300)])
    template = Mock()
    template.best.return_value = None
    assert not split(geo, template, group + (free,))
    assert split(geo, template, group + (free,), fallback=classify).startswith("q")
    intersect = geo.resample([(800, 850), (150, 100)])
    assert not split(geo, template, group + (intersect,), fallback=classify)
    template.best.return_value = (0, "大")
    assert split(geo, template, group, fallback=classify) == "大"


def check_variants(decoder, structure):
    embedded = runpy.run_path(str(decoder / "embedded.py"))
    variants = embedded["variants"]
    roots = dict(zip("木口日火水土辶", "abcdefg", strict=True))
    ids = {"甲": "⿰木口", "乙": "⿱甲日", "丙": "⿲乙甲乙", "丁": "⿺辶甲",
           "戊": "⿰甲木", "己": "⿱甲己", "庚": "⿰甲辛"}
    raw = {"木": "木", "甲": "木口", "乙": "木口日", "丙": "木口日木口木口日",
           "丁": "木口辶", "戊": "口木木", "己": "木口日", "庚": "木口?"}
    read = variants(structure, ids, roots, raw, {"甲": "火", "乙": "水土", "木": "土"})
    # Replace all occurrences of one named component, preserving the full
    # stream. Parent and child replacements must never be combined.
    nested = read("丙")
    assert len(nested) == 2 and dict(nested) == {"甲": "火日火火日", "乙": "水土木口水土"}
    assert read("乙") == (("甲", "火日"),)
    assert read("丁") == (("甲", "火辶"),)
    # Self, atomic root, mismatched order, cycle, and unknown sibling.
    assert all(read(form) == () for form in "甲木戊己庚")

    # The parent agrees with both outer components and the middle one's
    # raw roots. Only the middle branch disagrees with its own children.
    ids |= {"壬": "⿲癸戊癸", "癸": "⿰水土"}
    raw |= {"壬": "水土口木木水土", "癸": "水土"}
    changes = {"癸": "火", "甲": "水日", "木": "土", "壬": "木"}
    assert variants(structure, ids, roots, raw, changes)("壬") == ()
    bounded = embedded["bounded"](structure, ids, roots, raw, changes)
    assert bounded("壬") == (("癸", "火口木木火"),)
    assert bounded("丁") == (("甲", "水日辶"),)
    assert all(bounded(form) == () for form in "戊木甲庚")
    assert embedded["bounded"](structure, ids, roots, raw, {"甲": "水?"})("丁") == ()


def check_maximal_reader(structure):
    build = structure["maximal_reader"]
    roots = dict(zip("木口土林森水火辶", "moelswfz", strict=True))
    widths = dict(zip("木口土林森水火辶", (4, 3, 3, 8, 12, 4, 4, 3), strict=True))

    # These are synthetic shapes. A complete named root remains intact;
    # unnamed equivalents may associate only along the same ordered axis.
    local = {"林": ("⿰木口",), "森": ("⿲木口土",),
             "甲": ("⿰木⿰口土",), "乙": ("⿰⿰木口土",),
             "丙": ("⿲木口土",), "丁": ("⿰木戊",), "戊": ("⿰口土",),
             "己": ("⿱木⿰口土",), "庚": ("⿰口⿰木土",),
             "辛": ("⿺辶⿰木口",), "壬": ("⿱林土",), "癸": ("⿳木口土",)}
    read = build(local, roots, {"林": "木口", "森": "木口土"}, widths)
    assert read("林") == ("林",) and read("森") == ("森",)
    assert all(read(char) == ("森",) for char in "甲乙丙丁")
    assert read("己") == ("木口土",) and read("癸") == ("木口土",)
    assert read("庚") == ("口木土",)
    assert read("辛") == ("林辶",) and read("壬") == ("林土",)

    # Either adjacent pair of a three-part expression can form a root.
    # The first different root wins by stroke count, not the sum or tail.
    pairs = {"林": ("⿰木口",), "森": ("⿰口土",),
             "甲": ("⿲木口土",), "乙": ("⿳木口土",)}
    assert build(pairs, roots, {}, widths)("甲") == ("林土",)
    assert build(pairs, roots, {}, widths)("乙") == ("木口土",)
    right = {key: value for key, value in pairs.items() if key != "林"}
    assert build(right, roots, {}, widths)("甲") == ("木森",)

    # Matching leaves do not prove a root's identity, and two different
    # named roots with the same structure make that substitution ambiguous.
    ambiguous = local | {"水": ("⿰木口",), "子": ("⿰木口",),
                         "丑": ("⿱木口",), "寅": ("⿰口木",)}
    read = build(ambiguous, roots, {}, widths)
    assert read("子") == read("丑") == ("木口",)
    assert read("寅") == ("口木",) and read("林") == ("林",)

    alternatives = {"甲": ("⿰木森", "⿰林土"),
                    "乙": ("⿰木口", "⿰木林"),
                    "丙": ("⿰水土", "⿰火土", "⿰水土")}
    read = build(alternatives, roots, {}, widths)
    assert read("甲") == ("林土",) and read("乙") == ("木林",)
    assert read("丙") == ("水土", "火土")
    unknown_widths = {root: count for root, count in widths.items() if root != "森"}
    assert build(alternatives, roots, {}, unknown_widths)("甲") == ("林土", "木森")
    # Same keys do not identify the same root or the same local structure.
    same_keys = roots | {"果": roots["林"], "梁": "b"}
    sizes = widths | {"果": 8, "梁": 11}
    forms = {"林": ("⿰木木",), "果": ("⿱木木",),
             "甲": ("⿰林口", "⿰果口"), "乙": ("⿲木口林", "⿲水果口"),
             "丙": ("⿰林口", "⿰果口", "梁"), "丁": ("⿰甲口",),
             "戊": ("⿰林口", "⿰林口")}
    assert build(forms, same_keys, {}, sizes)("甲") == ("林口",)
    strict = build(forms, same_keys, {}, sizes, unique_roots=True)
    assert all(strict(char) == () for char in "甲乙丁")
    assert strict("丙") == ("梁",) and strict("戊") == ("林口",)
    assert build(forms, same_keys, {}, sizes | {"果": 0}, unique_roots=True)("甲") == ()
    reversed_forms = forms | {"甲": tuple(reversed(forms["甲"]))}
    assert build(reversed_forms, same_keys, {}, sizes, unique_roots=True)("甲") == ()

    # Only an IDS-less leaf (or a self spelling) may use its complete known
    # fallback. Unknown strokes, malformed IDS and cycles reject that branch.
    local = {"甲": ("⿰乙木",), "丙": ("①",), "丁": ("⿰②木",),
             "戊": ("⿰己木",), "己": ("⿱戊土",), "庚": ("⿰木",),
             "辛": ("辛",), "壬": ("⿰木口", "⿰癸木")}
    fallback = {"乙": "口土", "丙": "木", "丁": "木", "戊": "口",
                "庚": "口", "辛": "木口", "子": "木?", "丑": "木未"}
    read = build(local, roots, fallback, widths)
    assert read("甲") == ("口土木",) and read("乙") == ("口土",)
    assert read("辛") == read("壬") == ("木口",)
    assert all(read(char) == () for char in "丙丁戊己庚癸子丑寅")


def check_primary_reader(decoder, structure):
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    signature = runpy.run_path(str(decoder / "geometry.py"))["signature"]
    roots = dict.fromkeys("十一口土木八丶𭠍凵小", "a")
    widths = dict(zip(roots, (2, 1, 3, 3, 4, 2, 1, 3, 2, 3), strict=True))
    shapes = {"土": ("⿱十一",), "甲": ("⿳十一口",), "乙": ("⿱⿱十一口",),
              "丙": ("⿱十⿱一口",), "丁": ("⿱十⿰一口",), "戊": ("⿱十己",),
              "己": ("⿱一口",), "庚": ("⿱十⿴一口",), "辛": ("⿻木⿰口口",),
              "壬": ("⿶戈十",), "癸": ("⿶凵口",), "子": ("⿱十丶",),
              "寅": ("⿱十⿱一口", "⿰口土")}
    base = dict.fromkeys("甲乙丙丁戊庚寅", "十一口") | {
        "己": "一口", "辛": "木口口", "子": "十丶", "土": "十一", "癸": "凵?"}
    paths = {"子": [[(30, 60), (70, 60)], [(50, 80), (50, 0)], [(50, 90), (55, 85)]],
             "十": [[(30, 60), (70, 60)], [(50, 80), (50, 0)]]}
    def build(forms=shapes, sizes=widths, traces=paths):
        return structure["primary_reader"](forms, roots, base, sizes, traces, signature, optics)

    read = build()
    assert {read(c) for c in "甲乙丙"} == {"土口"}
    assert {read(c) for c in "丁戊庚寅"} == {"十一口"}
    assert read("土") == "土" and read("辛") == "十口口小"
    assert read("壬") == "十丶𭠍" and read("癸") == "凵口"
    assert read("子") == "丶十" and build(traces={})("子") == "十丶"
    assert read("未") == "?"
    assert build(sizes=widths | {"土": 4})("丙") == "十一口"
    assert build(sizes=widths | {"一": 0})("丙") == "十一口"
    assert build(shapes | {"八": ("⿱十一",)})("丙") == "十一口"
    assert build({"未": ("⿰木口",)}, widths | {"未": 7})("未") == "木口"
    assert build({"未": ("⿰木口",)}, widths | {"未": 8})("未") == "?"
    assert build({"未": ("⿰木口", "⿱木口")}, widths | {"未": 7})("未") == "?"
    # Horizontal grouping also feeds the height rule. A named neighbor or
    # a mixed axis must not be flattened just to produce a row of three.
    row = ("⿲甲乙丙", "⿰甲⿰乙丙", "⿰⿰甲乙丙")
    group = structure["sibling_tree"]
    assert {group(expr) for expr in row} == {("⿲", "甲", "乙", "丙")}
    assert group("⿰甲乙") == ("⿰", "甲", "乙")
    assert group("⿰甲⿱乙丙") == ("⿰", "甲", ("⿱", "乙", "丙"))
    assert group("⿰甲⿰乙") is None
    upright = [(0, 80), (0, 0)]
    strokes = {c: [upright] for c in "甲乙丙"}
    strokes["丁"] = [[(i, h), (i, 0)] for i, h in enumerate((35, 60, 90))]
    for expr in row:
        ordered = structure["primary_reader"]({"丁": (expr,)}, dict.fromkeys("甲乙丙", "a"),
                                              {"丁": "甲乙丙"}, dict.fromkeys("甲乙丙", 1),
                                              strokes, signature, optics)
        assert ordered("丁") == "丙乙甲"


def check_choose_largest(structure):
    fills = structure["fills_gap"]
    local = {"甲": ("⿰木口",), "乙": ("⿲木⿱口土水",), "丙": ("⿺辶木",),
             "丁": ("⿰林口",), "林": ("⿰木木",)}
    sizes = dict(木=4, 水=4, 口=3, 土=3, 辶=3, 林=8, 甲=7, 乙=14, 丙=7, 丁=11)
    assert all(fills("甲", parts, "木口", local, sizes) for parts in ("?", "木?", "?口"))
    assert fills("乙", "木?水", "木口土水", local, sizes)
    assert fills("丙", "?辶", "木辶", local, sizes)
    assert fills("丁", "?口", "林口", local, sizes)
    assert not fills("丁", "?口", "木木口", local, sizes)
    for parts in ("木口", "??", "木?口", "水?", "?土"):
        assert not fills("甲", parts, "木口", local, sizes)
    for choice in ("木?", "口木", "水口"):
        assert not fills("甲", "?", choice, local, sizes)
    for forms in ((), ("⿰木口", "⿱木口"), ("⿰木",), ("⿰木口[T]",), ("⿰木甲",), ("林",)):
        assert not fills("甲", "?", "木口", local | {"甲": forms}, sizes)
    assert not fills("甲", "?", "木①", {"甲": ("⿰木①",)}, sizes | {"①": 3})
    assert not fills("甲", "?", "甲口", {"甲": ("⿰甲口",)}, sizes)
    cycle = {"甲": ("⿰乙口",), "乙": ("甲",)}
    assert not fills("甲", "?", "木口", cycle, sizes)
    assert not fills("甲", "?", "木口", local, sizes | {"甲": 8})
    assert not fills("甲", "?", "木口", local, sizes | {"口": 0, "甲": 4})
    assert not fills("甲", "?", "木口", local, {"木": 4, "口": 3})

    choose = structure["choose_largest"]
    widths = {"木": 4, "水": 4, "口": 3, "土": 3, "林": 8, "果": 8, "森": 12, "一": 1, "二": 2}
    assert choose("木木口", ("林口",), widths) == "林口"
    assert choose("木口土", ("木水二",), widths) == "木水二"
    assert choose("林口", ("木木口",), widths) == "林口"
    # More strokes overall are a wrong boundary, not evidence of a larger root.
    assert choose("木木口", ("森口",), widths) == "木木口"
    assert choose("木木口", ("林口", "果土"), widths) == "木木口"
    # At the first different root, equal widths cannot be broken by later roots.
    assert choose("木口林", ("水林口",), widths) == "木口林"
    assert choose("木未", ("林口",), widths) == "木未"
    assert choose("木木口", ("林口", "未口"), widths) == "木木口"
    assert choose("木?", ("林口", "林口"), widths) == "林口"
    assert choose("木?", ("林口", "果土"), widths) == "木?"
    assert choose("木?", ("未口",), widths) == "木?"
    assert choose("木木口", (), widths) == "木木口"
    assert choose("", ("林口",), widths) == ""
    covers = structure["covers_roots"]
    expansions = {"林": ("⿰木木",), "森": ("⿱木林",), "果": ("⿰口木",)}
    for parts, proposed in (("木木口", "林口"), ("口木木", "口林"),
                            ("口木木土", "口林土"), ("木木木", "森"), ("口木", "果")):
        assert covers(parts, proposed, expansions)
    for parts, proposed in (("木口土", "木水二"), ("木口", "果"),
                            ("木?", "林"), ("木木", "?"), ("木木", "未")):
        assert not covers(parts, proposed, expansions)
    assert not covers("木木", "林", {})
    # Both readings have 15 strokes. A proposed split at 8 borrows the first
    # stroke of the second root and compensates with a short final root.
    spans = expansions | {"末": ("⿱木木",)}
    balanced = widths | {"果": 7, "末": 8}
    shifted = widths | {"果": 8, "末": 7}
    assert choose("口木木木", ("果末",), shifted) == "果末"
    assert covers("口木木木", "果末", spans)
    assert covers("口木木木", "果末", spans, widths=balanced)
    assert not covers("口木木木", "果末", spans, widths=shifted)
    assert not covers("口木木木", "果末", spans, widths=widths)
    assert not covers("口木木木", "果末", spans, widths=balanced | {"木": 0})
    assert covers("口木木木土", "口森土", expansions, widths=widths)
    # Equal flattened leaves do not make two local structures unambiguous.
    assert not covers("木木", "林", expansions | {"林": ("⿰木木", "⿱木木")})
    assert not covers("木木", "林", {"林": ("⿰森木",), "森": ("⿱林木",)})
    for invalid in ("⿰木?", "⿰木①", "⿰木"):
        assert not covers("木木", "林", {"林": (invalid,)})


def check_radical_reader(decoder, structure):
    read_radicals = runpy.run_path(str(decoder / "embedded.py"))["radical_reader"]

    def build(*args):
        return read_radicals(structure, *args)

    roots = dict(zip("木口土辶", "moez", strict=True))
    expressions = {"木": "⿰口土", "甲": "⿰木口", "乙": "⿱甲土",
                   "丙": "⿲木口木", "丁": "⿺辶甲", "戊": "⿰甲口",
                   "己": "⿰甲木", "庚": "⿰甲未", "辛": "⿰口木",
                   "壬": "⿱辛土", "子": "⿰木⿱口土", "丑": "⿰木口",
                   "辰": "⿰木", "巳": "⿰木未"}
    raw = {"木": "口土", "甲": "木口", "乙": "木口土", "丙": "木口木",
           "丁": "木口辶", "戊": "木口口", "己": "口木木", "庚": "木口?",
           "辛": "木口", "壬": "木口土", "子": "木口土", "寅": "木口",
           "辰": "木口", "巳": "木未"}
    alternatives = {"木": "xy", "口": "q", "甲": "uv", "辛": "zz", "丙": "rr"}
    read = build(expressions, roots, raw, alternatives)
    # The whole form cannot use its alternative, but its verified roots can.
    assert set(read("甲")) == {"xyo", "mq"}
    assert set(read("乙")) == {"xyoe", "mqe", "uve"}
    # Replace one original component type at a time, in all its occurrences.
    assert set(read("丙")) == {"xyoxy", "mqm"}
    assert set(read("戊")) == {"xyoo", "mqq", "uvo"}
    assert set(read("丁")) == {"xyoz", "mqz", "uvz"}
    # A verified name survives an invalid interior; its inner roots do not.
    assert set(read("壬")) == {"zze"}
    assert all(read(char) == () for char in "木己庚辛丑寅辰巳未")
    # No anonymous or cross-axis leaf span may masquerade as a named child.
    assert build(expressions, roots, raw, {"甲": "uv"})("子") == ()
    # Leave complete key streams intact, including the final written radical.
    assert set(build(expressions, roots, raw, {"土": "abcd"})("乙")) == {"moabcd"}
    assert set(build(expressions, roots, raw, {"辶": "abcd"})("丁")) == {"moabcd"}


def check_visible_reader(decoder):
    module = runpy.run_path(str(decoder / "visible.py"))
    build = module["reader"]
    base = {("T", "aaab"): ["甲", "乙"], ("T", "aaac"): ["甲"]}
    offered = {("T", key): ["甲"] for key in ("aabb", "aaaa", "aaab")}
    kept = module["preserve"](base, offered | {("T", "abbb"): ["乙", "丙"], ("J", "aaab"): ["乙"]})
    assert kept == base | {("T", "aaaa"): ["甲"], ("J", "aaab"): ["乙"]}
    assert len(base) == 2 and base["T", "aaab"] == ["甲", "乙"]
    roots = dict(zip("木口土日月水火金", "abcdefgh", strict=True))
    shapes = {"首": [("前", "金")],
              "前": [tuple(s) for s in ("木口土日", "木口土月", "木口土水", "火口土日")],
              "末": [("木", "口", "土", "尾")],
              "尾": [tuple(s) for s in ("木口土日", "月水火日", "水月火日", "月水火金")],
              "中": [tuple("木口土?金")], "左": [tuple("?口土日金")],
              "二": [tuple("木?土日金")], "三": [tuple("木口?日金")],
              "右": [tuple("木口土日?")], "短": [tuple("木口土")],
              "多": [tuple(s) for s in ("木口土日", "木口土月", "木口土水", "木口土金")],
              "循": [("循", "木")], "環": [("圈",)], "圈": [("環",)],
              "可": [("可",), tuple("木口土金")]}
    read = build(roots, lambda token: shapes.get(token, []))

    def visible(found):
        return {keys[:3] + keys[-1] for keys in found}

    # Prefix-only and suffix-only contexts must not spend their three slots
    # on differences that the enclosing character will omit.
    first, last = read("首"), read("末")
    assert visible(first) == {"abch", "gbch"} and len(first) == 2
    assert visible(last) == {"abcd", "abch"} and len(last) == 2
    assert all(len(keys) == 5 for keys in first)
    assert all(len(keys) == 7 for keys in last)
    assert set(read("中")) == {"abc?h"}
    assert all(read(form) == () for form in "左二三右短木未循環圈")
    assert set(read("可")) == {"abch"}
    # Keep only three distinct visible codes in split-priority order.
    assert visible(read("多")) == {"abcd", "abce", "abcf"}
    assert len(read("多")) == 3
    # Expanding each already-known root costs two, so this nested route
    # loses to the three direct alternatives despite split index zero.
    ranked = {"八": [("九",)], "九": [tuple("木口土日")],
              "優": [("八",), tuple("木口土月"), tuple("木口土水"), tuple("木口土金")]}
    read = build(roots | {"八": "i", "九": "j"}, lambda token: ranked.get(token, []))
    assert visible(read("優")) == {"abce", "abcf", "abch"}


# Public examples in 分節取碼 ⑥, https://boshiamy.com/tutorial_beginner.php?page=4
SECTIONS = {"乘": "gffs", "爽": "jxxb", "喪": "jook"}
FRAMES = {"申": "iqi", "油": "wiq"}  # 分節取碼 ①
WALLS = {  # 分節取碼 ② and ⑤, lesson expectations only
    "易": "dnm", "記": "ifl", "南": "jnbg", "兩": "enbb",
    "主": "ake", "年": "vsj", "錄": "acew", "企": "bze", "正": "eze", "足": "ozn",
    "疋": "yzn", "政": "ezp", "家": "neq", "知": "vdo", "除": "bbh",
}


def check_independent_sections(decoder, primary):
    shapes = {"易": "⿱日勿", "記": "⿰言己", "南": "⿱十⿵冂𢆉", "𢆉": "⿱丷干",
              "兩": "⿱一⿻巾𠓜", "𠓜": "⿰入入", "主": "⿱丶王", "年": "年",
              "錄": "⿰金彔", "彔": "⿱彑氺", "企": "⿱人止", "正": "⿱一止", "足": "⿱口龰",
              "政": "⿰正攵", "家": "⿱宀豕", "知": "⿰矢口", "矢": "⿱𠂉大",
              "除": "⿰阝余", "余": "⿱亼朩", "己": "己", "疋": "疋", "彑": "彑",
              "\ue200": "⿰己疋", "\ue201": "⿱木\ue200", "\ue202": "⿰巳已",
              "\ue203": "⿰亼朩", "\ue204": "⿱亼口", "\ue205": "⿱亼朩",
              "\ue206": "⿰木⿱亼朩", "\ue207": "⿱口年", "\ue208": "⿺辶己"}
    inventory = runpy.run_path(str(decoder / "roots.py"))
    family, ending = inventory["family"], inventory["ending"]
    _, derive = inventory["reader"]({c: [(expr, "T")] for c, expr in shapes.items()}, "T")
    base = {c: derive(c)[0][1] for c in shapes}
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    structure = runpy.run_path(str(decoder / "structure.py"))
    local = {c: (expr,) for c, expr in shapes.items()}
    read = structure["primary_reader"](local, family, base, {}, {}, None, optics, inventory["clusters"])
    assert read("記") == "言己" and read("疋") == "疋"
    cuts = structure["independent_sections"](local, family, {})
    assert read("\ue200", cuts) == "匚乚乛龰"
    assert read("\ue201", cuts) == "木匚乚乛龰"
    assert read("\ue207", cuts) == "口𠂉㐄" and read("\ue208", cuts) == "匚乚辶"
    assert read("\ue205", cuts) == "人禾" and read("\ue206", cuts) == "木人禾"
    for c in "\ue202\ue203\ue204":
        assert read(c, cuts) == read(c)
    assert "疋" not in structure["independent_sections"](local, set(family) - {"龰"}, {})
    # The same layout may be a single larger root in a different inventory.
    for forms, widths, expected in (
            (local | {"\ue205": ("⿱亼朩", "⿰亼朩")}, {}, "亼朩"),
            (local | {"甲": ("⿱亼朩",)}, {"甲": 7, "亼": 3, "朩": 4}, "甲")):
        choose = structure["primary_reader"](forms, family, base, widths, {}, None, optics)
        assert choose("\ue205") == expected
        assert choose("\ue205", structure["independent_sections"](forms, family, {})) == expected
    records = []
    for c in WALLS:
        parts = read(c, cuts)
        tail = ending[parts[-1]] if c in cuts and c in family else ending.get(c, "?")
        records.append(f"{ord(c)} {''.join(family[p] for p in parts)} {tail} {ending.get(parts[-1], '?')} ? 0\n")
    output = subprocess.check_output([primary], input="".join(records).encode("ascii")).decode("ascii")
    actual = dict(zip(WALLS, (row.split("\t")[-1] for row in output.splitlines()), strict=True))
    assert actual == WALLS, {c: (v, actual[c]) for c, v in WALLS.items() if actual[c] != v}


def check_frames(decoder, primary):
    geo = SimpleNamespace(**runpy.run_path(str(decoder / "geometry.py")))
    strokes = runpy.run_path(str(decoder / "segmentation.py"))
    def recognize(geometry, paths):
        return strokes["grid"](geometry, paths, projected=True)
    left = [(50, 640), (110, 570), (175, 125)]
    bend = [(110, 605), (670, 655), (760, 615), (685, 65)]
    base = [(185, 150), (680, 215)]
    bar = [(190, 380), (655, 420)]
    for top, bottom, expected in ((630, 185, "田"), (820, 185, "丨田"),
                                  (630, -60, "田丨"), (820, -60, "丨田丨")):
        stem = [(420, top), (410, bottom)]
        for order in ((stem, bar, base), (bar, stem, base), (bar, base, stem)):
            paths = (left, bend, *order)
            assert recognize(geo, paths) == expected
            reduced = [[(x / 5 + 90, y / 5 - 60) for x, y in p] for p in paths]
            assert recognize(geo, reduced) == expected
    stem = [(420, 820), (410, -60)]
    for wall in (bend[:-1], bend[:-1] + [(680, 450)], bend[:-1] + [(680, -350)],
                 [(110, 605), (680, 180)]):
        assert not recognize(geo, (left, wall, bar, base, stem))
    for line in ([(420, 460), (420, 180)], [(420, 820), (420, 305)],
                 [(420, 820), (730, -60)], [(420, -60), (420, 820)]):
        assert not recognize(geo, (left, bend, bar, base, line))
    assert not recognize(geo, (left, bend, [(420, 420), (650, 420)], base, [(420, 820), (420, -60)]))
    assert not recognize(geo, (left, bend, bar, base))
    # A tilted base intersects the stem above the lower left corner.
    assert recognize(geo, (left, bend, bar, base, [(550, 630), (550, 130)])) == "田丨"
    assert not recognize(geo, (left, bend, [(-300, 390), (900, 400)], base, stem))
    assert not recognize(geo, (left, bend, [], base, stem))

    inventory = runpy.run_path(str(decoder / "roots.py"))
    roots = inventory["family"]
    build = runpy.run_path(str(decoder / "structure.py"))["primary_reader"]
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    local = {"油": ("⿰氵由",), "申": ("申",), "由": ("由",),
             "\ue100": ("⿰口油",), "\ue101": ("⿰申申",), "\ue102": ("⿰木申",),
             "\ue103": ("⿰氵由", "⿰氵田"), "\ue104": ("⿺辶由",)}
    _, derive = inventory["reader"]({c: [(expr, "T") for expr in forms]
                                      for c, forms in local.items()}, "T")
    original = {c: derive(c)[0][1] for c in local}
    original["\ue102"] = "木日一"
    read = build(local, roots, original, {}, {}, None, optics)
    grids = {"申": recognize(geo, (left, bend, bar, base, stem)),
             "由": recognize(geo, (left, bend, [(420, 820), (420, 185)], bar, base))}
    assert read("申", grids) == "丨田丨" and read("由", grids) == "丨田"
    assert read("油", grids) == "氵丨田" and read("\ue100", grids) == "口氵丨田"
    assert read("\ue101", grids) == "丨田丨丨田丨"
    assert read("\ue104", grids) == "丨田辶"
    for c in "\ue102\ue103":
        assert read(c, grids) == original[c]
    assert read("油", {}) == original["油"] and read("申", {}) == original["申"]
    stream = "".join(f"{ord(c)} {''.join(roots[p] for p in read(c, grids))} ? ? ? 0\n" for c in FRAMES)
    output = subprocess.check_output([primary], input=stream.encode("ascii")).decode("ascii")
    assert [row.split("\t")[-1] for row in output.splitlines()] == list(FRAMES.values())
    check_nested_sections(decoder, primary, grids["申"])


DOTS = {"獄": "qiad", "魷": "ufak", "玉": "kaa", "叉": "uaa"}


GROUPED = {"亦": "lfa", "業": "febl", "述": "atw", "兆": "rbb", "燕": "rfof"}


def check_grouped_sections(decoder, primary):
    inventory = runpy.run_path(str(decoder / "roots.py"))
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    structure = runpy.run_path(str(decoder / "structure.py"))
    roots = inventory["family"]
    shapes = {"亦": "⿱亠④", "赤": "⿱土④", "业": "⿱④一", "業": "⿱业𦍎", "𦍎": "⿱䒑未",
              "兆": "兆", "朮": "⿺𣎳丶", "术": "⿺木丶", "北": "⿰③匕", "燕": "⿳廿⿴北口灬",
              "述": "⿺辶朮", "彎": "⿱䜌弓", "變": "⿱䜌攵", "䜌": "⿲糸言糸", "樂": "⿱⿲幺白幺朩",
              "白": "白", "非": "非",
              "\ue230": "⿰亦赤", "\ue231": "⿰木業", "\ue232": "⿺辶朮", "\ue233": "⿺辶术",
              "\ue234": "⿱兆冫", "\ue235": "⿰口燕", "\ue236": "⿴北日", "\ue237": "⿰北日",
              "\ue238": "⿴北⿰口日", "\ue239": "⿱亠④", "\ue23a": "⿰木亦", "\ue23b": "⿺土丶"}
    local = {c: (expr,) for c, expr in shapes.items()}
    _, derive = inventory["reader"]({c: [(expr, "T")] for c, expr in shapes.items()}, "T")
    base = {c: derive(c)[0][1] for c in shapes}
    base.update({"\ue239": "亠丿丨八", "\ue23a": "木土丿丨八"})

    def build(forms=local, raw=base, family=roots, previous=None):
        read = structure["primary_reader"](forms, family, raw, {}, {}, None, optics)
        groups = structure["grouped_sections"](forms, family, raw, read, previous or {})
        return read, groups

    read, groups = build()
    assert read("业", groups) == "灬一" and read("業", groups) == "灬一丷耒"
    assert read("\ue230", groups) == "亠灬土灬" and read("\ue231", groups) == "木灬一丷耒"
    assert read("\ue232", groups) == "丶𣎳辶" and read("\ue233", groups) == "丶木辶"
    assert read("\ue234", groups) == "儿丷丷冫"
    assert read("\ue235", groups) == "口廿匕口匕灬" and read("\ue236", groups) == "匕日匕"
    for c in "北\ue237\ue238\ue239\ue23a\ue23b":
        assert read(c, groups) == base[c]
    assert "業" not in build(local | {"𦍎": ("⿰䒑未",)})[1]
    assert "亦" not in build(local | {"亦": ("⿱亠④", "⿱亠灬")})[1]
    assert "兆" not in build(raw=base | {"兆": "冫儿冫"})[1]
    assert "赤" not in build(family=set(roots) - {"灬"})[1]
    assert "术" not in build(previous={"术": "木丶"})[1]
    assert ("⿴", "北", "口") not in build(raw=base | {"北": "匕爿"})[1]
    # The T output scope includes 業 but not its simplified upper component.
    # Removing a standalone target must not change decomposition of a parent.
    limited = base.copy()
    del limited["业"]
    def reader(raw):
        return structure["primary_reader"](local, roots, raw, {}, {}, None, optics)
    resolve = structure["regional_reader"](local, roots, limited, reader, {}, None, optics, {}, inventory["rewrites"])
    assert resolve("業")[0] == read("業", groups) and "业" not in limited
    assert resolve("業", "marks")[0] == limited["業"]
    supplement = structure["component_shapes"]
    assert supplement(local, roots, limited, {"业": "〢丷一"})["业"] == "〢丷一"
    assert supplement(local, roots, limited, {"业": "〢?一"}) == limited
    assert supplement(local, roots, base, {"业": "木"}) == base
    ambiguous = local | {"业": ("⿱④一", "⿰④一")}
    assert supplement(ambiguous, roots, limited, {"业": "〢丷一"}) == limited
    records = []
    for c, key in BOUNDARY.items():
        if c in ENCLOSED:
            continue
        parts, keys, final = resolve(c)
        ending = inventory["ending"]
        records.append(f"{ord(c)} {''.join(keys[p] for p in parts)} "
                       f"{ending.get(final or c, '?')} {ending.get(parts[-1], '?')} ? 0\n")
    output = subprocess.check_output([primary], input="".join(records).encode("ascii")).decode("ascii")
    for c, line in zip((c for c in BOUNDARY if c not in ENCLOSED), output.splitlines(), strict=True):
        assert line.split("\t")[-1] == BOUNDARY[c], (c, resolve(c)[0], line)


def check_dot_position(decoder):
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    structure = runpy.run_path(str(decoder / "structure.py"))
    signature = runpy.run_path(str(decoder / "geometry.py"))["signature"]
    # A tall left stroke extends above a short, high dot on the right.
    root = [[(10, 58), (95, 45)], [(35, 90), (32, 35), (10, 0)], [(44, 47), (99, 0)]]
    high, low = [(69, 75), (78, 61)], [(36, 20), (44, 10)]
    cut = optics.dot_position
    for scale in (0.5, 1, 10):
        def move(paths):
            return [[(scale * x - 17, scale * y + 4) for x, y in path] for path in paths]
        for parts in ("大丶", "丶大"):
            assert cut(parts, move(root + [high]), move(root), signature) == "丶大"
            assert cut(parts, move(root + [low]), move(root), signature) == "大丶"
    # Check the slope right under the dot, not the height of a distant end.
    assert cut("大丶", root + [[(78, 57), (90, 53)]], root, signature) == "丶大"
    for dot in ([(104, 80), (110, 70)], [(60, 80), (81, 33)], [(80, 65), (70, 58)],
                [(72, 73), (72, 73)], [(78, 55), (83, 46)]):
        assert not cut("大丶", root + [dot], root, signature)
    assert not cut("大丶", root + [high], root[::-1], signature)
    assert not cut("大丶", root, root, signature)
    assert not cut("大丶", root + [high], [], signature)
    assert not cut("大丶", root + [high, high], root, signature)
    # Even when the top of a sloping segment clears the entire dot, its
    # lower end may pass straight through it. Do not reverse either order.
    diagonal = [[(0, 120), (120, 0)]]
    for parts in ("丿丶", "丶丿"):
        assert not cut(parts, diagonal + [[(10, 105), (30, 95)]], diagonal, signature)
        assert not cut(parts, diagonal + [[(10, 110), (30, 100)]], diagonal, signature)
    shapes = {"犬": ("犬",), "太": ("⿵大丶",), "獄": ("⿲犭言犬",),
              "\ue220": ("⿰犬太",), "\ue221": ("⿱大丶", "⿱丶大"), "\ue222": ("⿰大木",)}
    base = {"犬": "大丶", "太": "大丶", "獄": "犭言大丶", "\ue220": "大丶大丶",
            "\ue221": "大丶", "\ue222": "大丶"}
    roots = dict.fromkeys("大丶犭言", "a")
    paths = {"大": root, "犬": root + [high], "太": root + [low],
             "\ue221": root + [high], "\ue222": root + [high]}
    read = structure["primary_reader"](shapes, roots, base, {}, paths, signature, optics)
    def detect(models):
        return structure["dot_sections"](shapes, roots, base, models, signature, optics, read, {})
    cuts = detect(paths)
    assert cuts == {"犬": "丶大", "太": "大丶"}
    assert read("獄", cuts) == "犭言丶大" and read("\ue220", cuts) == "丶大大丶"
    assert not detect({}) and not detect({"犬": paths["犬"]})
    assert read("獄") == "犭言大丶"
    # A confirmed final written dot takes precedence over the last read shape.
    glyph = "\ue223"
    local = {glyph: (glyph,)}
    family = dict.fromkeys("日丶口", "a")
    models = {"日": root, glyph: root + [high]}

    def build(raw):
        return structure["primary_reader"](local, family, raw, {}, models, signature, optics)

    resolve = structure["regional_reader"](local, family, {glyph: "日丶"}, build, models, signature, optics, {}, {})
    assert resolve(glyph)[0] == "丶日" and resolve(glyph)[2] == "丶"
    forms = {"魚": ("⿳𠂊田灬",), "\ue224": ("⿰⿱𠂊田刂",), "\ue225": ("⿱𠂊田",),
             "\ue226": ("⿰𠂊田",), "\ue227": ("⿳𠂊田灬",), "\ue228": ("⿱𠂊田", "⿰𠂊田")}
    base = {"魚": "勹田灬", "\ue224": "𠂊田刂", "\ue225": "𠂊田", "\ue226": "𠂊田",
            "\ue227": "木田灬", "\ue228": "𠂊田"}
    roots = dict.fromkeys("月𠂊勹田刂灬木", "a")
    read = structure["primary_reader"](forms, roots, base, {}, {}, None, optics)
    groups = structure["fish_sections"](forms, roots, base, read, {})
    assert read("魚", groups) == "月灬"
    assert read("\ue224", groups) == "月刂" and read("\ue225", groups) == "月"
    for c in "\ue226\ue227\ue228":
        assert read(c, groups) == base[c]
    assert not structure["fish_sections"](forms, set(roots) - {"月"}, base, read, {})


# Public examples in 分節取碼 ③, https://boshiamy.com/tutorial_beginner.php?page=4
ENCLOSED = {"城": "yaqn", "栽": "jaqt", "戒": "aqr", "威": "aqpg", "職": "rlad"}
BOUNDARY = GROUPED | ENCLOSED | {"彎": "sisq", "變": "sisp", "樂": "wpdt", "非": "rss"}

# Primary expectations only. 天 has a documented tolerant alternative,
# which cannot satisfy a primary test. The Han scope spells zero with 〇.
LARGE = {"李": "tzj", "買": "fmb", "較": "clx", "輪": "cam", "蒞": "rwpl",
         "部": "lob", "新": "ltk", "薪": "rltk", "能": "uuff", "給": "sao",
         "哈": "oao", "咖": "odo", "啡": "orss", "宗": "nrs", "綜": "snrs",
         "吃": "ovz", "菲": "rrss", "奇": "dto", "寄": "ndto", "邵": "dob",
         "員": "omb", "天": "gnn", "例": "pdr", "份": "pbd"}
LONG = {"機": "twwb", "靈": "uoow", "歸": "pbzn", "腳": "ubbp", "敵": "lnjp"}
SHORT = {"右": "xoo", "左": "xie", "直": "jml", "石": "loo", "苦": "rjo", "若": "rxo",
         "方": "fy", "仿": "pfy", "火": "fn", "伙": "pfn", "立": "le", "車": "cj",
         "上": "fe", "下": "fa", "合": "aoo", "口": "oo", "名": "coo", "酒": "weo",
         "雷": "uqo", "昔": "rdo", "出": "eei", "放": "fpx", "仁": "pre", "伍": "pwe"}
NUMERALS = dict(zip("〇一二三四五六七八九十", "oersfwlcbkj", strict=True))
FURTHER = LARGE | LONG | SHORT | NUMERALS | {"曹": "rfd", "呂": "opo", "頁": "tmb"}


def check_enclosed_sections(decoder, primary):
    inventory = runpy.run_path(str(decoder / "roots.py"))
    roots = inventory["family"]
    build = runpy.run_path(str(decoder / "structure.py"))["special_enclosure"]
    local = {
        "城": ("⿰土成",), "成": ("⿵戊𠃌",), "戊": ("戊",),
        "栽": ("⿹𢦏木",), "𢦏": ("⿶戈十",), "戈": ("⿻弋丿", "⿺𭠍丶"),
        "戒": ("⿹戈廾",), "廾": ("⿻一⿰丿丨",), "威": ("⿵戌女",), "戌": ("⿵戊一",),
        "職": ("⿰耳戠",), "戠": ("⿰音戈",), "音": ("⿱立日",), "識": ("⿰言戠",),
        "戍": ("⿵戊丶", "⿹戈人"), "戎": ("⿹戈𠂇", "⿹戈十"),
        "\ue240": ("⿵戊口",), "\ue241": ("⿰戈廾",), "\ue242": ("⿰木戈",),
        "\ue243": ("⿹𭠍口",), "\ue244": ("⿹戈己",), "\ue245": ("⿰木戒",),
    }

    def fallback(shapes, region):
        _, derive = inventory["reader"]({c: [(expr, region) for expr in forms]
                                         for c, forms in shapes.items()}, region)
        return {c: derive(c)[0][1] for c in shapes}

    base = fallback(local, "T")
    legacy = build(local, roots, base)
    assert legacy("戒") == "丶𭠍廾" and legacy("栽") == "十丶𭠍木"
    assert not any(map(legacy, "城威職"))

    read = build(local, roots, base, sections={})
    assert read("成") == "丶𭠍勹" and read("\ue240") == "丶𭠍丿口"
    assert read("戌") == "丶𭠍丿一" and read("威") == "丶𭠍丿一女"
    assert read("\ue245") == "木丶𭠍廿" and read("\ue243") == "𭠍口"
    assert not any(map(read, "戍戎\ue241\ue242"))
    assert read("\ue244") == "丶𭠍己"
    assert build(local, roots, base, sections={"己": "匚乚"})("\ue244") == "丶𭠍匚乚"
    # The local 音 subtree matters even when a stale fallback has the same leaves.
    assert not build(local | {"音": ("⿰立日",)}, roots, base, sections={})("職")
    assert not build(local, roots | {"音": "a"}, base, sections={})("職")
    assert not build(local, roots, base, sections={"音": "立口"})("職")
    simplified = local | {"戠": ("⿹⿶戈⿱亠丷日",)}
    mainland = build(simplified, roots, fallback(simplified, "G"), sections={})
    for reader in (read, mainland):
        assert reader("職") == "耳立丶𭠍日" and reader("識") == "言立丶𭠍日"
    # Send the full root streams so the production encoder performs truncation.
    stream = "".join(f"{ord(c)} {''.join(roots[p] for p in read(c))} ? ? ? 0\n" for c in ENCLOSED)
    output = subprocess.check_output([primary], input=stream.encode("ascii")).decode("ascii")
    actual = dict(zip(ENCLOSED, (row.split("\t")[-1] for row in output.splitlines()), strict=True))
    assert actual == ENCLOSED, {c: (v, actual[c]) for c, v in ENCLOSED.items() if actual[c] != v}

    # The default regional reader must compose the earlier sections and
    # the enclosed corner, even with no region-specific stroke medians.
    structure = runpy.run_path(str(decoder / "structure.py"))
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    combined = local | {"己": ("己",), "疋": ("疋",), "兆": ("兆",),
                        "\ue250": ("⿹戈兆",), "\ue251": ("⿰木成",)}
    raw = fallback(combined, "T")
    def reader(shapes):
        return structure["primary_reader"](combined, roots, shapes, {}, {}, None, optics)
    resolve = structure["regional_reader"](combined, roots, raw, reader, {}, None, optics, {}, inventory["rewrites"])
    assert resolve("城")[0] == "土丶𭠍勹" and resolve("\ue251")[0] == "木丶𭠍勹"
    assert resolve("\ue244")[0] == "丶𭠍匚乚" and resolve("\ue250")[0] == "丶𭠍儿丷丷"
    assert resolve("疋")[2] == "龰" and resolve("尢")[1]["尢"] == roots["九"]
    assert resolve("\ue244", "marks")[0] == "丶𭠍己"
    assert resolve("城", "marks")[0] == reader(raw)("城")
    assert resolve("疋", "engine")[2] is None and resolve("尢", "engine")[1]["尢"] == roots["尢"]


def check_layouts(decoder, primary):
    """The same primitive may span two adjacent, aligned components."""
    structure = runpy.run_path(str(decoder / "structure.py"))
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    inventory = runpy.run_path(str(decoder / "roots.py"))
    roots = inventory["family"]
    shapes = {
        "交": "⿱亠父", "父": "⿱八乂", "較": "⿰車交", "六": "⿱亠八", "校": "⿰木交",
        "敵": "⿰啇攵", "啇": "⿱⿱亠丷⿵冂古", "古": "⿱十口", "滴": "⿰氵啇",
        "帝": "⿱⿱⿱亠丷冖巾", "旁": "⿱⿱⿱亠丷冖方", "商": "⿱⿱亠丷冏", "冏": "⿵冂⿱儿口",
        "昔": "⿱龷日", "日": "日", "白": "白", "明": "⿰日月", "曹": "⿱⿻一曲日",
        "槽": "⿰木曹", "遭": "⿺辶曹", "曲": "曲", "帚": "⿳⿻コ一冖巾", "婦": "⿰女帚",
        "\ue260": "⿱一曲", "\ue261": "⿱⿻曲一日", "\ue262": "⿱⿻一曲豆",
        "\ue263": "⿰亠父", "\ue264": "⿱⿱亠丷木", "\ue265": "⿰⿱亠丷冂",
        "\ue266": "⿱⿱亠丷⿵冂口", "\ue267": "⿱コ一", "\ue268": "⿰木日",
        "\ue269": "⿰⿱亠丷⿵冂口", "\ue26a": "⿱⿻一曲日",
    }
    local = {c: (expr,) for c, expr in shapes.items()}
    _, derive = inventory["reader"]({c: [(expr, "T")] for c, expr in shapes.items()}, "T")
    base = {c: derive(c)[0][1] for c in shapes}
    widths = dict(zip("車亠父八乂六木", (7, 2, 4, 2, 2, 4, 4), strict=True))

    def resolve(forms=local, parts=base, sizes=widths, family=roots):
        def build(raw):
            return structure["primary_reader"](forms, family, raw, sizes, {}, None, optics, inventory["clusters"])
        return structure["regional_reader"](forms, family, parts, build, {}, None, optics, {}, inventory["rewrites"])

    read = resolve()
    assert read("較", "boundary")[0] == "車亠八乂" and read("較")[0] == "車六乂"
    assert read("交")[0] == "六乂" and read("校")[0] == "木六乂"
    assert resolve(sizes=widths | {"六": 5})("較")[0] == base["較"]
    assert resolve(forms=local | {"父": ("⿱八乂", "⿰八乂")})("較")[0] == base["較"]
    assert resolve(family=roots | {"父": "a"}, parts=base | {"交": "亠父"})("交")[0] == "亠父"
    assert read("啇")[0] == "立冂十口" and read("滴")[0] == "氵立冂十口"
    assert read("帝")[0] == "立冖巾" and read("旁")[0] == "立冖方"
    assert read("商")[0] == "立冂儿口" and read("\ue266")[0] == "立冂口"
    assert read("槽")[0] == "木廿罒日" and read("遭")[0] == "廿罒日辶"
    assert read("\ue262")[0] == "廿罒豆" and read("婦")[0] == "女彐冖巾"
    assert resolve(parts=base | {"\ue26a": "一田日"})("\ue26a")[0] == "一田日"
    for c in "曲\ue260\ue261\ue263\ue264\ue265\ue267\ue269":
        assert read(c)[0] == base[c], (c, read(c)[0], base[c])
    assert read("明")[2] is None and read("\ue268")[2] == "口"
    assert read("白")[2] == "口" and read("昔", "boundary")[2] is None

    # A second, disjoint maximal root may remain on either side of the seam.
    forms = {"甲": ("⿰木乙",), "乙": ("⿲木日月",), "丙": ("⿰丁月",), "丁": ("⿲木木日",),
             "林": ("⿰木木",), "明": ("⿰日月",)}
    sizes = {"木": 4, "日": 4, "月": 4, "林": 8, "明": 8}
    both = resolve(forms, {"甲": "木木日月", "丙": "木木日月"}, sizes, dict.fromkeys(sizes, "a"))
    assert both("甲", "boundary")[0] == "木木明" and both("丙", "boundary")[0] == "林日月"
    assert both("甲")[0] == both("丙")[0] == "林明"

    records = []
    for c in "較敵昔曹":
        parts, keymap, final = read(c)
        ending = inventory["ending"]
        records.append(f"{ord(c)} {''.join(keymap[p] for p in parts)} "
                       f"{ending.get(final or c, '?')} {ending.get(parts[-1], '?')} ? 0\n")
    output = subprocess.check_output([primary], input="".join(records).encode("ascii")).decode("ascii")
    assert [line.split("\t")[-1] for line in output.splitlines()] == [FURTHER[c] for c in "較敵昔曹"]


def check_nested_sections(decoder, primary, projected):
    """Local certificates survive a compound, but not a conflicting boundary."""
    structure = runpy.run_path(str(decoder / "structure.py"))
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    roots = dict(zip("木日月林明丨田", "tdulmiq", strict=True))
    widths = {"木": 4, "日": 4, "月": 4, "林": 8, "明": 8, "丨": 1, "田": 5}
    opaque, parent, nested, partial = "\ue270\ue271\ue272\ue273"
    forms = {opaque: (opaque,), parent: ("⿰木" + opaque,), nested: ("⿱月" + parent,),
             partial: ("⿰" + opaque + opaque,), "林": ("⿰木木",), "明": ("⿰日月",)}
    parts = {opaque: "?", parent: "木?", nested: "月木?", partial: "??"}

    def reader(local=forms, fallback=parts, grid=projected, leaf=opaque):
        def build(raw):
            return structure["primary_reader"](local, roots, raw, widths, {}, None, optics)
        return structure["regional_reader"](local, roots, fallback, build, {}, None, optics, {leaf: grid}, {})

    read = reader()
    assert read(opaque)[0] == "丨田丨"
    assert read(parent)[0] == "木丨田丨" and read(nested)[0] == "月木丨田丨"
    stream = "".join(f"{ord(c)} {''.join(roots[p] for p in read(c)[0])} ? ? ? 0\n" for c in (parent, nested))
    output = subprocess.check_output([primary], input=stream.encode("ascii")).decode("ascii")
    assert [row.split("\t")[-1] for row in output.splitlines()] == ["tiqi", "utii"]
    assert read(partial)[0] == "??"
    assert reader(fallback=parts | {parent: "?木"})(parent)[0] == "?木"
    assert reader(local=forms | {opaque: (opaque, "⿱日木")})(parent)[0] == "木?"
    assert reader(local=forms | {parent: ("⿰木" + opaque, "⿱木" + opaque)})(parent)[0] == "木?"
    assert reader(grid="丨金丨")(parent)[0] == "木?"
    assert reader(local=forms | {opaque: ("⿰日木",)})(parent)[0] == "木?"
    counts = forms | {parent: ("⿰木①",), "①": ("①",)}
    assert reader(counts, parts | {"①": "?"}, leaf="①")(parent)[0] == "木?"
    assert reader(local=forms | {opaque: (parent,)})(parent)[0] == "木?"

    # One child selects a larger root. The independently recognized grid
    # beside it should still match, whichever side the grid is on.
    merged, left, right = "\ue274\ue275\ue276"
    local = forms | {merged: ("⿲木木月",), left: ("⿰" + merged + opaque,), right: ("⿰" + opaque + merged,)}
    raw = {opaque: "田", merged: "木木月", left: "木木月田", right: "田木木月"}
    mixed = reader(local, raw)
    assert mixed(merged)[0] == "林月"
    assert mixed(left)[0] == "林月丨田丨" and mixed(right)[0] == "丨田丨林月"
    top = "\ue277"
    wrapped = reader(local | {top: ("⿱日" + left,)}, raw | {top: "日木木月田"})
    assert wrapped(top)[0] == "日" + mixed(left)[0]
    assert reader(local, raw | {left: "林月田"})(left)[0] == mixed(left)[0]
    assert reader(local, raw | {opaque: "?", left: "木木月?"})(left)[0] == "木木月丨田丨"
    assert reader(local, raw | {left: "木木月木"})(left)[0] == "木木月木"


def check_families(decoder, primary):
    """Reuse the same section in different positions, before truncating."""
    structure = runpy.run_path(str(decoder / "structure.py"))
    inventory = runpy.run_path(str(decoder / "roots.py"))
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    roots, ending = inventory["family"], inventory["ending"]
    shapes = {
        "州": "州", "洲": "⿰氵州", "酬": "⿰酉州", "卅": "⿻川一", "未": "未", "去": "⿱土厶",
        "其": "⿱⿱⑤一八", "棋": "⿰木其", "基": "⿱其土", "期": "⿰其月",
        "卒": "⿱𠅃十", "𠅃": "⿱亠从", "从": "⿰人人", "醉": "⿰酉卒", "萃": "⿱艹卒",
        "弋": "⿺𫠠丶", "𫠠": "⿻一乚", "式": "⿹弋工", "代": "⿰亻弋", "試": "⿰言式",
        "為": "為", "偽": "⿰亻為", "學": "⿱𦥯子", "𦥯": "⿶⿱𦥑冖爻", "爻": "⿱㐅乂",
        "興": "⿶⿳𦥑一八同", "同": "⿵𠔼口", "𠔼": "⿵冂一", "覺": "⿱𦥯見", "見": "⿱目儿",
        "\ue280": "⿰甘八", "\ue281": "⿱⿱⑤一八", "\ue282": "⿰川丶", "\ue283": "⿰木𠄌",
        "\ue284": "⿰其州", "\ue285": "⿰卅其",
    }
    local = {c: (expr,) for c, expr in shapes.items()}
    _, derive = inventory["reader"]({c: [(v, "T")] for c, v in shapes.items()}, "T")
    base = {c: derive(c)[0][1] for c in shapes}

    def resolve(forms=local, parts=base, family=roots):
        def build(raw):
            return structure["primary_reader"](forms, family, raw, {}, {}, None, optics, inventory["clusters"])
        return structure["regional_reader"](forms, family, parts, build, {}, None, optics, {}, inventory["rewrites"])

    read = resolve()

    def keys(c, lookup=read):
        parts, mapping, _ = lookup(c)
        return "".join(mapping.get(p, "?") for p in parts)

    assert keys("州") == "yyy" and keys("\ue284") == "kbyyy"
    assert keys("\ue285") == "skb" and keys("卅") == "s"
    assert keys("代") == "pax" and keys("式") == "axi" and keys("試") == "iaxi"
    assert keys("偽") == "pwf" and keys("興") == "seb"
    assert keys("學") == "snz" and keys("覺") == "snmr"
    assert keys("學", resolve(parts={c: s for c, s in base.items() if c != "𦥯"})) == "snz"
    for c in "\ue280\ue281\ue282\ue283":
        assert read(c)[0] == read(c, "layout")[0]
    assert resolve(forms=local | {"其": (shapes["其"], "⿱甘八")})("棋")[0] == base["棋"]
    assert resolve(parts=base | {"州": "川丶丶"})("洲")[0] == base["洲"]
    assert resolve(forms=local | {"𠅃": ("⿰亠从",)})("醉")[0] == base["醉"]
    assert resolve(forms=local | {"弋": ("⿰𫠠丶",)})("代")[0] == base["代"]
    assert resolve(family=roots | {"其": "a"})("其")[0] == "其"
    assert keys("未") == "et" and keys("去") == "yu"
    for opaque in ("州", "為", "其"):
        groups, _, evidence = structure["family_sections"]({opaque: local[opaque]}, roots, {}, {})
        assert opaque not in groups and not evidence
    assert read("弋")[2] == "丶"
    assert keys("卒") == "jj" and keys("其") == "kb" and keys("為") == "wf"
    pair, inside = "\ue286\ue287"
    wrapped = resolve(local | {pair: ("⿰州" + inside,), inside: ("⿹戈木",)},
                      base | {pair: base["州"] + "丶𭠍木"})
    assert wrapped(pair)[0] == read("州")[0] + "丶𭠍木"
    for c in "州其卒弋興":
        assert read(c, "layout")[0] == base[c]
    records = []
    for c in FAMILIES:
        parts, _, final = read(c)
        records.append(f"{ord(c)} {keys(c)} {ending.get(final or c, '?')} {ending.get(parts[-1], '?')} ? 0\n")
    output = subprocess.check_output([primary], input="".join(records).encode("ascii")).decode("ascii")
    assert [line.split("\t")[-1] for line in output.splitlines()] == list(FAMILIES.values())


def check_silhouettes(decoder, primary):
    structure = runpy.run_path(str(decoder / "structure.py"))
    inventory = runpy.run_path(str(decoder / "roots.py"))
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    roots, ending = inventory["family"], inventory["ending"]
    shapes = {
        "婁": "⿱⑧女", "樓": "⿰木婁", "屢": "⿸尸婁",
        "龍": "⿰𦚏⑦", "𦚏": "⿱立月", "龐": "⿸广龍", "籠": "⿱竹龍",
        "鹿": "⿸⿸广⿻コ⿰丨丨比", "塵": "⿸鹿土", "麓": "⿱林鹿", "林": "⿰木木",
        "北": "⿰③匕", "背": "⿱北⺼", "吂": "⿱亡口", "曲": "曲", "曹": "⿱⿻一曲日",
        "萬": "⿱艹禺", "万": "⿱一⿰丿𠃌", "奴": "⿰女又", "布": "⿸𠂇巾",
        "劣": "⿱少力", "初": "⿰衤刀", "聞": "⿵門耳", "取": "⿸耳又",
        "女": "女", "又": "又", "力": "力", "巾": "巾", "耳": "耳", "刀": "刀",
        "妄": "⿱亡女", "好": "⿰女子", "\ue291": "⿱⑧女", "\ue292": "⿰亡口",
        "\ue293": "⿰爿匕", "\ue294": "⿰𦚏⑦", "\ue295": "⿰門婁",
    }
    local = {c: (expr,) for c, expr in shapes.items()}
    _, derive = inventory["reader"]({c: [(v, "T")] for c, v in shapes.items()}, "T")
    base = {c: derive(c)[0][1] for c in shapes}
    contacts = {"女": "x", "又": "x", "耳": "j", "力": "x", "巾": "j"}

    def resolve(forms=local, raw=base, detected=contacts):
        def build(parts):
            return structure["primary_reader"](forms, roots, parts, {}, {}, None, optics, inventory["clusters"])
        return structure["regional_reader"](forms, roots, raw, build, {}, None, optics, {}, inventory["rewrites"],
                                             contacts=detected)

    read = resolve()
    assert read("好")[2] is None and read("妄")[2] == "乂"
    assert read("初")[2] is None and read("劣")[2] == "乂"
    assert read("聞")[2] == "十" and read("布")[2] == "十"
    assert read("奴")[2] == "乂" and read("奴", "families")[2] is None
    assert resolve(detected={})("奴")[2] is None
    assert resolve(detected={"又": "o"})("奴")[2] is None
    for c in "萬\ue291\ue292\ue293\ue294":
        assert read(c)[0] == read(c, "families")[0]
    assert resolve(raw=base | {"婁": "口一口女"})("樓")[0] == base["樓"]
    assert resolve(forms=local | {"𦚏": ("⿱月立",)})("龍")[0] == base["龍"]
    assert resolve(forms=local | {"北": ("⿰③匕", "⿰爿匕")})("背")[0] == base["背"]
    assert "万" not in resolve(forms=local | {"万": ("⿰一丁",)})("万")[1]
    assert "吂" not in resolve(raw=base | {"吂": "口亡"})("吂")[1]
    assert read("曹")[0] == "廿罒日" and read("曲")[1]["曲"] == "f"
    assert read("曲", "families")[1]["曲"] == "q" and read("爿")[1]["爿"] == "g"
    records = []
    for c in OUTLINES:
        parts, mapping, last = read(c)
        letters = "".join(mapping.get(p, "?") for p in parts)
        records.append(f"{ord(c)} {letters} {ending.get(last or c, '?')} {ending.get(parts[-1], '?')} ? 0\n")
    output = subprocess.check_output([primary], input="".join(records).encode("ascii")).decode("ascii")
    for c, row in zip(OUTLINES, output.splitlines(), strict=True):
        assert row.split("\t")[-1] == OUTLINES[c], (c, row, OUTLINES[c])


def check_sections(decoder, primary):
    """Exercise published structures and invented forms with the same reader."""
    check_silhouettes(decoder, primary)
    check_families(decoder, primary)
    check_layouts(decoder, primary)
    check_frames(decoder, primary)
    check_independent_sections(decoder, primary)
    check_dot_position(decoder)
    check_grouped_sections(decoder, primary)
    check_enclosed_sections(decoder, primary)
    shapes = {"乘": "⿻禾北", "北": "⿰③匕", "爽": "⿻大㸚", "㸚": "⿰爻爻",
              "爻": "⿱㐅乂", "喪": "⿱⿻土吅⿰𠄌⿺乀丿", "吅": "⿰口口",
              "\ue000": "⿻禾北", "\ue001": "⿻大⿰口口", "\ue002": "⿰口爽",
              "\ue003": "⿻大⿰口木", "\ue004": "⿰禾北", "\ue005": "⿻禾⿰③匕",
              "\ue006": "⿰大㸚", "\ue007": "⿺辶爽", "\ue008": "⿻禾\ue009",
              "\ue009": "⿰③匕", "\ue00a": "⿰⿻大吅⿲大口口"}
    inventory = runpy.run_path(str(decoder / "roots.py"))
    family = inventory["family"]
    _, derive = inventory["reader"]({c: [(expr, "T")] for c, expr in shapes.items()}, "T")
    base = {c: derive(c)[0][1] for c in shapes}
    optics = SimpleNamespace(**runpy.run_path(str(decoder / "visual_order.py")))
    build = runpy.run_path(str(decoder / "structure.py"))["primary_reader"]
    local = {c: (expr,) for c, expr in shapes.items()}

    def make(forms=local, decompositions=base):
        return build(forms, family, decompositions, {}, {}, None, optics, inventory["clusters"])

    read = make()
    assert read("乘") == read("\ue000") == "千匕匕小"
    assert read("爽") == "十㐅乂㐅乂人"
    assert read("喪") == "十口口一𧘇"
    assert read("\ue001") == "十口口人"
    assert read("\ue002") == "口" + read("爽")
    assert read("\ue007") == read("爽") + "辶"
    assert read("\ue00a") == "十口口人大口口"
    for c in "\ue003\ue004\ue005\ue006\ue008":
        assert read(c) == base[c]
    assert make(local | {"北": ("⿰③匕", "⿰口人")})("乘") == base["乘"]
    assert make(decompositions=base | {"爽": "大口口"})("爽") == "大口口"
    assert make(local | {"爽": ("⿰爽口",)})("爽") == base["爽"]

    # Exercise the actual emitted key stream through the C++17 composer.
    stream = "".join(f"{ord(c)} {''.join(family[p] for p in read(c))} ? ? ? 0\n" for c in SECTIONS)
    output = subprocess.check_output([primary], input=stream.encode("ascii")).decode("ascii")
    assert [row.split("\t")[-1] for row in output.splitlines()] == list(SECTIONS.values())


# Section families from https://boshiamy.com/tutorial_beginner.php?page=2.
# 州 is shown explicitly. The remaining compounds are independent predictions.
FAMILIES = {"州": "yyy", "洲": "wyyy", "酬": "eyyy", "棋": "tkb", "期": "kbu", "基": "kby",
            "醉": "ejj", "萃": "rjj", "代": "pax", "式": "axi", "試": "iaxi",
            "偽": "pwf", "興": "seb", "學": "snz", "覺": "snmr",
            "其": "kbn", "卒": "jjj", "為": "wfa", "弋": "axa"}


OUTLINES = {"曲": "fo", "女": "gx", "又": "ux", "力": "dx", "刀": "dp", "耳": "rj", "巾": "nj",
            "奴": "gux", "劣": "sdx", "聞": "mrj", "取": "rux", "妄": "fgx", "布": "xnj",
            "樓": "tmg", "屢": "cmg", "龍": "lul", "籠": "zlul", "龐": "llul",
            "塵": "lby", "麓": "ttlb", "北": "ffl", "背": "ffu", "万": "vy"}


def check_root_reader(decoder):
    roots = runpy.run_path(str(decoder / "roots.py"))
    ids = {"\ue000": (("⿰木口", "G"), ("⿱口木", "T")),
           "\ue001": (("⿺辶\ue000", ""),),
           "\ue002": (("⿲木木口", ""), ("⿰土", "")),
           "\ue003": (("⿱木\ue003", ""),), "木": (("⿱十八", ""),)}
    split, tw = roots["reader"](ids, "T")
    _, cn = roots["reader"](ids, "G")
    # Keep both intact readings before the more expensive split of 木.
    assert tw("\ue000", 10) == ((0, "口木"), (1, "木口"), (2, "口十八"))
    assert cn("\ue000", 10) == ((0, "木口"), (1, "口木"), (2, "十八口"))
    assert tw("\ue001", 10)[0] == (0, "口木辶")
    assert split("\ue002") == [tuple("木木口")]
    assert tw("\ue003", 3)[0][1].endswith("?")
    assert tw("木", 10)[:2] == ((0, "木"), (2, "十八"))
    assert tw("\ue004", 10) == ((8, "?"),)
    assert tw("\ue000", 0) == ()
    assert roots["family"]["木"] == "t" and roots["ending"]["木"] == "n"


def check(decoder, job):
    check_root_reader(decoder)
    check_bars(decoder)
    structure = runpy.run_path(str(decoder / "structure.py"))
    check_variants(decoder, SimpleNamespace(**structure))
    check_maximal_reader(structure)
    check_primary_reader(decoder, structure)
    check_choose_largest(structure)
    structure["special_tests"]()
    check_sibling_order(decoder, structure["parse"])
    rules = runpy.run_path(str(decoder / "root_rules.py"))
    source = rules["root_source"]
    explicit = {"木": "t", "林": "l", "口": "o"}
    assert source("木口", explicit) == "explicit"
    assert source("木月", explicit) == "sound"
    assert source("木車", explicit) == "meaning"
    assert source("木二", explicit) == "numeral"
    assert source("木果", explicit) == "alias"
    assert source("木月果", explicit) == "mixed"
    assert source("木?", explicit) == "unresolved"
    hook = rules["turning_hook"]
    assert hook([(0, 8), (5, 9), (1, 4), (2, 0), (8, 2)])
    assert not hook([(0, 8), (5, 9), (1, 4), (2, 0), (8, 0)])
    assert not hook([(0, 8), (5, 9), (1, 4), (2, 0), (2, 2)])
    assert not hook([(0, 8), (4, 4), (5, 2)])
    check_radical_reader(decoder, SimpleNamespace(**structure))
    check_visible_reader(decoder)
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

    # Only named descendants may use a shortcut. Keep raw keys for C++ to
    # complete or truncate after assembling the whole character.
    short = structure["shortcut_reader"](
        families | {"甲": "⿰森口", "乙": "⿱木甲", "丙": "⿺辶⿰森森",
                    "丁": "⿰森戊", "戊": "⿰木", "己": "⿰森庚", "庚": "⿰木己",
                    "辛": "⿳甲木甲", "壬": "⿰林森", "林": "⿰森森"},
        {"木": "m", "口": "o", "辶": "w", "林": "l"},
        {"戊": "木口水"}, {"森": "s", "乙": "y", "己": "j"})
    assert short("甲") == "so" and short("乙") == "mso"
    assert short("丙") == "ssw" and short("辛") == "somso"
    assert short("丁") == "smo?" and short("己") == "sm?"
    assert short("壬") == "ls" and not short("林")
    assert not short("森") and not short("戊") and not short("水")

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
    radicals = rules["radical_keys"](
        {"木": "x", "水": "i", "口": "p", "人": "n", "一": "a"},
        {"水": "木口", "口": "木?", "一": "木口", "人": "人一"},
        {"水": ["shuǐ"], "口": ["kǒu", "kóu"], "人": ["rén", "jìn"],
         "木": ["mù"], "一": ["yī"], "林": ["lín"]})
    assert radicals["radical_shape"] == {"水": "xp"}
    assert radicals["radical_sound"] == {"水": "s", "口": "k"}
    assert radicals["radical_meaning"]["水"] == "w"
    assert not set("木一林") & radicals["radical_meaning"].keys()
    alternate = rules["unique_alternative"]
    forms = {"T": {"甲": "木日"}, "G": {"甲": "木日"}, "J": {"甲": "木口"}}
    assert alternate(forms, "甲", "木日") == "木口"
    assert not alternate(forms, "甲", "木火")
    assert not alternate(forms | {"J": {"甲": "木?"}}, "甲", "木日")
    # A complete regional root must not inhibit splitting the same glyph
    # elsewhere (or inherit another region's split on a later lookup).
    strokes = Mock()
    strokes.split.return_value = "一土"
    analyze, _, _, _ = rules["stroke_model"](Mock(), strokes, Mock(), {"王": (1,)}, set())
    for mapping, expected in (({"王": "k"}, None), ({}, "一土"), ({"王": "k"}, None)):
        assert analyze("王", "王", mapping, False, "", [], "")[0] == expected
    known = rules["known_tail"]
    assert known("p", "土", {"土": "e"}) == "p"
    assert known("?", "土", {"土": "e"}) == "e"
    assert known("?", "乙", {"乙": "z"}) == "?"
    assert known("?", "木", {}) == "?"

    # The primary spellings are the first C++ field. An optional adjacent
    # expansion after a tab must never stand in for a missing primary.
    controls = runpy.run_path(str(Path(__file__).with_name("rules.py")))
    count = controls["terminal_evidence"]
    assert count(["ao", "bij", "za", "", "ee"], ["ao", "bix", "", "tt", "-"]) == dict(
        agree=1, conflict=1, unresolved=1, recovered=1)
    try:
        count(["ao"], ["bo"])
    except ValueError:
        pass
    else:
        raise AssertionError("stroke-only proof changed roots")
    replace = controls["substitute"]
    weights = {("TRADITIONAL", c): i for i, c in enumerate("甲乙丙丁")}
    original = {("TRADITIONAL", "aa"): ["乙", "甲"], ("TRADITIONAL", "bb"): ["丙"]}
    offers = [("TRADITIONAL", "bb", "甲"), ("TRADITIONAL", "", "乙"), ("TRADITIONAL", "bb", "丁")]
    assert replace(original, offers, weights) == {("TRADITIONAL", "bb"): ["丁", "丙", "甲"]}
    assert replace(original, (), weights) == original
    for invalid in (offers * 2, [("SIMPLIFIED", "cc", "甲")]):
        try:
            replace(original, invalid, weights | {("SIMPLIFIED", "甲"): 0})
        except ValueError:
            continue
        raise AssertionError("invalid regional replacement accepted")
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
    # Borrowed readings retain the alternate form for conversion, but
    # provenance belongs to the original input glyph, even in that case.
    original = [["T", "丙", "T", "甲", "0"]]
    borrowed = [["T", "丙", "T", "乙", "0"]]
    record = f"{ord('甲')} a o o o 0"
    source = "\t".join(["explicit"] * len(controls["ROOT_TRIALS"]) + [record])
    payload = controls["origin_payload"]
    classify = controls["stream_change"]
    assert classify("ab", "ab") == "unchanged_keys"
    assert classify("?b", "b") == "incomplete"
    assert classify("abc", "db") == "shorter"
    assert classify("ab", "cdb") == "longer"
    assert classify("abb", "bab") == "reordered_keys"
    assert classify("aab", "abb") == "different_keys"
    assert payload(source, original, borrowed) == (record + "\n").encode("ascii")
    for bad in (borrowed, [["S", "丙", "T", "甲", "0"]]):
        try:
            payload(source, bad, borrowed)
        except ValueError:
            continue
        raise AssertionError("misaligned origin accepted")

    # Verify the real IDS columns, including their fallback on an unresolved
    # final component. A known whole-glyph ending must still win.
    job.mkdir()
    for path in (decoder / "structure.py", decoder / "visual_order.py", decoder / "crossing.py", decoder / "roots.py",
                 decoder / "embedded.py", decoder / "stroke_data.py",
                 decoder / "geometry.py", decoder / "segmentation.py"):
        shutil.copyfile(path, job / path.name)
    with ZipFile(job / "Unihan.zip", "w") as archive:
        archive.writestr("Unihan_Readings.txt", "")
        archive.writestr("Unihan_IRGSources.txt", "U+6728\tkTotalStrokes\t4\nU+7530\tkTotalStrokes\t5 6\n")
        archive.writestr("Unihan_Variants.txt", "U+7532\tkSimplifiedVariant\tU+4E59\n")
    totals = rules["lexical_data"](job / "Unihan.zip")[-1]
    assert totals == {"木": 4}
    assert rules["regional_widths"](totals, {"木": (1, 2, 3), "田": (1, 2)}) == {"木": 3, "田": 2}
    assert rules["regional_widths"](totals, {}) == {"木": 4}
    (job / "scope.tsv").write_text("TRADITIONAL\t甲\tT\t甲\t1\nTRADITIONAL\t乙\tT\t乙\t2\n"
                                  "TRADITIONAL\t丙\tT\t丙\t3\nTW_SIMPLIFIED\t丁\tT\t丙\t4\n"
                                  "JAPANESE\t丙\tJ\t丙\t5\n", encoding="utf-8")
    (job / "shapes.tsv").write_text("R\tT\t木\tt\tn\t-\nR\tT\t口\to\to\t-\nR\tT\t囗\to\to\t-\n"
                                   "G\tT\t甲\t0\t?\t木?\nG\tT\t乙\t0\te\t木?\nG\tT\t丙\t0\tn\t囗木木\n"
                                   "R\tJ\t口\tc\to\t-\nG\tJ\t丙\t0\te\t口木木\n", encoding="utf-8")
    (job / "ids.txt").write_text("U+7532\t甲\t⿰木口\nU+4E59\t乙\t⿰木口\n"
                                "U+4E19\t丙\t⿴囗森[T]\t⿰口森[J]\n", encoding="utf-8")
    (job / "abbreviations.tsv").write_text("TRADITIONAL\t森\ts\nTW_SIMPLIFIED\t森\tf\n"
                                          "JAPANESE\t森\tj\n", encoding="utf-8")
    for name in ("graphics.txt", "graphicsZhHant.txt", "graphicsJa.txt", "decompositions.tsv"):
        (job / name).touch()
    stream = subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"],
                                     cwd=job).splitlines()
    stride = controls["STRIDE"]
    assert len(stream) == 5 * stride and controls["COLUMNS"][-1] == "contracted"
    direct = (job / "primary.txt").read_text(encoding="ascii").splitlines()
    assert len(direct) == 20 and direct[::4] == direct[1::4]
    assert direct[8] == direct[12] == f"{ord('丙')} ott n n ? 2"
    assert direct[16] == f"{ord('丙')} c?? e ? ? 0"
    # Two modes share a T glyph but have different shortcuts. The enclosure's
    # closing stroke takes priority over the initial fallback ending.
    assert stream[stride - 1::stride] == [b"? ? ? 0 -", b"? e ? 0 -", b"os o ? 0 - -",
                                          b"of o ? 0 - -", b"cj e ? 0 - -"]
    for column in controls["TREES"]:
        pos = controls["COLUMNS"].index(column)
        assert stream[pos].split()[:2] == [b"to", b"o"]
        assert stream[pos + controls["STRIDE"]].split()[:2] == [b"to", b"e"]
    assert (job / "conversion.tsv").read_text(encoding="utf-8") == "甲\t乙\n"
    assert not (job / "traditional.tsv").read_bytes()

    # When the glyph has no declared ending, two different final roots
    # need their own completions. Keep a declared ending across both shapes.
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        out.write("R\tT\t日\td\te\t-\nG\tT\t甲\t0\t?\t木口\nG\tT\t乙\t0\tj\t木口\n")
        out.write("R\tJ\t木\tt\tn\t-\nG\tJ\t甲\t0\t?\t木口\nR\tG\t木\tt\tn\t-\n"
                  "R\tG\t口\to\to\t-\nG\tG\t甲\t0\t?\t木口\n")
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("JAPANESE\t甲\tJ\t甲\t1\nTW_SIMPLIFIED\t乙\tT\t甲\t1\nSIMPLIFIED\t甲\tG\t甲\t1\n")
    (job / "graphicsZhHant.txt").write_text('{"character":"甲","medians":[[[0,0],[500,0]]]}\n', encoding="utf-8")
    (job / "graphicsJa.txt").write_text('{"character":"甲","medians":[[[0,500],[0,0]]]}\n', encoding="utf-8")
    with (job / "ids.txt").open("a", encoding="utf-8") as out:
        out.write("U+65E5\t日\t⿰木口\n")
    stream = subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"],
                                     cwd=job).splitlines()
    context = (job / "contexts.tsv").read_text(encoding="utf-8").splitlines()
    assert "0\town_tail\td\te" in context and "0\town_tail\td\to" not in context
    direct = (job / "primary.txt").read_text(encoding="ascii").splitlines()[::4]
    assert direct[0] == direct[6] == f"{ord('甲')} to ? o e 0"
    assert direct[5] == f"{ord('甲')} tc ? o i 0"
    assert direct[7] == f"{ord('甲')} to ? o ? 0"
    samples = (job / "primary.txt").read_text(encoding="ascii").splitlines()[1::4]
    assert samples[0].split()[6:] == samples[6].split()[6:] == ["e","e","0","0","500","0"]
    assert samples[5].split()[6:] == ["i","i","0","500","0","0"]
    assert len(samples[7].split()) == 6
    assert "1\town_tail\td\tj" in context and "1\town_tail\td\te" not in context
    # Scope indexes 0, 5 and 6 refer to the same written form. Index 6
    # converts to another output. Index 7 is mainland and must be untouched.
    assert [row for row in context if "\tnative_tail\t" in row] == [
        "0\tnative_tail\tto\te", "5\tnative_tail\ttc\ti", "6\tnative_tail\tto\te"]
    assert stream[controls["COLUMNS"].index("ending")].split()[:2] == [b"to", b"o"]

    # A named three-stroke component can contribute a single key. A known
    # root of the same shape, or a larger root containing it, takes priority.
    traces = [[[150, 650], [850, 650]], [[100, 350], [900, 350]], [[500, 850], [500, 100]]]
    with (job / "graphicsZhHant.txt").open("a", encoding="utf-8") as out:
        for form in ("戊", "木"):
            print(json.dumps({"character": form, "medians": traces}), file=out)
    with (job / "ids.txt").open("a", encoding="utf-8") as out:
        out.write("U+5DF1\t己\t⿰木戊\nU+6728\t木\t⿰口戊\n")
        out.write("U+4E01\t丁\t⿱甲日\nU+8F9B\t辛\t⿰丁口\n")
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("TRADITIONAL\t己\tT\t己\t1\nTRADITIONAL\t木\tT\t木\t1\n")
        out.write("TRADITIONAL\t丁\tT\t丁\t1\nTRADITIONAL\t辛\tT\t辛\t1\n")
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        out.write("G\tT\t己\t0\tj\t木?\n")
        out.write("G\tT\t丁\t0\t?\t木口日\nG\tT\t辛\t0\t?\t木口日口\n")
    # A component contributes the raw roots 日木, never its standalone code.
    (job / "decompositions.tsv").write_text("TRADITIONAL\t甲\t甲\tunused\t1\t日木\tB2\t1\n", encoding="utf-8")
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    rows = (job / "contexts.tsv").read_text(encoding="utf-8").splitlines()
    assert [r for r in rows if "\tbars\t" in r] == ["8\tbars\ttq\tj"]
    assert "10\tinner_local\tdtd\te" in rows
    assert "11\tinner_local\tdtdo\to" in rows
    assert "11\tinner_edges\ttdo\to" in rows
    usage = json.loads((job / "component-usage.json").read_bytes())
    assert usage["inner_local"]["甲"] == 2

    # An enclosing stroke can have a different placement in another region.
    # Verify actual ordering in the C++ input, including the written scalar.
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        for region in "TJ":
            out.write(f"R\t{region}\t丶\ta\ta\t-\nR\t{region}\t𭠍\tq\t?\t-\n")
            out.write(f"G\t{region}\t庚\t0\t?\t木木\n")
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("TW_SIMPLIFIED\t壬\tT\t庚\t0\nJAPANESE\t庚\tJ\t庚\t0\n")
    with (job / "ids.txt").open("a", encoding="utf-8") as out:
        out.write("U+5E9A\t庚\t⿹⿶戈口口[T]\t⿰口戈[J]\n")
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    direct = (job / "primary.txt").read_text(encoding="ascii").splitlines()
    assert [row.split()[1] for row in direct[-8:]] == ["tt", "oaqo", "oaqo", "oaqo"] + ["tt"] * 4
    assert all(row.startswith(str(ord("庚")) + " ") for row in direct[-8:])
    assert (job / "engine.txt").read_text(encoding="ascii").splitlines()[-2:] == [direct[-7], direct[-3]]

    # The component 土 covers the first two roots. Verify that the winning
    # sequence reaches the actual C++ input, before truncation or completion.
    with (job / "graphicsZhHant.txt").open("a", encoding="utf-8") as out:
        for form, paths in (("一", traces[:1]), ("十", traces[1:]), ("土", traces), ("口", traces)):
            print(json.dumps({"character": form, "medians": paths}), file=out)
    with (job / "ids.txt").open("a", encoding="utf-8") as out:
        out.write("U+571F\t土\t⿱十一\nU+58EC\t壬\t⿱⿱十一口\n")
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("TRADITIONAL\t壬\tT\t壬\t0\n")
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        out.write("R\tT\t一\te\te\t-\nR\tT\t十\tj\tj\t-\nR\tT\t土\ty\te\t-\nG\tT\t壬\t0\t?\t十一口\n")
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    direct = (job / "primary.txt").read_text(encoding="ascii").splitlines()
    assert direct[-4].split()[1] == "jeo" and direct[-2] == direct[-1] == f"{ord('壬')} yo ? o ? 0"
    def decision():
        row = (job / "root-origin.tsv").read_text(encoding="ascii").splitlines()[-1]
        return row.split("\t")
    assert decision() == ["explicit", "explicit", "explicit", direct[-1]]
    assert (job / "engine.txt").read_text(encoding="ascii").splitlines()[-1].split()[:4] == [
        str(ord("壬")), "yo", "?", "o"]
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        out.write("G\tT\t壬\t0\t?\t一十口\n")
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    direct = (job / "primary.txt").read_text(encoding="ascii").splitlines()
    assert direct[-2].split()[1] == "yo" and direct[-1].split()[1] == "ejo"
    assert decision()[-1] == direct[-1]
    assert (job / "engine.txt").read_text(encoding="ascii").splitlines()[-1].split()[1] == "ejo"
    # A reversible spelling variant may supply a key for comparison but
    # cannot by itself licence a component as an independent primary root.
    with ZipFile(job / "Unihan.zip", "w") as archive:
        archive.writestr("Unihan_Readings.txt", "")
        archive.writestr("Unihan_IRGSources.txt", "U+679C\tkTotalStrokes\t3\n")
        archive.writestr("Unihan_Variants.txt", "U+679C\tkSimplifiedVariant\tU+571F\n"
                         "U+571F\tkTraditionalVariant\tU+679C\n")
    (job / "ids.txt").write_text("U+679C\t果\t⿱一十\nU+58EC\t壬\t⿰果口\n", encoding="utf-8")
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    direct = (job / "primary.txt").read_text(encoding="ascii").splitlines()
    assert direct[-1].split()[1] == "yo"
    assert decision() == ["alias", "alias", "explicit", direct[-4]]

    # Only the B24 input with no declared ending needs raw terminal evidence.
    # Keep the actual final stroke of the written form, not the preceding one
    # or a stroke from the converted output / another regional font.
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("TW_SIMPLIFIED\t甲\tT\t癸\t1\nJAPANESE\t癸\tJ\t癸\t1\n")
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        for region in ("T", "J"):
            out.write(f"R\t{region}\t乙\tz\tz\t-\nG\t{region}\t癸\t0\t?\t木乙\n")
    with (job / "graphicsZhHant.txt").open("a", encoding="utf-8") as out:
        final = [[200,300],[200,0],[600,0],[600,140]]
        print(json.dumps({"character": "癸", "medians": [[[0,175],[400,175]], final]}), file=out)
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    direct = (job / "primary.txt").read_text(encoding="ascii").splitlines()
    # The older hook heuristic returns L, but the stem crosses the bar.
    assert direct[-7].split()[4:8] == ["l", "0", "j", "?"]
    assert direct[-7].split()[8:] == [str(n) for pt in final for n in pt]
    assert len(direct[-3].split()) == len(direct[-8].split()) == 6
    assert (job / "engine.txt").read_text(encoding="ascii").splitlines()[-2:] == [direct[-7], direct[-3]]


    # A mainland trace must not change the same form in T/J. The converted
    # output also uses its written form's geometry, never the output's traces.
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        for region in "GTJ":
            for c, k, tail in (("田", "q", "o"), ("丨", "i", "i"), ("\ue0f0", "b", "e")):
                out.write(f"R\t{region}\t{c}\t{k}\t{tail}\t-\n")
            out.write(f"G\t{region}\t\ue0f0\t0\t?\t\ue0f0\n")
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("SIMPLIFIED\t\ue0f0\tG\t\ue0f0\t1\nTW_SIMPLIFIED\t\ue0f1\tT\t\ue0f0\t1\n"
                  "JAPANESE\t\ue0f0\tJ\t\ue0f0\t1\n")
    for file, c in (("graphics.txt", "\ue0f0"), ("graphicsZhHant.txt", "\ue0f1")):
        with (job / file).open("a", encoding="utf-8") as out:
            print(json.dumps({"character": c, "medians": [
                [[0,600],[0,0]], [[0,600],[600,600],[600,0]], [[50,300],[550,300]],
                [[0,0],[600,0]], [[300,800],[300,-200]]]}), file=out)
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    assert [row.split()[1] for row in (job / "grid.txt").read_text().splitlines()[-3:]] == ["iqi", "b", "b"]
    assert [row.split()[1] for row in (job / "engine.txt").read_text().splitlines()[-3:]] == ["b"] * 3
    assert [row.split()[1] for row in (job / "walls.txt").read_text().splitlines()[-3:]] == ["iqi", "b", "b"]

    # A formerly atomic root's old terminal must not mask the last section.
    with (job / "ids.txt").open("a", encoding="utf-8") as out:
        out.write("U+758B\t疋\t疋\nU+E121\t\ue121\t⿰木疋\n")
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        out.write("R\tT\t疋\tz\tl\t-\nR\tT\t乛\ty\ty\t-\nR\tT\t龰\tz\tn\t-\n"
                  "G\tT\t疋\t0\tl\t疋\nG\tT\t\ue121\t0\t?\t木疋\n")
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("TRADITIONAL\t疋\tT\t疋\t1\nTRADITIONAL\t\ue121\tT\t\ue121\t1\n")
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    assert [row.split()[1:4] for row in (job / "walls.txt").read_text().splitlines()[-2:]] == [
        ["yz", "n", "n"], ["tyz", "?", "n"]]
    assert [row.split()[1] for row in (job / "grid.txt").read_text().splitlines()[-2:]] == ["z", "tz"]

    # A verified upper dot is read first, but still supplies the terminal.
    # Without local medians only the primitive family changes.
    with (job / "ids.txt").open("a", encoding="utf-8") as out:
        out.write("U+E230\t\ue230\t⿺尢丶\nU+E231\t\ue231\t⿰木\ue230\n")
    with (job / "shapes.tsv").open("a", encoding="utf-8") as out:
        for region in ("T", "J"):
            for c, key, tail in (("尢", "r", "l"), ("九", "k", "z"), ("丶", "a", "a")):
                out.write(f"R\t{region}\t{c}\t{key}\t{tail}\t-\n")
            out.write(f"G\t{region}\t\ue230\t0\tx\t尢丶\n")
        out.write("G\tT\t\ue231\t0\t?\t木尢丶\n")
    with (job / "scope.tsv").open("a", encoding="utf-8") as out:
        out.write("TRADITIONAL\t\ue230\tT\t\ue230\t1\nTRADITIONAL\t\ue231\tT\t\ue231\t1\n"
                  "JAPANESE\t\ue230\tJ\t\ue230\t1\n")
    with (job / "graphicsZhHant.txt").open("a", encoding="utf-8") as out:
        root = [[[40, 430], [680, 470]], [[370, 830], [320, 280], [55, 70]],
                [[465, 380], [470, 80], [850, 80], [855, 180]]]
        for c, paths in (("尢", root), ("\ue230", root + [[[530, 720], [620, 635]]])):
            print(json.dumps({"character": c, "medians": paths}), file=out)
    subprocess.check_output([sys.executable, "-I", "-S", "-X", "utf8", decoder / "root_rules.py"], cwd=job)
    assert [row.split()[1:4] for row in (job / "marks.txt").read_text().splitlines()[-3:]] == [
        ["ak", "a", "l"], ["tak", "?", "l"], ["ka", "x", "a"]]
    assert [row.split()[1] for row in (job / "walls.txt").read_text().splitlines()[-3:]] == ["ra", "tra", "ra"]
    assert (job / "boundary.txt").read_bytes() == (job / "marks.txt").read_bytes()


def check_sibling_order(decoder, parse):
    visual = runpy.run_path(str(decoder / "visual_order.py"))
    geo = runpy.run_path(str(decoder / "geometry.py"))
    order = visual["sibling_order"]
    dot = [(50, 90), (55, 85)]
    low = [(0, 25), (25, 20)]
    mid = [(30, 60), (70, 60)]
    upright = [(50, 80), (50, 0)]
    roots = {"一": [mid], "十": [mid, upright], "丶": [dot]}
    def read(expr, parts, paths):
        return order(parse(expr), parts, paths, roots, geo["signature"])

    # A matching total is insufficient. The right dot cannot cross the left subtree.
    paths = [low, mid, upright, dot]
    assert visual["visual_order"]("一丶十", paths, {"一": 1, "丶": 1, "十": 2}) == "丶一十"
    assert not read("⿰一⿱丶十", "一丶十", paths)
    assert read("⿰一⿱十丶", "一十丶", paths) == "一丶十"
    assert read("⿱十丶", "十丶", [mid, upright, dot]) == "丶十"
    assert read("⿱丶十", "丶十", [[(50, 45), (55, 40)], mid, upright]) == "十丶"
    assert not read("⿱十丶", "十丶", [upright, mid, dot])
    assert not read("⿱十丶", "十丶", [mid, upright])
    assert not read("⿰十丶", "十?", [mid, upright, dot])
    del roots["丶"]
    assert read("⿱丶十", "丶十", [dot, mid, upright]) == "丶十"
    assert read("⿱十丶", "十丶", [mid, upright, dot]) == "丶十"
    assert not read("⿱十丶", "十丶", [mid, upright, low])
    # Only an intact three-root sibling group can be reordered by its heights.
    roots.update({"甲": [upright], "乙": [upright], "丙": [upright]})
    for heights, expected in (((80, 80, 80), "甲乙丙"), ((35, 60, 90), "丙乙甲")):
        row = [[(i, h), (i, 0)] for i, h in enumerate(heights)]
        assert read("⿲甲乙丙", "甲乙丙", row) == expected
        assert not read("⿰甲⿰乙丙", "甲乙丙", row)
