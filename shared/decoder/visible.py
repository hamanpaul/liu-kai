"""Bound IDS alternatives by positions the enclosing four-key code can use."""
from collections import Counter
from functools import lru_cache


def preserve(base, additions):
    """Fill spare slots, preserving each existing group and the three-code cap."""
    used = Counter((mode, char) for (mode, _), chars in base.items() for char in chars)
    kept = dict(base)
    for (mode, key), chars in sorted(additions.items()):
        if (mode, key) not in base and len(chars) == 1 and used[mode, chars[0]] < 3:
            kept[mode, key] = chars
            used[mode, chars[0]] += 1
    return kept


def reader(roots, splits):
    def prune(options, need, final):
        # A short stream consumes fewer slots, so keep it separate. Once
        # saturated, later children can only distinguish the visible keys.
        buckets = {}
        for cost, stream in sorted(options, key=lambda pair: (pair[0], len(pair[1]))):
            key = stream[:need]
            if final and len(stream) > need:
                key += stream[-1]
            if "?" in key:
                continue
            group = buckets.setdefault(len(key), {})
            if len(group) < 3:
                group.setdefault(key, (cost, stream))
        return tuple(pair for group in buckets.values() for pair in group.values())

    @lru_cache(65536)
    def visit(token, need, final, path):
        if token in path or len(path) >= 10:
            return ()
        options = [(0, roots[token])] if token in roots else []
        branches = splits(token)
        if not options and not branches:
            # An opaque leaf is still one or more strokes. It cannot provide
            # a visible key, but can occur between the third and last roots.
            return ((8, "?"),) if not need and not final else ()
        for priority, children in enumerate(branches):
            if not children:
                continue
            choices = [(priority + (2 if token in roots else 0), "")]
            for i, child in enumerate(children):
                tail = final and i == len(children) - 1
                combined = []
                for cost, prefix in choices:
                    left = max(need - len(prefix), 0)
                    for extra, suffix in visit(child, left, tail, path + (token,)):
                        combined.append((cost + extra, prefix + suffix))
                choices = prune(combined, need, tail)
                if not choices:
                    break
            options.extend(choices)
        return prune(options, need, final)

    def read(form):
        return tuple(stream for cost, stream in visit(form, 3, True, ())
                     if len(stream) >= 4)

    return read
