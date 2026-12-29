"""Synthetic split/link checks. Executed by the TestPilot decoder plugin."""
from pathlib import Path
import runpy
import subprocess
import sys
from types import SimpleNamespace

root, compiler = map(Path, sys.argv[1:])
workload = Path(__file__).parent
runpy.run_path(str(workload / "structure_contract.py"))["check"](compiler.parent)
geometry = SimpleNamespace(**runpy.run_path(str(workload / "b3/geometry.py")))
visual = SimpleNamespace(**runpy.run_path(str(compiler.with_name("visual_order.py"))))
runpy.run_path(str(workload / "b5_geometry.py"))["tests"](geometry, visual)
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
merge = proposals["union"]
project = proposals["project"]
runpy.run_path(str(compiler.with_name("kana.py")))["tests"]()
tw = "TW_SIMPLIFIED"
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
