"""Count unmatched pairs after comparison. Never return individual rows."""
from collections import Counter, defaultdict
from pathlib import Path
import runpy
import unicodedata


def _non_han(char):
    # Halfwidth kana belong to the width group. Kana punctuation stays in P.
    if "\uff00" <= char <= "\uffef":
        return "half_full_width"
    category = unicodedata.category(char)[0]
    name = unicodedata.name(char, "")
    if category in "LM" and any(tag in name for tag in ("HIRAGANA", "KATAKANA", "HENTAIGANA")):
        return "kana"
    if name.startswith("BOPOMOFO "):
        return "bopomofo"
    return category


def _han_gap(code, choices):
    if not choices:
        return "no_proposal"
    positions = set()
    shorter = False
    for candidate in choices:
        if len(candidate) == len(code):
            diff = [i for i, (a, b) in enumerate(zip(code, candidate)) if a != b]
            if len(diff) == 1:
                positions.add(diff[0])
        elif not shorter and len(candidate) > len(code):
            remaining = iter(candidate)
            shorter = all(c in remaining for c in code)
    # Prefer a one-key difference, then a proper subsequence, then an assist.
    if len(positions) > 1:
        return "multiple_positions"
    if positions:
        i = positions.pop()
        return "first_only" if i == 0 else "last_only" if i == len(code) - 1 else "inner_only"
    if shorter:
        return "shorter_subsequence"
    if code[-1] in "vrsfwlcb" and code[:-1] in choices:
        return "assist_suffix"
    return "other"


def summarize(proposals, missing, han):
    by_char = defaultdict(set)
    for mode, code, char in proposals:
        by_char[mode, char].add(code)
    ideographs, others = Counter(), Counter()
    for mode, code, char in missing:
        if han(char):
            ideographs[_han_gap(code, by_char.get((mode, char)))] += 1
        else:
            others[_non_han(char)] += 1
    if sum(ideographs.values()) + sum(others.values()) != len(missing):
        raise ValueError("gap count mismatch")
    return {"total": len(missing), "han": dict(sorted(ideographs.items())),
            "non_han": dict(sorted(others.items()))}


def gap_groups(proposals, truth, han):
    """Disjoint counts of missing codes, without guessing their intended use."""
    expected = Counter((m, c) for m, _, c in truth)
    found = {(m, c) for m, _, c in proposals & truth}
    lengths, targets = defaultdict(Counter), defaultdict(set)
    missing = truth - proposals
    for mode, key, char in missing:
        item = mode, char
        if not han(char):
            group = "non_han"
        elif item in found:
            group = "partial"
        else:
            group = "only" if expected[item] == 1 else "multiple"
        targets[group].add(item)
        lengths[group][len(key)] += 1
    return {"total": len(missing), "lengths": dict(lengths),
            "missing_pairs": {g: sum(counts.values()) for g, counts in lengths.items()},
            "missing_targets": {g: len(items) for g, items in targets.items()}}


def recovery(baseline, branches, truth, han):
    """Credit the first recovery per mode and character, never expose rows."""
    lengths = defaultdict(set)
    for mode, key, char in truth:
        if han(char):
            lengths[mode, char].add(len(key))
    found = {(m, c) for m, _, c in baseline & truth if (m, c) in lengths}
    missing = lengths.keys() - found
    unseen = {c for _, c in missing} - {c for _, c in found}
    report = {"before": len(missing), "unseen_before": len(unseen)}
    for name, pairs in branches.items():
        hits = pairs & truth
        gained = {(m, c) for m, _, c in hits} & missing
        chars = {c for _, c in gained} & unseen
        report[name] = dict(proposed=len(pairs), matched=len(hits), recovered=len(gained),
                            by_mode=dict(Counter(m for m, _ in gained)), new_han=len(chars))
        missing -= gained
        unseen -= chars
    report.update(remaining=len(missing), unseen_after=len(unseen),
                  shortest=dict(Counter(min(lengths[k]) for k in missing)),
                  longest=dict(Counter(max(lengths[k]) for k in missing)))
    return report


def han_fidelity(primary, proposed, shipped):
    """Compare complete key sets per (mode, Han character), before rank filtering."""
    def group(rows):
        keys = defaultdict(set)
        for mode, char, code in rows:
            keys[mode, char].add(code)
        return keys

    first, offered, expected = map(group, (primary, proposed, shipped))
    if not primary <= proposed or any(len(keys) != 1 for keys in first.values()):
        raise ValueError("primary must be a single retained reading per mode and character")

    counts = defaultdict(Counter)
    for item, codes in expected.items():
        row = counts[item[0]]
        direct = bool(first.get(item, set()) & codes)
        choices = offered.get(item, set())
        row.update(targets=1, primary_match=int(direct),
                   alternatives_only=int(not direct and bool(choices & codes)),
                   missed=int(choices.isdisjoint(codes)), exact=int(choices == codes),
                   extra_codes=len(choices - codes), outside_codes=0,
                   single_targets=int(len(codes) == 1), single_primary=int(direct and len(codes) == 1))
    for item in offered.keys() - expected.keys():
        counts[item[0]]["outside_codes"] += len(offered[item])
    total = Counter()
    for row in counts.values():
        total.update(row)
    return {**counts, "by_mode": total}


def replacement_status(former, current, truth, available):
    """Partition changed former hits, including legal alternate replacements."""
    counts = dict(lost=0, both=0, missed=0, abstained=0, preserved=0)
    for (mode, char), old in former.items():
        new = current.get((mode, char))
        pair = mode, old, char
        if pair in truth and new != old:
            counts["lost"] += 1
            status = "abstained" if not new else "both" if (mode, new, char) in truth else "missed"
            counts[status] += 1
            counts["preserved"] += pair in available
    return counts


def by_origin(former, current, truth, origins):
    """Count changed readings by source. A valid replacement counts on both sides."""
    counts = defaultdict(Counter)
    for item in former.keys() | current.keys():
        old, new = former.get(item, ""), current.get(item, "")
        if old == new:
            continue
        label = origins.get(item)
        if not label:
            raise ValueError("missing origin for changed primary")
        mode, char = item
        lost = (mode, old, char) in truth
        gained = (mode, new, char) in truth
        counts[label].update(changed=1, gained=int(gained), lost=int(lost),
                             both=int(lost and gained), neither=int(not (lost or gained)))
    return {label: dict(counts[label]) for label in sorted(counts)}


def fidelity(stat, reference, baseline, table):
    counts = stat(reference, baseline, table)
    return dict(counts, missing=counts["ref_pairs"] - counts["hit"],
                extra=counts["generated"] - counts["hit"], identical=int(table == reference))


def tests():
    # Code counts and character counts cannot be interchanged. Another
    # spelling or a match in a second mode is no proof for this missing row.
    goals = {(0, "a", "甲"), (0, "az", "甲"), (1, "a", "甲"), (1, "b", "乙"),
             (1, "bb", "乙"), (0, "c", "丙"), (0, "z", "。")}
    offered = {(0, "a", "甲"), (0, "c", "丙"), (1, "cc", "乙")}
    counts = gap_groups(offered, goals, lambda c: c != "。")
    assert counts["total"] == 5
    assert counts["missing_pairs"] == {"only": 1, "multiple": 2, "partial": 1, "non_han": 1}
    assert counts["missing_targets"] == {"only": 1, "multiple": 1, "partial": 1, "non_han": 1}
    assert counts["lengths"]["multiple"] == {1: 1, 2: 1}
    assert gap_groups(goals, goals, lambda c: True)["total"] == 0
    # Full pair coverage alone must not hide order or extra-key changes.
    base = {("T", "a"): ["甲", "乙"], ("S", "a"): ["甲"]}
    stat = runpy.run_path(str(Path(__file__).parent / "b3/evaluate.py"))["stat"]
    for table, expected in (
        (base, (0, 0, 1)),
        (base | {("T", "a"): ["乙", "甲"]}, (0, 0, 0)),
        (base | {("T", "a"): ["甲", "乙", "丙"]}, (0, 1, 0)),
        (base | {("T", "b"): ["乙"]}, (0, 1, 0)),
        ({("T", "a"): ["甲", "乙"]}, (1, 0, 0)),
    ):
        result = fidelity(stat, base, base, table)
        assert (result["missing"], result["extra"], result["identical"]) == expected
    proposals = {(0, key, "字") for key in ("abcd", "xbcz", "ab")}
    missing = {(0, key, "字") for key in ("qbcd", "axcd", "abcf", "abcz", "acd", "abv", "aaa")}
    missing.add((1, "abcd", "字"))
    missing.update((0, "x", ch) for ch in "アㄅＡｱ。★")
    result = summarize(proposals, missing, lambda ch: ch == "字")
    assert result["total"] == 14
    assert result["han"] == dict(no_proposal=1, first_only=1, inner_only=1, last_only=1,
                                 multiple_positions=1, shorter_subsequence=1, assist_suffix=1, other=1)
    assert result["non_han"] == dict(half_full_width=2, kana=1, bopomofo=1, P=1, S=1)
    assert _han_gap("a", {"b", "aa"}) == "first_only"
    assert _han_gap("av", {"a", "axv"}) == "shorter_subsequence"
    base = {(0, "x", "甲")}
    groups = {"first": {(1, "x", "甲"), (0, "ab", "乙"), (0, "abc", "乙")},
              "next": {(0, "abv", "乙"), (1, "x", "丙")}}
    truth = base | groups["first"] | {(0, "abv", "乙"), (1, "z", "丙"), (1, "zz", "丙"), (1, ".", "。")}
    rows = recovery(base, groups, truth, lambda c: c != "。")
    assert rows["before"] == 3 and rows["unseen_before"] == 2
    assert rows["first"]["recovered"] == 2 and rows["first"]["new_han"] == 1
    assert rows["next"]["matched"] == 1 and rows["next"]["recovered"] == 0
    assert rows["remaining"] == rows["unseen_after"] == 1
    assert rows["shortest"] == {1: 1} and rows["longest"] == {2: 1}
    former = {(0, "甲"): "a", (1, "甲"): "a", (0, "乙"): "b", (0, "丙"): "c",
              (0, "丁"): "d", (0, "戊"): "e", (0, "庚"): "f"}
    current = {(0, "甲"): "x", (1, "甲"): "x", (0, "乙"): "b", (0, "丙"): "y",
               (0, "戊"): "", (0, "庚"): "", (0, "己"): "z"}
    truth = {(0, "a", "甲"), (1, "a", "甲"), (0, "x", "甲"), (0, "b", "乙"),
             (0, "c", "丙"), (1, "y", "丙"), (0, "d", "丁"), (0, "f", "庚")}
    available = {(0, "a", "甲"), (0, "c", "丙"), (0, "b", "乙"), (1, "d", "丁")}
    assert replacement_status(former, current, truth, available) == dict(
        lost=5, both=1, missed=2, abstained=2, preserved=2)
    assert replacement_status({}, current, truth, available) == dict(
        lost=0, both=0, missed=0, abstained=0, preserved=0)
    origins = {(0, "甲"): "shape", (1, "甲"): "shape", (0, "丙"): "shape",
               (0, "丁"): "tail", (0, "戊"): "tail", (0, "庚"): "tail", (0, "己"): "tail"}
    assert by_origin(former, current, truth | {(0, "z", "己")}, origins) == {
        "shape": dict(changed=3, gained=1, lost=3, both=1, neither=0),
        "tail": dict(changed=4, gained=1, lost=2, both=0, neither=1)}
    del origins[1, "甲"]
    try:
        by_origin(former, current, truth, origins)
    except ValueError:
        pass
    else:
        raise AssertionError("accepted a changed primary without an origin")
