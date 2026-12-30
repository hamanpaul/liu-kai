"""Transform isolated public glyph inputs into root features for compose.cpp."""
import collections
import json
import sys
from pathlib import Path
from types import ModuleType


def rows(name):
    for line in Path(name).read_text(encoding="utf-8").splitlines():
        yield line.split("\t")


def features():
    geo = ModuleType("geometry")
    exec(compile(Path("geometry.py").read_bytes(), "geometry.py", "exec"), geo.__dict__)
    roots, glyphs, tails = {}, {}, {}
    for kind, region, char, flag, last, parts in rows("shapes.tsv"):
        if kind == "R":
            roots[region, char] = flag, last, parts
        else:
            glyphs[region, char] = flag, last, parts
    for line in Path("graphics.txt").read_bytes().splitlines():
        item = json.loads(line)
        if set(item) != {"character", "strokes", "medians"}:
            raise ValueError("unexpected graphics fields")
        tails[item["character"]] = geo.tail([geo.resample(p) for p in item["medians"]])

    for _, _, region, form, _ in rows("scope.tsv"):
        numeral, last, parts = glyphs.get((region, form), ("0", "?", "?"))

        def info(token):
            return roots.get((region, token), ("?", "?", "-"))

        def letters(sequence):
            return "".join(info(p)[0] for p in sequence)

        if last == "?":
            last = info(parts[-1])[1]
        # The pen can finish on the frame, not the inner component. Do not
        # transfer the inner stroke to an enclosing box or movement radical.
        component = tails.get(parts[-1]) or "?"
        if parts[0] in "囗匚凵" or parts[-1] in "辶廴":
            component = "?"
        splits = [letters(info(p)[2]) if info(p)[2] != "-" else "-" for p in parts]
        print(letters(parts), last, component, numeral, *splits)


def assemble(profile):
    # The compact control keeps only first structural readings and the short
    # forms. The inclusive profile preserves B3 candidate order at each key.
    base = collections.defaultdict(list)
    first = set()
    for mode, code, char, _, variant in list(rows("b3.tsv"))[1:]:
        base[mode, code].append(char)
        if variant == "0":
            first.add((mode, code, char))
    for mode, code, char, rule, _ in list(rows("changes.tsv"))[1:]:
        if rule == "short":
            first.add((mode, code, char))
    if profile == "compact":
        for (mode, code), group in base.items():
            group[:] = [c for c in group if (mode, code, c) in first]
    pool = collections.defaultdict(dict)
    counts = collections.Counter((s, c) for (s, _), group in base.items() for c in group)
    for scope, proposals in zip(rows("scope.tsv"), rows("codes.tsv"), strict=True):
        mode, char, _, _, freq = scope
        for index, code in enumerate(proposals):
            if not code or char in base[mode, code]:
                continue
            if len(code) > 4 or not (code.isascii() and code.isalpha() and code.islower()):
                raise ValueError("bad native key")
            if profile == "compact" and index > 0:
                continue
            pool[mode, code].setdefault(char, (min(index, 2), -int(freq), ord(char)))
    assist = "vrsfwlcb"
    for mode, code in sorted(pool, key=lambda k: (len(k[1]), k)):
        group = base[mode, code]
        if not group and len(code) > 1 and code[-1] in assist:
            if len(base.get((mode, code[:-1]), ())) > assist.index(code[-1]) + 1:
                continue
        for char in sorted(pool[mode, code], key=pool[mode, code].get):
            if len(group) < 64 and counts[mode, char] < 8:
                group.append(char)
                counts[mode, char] += 1
    print("section\tcode\ttext\tposition\tvariant")
    for (mode, code), group in sorted(base.items()):
        for pos, char in enumerate(group, 1):
            print(mode, code, char, pos, "native", sep="\t")


if __name__ == "__main__":
    if not sys.flags.isolated or not sys.flags.no_site:
        raise SystemExit("use python -I -S")
    phase = sys.argv[1]
    allowed = {"scope.tsv", "shapes.tsv", "graphics.txt", "geometry.py"} if phase == "features" else {
        "scope.tsv", "codes.tsv", "b3.tsv", "changes.tsv"}
    base_dir = Path.cwd()
    seen = set()

    def audit(event, args):
        if event == "open" and not isinstance(args[0], int):
            path = Path(args[0]).absolute()
            if path.parent != base_dir or path.name not in allowed or args[1] not in ("r", "rb"):
                raise PermissionError(path)
            seen.add(path.name)
        if event in ("subprocess.Popen", "os.system", "socket.connect", "os.listdir", "os.scandir"):
            raise PermissionError(event)

    sys.addaudithook(audit)
    if phase == "features":
        features()
    else:
        assemble(phase)
    if seen != allowed:
        raise ValueError("unexpected input set")
