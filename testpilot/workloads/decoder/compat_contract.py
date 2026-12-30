"""Synthetic split/link checks. Executed by the TestPilot decoder plugin."""
from pathlib import Path
import runpy
import subprocess
import sys
from types import SimpleNamespace

root, compiler = map(Path, sys.argv[1:])
workload = Path(__file__).parent
runpy.run_path(str(workload / "structure_contract.py"))["check"](compiler.parent, root / "forms")
geometry = SimpleNamespace(**runpy.run_path(str(compiler.with_name("geometry.py"))))
runpy.run_path(str(compiler.with_name("stroke_data.py")))["tests"](geometry, root)
visual = SimpleNamespace(**runpy.run_path(str(compiler.with_name("visual_order.py"))))
structure = SimpleNamespace(**runpy.run_path(str(compiler.with_name("structure.py"))))
structure.short_tests()
runpy.run_path(str(compiler.with_name("embedded.py")))["tests"](structure)
crossing = SimpleNamespace(**runpy.run_path(str(compiler.with_name("crossing.py"))))
crossing.tests(geometry)
context = runpy.run_path(str(compiler.with_name("root_rules.py")))["crossing_keys"]
paths = [geometry.resample(p) for p in (((100, 400), (800, 400)),
        ((580, 700), (220, 100)), ((470, 240), (740, 240)))]
assert context(geometry, crossing, paths, "𠂇一", {"一": 1}, {"𠂇": "x", "一": "e"}, "e", False) == ("je", "e")
assert context(geometry, crossing, paths[2:] + paths[:2], "木", {}, {"木": "t"}, "x", False) == ("t", "j")
runpy.run_path(str(compiler.with_name("segmentation.py")))["tests"](geometry, visual)
header = "section\tcode\ttext\tfreq\torder\n"


def fixture(name, rows):
    path = root / name
    path.write_text(header + "".join("\t".join(map(str, r)) + "\n" for r in rows), encoding="utf-8")
    return path


def execute(*args, ok=True):
    proc = subprocess.run([sys.executable, "-B", "-I", "-S", "-X", "utf8", compiler, *args],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if ok and proc.returncode:
        raise RuntimeError(proc.stderr.decode("utf-8", "replace"))
    if not ok and (not proc.returncode or linked.exists()):
        raise RuntimeError("invalid compatibility sources accepted")


t, s, j = "TRADITIONAL", "SIMPLIFIED", "JAPANESE"
structural = runpy.run_path(str(Path(__file__).with_name("shortcuts.py")))["structural_source"]
proposals = runpy.run_path(str(compiler.with_name("proposals.py")))
proposals["quick_tests"]()
proposals["written_forms_tests"]()
# A repeated variant in one family is still a single observation. Votes
# cannot cross modes or assign new keys. The surviving order is stable.
ranked = {(t, "k"): list("木水火土"), (j, "k"): ["水"], (s, "a"): ["金"]}
direct = [(t, "k", c) for c in "土木水火火"]
second = [(t, "k", c) for c in "土木"] + [(j, "k", "水")]
assert proposals["corroborate"](ranked, [(t, "k", "水"), (s, "b", "金")], [direct, second]) == {
    (t, "k"): list("木水土")}
assert ranked[t, "k"] == list("木水火土")
runpy.run_path(str(compiler.with_name("symbols.py")))["tests"]()
for name in ("phonetic_symbols", "drawn_symbols"):
    runpy.run_path(str(compiler.with_name(name + ".py")))["tests"]()
gap_audit = runpy.run_path(str(workload / "gap_audit.py"))
gap_audit["tests"]()
fidelity = gap_audit["han_fidelity"]
# Count characters once even when several alternate codes match. The same
# glyph and code in another mode provide no evidence for this mode.
shipped = {(t, "甲", "a"), (t, "甲", "b"), (t, "乙", "c"), (t, "乙", "d"),
           (t, "丙", "e"), (t, "丁", "f"), (t, "戊", "g"), (j, "甲", "k")}
primary = {(t, "甲", "a"), (t, "乙", "x"), (t, "丙", "y"),
           (t, "丁", "f"), (t, "戊", "g"), (j, "甲", "a")}
proposed = primary | {(t, "甲", "b"), (t, "乙", "c"), (t, "乙", "d"),
                      (t, "丁", "q"), (t, "己", "z"), (t, "己", "w"), (j, "丁", "f")}
fields = ("targets primary_match alternatives_only missed exact extra_codes "
          "outside_codes single_targets single_primary").split()
expected = {t: (5, 3, 1, 1, 2, 3, 2, 3, 2), j: (1, 0, 0, 1, 0, 1, 1, 1, 0),
            "by_mode": (6, 3, 1, 2, 2, 4, 3, 4, 2)}
assert fidelity(primary, proposed, shipped) == {
    mode: dict(zip(fields, values, strict=True)) for mode, values in expected.items()}
for first, offers in ((primary, proposed - {(t, "甲", "a")}),
                      (primary | {(t, "甲", "b")}, proposed)):
    try:
        fidelity(first, offers, shipped)
    except ValueError:
        continue
    raise AssertionError("invalid Han primary readings accepted")
merge = proposals["union"]
project = proposals["project"]
runpy.run_path(str(compiler.with_name("kana.py")))["tests"]()
tw = "TW_SIMPLIFIED"
audit = runpy.run_path(str(workload / "reachability.py"))
reachable = audit["assists"]
demo = {(t, "a"): list("一二三四五六七八九十"), (t, "avx"): ["水"], (t, "ar"): ["木"],
        (t, "abcd"): ["甲", "乙"], (s, "a"): ["火", "土"]}
win, android = reachable(demo)
assert (t, "av", "二") in win - android and (s, "av", "土") in android
assert (t, "aw", "六") in win - android and (t, "ab", "九") in win - android
assert (t, "as", "四") in android and (t, "af", "五") in android
assert (t, "abcdv", "乙") in android and android <= win
assert not any(m == t and key == "ar" for m, key, _ in win)
assert len(win) == 9 and len(android) == 4
expanded = demo | {(t, "afx"): ["月"], (t, "abc"): ["日"], (s, "abc"): ["口"]}
assert (t, "af", "五") not in reachable(expanded)[1]
kept = proposals["on_existing_paths"](demo, expanded | {(t, "av"): ["春"]})
assert kept == demo | {(t, "abc"): ["日"]}
assert reachable(kept) == (win, android)
missing = {(t, "av", "二"), (s, "ar", "土"), (s, "ac", "七"), (t, "a", "一"), (t, "z", "！")}
gap = audit["partition"](demo, missing, lambda c: c != "！")
assert gap == {"matching_rank": 1, "other_rank": 1, "other_parent": 1, "single": 1, "non_han": 1}
transfer = proposals["transfer"]
scope = [(t, "甲", "T", "甲", "1"), (j, "甲", "J", "甲", "1"),
         (s, "甲", "G", "甲", "1"), (s, "马", "G", "马", "2"),
         (t, "馬", "T", "馬", "3"), (tw, "马", "T", "馬", "5")]
source = {(t, "abc"): ["甲"], (j, "abd"): ["甲"], (s, "ade"): ["马"],
          (t, "abcx"): ["馬"], (tw, "xyz"): ["马"]}
common, variant = transfer(scope, source, {"馬": "马"})
assert common == {(t, "abd"): ["甲"], (j, "abc"): ["甲"], (s, "abc"): ["甲"],
                  (s, "abd"): ["甲"], (tw, "abcx"): ["马"], (t, "xyz"): ["馬"]}
assert variant == {(t, "ade"): ["馬"], (s, "abcx"): ["马"]}
assert transfer(reversed(scope), source, {"馬": "马"}) == (common, variant)
assert transfer(scope, source, {}) == (common, {})
for inputs, aliases in ((source, {"馬": "马", "乙": "马"}), (source | {(t, "xx"): ["甲"]}, {})):
    try:
        transfer(scope, inputs, aliases)
    except ValueError:
        pass
    else:
        raise AssertionError("ambiguous input accepted")
assert transfer(scope, source | {(s, "abc"): ["甲"]}, {})[0].get((s, "abc")) is None
assert not any(k[0] == tw for k in variant)
assert source[tw, "xyz"] == ["马"]
convert = proposals["convert"]
# Two traditional inputs, one simplified output. Do not infer the inverse,
# chain a generated spelling or copy punctuation / a missing target.
weights = {(t, "甲"): 3, (t, "乙"): 9, (t, "丙"): 5, (s, "丁"): 1,
           (tw, "丁"): 2, (tw, "丙"): 4, (j, "丁"): 2}
native = [(t, "aa", "甲"), (t, "ab", "乙"), (s, "ac", "丁"), (j, "bb", "丁"),
          (t, "az", "甲"), (t, "az", "乙")]
typed = native + [(t, "cd", "丙"), (t, "x.", "甲"), (tw, "ce", "丁")]
forward = {"甲": ["丁", "戊"], "乙": ["丁"]}
backward = {"丁": ["丙", "甲"]}
tw_keys, alternate = convert(weights, typed, native, forward, backward, set())
assert tw_keys == {(tw, "aa"): ["丁"], (tw, "ab"): ["丁"], (tw, "az"): ["丁"], (tw, "cd"): ["丙"]}
assert alternate == {(s, "aa"): ["丁"], (s, "ab"): ["丁"], (s, "az"): ["丁"], (t, "ac"): ["丙", "甲"]}
assert convert(weights, reversed(typed), reversed(native), forward, backward, set()) == (tw_keys, alternate)
assert convert(weights, typed, native, forward, {}, set())[1].get((t, "ac")) is None
old = {(tw, "aa", "丁"), (t, "ac", "丙")}
fresh_tw, fresh_alt = convert(weights, typed, native, forward, backward, old)
assert (tw, "aa") not in fresh_tw and fresh_alt[t, "ac"] == ["甲"]
fill = proposals["fill"]
reserved = {(t, "ab"): ["甲", "乙"], (t, "z"): ["水"]}
offered = {(t, "ab"): ["丁"], (t, "abv"): ["人"], (t, "cyv"): ["口"],
           (t, "cy"): ["木", "火"], (s, "abv"): ["土"], (t, "zi"): ["水"]}
assert fill(reserved, offered) == reserved | {(t, "cy"): ["木", "火"], (s, "abv"): ["土"], (t, "zi"): ["水"]}
assert reserved == {(t, "ab"): ["甲", "乙"], (t, "z"): ["水"]}
assert fill(reserved, dict(reversed(offered.items()))) == fill(reserved, offered)
assert fill(fill(reserved, offered), offered) == fill(reserved, offered)
# Two forms merge, a third one has several outputs. The existing position
# remains the first, and both the main and assist of a shorter code survive.
groups = {(t, "ab"): ["髮", "發", "甲", "後", "書"], (tw, "ab"): ["乙"],
          (tw, "c"): ["甲", "乙"], (t, "cv"): ["書"], (s, "x"): ["髮"]}
conversion = {"髮": ("发",), "發": ("发",), "後": ("后", "後"), "書": ("书",)}
new = project(groups, conversion, set("发甲后書书"), (("o,", "お"), ("o.", "オ")))
assert new[tw, "ab"] == ["乙", "发", "甲", "后", "书"]
assert new[tw, "c"] == ["甲", "乙"] and (tw, "cv") not in new and (tw, "x") not in new
assert all(new[m, "o,"] == ["お"] and new[m, "o."] == ["オ"] for m in (t, s, tw, j))
assert groups[tw, "ab"] == ["乙"] and (tw, "o,") not in groups
assert new == project(new, conversion, set("发甲后書书"), (("o,", "お"), ("o.", "オ")))
assert (tw, "ab") not in project({(t, "ab"): ["書"]}, conversion, {"書"}, ())
assert (tw, "b") not in project({(s, "b"): ["書"]}, conversion, {"书"}, ())
assert (tw, "o.") not in project({(t, "o."): ["オ"]}, {}, {"オ"}, ())
limit = list(map(chr, range(0x4E00, 0x4E40)))
assert project({(tw, "a,"): limit}, {}, set(), (("a,", "あ"),))[tw, "a,"] == limit
pending = {(t, "av"): ["乙"], (t, "a"): ["丙", "丁"]}
assert (tw, "av") not in project(pending, {}, set("乙丙丁"), ())
assert project({**pending, (tw, "av"): ["甲"]}, {}, set("乙丙丁"), ())[tw, "av"] == ["甲", "乙"]
short = proposals["two_keys"]({(t, "星"): "abcd", (t, "河"): "aaa", (s, "雪"): "zxy"}, {"星": "雪"})
assert short["picked"] == {(t, k, "星") for k in ("ac", "bc", "bd", "cd")} | {(s, "xy", "雪")}
assert short["borrowed"] == {(t, "zx", "星"), (t, "zy", "星")}
# Overlapping IDS variants must not steal positions, duplicate a full code or
# leak an unassigned abbreviation into the output. Column two is a tail guess.
(root / "scope.tsv").write_text(f"{t}\t星\n{t}\t河\n{s}\t雪\n", encoding="utf-8")
(root / "codes.tsv").write_text("abcd\ttrap\tmist\nabcd\t\nqq\t\n", encoding="ascii")
generated = structural(root, expand=True, tree=["ab mist\tab\tab", "ab\t\t", "\t\t"])
(root / "changes.tsv").write_text(f"{t}\tab\t星\tshort\tprefix\n{t}\tax\t河\torder\tother\n",
                                  encoding="utf-8")
assert structural(root, expand=True, tree=["\t\t", "ab\t\t", "\t\t"], abbreviate=True) == generated
assert generated == fixture("structural.tsv", [
    (t, "abcd", "星", 0, 0), (t, "mist", "星", 0, 1), (t, "ab", "星", 0, 2),
    (t, "abcd", "河", 0, 3), (t, "ab", "河", 0, 4), (s, "qq", "雪", 0, 0),
]).read_text(encoding="utf-8").encode()
scope = [(t, "星"), (t, "河"), (s, "雪")]
codes = [["ab", "", "ab", "cd"], ["cd", "cd"], ["ab"]]
ranked = [["section", "code", "text"], [t, "cd", "星"], [s, "ab", "星"]]
merged, counts = merge(generated, scope, codes, iter(ranked))
assert counts == {t: 7, s: 3}
assert merged == generated + (f"{t}\tcd\t星\t0\t5\n{t}\tcd\t河\t0\t6\n"
                              f"{s}\tab\t雪\t0\t1\n{s}\tab\t星\t0\t2\n").encode()
direct = [["section", "code", "text", "position", "variant"],
          [t, "ab", "河", "1", "0"], [t, "ab", "星", "2", "0"], [s, "ab", "星", "1", "0"]]
ordered, totals = proposals["primary_first"](iter(direct), generated)
assert totals == {t: 5, s: 2}
assert ordered == (header + f"{t}\tab\t河\t0\t0\n{t}\tab\t星\t0\t1\n{s}\tab\t星\t0\t0\n"
                   f"{t}\tabcd\t星\t0\t2\n{t}\tmist\t星\t0\t3\n{t}\tabcd\t河\t0\t4\n"
                   f"{s}\tqq\t雪\t0\t1\n").encode()
for bad in ([t, "cd", "星", "1", "0"], [t, "ab", "星", "3", "0"],
            [t, "ab", "雪", "1", "0"], [s, "", "雪", "1", "0"]):
    try:
        proposals["primary_first"](iter([*direct, bad]), generated)
    except ValueError:
        continue
    raise AssertionError("invalid primary reading accepted")
for short, values in ((scope, codes[:-1]), (scope[:-1], codes)):
    try:
        merge(generated, short, values)
    except ValueError:
        continue
    raise AssertionError("misaligned rule columns accepted")
try:
    structural(root, expand=True, tree=["ab\t\t"])
except ValueError:
    pass
else:
    raise AssertionError("misaligned hierarchy accepted")
formula = fixture("primary.tsv", [(t, "abcd", "星", 2, 0), (t, "abcd", "河", 3, 1),
                                  (t, "mist", "霧", 4, 2), (s, "qq", "雪", 5, 0)])
reference = fixture("target.tsv", [(t, "abcd", "河", 120, 0), (t, "ab", "星", 12, 1),
                                   (t, "abcd", "雨", 11, 2), (t, "abcd", "星", 7, 3),
                                   (t, "acbd", "星", 4, 4), (s, "qq", "雪", 42, 0),
                                   (j, "zz", "𠮷", 127, 0)])
extra = fixture("delta.tsv", [(t, "ab", "星", 12, 0), (t, "abcd", "雨", 11, 1),
                               (t, "acbd", "星", 4, 2), (j, "zz", "𠮷", 127, 0)])
linked = root / "linked.a2"
expected = root / "expected.a2"
parts = root / "patch"
execute(reference, expected)
trial = root / "structural-patch"
execute("split", root / "structural.tsv", reference, trial, "--audit")
assert not (trial / "exceptions.a2").exists()
execute("link", root / "structural.tsv", trial, linked, "--audit")
assert linked.read_bytes() == expected.read_bytes()
linked.unlink()
(trial / "unresolved.a2").rename(trial / "exceptions.a2")
execute("link", root / "structural.tsv", trial, linked, ok=False)
execute(extra, root / "extra.a2")
reviewed = root / "reviewed.tsv"
note = ("section\tcode\ttext\treason\n"
        f"{t}\tab\t星\tshortcut\n{t}\tabcd\t雨\tmanual assignment\n"
        f"{t}\tacbd\t星\ttolerated spelling\n{j}\tzz\t𠮷\tlegacy alternate\n")
execute("split", formula, reference, parts, ok=False)
for invalid in (note.rsplit(f"{j}\t", 1)[0], note.replace("shortcut", "  "),
                note + f"{t}\tab\t星\tduplicate\n", note + f"{t}\tabcd\t河\tobsolete\n"):
    reviewed.write_text(invalid, encoding="utf-8")
    execute("split", formula, reference, parts, "--reviewed", reviewed, ok=False)
    assert not parts.exists()
reviewed.write_text(note, encoding="utf-8")
execute("split", formula, reference, parts, "--reviewed", reviewed)
assert (parts / "exceptions.a2").read_bytes() == (root / "extra.a2").read_bytes()
reference.unlink()  # Assembly cannot consult the source table.
execute("link", formula, parts, linked)
assert linked.read_bytes() == expected.read_bytes()
linked.unlink()
execute("link", extra, parts, linked, ok=False)
for name in ("exceptions.a2", "ranks.bin"):
    path = parts / name
    valid = path.read_bytes()
    for bad in (valid[:7], valid[:-1], valid + b"\0", valid[:-1] + bytes([valid[-1] ^ 1])):
        path.write_bytes(bad)
        execute("link", formula, parts, linked, ok=False)
    path.write_bytes(valid)

empty = fixture("empty.tsv", [])
for i, (source, target) in enumerate(((formula, formula), (empty, extra), (formula, empty))):
    part = root / f"patch-{i}"
    execute("split", source, target, part, *(("--reviewed", reviewed) if source == empty else ()))
    execute("link", source, part, linked)
    execute(target, expected)
    assert linked.read_bytes() == expected.read_bytes()
    linked.unlink()


def check_wide_sources():
    import struct

    # Only the second mode grows. Narrow matches on both sides and an empty
    # third mode catch mistakes in the offsets between sections.
    source = fixture("large.tsv", ((s, "abcdefg"[i // 10000], chr(0x4e00 + i % 10000), 0, i)
                                   for i in range(65535)))
    target = fixture("small.tsv", [(t, "x", "星", 3, 0), (s, "y", "河", 5, 0),
                                   (s, "z", "雲", 127, 1), (j, "w", "月", 9, 0)])
    execute(target, expected)
    for n, lines in ((65535, f"{t}\tx\t星\t0\t0\n{j}\tw\t月\t0\t0\n"),
                     (65536, f"{s}\ty\t河\t0\t65535\n"), (65537, f"{s}\tz\t雲\t0\t65536\n")):
        with source.open("a", encoding="utf-8") as out:
            out.write(lines)
        audit = root / f"audit-{n}"
        execute("split", source, target, audit, "--audit")
        plan = audit / "ranks.bin"
        valid = plan.read_bytes()
        assert valid[:8] == (b"LKOR0001" if n == 65535 else b"LKOR0003")
        execute("link", source, audit, linked, "--audit")
        assert linked.read_bytes() == expected.read_bytes()
        linked.unlink()
        if n == 65536:
            execute("split", source, source, root / "oversized-target", "--audit", ok=False)
            execute("split", source, source, root / "oversized-release", ok=False)
            # The second simplified row is still absent. A wide source
            # must not bypass explicit review of that one missing pair.
            reviewed = root / "wide-reviewed.tsv"
            reviewed.write_text("section\tcode\ttext\treason\n" + f"{s}\tz\t雲\tsynthetic\n", encoding="utf-8")
            execute("split", source, target, root / "missing-approval", ok=False)
            assert not (root / "missing-approval").exists()
            approved = root / "wide-reviewed"
            execute("split", source, target, approved, "--reviewed", reviewed)
            assert (approved / "ranks.bin").read_bytes()[:8] == b"LKOR0004"
            execute("link", source, approved, linked)
            assert linked.read_bytes() == expected.read_bytes()
            linked.unlink()
            # Renaming a research delta is insufficient, in either direction.
            (approved / "unresolved.a2").write_bytes((approved / "exceptions.a2").read_bytes())
            (audit / "exceptions.a2").write_bytes((audit / "unresolved.a2").read_bytes())
            execute("link", source, audit, linked, ok=False)
            execute("link", source, approved, linked, "--audit", ok=False)

    release = root / "full-coverage"
    execute("split", source, target, release)
    execute("split", source, target, root / "stale-approval", "--reviewed", reviewed, ok=False)
    execute("link", source, release, linked)
    assert linked.read_bytes() == expected.read_bytes()
    linked.unlink()
    start = struct.calcsize("<8s32s32s32s4H")
    first = struct.pack("<HHB", 0, 0, 3)
    middle = struct.pack("<HHBHHB", 0, 65535, 5, 1, 0, 255)
    last = struct.pack("<HHB", 0, 0, 9)
    assert valid[start:] == first + middle + last
    # Shift a narrow entry across modes without changing the total byte count.
    shifted = valid[:start - 8] + struct.pack("<4H", 0, 2, 0, 2) + valid[start:]
    lost_bit = valid[:start + 14] + b"\x7f" + last
    for bad in (b"LKOR0001" + valid[8:], valid[:-1], shifted, lost_bit, valid[:start] + last + middle + first):
        plan.write_bytes(bad)
        execute("link", source, audit, linked, "--audit", ok=False)
    plan.write_bytes(valid)
    # Even a change to an unused proposal invalidates the source digest.
    source.write_bytes(source.read_bytes().replace(b"\t0\t0", b"\t1\t0", 1))
    execute("link", source, audit, linked, "--audit", ok=False)
    execute("link", source, release, linked, ok=False)

    with source.open("a", encoding="utf-8") as out:
        for i in range(65537, 131071):
            out.write(f"{s}\t{'ghijklmnop'[i // 10000 - 6]}\t{chr(0x4e00 + i % 10000)}\t0\t{i}\n")
        out.write(f"{s}\tq\t雪\t0\t131071\n")
    edge = fixture("edge.tsv", [(s, "q", "雪", 127, 0)])
    execute("split", source, edge, root / "max-rank", "--audit")
    assert (root / "max-rank/ranks.bin").read_bytes()[-5:] == struct.pack("<HHB", 0, 65535, 255)
    execute("link", source, root / "max-rank", linked, "--audit")
    execute(edge, expected)
    assert linked.read_bytes() == expected.read_bytes()
    linked.unlink()
    execute("split", source, edge, root / "max-release")
    execute("link", source, root / "max-release", linked)
    assert linked.read_bytes() == expected.read_bytes()
    linked.unlink()
    with source.open("a", encoding="utf-8") as out:
        out.write(f"{s}\tr\t雨\t0\t131072\n")
    execute("split", source, edge, root / "overflow", "--audit", ok=False)
    execute("split", source, edge, root / "overflow-release", ok=False)


check_wide_sources()
