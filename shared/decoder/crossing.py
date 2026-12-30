"""Resolve the horizontal and falling-left pair in a whole glyph.

The lesson distinguishes a blocked lower side. The second account specifies
that the upper side must also be clear and that penetration is oblique.
https://boshiamy.com/tutorial_beginner.php?page=4
https://deltazone.pixnet.net/blog/posts/13360499892
"""


def _straight(geo, path):
    # Require forward motion and a narrow corridor about the chord. A hook
    # or a curved sweep can have the same endpoint directions as a slash.
    dx, dy = chord = geo.delta(path[0], path[-1])
    squared = dx * dx + dy * dy
    for a, b in zip(path, path[1:]):
        u, v = geo.delta(a, b)
        if dx * u + dy * v <= 0 or abs(geo.cross(chord, geo.delta(path[0], b))) > .08 * squared:
            return False
    return True


def whole_relation(geo, paths, observed):
    """A segment hit may override a competing ending only for two intact strokes."""
    if observed not in ("j", "x"):
        return observed

    def straight(path):
        # Repeated samples at a stationary pen are not reversals.
        points = [p for i, p in enumerate(path) if not i or p != path[i-1]]
        return points if len(points) >= 2 and _straight(geo, points) else ()

    last = straight(paths[-1]) if paths else ()
    if not last:
        return ""
    matches = set()
    for other in paths[:-1]:
        previous = straight(other)
        hit = previous and geo.crossing(last, previous)
        if hit:
            # The whole chords must support the same class as the intersecting segments.
            orthogonal = {geo.direction(last), geo.direction(previous)} == {"h", "v"}
            if (hit == "j") != orthogonal:
                return ""
            matches.add(hit)
    return observed if matches == {observed} else ""


def through_tail(geo, paths):
    """Classify a through-stroke on an isolated root, in its own coordinates."""
    if len(paths) < 2 or any(len(p) < 2 for p in paths):
        return ""
    tail = paths[-1]
    chord = geo.delta(tail[0], tail[-1])
    span = geo.length(chord)
    if not span:
        return ""
    # A sloping sweep may curve. A returning hook or a folded final stroke
    # must not be classified by an intersection on just one of its arms.
    length = 0
    previous = None
    for p, q in zip(tail, tail[1:]):
        dx, dy = geo.delta(p, q)
        if not dx and not dy:
            continue
        if dx * chord[0] + dy * chord[1] < 0:
            return ""
        if previous and dx * previous[0] + dy * previous[1] <= 0:
            return ""
        previous = dx, dy
        length += geo.length((dx, dy))
    if length > 1.18 * span:
        return ""

    def axis(vector):
        x, y = map(abs, vector)
        return "h" if x >= 4*y else "v" if y >= 4*x else "slanted"

    # Classify the final stroke by the whole chord and the earlier one by
    # the arm that was crossed. A slash can pierce the top bar of a fold.
    def passes(points, vertex, direction):
        if vertex == 0 or vertex == len(points) - 1:
            return False
        turn = points[vertex]
        left = geo.cross(direction, geo.delta(turn, points[vertex - 1]))
        right = geo.cross(direction, geo.delta(turn, points[vertex + 1]))
        return left * right < 0

    hits = set()
    for other in paths[:-1]:
        for i, (p, q) in enumerate(zip(tail, tail[1:])):
            u = geo.delta(p, q)
            for j, (a, b) in enumerate(zip(other, other[1:])):
                v = geo.delta(a, b)
                det = geo.cross(u, v)
                if not det or abs(det) < .42 * geo.length(u) * geo.length(v):
                    continue
                offset = geo.delta(p, a)
                t, s = geo.cross(offset, v)/det, geo.cross(offset, u)/det
                if not (0 <= t <= 1 and 0 <= s <= 1):
                    continue
                # A shared sample may be a turn touching the other stroke
                # from only one side. Require a genuine change of side.
                if t in (0, 1) and not passes(tail, i + int(t), v):
                    continue
                if s in (0, 1) and not passes(other, j + int(s), u):
                    continue
                point = geo.along(p, u, t)
                if any(geo.length(geo.delta(point, end)) < .08 * span
                       for end in (tail[0], tail[-1], other[0], other[-1])):
                    continue
                hits.add("j" if {axis(chord), axis(v)} == {"h", "v"} else "x")
    return hits.pop() if len(hits) == 1 else ""


def _heights(path, left, right, origin, slope):
    # Clip each segment to the interior of the bar's horizontal span. A
    # neighboring component can be lower without actually lying below it.
    for a, b in zip(path, path[1:]):
        (x, y), (u, v) = sorted((a, b))
        if u < left or x > right:
            continue
        if x == u:
            base = origin[1] + slope * (x - origin[0])
            yield y - base
            yield v - base
        else:
            for t in (max(x, left), min(u, right)):
                yield y + (v - y) * (t - x) / (u - x) - origin[1] - slope * (t - origin[0])


def classify(geo, paths, i, j):
    """Return a completion class, or abstain if this is not the target pair."""
    if (not paths or i == j or min(i, j) < 0 or max(i, j) >= len(paths)
            or any(not path or len(path) < 2 for path in paths)):
        return ""
    bar, slash = paths[i], paths[j]
    if geo.direction(slash) == "h":
        bar, slash = slash, bar
    width, rise = geo.delta(bar[0], bar[-1])
    run, drop = geo.delta(slash[-1], slash[0])
    if geo.direction(bar) != "h" or width <= 0 or drop <= 0 or not .25 * drop <= run <= 2 * drop:
        return ""
    if not _straight(geo, bar) or not _straight(geo, slash) or not geo.crossing(bar, slash):
        return ""

    # Scale the edge and contact tolerances to this component. A stroke
    # through either arm differs from one confined to the lower side.
    margin = .08 * min(width, drop)
    left, right = bar[0][0] + margin, bar[-1][0] - margin
    slope = rise / width
    tip = slash[0][1] - bar[0][1] - slope * (slash[0][0] - bar[0][0])
    below = uncertain = False
    for k, path in enumerate(paths):
        if k in (i, j):
            continue
        if geo.crossing(bar, path) or geo.crossing(slash, path):
            return "x"
        heights = tuple(_heights(path, left, right, bar[0], slope))
        if not heights:
            continue
        # A separate upper component beyond the slash tip is not connected.
        if min(heights) > tip + margin:
            continue
        if max(heights) > margin:
            return "x"
        if min(heights) < -margin:
            below = True
        else:
            uncertain = True
    if uncertain:
        return ""
    return "j" if below else "x"


def classify_bars(geo, paths):
    """Distinguish two bars by how far the descending stroke penetrates.

    https://boshiamy.com/tutorial_beginner.php?page=2
    """
    if not paths or len(paths) != 3:
        return ""
    bars, stems = [], []
    for path in paths:
        if not path or len(path) < 2:
            return ""
        dx, dy = geo.delta(path[0], path[-1])
        if dx > 0 and abs(dy) <= .2 * dx:
            bars.append(path)
        elif dy < 0 and 1.5 * dy <= dx <= -.06 * dy:
            stems.append(path)
        else:
            return ""
    if len(bars) != 2 or any(not _straight(geo, p) for p in paths):
        return ""
    top, bottom = sorted(bars, key=lambda p: p[0][1], reverse=True)
    if min(y for _, y in top) <= max(y for _, y in bottom):
        return ""

    stem = stems[0]
    fall = geo.delta(stem[0], stem[-1])
    # Measure contact along the stem in fractions of its own length.
    hits = []
    for bar in bars:
        edge = geo.delta(bar[0], bar[-1])
        angle = -geo.cross(edge, fall)
        if (angle < .55 * geo.length(edge) * geo.length(fall)
                or not .2 * edge[0] <= -fall[1] <= 5 * edge[0]):
            return ""
        t = geo.cross(edge, geo.delta(bar[0], stem[0])) / angle
        x = stem[0][0] + max(0, t) * fall[0]
        if not .09 <= (x - bar[0][0]) / edge[0] <= .91:
            return ""
        hits.append(t)
    upper, lower = sorted(hits)
    if not .1 <= lower <= .9 or lower - upper < .12:
        return ""
    if upper >= .1:
        return "q"
    return "g" if -.08 <= upper <= .02 else ""


def tests(geo):
    def line(*points):
        return geo.resample(points)

    bar = line((100, 400), (800, 400))
    slash = line((580, 700), (220, 100))
    bottom = line((470, 240), (740, 240))
    top = line((580, 700), (800, 700))
    side = line((860, 320), (870, 120))
    through = line((100, 240), (730, 240))
    assert classify(geo, (bar, slash), 0, 1) == "x"
    assert classify(geo, (bar, slash, side), 0, 1) == "x"
    assert classify(geo, (side, slash, bottom, bar), 1, 3) == "j"
    assert classify(geo, (side, slash, bottom, bar), 3, 1) == "j"
    assert classify(geo, (bar, slash, top, bottom), 0, 1) == "x"
    assert classify(geo, (bar, slash, bottom, line((160, 910), (700, 910))), 0, 1) == "j"
    assert classify(geo, (bar, slash, through), 0, 1) == "x"
    assert classify(geo, (bar, slash, line((600, 350), (600, 110))), 0, 1) == "j"
    assert classify(geo, (bar, slash, line((160, 405), (250, 405))), 0, 1) == ""
    for other in ((), line((400, 700), (400, 100)), line((400, 400), (200, 100)),
                  line((200, 700), (600, 100)), line((580, 700), (580, 250), (220, 100)),
                  line((580, 700), (300, 200), (450, 150))):
        assert classify(geo, (bar, other), 0, 1) == ""
    assert classify(geo, (), 0, 1) == ""
    assert classify(geo, (bar, slash), 0, 2) == ""
    assert classify(geo, (bar, slash), 0, 0) == ""
