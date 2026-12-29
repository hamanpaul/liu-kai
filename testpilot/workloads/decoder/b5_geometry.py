"""Whole-glyph stroke relationships over B3's ordered median samples."""

_SINGLE = dict(a="丶", e="一", i="丨", n="乀", p="丿")


def _frame(geo, paths):
    """Find the opening sides of a box closed by the final horizontal."""
    base = paths[-1]
    (x, y), (right, bottom) = base[0], base[-1]
    width = right - x
    if width <= 0 or geo.direction(base) != "h":
        return None
    for i, left in enumerate(paths[:-2]):
        height = left[0][1] - y
        if height <= 0 or geo.direction(left) != "v":
            continue
        slack = max(28, 0.24 * min(width, height))
        if abs(left[0][0] - x) > slack or geo.length(geo.delta(left[-1], base[0])) > slack:
            continue
        for j in range(i + 1, len(paths) - 1):
            bend = paths[j]
            if geo.length(geo.delta(left[0], bend[0])) > slack:
                continue
            if geo.length(geo.delta(bend[-1], base[-1])) > slack:
                continue
            if any(u > x + .6 * width and v > bottom + .6 * height for u, v in bend):
                return i, j
    return None


def tail(geo, paths):
    if not paths or not paths[-1]:
        return ""
    last = paths[-1]
    if _frame(geo, paths) is not None:
        return "o"
    for earlier in reversed(paths[:-1]):
        hit = geo.crossing(last, earlier)
        if hit:
            return hit
    # A double bend descends on both sides of a rightward ledge.
    drop = last[0][1] - last[-1][1]
    for a, b in zip(last[1:-2], last[2:-1]):
        if (drop > 0 and last[0][1] - a[1] > .2 * drop and b[1] - last[-1][1] > .2 * drop
                and b[0] - a[0] > .2 * drop and geo.direction((a, b)) == "h"):
            return "k"
    return geo.tail(paths[-1:])


def split(geo, segmenter, paths, enclosed=False):
    """Cover every stroke once. Only a verified enclosure may span its contents."""
    if not 3 <= len(paths) <= 24:
        return None
    if enclosed:
        if len(paths) <= 3 or _frame(geo, paths) != (0, 1):
            return None
        paths = paths[2:-1]
    n = len(paths)
    blocked = set()
    for j in range(n):
        for i in range(j):
            if geo.crossing(paths[i], paths[j]):
                blocked.update(range(i + 1, j + 1))
    # Keep the cheapest prefix per final-root type. Longer matches win ties.
    routes = [{} for _ in range(n + 1)]
    routes[0][False] = (0, "囗" if enclosed else "")
    for end in range(1, n + 1):
        if end in blocked:
            continue
        for start in range(max(0, end - 12), end):
            if not routes[start]:
                continue
            span = paths[start:end]
            single = len(span) == 1
            if single:
                root = _SINGLE.get(tail(geo, span))
                if not root:
                    continue
                cost = 1.6
            else:
                fit = segmenter.best(span)
                if not fit:
                    continue
                error, root = fit
                cost = .7 + 5 * len(span) * error
            for prev, (score, roots) in routes[start].items():
                if prev and single:
                    continue
                prior = routes[end].get(single)
                if prior is None or score + cost < prior[0]:
                    routes[end][single] = (score + cost, roots + root)
    if not routes[n]:
        return None
    score, roots = min(routes[n].values())
    return roots if score <= .8 * n + .9 and len(roots) <= 6 else None


def tests(geo, visual):
    visual_order = visual.visual_order
    # A nested overlay can be split only if both flanks are present.
    pair = {"吅": "⿰口口"}
    assert visual.interleaved(pair, "⿱⿻土吅八", "土口口八", str) == "十口口一八"
    assert visual.interleaved({}, "⿻木⿰人人", "木人人", str) == "十人人八"
    assert visual.interleaved({}, "⿰⿻木⿰人人⿲木人人", "木人人木人人", str) == "十人人八木人人"
    assert visual.interleaved({}, "⿰⿲木人人⿻木⿰人人", "木人人木人人", str) == "木人人十人人八"
    assert not visual.interleaved({}, "⿱⿻木⿰人人一", "木人人八", str)
    assert not visual.interleaved({}, "⿻木⿰人人一", "木人人", str)
    assert not visual.interleaved(pair, "⿻土吅", "土口八", str)
    assert not visual.interleaved({}, "⿻大⿰口人", "大口人", str)
    s = geo.resample
    h = s([(100, 300), (500, 300)])
    v = s([(300, 500), (300, 100)])
    p = s([(500, 500), (100, 100)])
    n = s([(100, 500), (500, 100)])
    dot = s([(800, 500), (900, 400)])
    left = s([(0, 600), (0, 0)])
    bend = s([(0, 600), (600, 600), (600, 0)])
    base = s([(0, 0), (600, 0)])
    box = (left, bend, h, v, base)
    cases = {"a": (dot,), "e": (h,), "i": (v,), "j": (h, *[dot] * 5, v),
             "k": (s([(0, 600), (0, 300), (600, 300), (600, 0)]),),
             "l": (s([(0, 600), (0, 0), (600, 0)]),), "n": (n,),
             "o": box, "p": (p,), "x": (p, n), "y": (bend,)}
    for key, paths in cases.items():
        assert tail(geo, paths) == key, key
    seg = geo.Segmenter({"十": (h, v)}, {"十": "j"})
    assert split(geo, seg, box, True) == "囗十"
    assert split(geo, seg, (dot, h, v, dot)) == "丶十丶"
    assert split(geo, seg, (dot, dot, h, v)) is None
    assert split(geo, seg, (dot, h, v, dot), True) is None
    widths = dict(a=1, b=1, c=1, 丶=1)
    a, b, c = (((x, 0), (x + 5, 100)) for x in (10, 30, 50))
    high = ((30, 0), (35, 150))
    above, below = ((34, 140), (37, 130)), ((8, -10), (9, -12))
    assert visual_order("cab", (c, a, b), widths) == "abc"
    assert visual_order("abc", (a, high, c), widths) == "bac"
    assert visual_order("a丶", (a, above), widths) == "丶a"
    assert visual_order("丶a", (below, a), widths) == "a丶"
    assert visual_order("丶a", (((12, 50), (13, 40)), a), widths) == "a丶"
    assert visual_order("囗a丶", (left, bend, a, above, base), widths, True) == "囗丶a"
    assert not visual_order("a丶", (a, b, above), widths)
    assert not visual_order("abc", (a, a, c), widths)
    return set(cases)
