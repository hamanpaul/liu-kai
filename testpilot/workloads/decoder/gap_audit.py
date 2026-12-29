"""Count unmatched pairs after comparison. Never return individual rows."""
from collections import Counter, defaultdict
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


def tests():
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
