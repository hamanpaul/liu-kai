"""Read whole glyphs from public JSONL stroke medians."""
import json
from math import isfinite
from pathlib import Path


def _point(point):
    return (isinstance(point, list) and len(point) == 2
            and all(type(x) in (int, float) and isfinite(x) for x in point))


def read(path, geo, *, terminals=None):
    raw = {}
    with Path(path).open(encoding="utf-8-sig") as source:
        for line_no, line in enumerate(source, 1):
            glyph = json.loads(line)
            if not isinstance(glyph, dict):
                raise ValueError(f"{path}:{line_no}: expected a glyph object")
            char, strokes = glyph.get("character"), glyph.get("medians")
            if not isinstance(char, str) or len(char) != 1:
                raise ValueError(f"{path}:{line_no}: invalid character")
            # AnimCJK explicitly represents ideographic space with no strokes.
            if char == "\u3000" and strokes == [] and glyph.get("strokes") == []:
                continue
            if not (isinstance(strokes, list) and strokes and all(
                    isinstance(s, list) and s and all(map(_point, s)) for s in strokes)):
                raise ValueError(f"{path}:{line_no}: invalid stroke medians")
            # Distinct paths can coincide after resampling. Compare the originals.
            if raw.setdefault(char, strokes) != strokes:
                raise ValueError(f"{path}:{line_no}: conflicting stroke medians")
    if terminals is not None:
        terminals.update((c, strokes[-1]) for c, strokes in raw.items())
    return {c: tuple(geo.resample(s) for s in strokes) for c, strokes in raw.items()}


def overlay(base, local):
    """Each region receives its own mapping of complete, immutable glyphs."""
    return base | local


def tests(geo, tmp):
    path = tmp / "synthetic-strokes.jsonl"

    def load(*records):
        path.write_text("".join(json.dumps(r) + "\n" for r in records), encoding="utf-8")
        return read(path, geo)

    h, v = [[0, 0], [4, 0]], [[2, 2], [2, -2]]
    a = {"character": "甲", "medians": [h, v]}
    b = {"character": "乙", "medians": [v]}
    base = load(a, b, a)
    originals = {}
    assert read(path, geo, terminals=originals) == base
    assert originals == {"甲": v, "乙": v}
    assert len(originals["甲"]) == 2 and len(base["甲"][-1]) == 5
    blank = {"character": "\u3000", "medians": [], "strokes": []}
    assert load(blank, a, b) == base
    assert base == {"甲": (geo.resample(h), geo.resample(v)), "乙": (geo.resample(v),)}
    local = load(a | {"medians": [v]})
    region = overlay(base, local)
    assert region["甲"] == local["甲"] and region["乙"] == base["乙"]
    assert len(overlay(base, {})["甲"]) == 2 and "乙" not in local
    def reject(*records):
        try:
            load(*records)
        except ValueError:
            return
        raise AssertionError("accepted invalid stroke data")

    reject({"character": "甲"})
    reject(blank | {"strokes": ["M0,0"]})
    reject(blank | {"character": "甲"})
    reject({"medians": [h]})
    reject(a | {"character": "甲乙"})
    for bad in ([], [[]], [[[1]]], [[[True, 0]]], [[[0, "x"]]], [[[0, float("nan")]]]):
        reject(a | {"medians": bad})
    reject(a, a | {"medians": [[[0, 0], [2, 0], [4, 0]], v]})
