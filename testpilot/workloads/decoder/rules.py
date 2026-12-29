"""Blind generation and independent comparison of component-level rules."""
import hashlib
import os
import runpy
import shutil
import subprocess


BASE = "135cd3479ca9b8601d2c65fea6dcb640efffe3c34935a64ecc7e2cf0a7180246"
FROZEN = "af2fd5b3ac70a24e321e1f108d2f4d248e529b5907367c598b06d3c18c23fc7c"
RULES = ("roots", "ending", "segments")


def generate(tmp, job, here, decoder, compiler, python):
    work = tmp / ("rules-" + job.name)
    work.mkdir()
    for path in (decoder / "root_rules.py", here / "b5_geometry.py", job / "geometry.py",
                 job / "scope.tsv", job / "shapes.tsv", job / "graphics.txt",
                 tmp / "inputs/Unihan.zip", tmp / "inputs/ids.txt"):
        shutil.copyfile(path, work / path.name)
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    features = subprocess.check_output([*python, "root_rules.py"], env=clean, cwd=work)
    emitted = subprocess.check_output([compiler], input=features, env=clean, cwd=work)
    return emitted.replace(b"\r\n", b"\n"), int((work / "tested.txt").read_text(encoding="ascii"))


def measure(tmp, output, here, decoder, build, reader, write, python):
    previous = runpy.run_path(str(here / "shortcuts.py"))
    rows = previous["rows"]
    compiler = tmp / ("rules" + (".exe" if os.name == "nt" else ""))
    build(here / "b4/compose.cpp", compiler)
    first = tmp / "b4/first"
    raw, classified = generate(tmp, first, here, decoder, compiler, python)
    if (raw, classified) != generate(tmp, tmp / "b4/repeat", here, decoder, compiler, python):
        raise ValueError("unstable rule output")
    sha = hashlib.sha256(raw).hexdigest()
    write(output / "rules-freeze.json", {"codes_sha256": sha, "columns": RULES})
    features = raw.decode("ascii").splitlines()
    scope = list(rows(first / "scope.tsv"))
    if len(features) != len(scope) * len(RULES):
        raise ValueError("incomplete root hypotheses")
    result = {"repeatable": 1, "reference_free": int(reader is None), "tail_classes": classified}
    if reader is None:
        return result
    if sha != FROZEN:
        raise ValueError("run reference-free rules first and verify the frozen hash")

    # Reproduce the previous proposal set in isolation. No patch is loaded.
    binary = tmp / ("tree" + (".exe" if os.name == "nt" else ""))
    build(decoder / "hierarchy.cpp", binary)
    tree = previous["hierarchy"](tmp, first, binary, python)
    base = previous["structural_source"](first, expand=True, tree=tree, abbreviate=True)
    if hashlib.sha256(base).hexdigest() != BASE:
        raise ValueError("changed baseline rules")
    current = {tuple(line.split("\t")[:3]) for line in base.decode().splitlines()[1:]}
    branches = {}
    for i, rule in enumerate(RULES):
        choices = (line.partition("\t")[0] for line in features[i::len(RULES)])
        branches[rule] = {(m, code, c) for (m, c, *_), code in zip(scope, choices, strict=True) if code}

    reference = rows(reader(tmp))
    next(reference)
    truth, first_choice = set(), {}
    for mode, key, char, *_ in reference:
        truth.add((mode, key, char))
        first_choice.setdefault((mode, key), char)
    result.update(baseline_matched=len(current & truth), baseline_missed=len(truth - current))
    unmatched = {(m, c) for m, _, c in truth} - {(m, c) for m, _, c in current & truth}
    for rule, pairs in branches.items():
        novel = pairs - current
        hits = novel & truth
        result[rule + "_standalone"] = len(pairs & truth)
        result[rule + "_proposals"] = len(novel)
        result[rule + "_hits"] = len(hits)
        result[rule + "_unsupported"] = len(novel - truth)
        result[rule + "_contains_first"] = sum(first_choice[m, k] == c for m, k, c in hits)
        current.update(novel)
    result["matched"] = len(current & truth)
    result["recovered_mode_chars"] = len(unmatched & {(m, c) for m, _, c in current & truth})
    han = runpy.run_path(str(here / "han.py"))["HAN"]
    gaps = previous["gap_counts"](first / "scope.tsv", current, truth, han)
    if sum(gaps.values()) + result["matched"] != len(truth):
        raise ValueError("unaccounted reference pairs")
    write(output / "rules-gaps.json", gaps)
    return result
