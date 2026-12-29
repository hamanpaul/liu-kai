"""Reuse a component's local stroke sections within a larger IDS."""
from functools import lru_cache


def _streams(structure, expressions, roots, fallback, changes, separate, bounded=False, letters=False):
    def render(parts):
        return "".join(roots.get(c, "?") for c in parts) if letters else parts

    @lru_cache(None)
    def tree(form):
        return structure.parse(expressions.get(form, ""))

    def known(parts):
        return parts and all(r in roots and r != "?" and not "①" <= r <= "⑳" for r in parts)

    def direct(item):
        # Only anonymous IDS groups open here. Named children are indivisible.
        if isinstance(item, tuple):
            return "".join(direct(child) for child in structure.children(item))
        if "①" <= item <= "⑳":
            return "?"
        return item if item in roots else fallback.get(item) or "?"

    def visit(item, path):
        if isinstance(item, tuple):
            children = structure.children(item)
            streams = [visit(child, path) for child in children]
            if None in streams:
                if not bounded:
                    return None
                # A cycle in an alias chain invalidates only that child.
                streams = [s or (direct(child), {}) for child, s in zip(children, streams)]
            original = "".join(raw for raw, _ in streams)
            # Repeated occurrences share one choice. Other branches stay intact.
            names = dict.fromkeys(name for _, edits in streams for name in edits)
            return original, {name: "".join(edits[name] if name in edits else render(raw) for raw, edits in streams)
                              for name in names}

        if item in path or "①" <= item <= "⑳":
            return None
        local = changes.get(item) if path else None
        if item in roots:
            return item, {item: local} if letters and local else {}
        original = fallback.get(item)
        if len(path) >= 16 or not known(original):
            return None
        edits = {}
        if letters and local:
            edits[item] = local
        elif not letters and local != original and known(local):
            if not separate:
                # The original reader applies all outermost sections together.
                return original, {None: local}
            edits[item] = local

        branch = tree(item)
        if bounded and (not branch or direct(branch) != original):
            # The parent verified this component, but no interior boundary.
            return original, edits
        if separate and branch is None and expressions.get(item):
            return None
        if isinstance(branch, tuple) or (separate and branch):
            result = visit(branch, path + (item,))
            if result is None:
                return None
            if result[0] != original:
                return None if separate else (original, {})
            edits.update(result[1])
        return original, edits

    def read(form):
        result = visit(form, ())
        if not result:
            return {}
        original, edits = result
        return {name: seq for name, seq in edits.items() if seq != render(original)}

    return read


def reader(structure, expressions, roots, fallback, sections):
    collect = _streams(structure, expressions, roots, fallback, sections, separate=False)
    return lambda form: collect(form).get(None, "")


def variants(structure, expressions, roots, fallback, changes):
    """Return one full root stream per changed component, in IDS writing order."""
    collect = _streams(structure, expressions, roots, fallback, changes, separate=True)
    return lambda form: tuple(collect(form).items())


def bounded(structure, expressions, roots, fallback, changes):
    """Offer each component separately within its verified parent boundary."""
    collect = _streams(structure, expressions, roots, fallback, changes, separate=True, bounded=True)
    return lambda form: tuple(collect(form).items())


def radical_reader(structure, expressions, roots, fallback, alternatives):
    """One change per component type, including terminal roots, in untruncated keys."""
    collect = _streams(structure, expressions, roots, fallback, alternatives,
                       separate=True, bounded=True, letters=True)
    return lambda form: tuple(dict.fromkeys(collect(form).values()))


def tests(structure):
    roots = dict(zip("一丨丶十辶口", "abcdef", strict=True))
    ids = {"甲": "⿰一丨", "乙": "⿱甲丶", "丙": "⿲乙甲乙", "丁": "⿺辶甲",
           "戊": "⿰甲口", "口": "⿱甲丶", "己": "⿰甲一", "庚": "⿰甲庚",
           "辛": "⿰甲壬", "癸": "⿰甲⿱一丨", "子": "⿰丑一"}
    raw = {"甲": "一丨", "乙": "一丨丶", "丙": "一丨丶一丨一丨丶", "丁": "一丨辶",
           "戊": "一丨口", "口": "一丨丶", "己": "丨一一", "庚": "一丨丶",
           "辛": "一丨?", "癸": "一丨一丨", "子": "丨一一", "丑": "丨一"}
    read = reader(structure, ids, roots, raw, {"甲": "十", "口": "十丶", "丑": "未"})
    assert not read("甲") and not read("口")
    assert read("乙") == "十丶" and read("丙") == "十丶十十丶"
    assert read("丁") == "十辶" and read("戊") == "十口"
    assert read("癸") == "十一丨"
    assert not any(map(read, "己庚辛子"))
    assert not reader(structure, ids, roots, raw, {"甲": "一丨"})("乙")
