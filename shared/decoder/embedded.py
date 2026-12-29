"""Reuse a component's local stroke sections within a larger IDS."""
from functools import lru_cache


def reader(structure, expressions, roots, fallback, sections):
    @lru_cache(None)
    def tree(form):
        return structure.parse(expressions.get(form, ""))

    def known(parts):
        return parts and all(r in roots and r != "?" and not "①" <= r <= "⑳" for r in parts)

    def visit(item, path):
        if isinstance(item, tuple):
            streams = [visit(child, path) for child in structure.children(item)]
            if None in streams:
                return None
            return tuple("".join(column) for column in zip(*streams))

        if item in path or "①" <= item <= "⑳":
            return None
        if item in roots:
            return item, item
        original = fallback.get(item)
        if len(path) >= 16 or not known(original):
            return None
        local = sections.get(item) if path else None
        if local != original and known(local):
            return original, local

        branch = tree(item)
        if isinstance(branch, tuple):
            result = visit(branch, path + (item,))
            # A different decomposition cannot establish the same boundaries.
            if result is None or result[0] == original:
                return result
        return original, original

    def read(form):
        result = visit(form, ())
        return result[1] if result and result[0] != result[1] else ""

    return read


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
