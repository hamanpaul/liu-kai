"""Blind generation and independent comparison of component-level rules."""
from collections import defaultdict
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
SINGLE_FREEZE = "a6c8148c807bf8dff8427d99bd54567112dfca3dd9b62d189511f7060f305d66"
SUPPLEMENT_FREEZE = "fd11af001dd235d09bf0d3349cfa67fab2930b27e245608419ab3d7d91b0021a"
RULES = ("roots", "ending", "segments", "visual", "interleaved", "alternative1", "alternative2")


def save_candidates(folder, groups):
    table = ["section\tcode\ttext\tposition\tvariant\n"]
    for (mode, code), chars in sorted(groups.items()):
        for pos, (_, char) in enumerate(sorted(chars), 1):
            table.append(f"{mode}\t{code}\t{char}\t{pos}\t0\n")
    folder.mkdir(parents=True)
    data = "".join(table).encode()
    (folder / "dictionary.tsv").write_bytes(data)
    return hashlib.sha256(data).digest()


def continuations(groups):
    by_prefix = defaultdict(set)
    for mode, code in groups:
        for i, next_key in enumerate(code):
            by_prefix[mode, code[:i]].add(next_key)
    return by_prefix


def one_per_character(tmp, job, lines):
    # No alternative readings or short codes. Both controls get the same
    # public frequency weight, then scalar order for a deterministic tie.
    scope = (job / "scope.tsv").read_text(encoding="utf-8").splitlines()
    columns = len(RULES) + 1
    digest = hashlib.sha256()
    controls = {}
    for name, column in (("basic", 0), ("sectioned", len(RULES))):
        groups = defaultdict(list)
        for record, row in zip(scope, lines[column::columns], strict=True):
            mode, char, _, _, weight = record.split("\t")
            key = row.partition(b"\t")[0].decode("ascii")
            if key:
                groups[mode, key].append((-int(weight), char))
        controls[name] = groups
        digest.update(save_candidates(tmp / name / job.name, groups))
    # Reserve basic candidate lists and their assisted selections. These
    # assignments come solely from the public control, never the reference.
    basic = controls["basic"]
    assigned = {(mode, c) for (mode, _), chars in basic.items() for _, c in chars}
    supplement = dict(basic)
    for (mode, key), chars in controls["sectioned"].items():
        if (mode, key) in basic or (key[-1] in "vrsfwlcb" and (mode, key[:-1]) in basic):
            continue
        missing = [(w, c) for w, c in chars if (mode, c) not in assigned]
        if missing:
            supplement[mode, key] = missing
    return digest.hexdigest(), save_candidates(tmp / "supplement" / job.name, supplement).hex()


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
    lines = emitted.replace(b"\r\n", b"\n").splitlines(keepends=True)
    single = one_per_character(tmp, job, lines)
    # Keep the seven-column experiment and its frozen order unchanged.
    raw = b"".join(line for i, line in enumerate(lines) if i % (len(RULES) + 1) < len(RULES))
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
    return raw, int((work / "tested.txt").read_text(encoding="ascii")), ranked, single


def measure(tmp, output, here, decoder, build, reader, write, python):
    previous = runpy.run_path(str(here / "shortcuts.py"))
    rows = previous["rows"]
    compiler = tmp / ("rules" + (".exe" if os.name == "nt" else ""))
    build(here / "b4/compose.cpp", compiler)
    first = tmp / "b4/first"
    raw, classified, ranked, single = generate(tmp, first, here, decoder, compiler, python)
    if (raw, classified, ranked, single) != generate(tmp, tmp / "b4/repeat", here, decoder, compiler, python):
        raise ValueError("unstable rule output")
    sha = hashlib.sha256(raw).hexdigest()
    ordered_sha = hashlib.sha256(ranked).hexdigest()
    write(output / "rules-freeze.json", {"codes_sha256": sha, "columns": RULES, "ranked_sha256": ordered_sha,
                                         "single_sha256": single[0], "supplement_sha256": single[1]})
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
    basic, sectioned, supplement = (evaluation["read"](tmp / name / "first/dictionary.tsv")
                                    for name in ("basic", "sectioned", "supplement"))
    for table in (basic, sectioned, supplement):
        pairs = evaluation["pairs"](table)
        if len(pairs) != len(evaluation["chars"](pairs)):
            raise ValueError("multiple codes in single-reading control")
    result["single_reading"] = 1
    if not all(supplement.get(key) == seq for key, seq in basic.items()):
        raise ValueError("reserved basic group changed")
    result["basic_preserved"] = 1
    before, after = continuations(basic), continuations(supplement)
    if any(not keys <= after[prefix] for prefix, keys in before.items()):
        raise ValueError("lost a basic next key")
    result["basic_prefixes"] = len(before)
    result["changed_prefixes"] = sum(keys != after[prefix] for prefix, keys in before.items())
    result["new_prefixes"] = len(after.keys() - before.keys())
    result["extendable_leaves"] = len((after.keys() - before.keys()) & basic.keys())
    if not all(new.get(key, [])[:len(seq)] == seq for key, seq in old.items()):
        raise ValueError("lost a B4 candidate position")
    result["b4_preserved"] = 1
    if reader is None:
        return result
    if sha != ORDER_FREEZE or ordered_sha != RANK_FREEZE or single != (SINGLE_FREEZE, SUPPLEMENT_FREEZE):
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
    # Change one factor at a time, reusing only predictions frozen above.
    if branches["roots"] != evaluation["pairs"](basic):
        raise ValueError("single reading baseline does not equal the basic branch")
    steps = {}
    prior = branches["roots"]
    for name, proposed in (("ending", branches["ending"]), ("sections", evaluation["pairs"](sectioned))):
        steps[name] = {"new_hits": len((proposed - prior) & truth),
                       "lost_hits": len((prior - proposed) & truth),
                       "hits": len(proposed & truth)}
        result.update({"step_" + name + "_" + k: v for k, v in steps[name].items()})
        prior = proposed
    write(output / "single-steps.json", steps)
    estimates = {}
    for name, predictions, baseline in (("b4", old, old), ("b5", new, old),
                                        ("basic", basic, basic), ("sectioned", sectioned, basic),
                                        ("supplement", supplement, basic)):
        scores = evaluation["stat"](reference, baseline, predictions)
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
