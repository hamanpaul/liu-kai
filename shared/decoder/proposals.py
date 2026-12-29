"""Combine generated readings before comparison. Never read a reference or ranks."""
from collections import Counter, defaultdict
from itertools import combinations


def transfer(scope, primary, simplified):
    """Try another region's spelling of the input form, never chain proposals."""
    candidates = {(mode, char): code for (mode, code), group in primary.items() for char in group}
    if sum(map(len, primary.values())) != len(candidates):
        raise ValueError("expected a single primary spelling")
    traditional = {short: long for long, short in simplified.items()}
    if len(traditional) != len(simplified):
        raise ValueError("expected reversible forms")
    local = defaultdict(set)
    targets = {}
    for mode, char, _, form, weight in scope:
        targets[mode, char] = form, int(weight)
        key = candidates.get((mode, char))
        if key:
            local[form].add(key)

    common, variant = defaultdict(list), defaultdict(list)
    for (mode, char), (form, weight) in targets.items():
        own = candidates.get((mode, char))
        for code in local[form] - {own}:
            common[mode, code].append((-weight, char))
        if mode == "TRADITIONAL":
            other = candidates.get(("SIMPLIFIED", simplified.get(form)))
        elif mode == "SIMPLIFIED":
            other = candidates.get(("TRADITIONAL", traditional.get(form)))
        else:
            continue
        if other and other not in local[form]:
            variant[mode, other].append((-weight, char))

    return tuple({k: [c for _, c in sorted(xs)] for k, xs in choices.items()}
                 for choices in (common, variant))


def convert(weights, spellings, native, simplified, traditional, known):
    """Convert output once. Only the directed Unicode field authorizes each mapping."""
    tw, alternate = defaultdict(set), defaultdict(set)

    def add(groups, mode, key, targets):
        for char in targets:
            if (mode, char) in weights and (mode, key, char) not in known:
                groups[mode, key].add((-weights[mode, char], char))

    # Typing traditional forms keeps the input code, including short codes.
    for mode, key, char in spellings:
        if mode == "TRADITIONAL" and key.isalpha():
            add(tw, "TW_SIMPLIFIED", key, simplified.get(char, (char,)))
    # Alternative written forms use independent full decompositions only.
    for mode, key, char in native:
        if not key.isalpha():
            continue
        if mode == "TRADITIONAL":
            add(alternate, "SIMPLIFIED", key, simplified.get(char, ()))
        elif mode == "SIMPLIFIED":
            add(alternate, "TRADITIONAL", key, traditional.get(char, ()))
    return tuple({k: [c for _, c in sorted(xs)] for k, xs in groups.items()}
                 for groups in (tw, alternate))


def written_forms(scope, native, simplified, traditional):
    """Transfer native readings once, by written form or an explicit Unicode edge."""
    t, s, j = "TRADITIONAL", "SIMPLIFIED", "JAPANESE"
    directions = {t: (simplified, ("TW_SIMPLIFIED", s)), s: (traditional, (t,))}
    by_form, targets = defaultdict(set), set()
    for mode, char, _, form, _ in scope:
        by_form[form].add((mode, char))
        targets.add((mode, char))

    same, directed = set(), set()
    for mode, code, char in native:
        if mode not in (t, s, j) or (mode, char) not in by_form.get(char, ()):
            continue
        if not code.isascii() or not code.isalpha():
            continue
        same.update((dest, code, out) for dest, out in by_form[char] if dest != mode)
        if mode in directions:
            variants, modes = directions[mode]
            directed.update((dest, code, out) for out in variants.get(char, ())
                            for dest in modes if (dest, out) in targets)
    return sorted(same), sorted(directed)


def written_forms_tests():
    t, s, j, tw = "TRADITIONAL", "SIMPLIFIED", "JAPANESE", "TW_SIMPLIFIED"
    scope = [(t, "甲", "T", "甲", 4), (s, "甲", "G", "甲", 0), (j, "甲", "J", "甲", 2),
             (tw, "乙", "T", "甲", 1), (s, "丙", "G", "丙", 1), (tw, "丙", "T", "丁", 3),
             (t, "丁", "T", "丁", 5), (s, "戊", "G", "己", 9), (tw, "戊", "T", "戊", 1),
             (t, "戊", "T", "戊", 3)]
    native = [(t, "ab", "甲"), (t, "ab", "甲"), (j, "cd", "甲"), (s, "e", "丙"), (t, "fg", "丁"),
              (tw, "h", "戊"), (s, "i", "戊"), (j, "k", "丁"), (t, "a.", "甲"), (t, "字", "甲")]
    simplified, traditional = {"甲": ("丙", "戊", "缺")}, {"丙": ("丁", "缺")}
    # The same input may produce another output. A directed edge cannot
    # be reversed or chain through 丙 to create a reading for 丁.
    same = [(s, "ab", "甲"), (j, "ab", "甲"), (tw, "ab", "乙"), (t, "cd", "甲"),
            (s, "cd", "甲"), (tw, "cd", "乙"), (tw, "fg", "丙")]
    directed = [(s, "ab", "丙"), (tw, "ab", "丙"), (s, "ab", "戊"), (tw, "ab", "戊"), (t, "e", "丁")]
    expected = sorted(same), sorted(directed)
    assert written_forms(scope, native, simplified, traditional) == expected
    assert written_forms(reversed(scope), reversed(native), simplified, traditional) == expected


def corroborate(ranked, required, families):
    """Test a stable subset. A family gets one vote regardless of its variants."""
    keep = set(required)
    seen = set()
    for readings in families:
        votes = set(readings)
        keep.update(seen & votes)
        seen.update(votes)
    result = {}
    for (mode, code), group in ranked.items():
        selected = [c for c in group if (mode, code, c) in keep]
        if selected:
            result[mode, code] = selected
    return result


def on_existing_paths(reserved, expanded):
    """Allow a new complete code only at an existing interior prefix."""
    reachable = {(mode, code[:n]) for mode, code in reserved for n in range(1, len(code))}
    return fill(reserved, {k: v for k, v in expanded.items() if k not in reserved and k in reachable})


def fill(reserved, offers):
    """Preserve every existing list and reserve its assist keys before extension."""
    result = dict(reserved)
    for mode, key in sorted(offers, key=lambda pair: len(pair[1])):
        if (mode, key) in result or (key[-1] in "vrsfwlcb" and (mode, key[:-1]) in result):
            continue
        result[mode, key] = offers[mode, key][:64]
    return result


def project(ranked, simplified, targets, kana):
    """Carry the code of the input form through output conversion, in order."""
    groups = {key: list(chars) for key, chars in ranked.items()}
    tw = "TW_SIMPLIFIED"
    assist = "vrsfwlcb"

    def append(mode, code, char):
        group = groups.setdefault((mode, code), [])
        if len(group) < 64 and char not in group:
            group.append(char)

    # Resolve shorter keys first, so eligibility for their assists is known.
    keys = (code for mode, code in ranked if mode == "TRADITIONAL" and code.isalpha())
    for key in sorted(keys, key=len):
        if (tw, key) not in groups and len(key) > 1 and key[-1] in assist:
            if len(groups.get((tw, key[:-1]), ())) > 1 + assist.index(key[-1]):
                continue
        for char in ranked["TRADITIONAL", key]:
            for output in simplified.get(char, (char,)):
                if output in targets:
                    append(tw, key, output)
    for key, char in kana:
        for mode in ("TRADITIONAL", "SIMPLIFIED", tw, "JAPANESE"):
            append(mode, key, char)
    return groups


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


def quick(primary, weights):
    """Offer one shortcut per frequent character, before existing-key checks."""
    ranked = ((mode, -weights[mode, char], char, code)
              for (mode, char), code in primary.items()
              if len(code) >= 3 and weights[mode, char] > 0)
    winners = {}
    for mode, _, char, code in sorted(ranked):
        # In frequency order, try the prefix first, then the outer letters.
        for short in (code[:2], code[0] + code[-1]):
            if (mode, short) not in winners:
                winners[mode, short] = [char]
                break
    return winners


def quick_tests():
    t, s = "TRADITIONAL", "SIMPLIFIED"
    primary = {(t, "一"): "abc", (t, "二"): "abxd", (t, "三"): "acd",
               (t, "四"): "ce", (t, "五"): "fgj", (t, "六"): "ijk",
               (t, "乙"): "mnn", (t, "丁"): "mnn", (s, "一"): "abc"}
    weights = {(t, "一"): 5, (t, "二"): 9, (t, "三"): 3,
               (t, "四"): 99, (t, "五"): 0, (t, "六"): -1,
               (t, "乙"): 2, (t, "丁"): 2, (s, "一"): 1}
    # The fallback of a more frequent character beats a later prefix.
    # Equal weights use Unicode order, independent of dictionary iteration.
    expected = {(t, "ab"): ["二"], (t, "ac"): ["一"], (t, "ad"): ["三"],
                (t, "mn"): ["丁"], (s, "ab"): ["一"]}
    assert quick(primary, weights) == expected
    assert quick(dict(reversed(primary.items())), weights) == expected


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


def primary_first(primary, prior):
    """Give one direct reading per mode and character precedence over prior proposals."""
    header = b"section\tcode\ttext\tfreq\torder\n"
    columns = next(primary, None)
    if not prior.startswith(header) or columns != ["section", "code", "text", "position", "variant"]:
        raise ValueError("invalid proposal header")

    def checked():
        yield columns
        seen, positions = set(), Counter()
        for mode, code, char, position, variant in primary:
            positions[mode, code] += 1
            if (mode not in ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
                    or not 1 <= len(code) <= 4 or not code.isascii() or not code.isalpha() or not code.islower()
                    or len(char) != 1 or (mode, char) in seen
                    or position != str(positions[mode, code]) or variant != "0"):
                raise ValueError("invalid primary reading")
            seen.add((mode, char))
            yield mode, code, char

    return union(header, (), (), checked(), (line.split("\t") for line in prior.decode().splitlines()))
