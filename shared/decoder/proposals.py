"""Combine generated readings before comparison. Never read a reference or ranks."""
from collections import Counter
from itertools import combinations


def two_keys(primary, simplified):
    """New two-position and simplified-form hypotheses, before key allocation."""
    picked, borrowed = set(), set()
    for (mode, char), code in primary.items():
        if len(code) < 3:
            continue
        # B3 already considers prefix and outer positions. Work in stroke
        # order, not permutations, and do not offer the same pair twice.
        existing = {code[:2], code[0] + code[-1]}
        picked.update((mode, a + b, char) for a, b in combinations(code, 2) if a + b not in existing)
        if mode != "TRADITIONAL" or char not in simplified:
            continue
        other = primary.get(("SIMPLIFIED", simplified[char]), "")
        if len(other) >= 2:
            borrowed.update((mode, key, char) for key in {other[:2], other[0] + other[-1]} - existing)
    return {"picked": picked, "borrowed": borrowed}


def union(base, scope, codes, *ranked):
    """Keep the first derivation of each (mode, code, scalar) in fixed order."""
    records = base.decode("utf-8").splitlines()
    seen, counts = set(), Counter()
    for line in records[1:]:
        mode, code, char, _, pos = line.split("\t")
        if int(pos) != counts[mode] or (mode, code, char) in seen:
            raise ValueError("invalid formula baseline")
        seen.add((mode, code, char))
        counts[mode] += 1

    def add(mode, code, char):
        if code and (mode, code, char) not in seen:
            seen.add((mode, code, char))
            records.append(f"{mode}\t{code}\t{char}\t0\t{counts[mode]}")
            counts[mode] += 1

    for (mode, char, *_), choices in zip(scope, codes, strict=True):
        for code in choices:
            add(mode, code, char)
    for table in ranked:
        if next(table)[:3] != ["section", "code", "text"]:
            raise ValueError("unexpected generated reading header")
        for mode, code, char, *_ in table:
            add(mode, code, char)
    return ("\n".join(records) + "\n").encode("utf-8"), dict(counts)
