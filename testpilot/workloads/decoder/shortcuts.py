"""Separate shortcut proposal coverage from the assignment of a crowded key."""
from collections import defaultdict
import hashlib
import os
import subprocess


def rows(path):
    with path.open(encoding="utf-8") as f:
        for line in f:
            yield line.rstrip("\n").split("\t")


def proposals(tmp, job, binary):
    # Reconstruct B3's pre-allocation domain from its pinned B2 input.
    # No character/code overrides. Do not prune occupied slots or choose a winner.
    whole, all_whole = set(), set()
    decompositions = rows(tmp / "b2/first/decompositions.tsv")
    next(decompositions)
    for mode, char, _, key, variant, _, _, frequency in decompositions:
        if variant != "0" or len(key) < 2:
            continue
        choices = {(mode, key[0], char)}
        if len(key) >= 3:
            choices.add((mode, key[:2], char))
            choices.add((mode, key[0] + key[-1], char))
        all_whole.update(choices)
        if int(frequency):
            whole.update(choices)
    selected = {(m, k, c) for m, k, c, rule, _ in rows(job / "changes.tsv") if rule == "short"}
    if not selected <= whole:
        raise ValueError("B3 assigned a shortcut outside the proposal set")

    # Include only alternatives different from the complete B4 expansions.
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    output = subprocess.check_output([binary], input=(job / "features.txt").read_bytes(), env=clean)
    components, primary, scores = set(), set(), {}
    for source, codes, line in zip(rows(job / "scope.tsv"), rows(job / "codes.tsv"),
                                   output.decode("ascii").splitlines(), strict=True):
        m, c, _, _, freq = source
        scores[m, c] = -int(freq), ord(c)
        if codes[0]:
            primary.add((m, codes[0], c))
        components.update((m, k, c) for k in line.split() if k not in codes)
    # Independent frequency ranking is a control, not the historical ordering.
    groups = defaultdict(list)
    for m, k, c in whole:
        groups[m, k].append(c)
    ranked = {(m, k, min(chars, key=lambda c: scores[m, c])) for (m, k), chars in groups.items()}
    return {"primary": primary, "b3_selected": selected, "whole": whole,
            "frequency_first": ranked, "component": components, "all_whole": all_whole}


def measure(tmp, output, here, build, control_table, write):
    binary = tmp / ("shortcuts.exe" if os.name == "nt" else "shortcuts")
    build(here / "shortcuts.cpp", binary)
    sets = proposals(tmp, tmp / "b4/first", binary)
    if sets != proposals(tmp, tmp / "b4/repeat", binary):
        raise ValueError("unstable shortcuts")
    frozen = {name: hashlib.sha256("".join("\t".join(row) + "\n" for row in sorted(pairs)).encode()).hexdigest()
              for name, pairs in sets.items()}
    write(output / "shortcuts-freeze.json", frozen)

    # First access to the original reference, after both independent passes.
    reference = rows(control_table(tmp))
    next(reference)
    truth, first = set(), {}
    for m, k, c, *_ in reference:
        truth.add((m, k, c))
        first.setdefault((m, k), c)
    top = {(m, k, c) for (m, k), c in first.items()}
    sets["combined"] = sets["all_whole"] | sets["component"]
    summary = {}
    for name, pairs in sets.items():
        keys = {(m, k) for m, k, _ in pairs}
        summary[name] = dict(proposed=len(pairs), keys=len(keys), matched=len(pairs & truth),
                             extra_matches=len((pairs - sets["primary"]) & truth),
                             contains_first=len(pairs & top), unsupported=len(pairs - truth))
    write(output / "shortcuts.json", summary)
    return {f"{name}_{metric}": n for name, section in summary.items() for metric, n in section.items()}
