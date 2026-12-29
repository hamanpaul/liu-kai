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


def _projected(geo, left, bend, base, middle, stem):
    """Read upper and lower extensions against the two local edges of a tilted box."""
    corner = max(bend)
    width = corner[0] - bend[0][0]
    height = left[0][1] - base[0][1]
    scale = min(width, height)
    if (scale <= 0 or geo.direction(left) != "v" or left[0][1] <= left[-1][1]
            or base[0][0] >= base[-1][0] or middle[0][0] >= middle[-1][0]
            or corner[1] - bend[-1][1] < height / 2):
        return ""
    # Check adjacent corners, not the horizontal offset of the entire wall.
    # The side strokes may continue a short way below the closing bar.
    slack = scale / 4
    if geo.length(geo.delta(left[0], bend[0])) > slack:
        return ""
    if not (min(left[0][0], base[0][0]) <= middle[0][0] < middle[-1][0] <= corner[0]):
        return ""
    for side, point in ((left, base[0]), (bend, base[-1])):
        dx, dy = geo.delta(side[-1], point)
        if abs(dx) > slack or not -slack <= dy <= 2 * slack:
            return ""

    def edge(a, b, x):
        return a[1] + (b[1] - a[1]) * (x - a[0]) / (b[0] - a[0])

    if not (bend[0][0] < stem[0][0] < corner[0] and base[0][0] < stem[-1][0] < base[-1][0]):
        return ""
    top = edge(bend[0], corner, stem[0][0])
    bottom = edge(base[0], base[-1], stem[-1][0])
    margin = (top - bottom) / 8
    if margin <= 0 or not all(bottom + margin < y < top - margin for _, y in middle):
        return ""
    if stem[0][1] < top - margin or stem[-1][1] > bottom + margin:
        return ""
    # The common intersection test rejects endpoint contacts in glyph units.
    def scaled(path):
        return [(x * 512 / scale, y * 512 / scale) for x, y in path]
    if geo.crossing(scaled(stem), scaled(middle)) != "j":
        return ""
    return "丨" * (stem[0][1] > top + margin) + "田" + "丨" * (stem[-1][1] < bottom - margin)


def grid(geo, paths, *, projected=False):
    """A vertical through a divided box can project above or below its frame."""
    if len(paths) != 5 or any(len(p) < 2 for p in paths):
        return ""
    left, bend, *rest = paths
    verticals = [p for p in rest if geo.direction(p) == "v"]
    bars = sorted((p for p in rest if geo.direction(p) == "h"), key=lambda p: p[0][1])
    if len(verticals) != 1 or len(bars) != 2:
        return ""
    stem, (base, middle) = verticals[0], bars
    if projected:
        return _projected(geo, left, bend, base, middle, stem)
    if _frame(geo, (left, bend, base)) != (0, 1) or geo.crossing(stem, middle) != "j":
        return ""
    y0, y1 = base[0][1], left[0][1]
    margin = (y1 - y0) / 8
    if not y0 + margin < middle[0][1] < y1 - margin:
        return ""
    if not base[0][0] < stem[0][0] < base[-1][0] or stem[0][1] < y1 - margin or stem[-1][1] > y0 + margin:
        return ""
    above = stem[0][1] > y1 + margin
    below = stem[-1][1] < y0 - margin
    return "丨" * above + "田" + "丨" * below


def dots(paths):
    """Recognize separated short strokes only within an existing run of dots."""
    if len(paths) not in (2, 3, 4):
        return ""
    if any(max(abs(p[0][i] - p[-1][i]) for i in (0, 1)) > 240 for p in paths):
        return ""
    x, y = zip(*(p[0] for p in paths))
    if len(paths) == 4:
        if max(y) - min(y) < 100 and all(b - a > 50 for a, b in zip(x, x[1:])):
            return "灬"
    elif max(x) - min(x) < 160 and all(a - b > 50 for a, b in zip(y, y[1:])):
        if paths[-1][-1][1] > paths[-1][0][1] and paths[-1][-1][0] > paths[-1][0][0]:
            return "冫" if len(paths) == 2 else "氵"
    return ""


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


def full_frame(geo, paths):
    return bool(paths) and len(paths) > 3 and _frame(geo, paths) == (0, 1)


def split(geo, segmenter, paths, enclosed=False, fallback=None):
    """Cover every stroke once. Only a verified enclosure may span its contents."""
    if not 3 <= len(paths) <= 24:
        return None
    if enclosed:
        if not full_frame(geo, paths):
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
                if fit:
                    error, root = fit
                    cost = .7 + 5 * len(span) * error
                elif fallback and len(span) == 3 and (root := fallback(geo, span)):
                    # Price an inferred family above a matched template.
                    cost = 1.6
                else:
                    continue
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
    for radical in "辶廴辵":
        shape = "⿺" + radical + "⿻木⿰人人"
        assert visual.interleaved({}, shape, "木人人" + radical, str) == "十人人八" + radical
        assert not visual.interleaved({}, shape, radical + "木人人", str)
    assert visual.interleaved({}, "⿺口⿻木⿰人人", "口木人人", str) == "口十人人八"
    assert not visual.interleaved({}, "⿱⿻木⿰人人一", "木人人八", str)
    assert not visual.interleaved({}, "⿻木⿰人人一", "木人人", str)
    assert not visual.interleaved(pair, "⿻土吅", "土口八", str)
    assert not visual.interleaved({}, "⿻大⿰口人", "大口人", str)
    for op, outer in zip("⿵⿶⿷", "冂凵匚", strict=True):
        assert visual.enclosure(op + outer + "木", str) == outer + "木"
    assert not visual.enclosure("⿵匚木", str)
    assert not visual.enclosure("⿵冂?", str)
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
    for start, end, roots in ((600, 0, "田"), (750, 0, "丨田"), (600, -150, "田丨"), (750, -150, "丨田丨")):
        stem = s([(300, start), (300, end)])
        assert grid(geo, (left, bend, stem, h, base)) == roots
        assert grid(geo, (left, bend, h, base, stem)) == roots
    assert not grid(geo, (left, bend, h, s([(50, 750), (50, -150)]), base))
    high = s([(100, 600), (155, 540)])
    mid = s([(80, 400), (145, 330)])
    rise = s([(70, 100), (190, 220)])
    assert dots((high, mid, rise)) == "氵" and dots((mid, rise)) == "冫"
    assert not dots((high, mid))
    fire = tuple(s([(x, 140), (x + 30, 55)]) for x in (50, 200, 350, 500))
    assert dots(fire) == "灬"
    widths = {"丶": 1, "十": 2, "丨": 1, "一": 1, "甲": 5}
    assert visual.sections("十丶丶丶丶", (h, v, *fire), widths, {}, dots) == "十灬"
    framed = (left, bend, *fire, base)
    assert full_frame(geo, framed) and not full_frame(geo, framed[:-1])
    assert not full_frame(geo, None) and not full_frame(geo, (left, bend, base))
    assert visual.sections("囗丶丶丶丶", framed, widths | {"囗": 3}, {}, dots, enclosed=True) == "囗灬"
    assert visual.sections("囗丶丶丶丶", (left, bend, *([mid] * 4), base),
                           widths, {}, dots, enclosed=True) == "囗丶丶丶丶"
    assert visual.sections("囗丶丶丶丶", framed, widths | {"囗": 3}, {}, dots) == "囗丶丶丶丶"
    assert visual.sections("囗丶丶丶", framed, widths, {}, dots, enclosed=True) == "囗丶丶丶"
    # All four dots are a unit, even if the last one lies below the next root.
    split_widths = widths | {"囗": 3, "灬": 4}
    assert visual.sections("囗丶丶丶丶一", (left, bend, *fire, h, base),
                           split_widths, {}, dots, enclosed=True) == "囗灬一"
    assert visual.sections("丶丶丶丶一", (*fire, h), split_widths, {}, dots) == "灬一"
    assert visual.sections("丶一", (fire[-1], h), split_widths, {}, dots) == "一丶"
    assert visual.sections("甲", box, widths, {"甲": "田丨"}, dots) == "田丨"
    assert visual.sections("甲", (h, v), widths, {"甲": "田丨"}, dots) == "甲"
    larger = visual.larger_root
    fit = geo.Segmenter({"十": (h, v)}, {"十": "j"}).best
    assert larger("一丨", ["十"], widths, (h, v), fit) == "十"
    assert larger("一丨", ["十"], widths, (h, h), fit) == "一丨"
    assert larger("十", ["一丨", "十丨"], widths, (h, v), fit) == "十"
    assert full_frame(geo, box) and not grid(geo, box)
    assert larger("囗一丨", ["囗十"], split_widths, box, fit, enclosed=True) == "囗十"
    assert larger("囗一丨", ["囗十"], split_widths, (left, bend, h, h, base),
                  fit, enclosed=True) == "囗一丨"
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
    middle = ((50, 0), (55, 125))
    row = (a, high, middle)
    assert visual_order("abc", row, widths) == "bac"
    assert visual_order("abc", row, widths, levels=True) == "bca"
    assert visual_order("囗abc", (left, bend, *row, base), widths, enclosed=True, levels=True) == "囗bca"
    assert visual_order("abc", (a, high, ((50, 0), (55, 110))), widths, levels=True) == "bac"
    assert visual_order("abc", (a, high, ((50, 0), (55, 155))), widths, levels=True) == "bca"
    assert not visual_order("abc", (a, high, ((33, 0), (55, 125))), widths, levels=True)
    assert visual_order("a丶", (a, above), widths) == "丶a"
    assert visual_order("丶a", (below, a), widths) == "a丶"
    assert visual_order("丶a", (((12, 50), (13, 40)), a), widths) == "a丶"
    assert visual_order("囗a丶", (left, bend, a, above, base), widths, True) == "囗丶a"
    assert not visual_order("a丶", (a, b, above), widths)
    assert not visual_order("abc", (a, a, c), widths)
    return set(cases)
