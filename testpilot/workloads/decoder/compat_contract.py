"""Synthetic split/link checks. Executed by the TestPilot decoder plugin."""
from pathlib import Path
import subprocess
import sys

root, compiler = map(Path, sys.argv[1:])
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
execute(extra, root / "extra.a2")
execute("split", formula, reference, parts)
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
    execute("split", source, target, part)
    execute("link", source, part, linked)
    execute(target, expected)
    assert linked.read_bytes() == expected.read_bytes()
    linked.unlink()
