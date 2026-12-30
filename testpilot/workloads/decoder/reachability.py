"""Separate direct spellings from default selection gestures. No user overlays."""
from collections import Counter


ASSISTS = "vrsfwlcb"


def assists(groups):
    """Assume all candidates are visible. Windows lists, Android commits."""
    prefixes = {(m, k[:n]) for m, k in groups for n in range(1, len(k))}
    windows, android = set(), set()
    for (mode, code), candidates in groups.items():
        for suffix, char in zip(ASSISTS, candidates[1:]):
            extended = code + suffix
            if (mode, extended) in groups:
                continue
            row = mode, extended, char
            windows.add(row)
            if suffix in "vrsf" and (mode, extended) not in prefixes:
                android.add(row)
    return windows, android


def partition(reference, missing, han):
    """Describe existing rows only. A suffix match alone is not an explanation."""
    def kind(mode, code, char):
        if not han(char):
            return "non_han"
        if len(code) == 1:
            return "single"
        suffix = ASSISTS.find(code[-1])
        parent = reference.get((mode, code[:-1]))
        if suffix >= 0 and parent:
            if len(parent) > suffix + 1 and parent[suffix + 1] == char:
                return "matching_rank"
            return "other_rank" if char in parent else "other_parent"
        return "length_" + str(len(code))

    return dict(Counter(kind(*p) for p in missing))


def compare(before, after, reference, missing, han):
    gap = partition(reference, missing, han)
    if sum(gap.values()) != len(missing):
        raise ValueError("incomplete direct-key partition")
    result = {"unresolved": gap}
    for platform, prior, current in zip(("windows", "android"), assists(before), assists(after), strict=True):
        result[platform] = {"before": len(prior), "after": len(current),
                            "lost": len(prior - current), "added": len(current - prior),
                            "also_unresolved_direct": len(current & missing)}
    return result
