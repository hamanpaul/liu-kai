"""Offline feature extraction. No character-code pairs or ranking input."""
from collections import defaultdict
import json
from pathlib import Path
import re
import unicodedata
import zipfile


def rows(name):
    with Path(name).open(encoding="utf-8") as handle:
        for line in handle:
            yield line.rstrip("\n").split("\t")


# These are classes of primitive roots, never full codes for output characters.
# A pronunciation rule requires a known sound-bearing primitive. Do not apply
# the initial of an arbitrary compound or guess a translation for a new form.
SOUND = frozenset("半不比八大刀豆歹鬥雨月又皮平片米門毛目文瓦午方禾立干甘")
MEANING = {"車": "car", "我": "I", "小": "small", "日": "day", "心": "heart",
           "手": "hand", "木": "tree"}
NUMBERS = dict(zip("〇一二三四五六七八九十", "oersfwlcbkj", strict=True))
ENDINGS = frozenset("aeijklnopxy")


def sound_key(root, reading):
    if root not in SOUND or not reading:
        return ""
    reading = "".join(c for c in unicodedata.normalize("NFD", reading) if not unicodedata.combining(c))
    # ㄩ and ㄧㄡ in these families use the vowel, not orthographic y.
    if reading.startswith(("yu", "you")):
        return "u"
    return reading[0]


def primitives(archive, visual):
    sounds, variants = {}, defaultdict(set)
    with zipfile.ZipFile(archive) as z:
        for name in ("Readings", "Variants"):
            for line in z.read("Unihan_" + name + ".txt").decode().splitlines():
                if not line.startswith("U+"):
                    continue
                cp, field, value = line.split("\t")
                if field == "kMandarin":
                    sounds[chr(int(cp[2:], 16))] = value.split()
                elif field in ("kTraditionalVariant", "kSimplifiedVariant"):
                    variants[chr(int(cp[2:], 16))].update(
                        chr(int(n, 16)) for n in re.findall(r"U\+([0-9A-F]+)", value))
    for region in visual:
        keys = dict(visual[region])
        for root in SOUND:
            if root in sounds:
                keys[root] = sound_key(root, sounds[root][0 if region == "G" else -1])
        keys.update({root: word[0].lower() for root, word in MEANING.items()})
        keys.update(NUMBERS)
        # Propagate only one-to-one, reversible primitive variants. Do not
        # propagate through chains or overwrite a distinct regional shape.
        inherited = {}
        for root, choices in variants.items():
            if root in keys or len(choices) != 1:
                continue
            other, = choices
            if other in keys and variants.get(other) == {root}:
                inherited[root] = keys[other]
        yield region, keys | inherited


def independent_sections(parts, boxes, root):
    # Count the frame only once. Its last stroke is written after the interior.
    if root in boxes and parts.startswith("囗"):
        return "o"
    return ""


def features(geo, strokes):
    visual, ends, shapes = defaultdict(dict), {}, {}
    for kind, region, ch, flag, last, parts in rows("shapes.tsv"):
        if kind == "R":
            visual[region][ch] = flag
            ends[region, ch] = last
        else:
            shapes[region, ch] = (flag, last, parts)
    keys = dict(primitives("Unihan.zip", visual))
    boxes = {row[1] for row in rows("ids.txt")
             if row[0].startswith("U+") and any(f.startswith("⿴囗") for f in row[2:])}
    medians = {}
    for line in Path("graphics.txt").read_bytes().splitlines():
        glyph = json.loads(line)
        medians[glyph["character"]] = tuple(geo.resample(p) for p in glyph["medians"])
    segmenter = geo.Segmenter(medians, set().union(*keys.values()))
    endings = {c: strokes.tail(geo, paths) for c, paths in medians.items()}
    segmented = {}
    for _, _, region, form, _ in rows("scope.tsv"):
        number, last, parts = shapes.get((region, form), ("0", "?", "?"))
        mapping = keys[region]
        if form in mapping and form not in visual[region] and "?" in parts:
            parts = form
        if last == "?":
            last = ends.get((region, parts[-1]), "?")
        # The visual chain supplies the main form. Only use geometry for the
        # entire final stroke, never a stroke imported from a shortened key.
        if last not in ENDINGS:
            last = "?"
        closing = independent_sections(parts, boxes, form)
        final = closing or endings.get(form) or last
        if form not in segmented:
            segmented[form] = (strokes.split(geo, segmenter, medians[form], form in boxes)
                               if form in medians and form not in mapping else None)
        for roots, tail in ((parts, last), (parts, final), (segmented[form] or "?", final)):
            if tail != "?" and tail not in ENDINGS:
                raise ValueError("unrecognized final stroke")
            spelling = "".join(mapping.get(r, "?") for r in roots)
            print(spelling, tail, "?", number, *(["-"] * len(spelling)))


if __name__ == "__main__":
    # Isolated subprocess. Load only the two staged geometry modules.
    from types import ModuleType
    def load(name):
        module = ModuleType(name)
        exec(compile(Path(name + ".py").read_bytes(), name + ".py", "exec"), module.__dict__)
        return module

    geo, strokes = load("geometry"), load("b5_geometry")
    tested = strokes.tests(geo)
    assert tested == ENDINGS
    Path("tested.txt").write_text(str(len(tested)), encoding="ascii")
    assert sound_key("刀", "dāo") == "d" and sound_key("雨", "yǔ") == "u"
    assert sound_key("又", "yòu") == sound_key("又", "yo\u0300u") == "u"
    assert not sound_key("林", "lin") and MEANING["車"][0] == "c"
    features(geo, strokes)
