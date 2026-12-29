"""Blind generation and independent comparison of component-level rules."""
import hashlib
import os
import runpy
import shutil
import subprocess


BASE = "135cd3479ca9b8601d2c65fea6dcb640efffe3c34935a64ecc7e2cf0a7180246"
FROZEN = "af2fd5b3ac70a24e321e1f108d2f4d248e529b5907367c598b06d3c18c23fc7c"
VISUAL_FREEZE = "c7b1a7888c4b9428ec662996933a8ec6a16cfe17643e1e7d1eff8cda3d754c8c"
ORDER_FREEZE = "54e288789dddfe8f6996c2b8fac078485e9986c85b0725568343b9a3c0c06855"
RANK_FREEZE = "565ec32d6239dcc0a7c0e5c19c6caff67ff3f6b278373de560484c58e0dd371b"
RULES = ("roots", "ending", "segments", "visual", "interleaved", "alternative1", "alternative2")


def generate(tmp, job, here, decoder, compiler, python):
    work = tmp / ("rules-" + job.name)
    work.mkdir()
    for path in (decoder / "root_rules.py", decoder / "visual_order.py", here / "b5_geometry.py", job / "geometry.py",
                 job / "scope.tsv", job / "shapes.tsv", job / "graphics.txt",
                 tmp / "inputs/Unihan.zip", tmp / "inputs/ids.txt", tmp / "b2/first/decompositions.tsv"):
        shutil.copyfile(path, work / path.name)
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    features = subprocess.check_output([*python, "root_rules.py"], env=clean, cwd=work)
    emitted = subprocess.check_output([compiler], input=features, env=clean, cwd=work)
    raw = emitted.replace(b"\r\n", b"\n")
    # Keep every B4 position. Reuse the same independent assignment limits,
    # assist-key exclusions, layer weights and frequency tie breaks as B4.
    ordered = tmp / "b5" / job.name
    ordered.mkdir(parents=True)
    for name in ("features.py", "scope.tsv", "changes.tsv"):
        shutil.copyfile(job / name, ordered / name)
    shutil.copyfile(job / "dictionary.tsv", ordered / "b3.tsv")
    codes = [line.partition(b"\t")[0] for line in raw.splitlines()]
    with (ordered / "codes.tsv").open("wb") as table:
        for start in range(0, len(codes), len(RULES)):
            table.write(b"\t".join(codes[start:start+len(RULES)]) + b"\n")
    ranked = subprocess.check_output([*python, "features.py", "inclusive"], env=clean, cwd=ordered)
    ranked = ranked.replace(b"\r\n", b"\n")
    (ordered / "dictionary.tsv").write_bytes(ranked)
    return raw, int((work / "tested.txt").read_text(encoding="ascii")), ranked


def measure(tmp, output, here, decoder, build, reader, write, python):
    previous = runpy.run_path(str(here / "shortcuts.py"))
    rows = previous["rows"]
    compiler = tmp / ("rules" + (".exe" if os.name == "nt" else ""))
    build(here / "b4/compose.cpp", compiler)
    first = tmp / "b4/first"
    raw, classified, ranked = generate(tmp, first, here, decoder, compiler, python)
    if (raw, classified, ranked) != generate(tmp, tmp / "b4/repeat", here, decoder, compiler, python):
        raise ValueError("unstable rule output")
    sha = hashlib.sha256(raw).hexdigest()
    ordered_sha = hashlib.sha256(ranked).hexdigest()
    write(output / "rules-freeze.json", {"codes_sha256": sha, "columns": RULES, "ranked_sha256": ordered_sha})
    features = raw.decode("ascii").splitlines()
    for count, expected in ((3, FROZEN), (4, VISUAL_FREEZE)):
        previous_rows = (line for i, line in enumerate(raw.splitlines(keepends=True)) if i % len(RULES) < count)
        if hashlib.sha256(b"".join(previous_rows)).hexdigest() != expected:
            raise ValueError("unexpected change to preceding rule families")
    scope = list(rows(first / "scope.tsv"))
    if len(features) != len(scope) * len(RULES):
        raise ValueError("incomplete root hypotheses")
    result = {"repeatable": 1, "reference_free": int(reader is None), "tail_classes": classified}
    evaluation = runpy.run_path(str(here / "b3/evaluate.py"))
    old = evaluation["read"](first / "dictionary.tsv")
    new = evaluation["read"](tmp / "b5/first/dictionary.tsv")
    if not all(new.get(key, [])[:len(seq)] == seq for key, seq in old.items()):
        raise ValueError("lost a B4 candidate position")
    result["b4_preserved"] = 1
    if reader is None:
        return result
    if sha != ORDER_FREEZE or ordered_sha != RANK_FREEZE:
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
    branches["alternative"] = branches.pop("alternative1") | branches.pop("alternative2")

    reference = evaluation["read"](reader(tmp))
    truth = evaluation["pairs"](reference)
    first_choice = {key: seq[0] for key, seq in reference.items()}
    estimates = {}
    for name, predictions in (("b4", old), ("b5", new)):
        scores = evaluation["stat"](reference, old, predictions)
        scores["extra_keys"] = len(predictions.keys() - reference.keys())
        estimates[name] = scores
        result.update({name + "_ranked_" + k: v for k, v in scores.items()})
    write(output / "rules-order.json", estimates)
    result.update(baseline_matched=len(current & truth), baseline_missed=len(truth - current))
    unmatched = {(m, c) for m, _, c in truth} - {(m, c) for m, _, c in current & truth}
    for rule, pairs in branches.items():
        if rule == "visual":
            result["before_visual"] = len(current & truth)
            result["before_visual_recovered"] = len(unmatched & {(m, c) for m, _, c in current & truth})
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
