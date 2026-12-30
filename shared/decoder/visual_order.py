"""Order independently segmented roots by their occupied regions."""


# A root crossing two matching flanks is read above them, then below.
# These are cuts of primitive shapes, not encodings of the surrounding glyph.
_CUTS = {"木": "十八", "禾": "千八", "大": "一人", "土": "十一",
         "工": "丅一", "王": "干一", "夫": "二人"}

# The centre stroke continues through the flanks. Its lower section in
# 木/禾 retains the vertical, and the upper bar in 大 is crossed.
# https://boshiamy.com/tutorial_beginner.php?page=4 (分節取碼 ⑥)
STEM_CUTS = _CUTS | {"木": "十小", "禾": "千小", "大": "十人"}


def interleaved(expressions, shape, parts, decompose):
    """Respect a symmetry boundary only if it accounts for the existing roots."""
    if "⿻" not in shape:
        return ""
    tokens = iter(shape)

    def read(op):
        if not op:
            return "?", "?"
        if not "⿰" <= op <= "⿻":
            value = decompose(op) or "?"
            return value, value
        if op == "⿻":
            centre, pair = next(tokens, ""), next(tokens, "")
            sides = pair + next(tokens, "") + next(tokens, "") if pair == "⿰" else expressions.get(pair, "")
            if centre not in _CUTS or len(sides) != 3 or sides[0] != "⿰" or sides[1] != sides[2]:
                return "?", "?"
            flank = decompose(sides[1]) or "?"
            top, base = _CUTS[centre]
            return centre + flank * 2, top + flank * 2 + base
        first = next(tokens, "")
        children = [read(first), read(next(tokens, ""))]
        if op in "⿲⿳":
            children.append(read(next(tokens, "")))
        # As in structure.children, inspect the literal radical before flattening.
        if op == "⿺" and first in ("辶", "廴", "辵"):
            children.reverse()
        return tuple("".join(column) for column in zip(*children))

    original, split = read(next(tokens, ""))
    return split if original == parts and "?" not in original and not next(tokens, "") else ""


def bounds(paths):
    xs, ys = zip(*(p for path in paths for p in path))
    return min(xs), min(ys), max(xs), max(ys)


def larger_root(primary, choices, widths, paths, match, enclosed=False):
    """Prefer more strokes at the first difference, with evidence at that position."""
    if not paths or not all(widths.get(r) for r in primary):
        return primary
    best = tuple(widths[r] for r in primary)
    if sum(best) != len(paths):
        return primary
    result = primary
    for other in choices:
        sizes = tuple(widths.get(r, 0) for r in other)
        if not all(sizes) or sum(sizes) != len(paths) or sizes <= best:
            continue
        i = next(i for i, (a, b) in enumerate(zip(primary, other)) if a != b)
        if sizes[i] <= widths[primary[i]]:
            continue
        start = sum(sizes[:i])
        if enclosed and i and primary.startswith("囗"):
            # The shared frame closes after the entire interior.
            start -= 1
        fit = match(paths[start:start + sizes[i]])
        if fit and fit[1] == other[i]:
            result, best = other, sizes
    return result


def enclosure(expr, decompose):
    """Three-sided enclosures keep their outside root, even when closed last."""
    if len(expr) != 3 or expr[0] not in "⿵⿶⿷":
        return ""
    if expr[1] not in {"⿵": "冂冖勹門", "⿶": "凵", "⿷": "匚匸"}[expr[0]]:
        return ""
    inside = decompose(expr[2])
    return expr[1] + inside if inside and "?" not in inside else ""


def sections(parts, paths, widths, grids, dots, enclosed=False):
    """Group strokes in writing order before moving any independent root."""
    if enclosed != parts.startswith("囗"):
        return parts
    if enclosed:
        # The outside is written in two runs. Never consume its strokes as
        # a contiguous prefix, even when the width of 囗 is known.
        if not paths or len(paths) <= 3:
            return parts
        return "囗" + sections(parts[1:], paths[2:-1], widths, grids, dots)
    if not paths or any(not widths.get(root) for root in parts):
        return parts
    sizes = [widths[root] for root in parts]
    if sum(sizes) != len(paths):
        return parts
    original = paths
    result = []
    start = 0
    for root, size in zip(parts, sizes, strict=True):
        if root == "丶":
            start += 1
            continue
        if start:
            result.append(dots(paths[:start]) or "丶" * start)
        result.append(grids.get(root, root))
        paths = paths[start+size:]
        start = 0
    if start:
        result.append(dots(paths) or "丶" * start)
    grouped = "".join(result)
    return visual_order(grouped, original, widths) or grouped


def dot_position(parts, paths, model, signature):
    """Order a separately written final dot against the root directly under it."""
    if (len(parts) != 2 or parts.count("丶") != 1 or not model or len(paths) != len(model) + 1
            or signature(paths[:-1]) != signature(model)):
        return ""
    dot = paths[-1]
    x0, y0, x1, y1 = bounds([dot])
    left, base, right, top = bounds(paths[:-1])
    if (dot[-1][0] <= dot[0][0] or dot[-1][1] >= dot[0][1]
            or 3 * (x1 - x0) > right - left or 3 * (y1 - y0) > top - base):
        return ""
    # A left-hand stem can be higher than the dot. Clip each segment to
    # the dot's horizontal span before computing the upper contour.
    overlaps = covered = False
    for path in paths[:-1]:
        for a, b in zip(path, path[1:]):
            (x, y), (u, v) = (a, b) if a[0] <= b[0] else (b, a)
            if x > x1 or u < x0:
                continue
            overlaps = True
            if u != x:
                slope = (v - y) / (u - x)
                y, v = y + slope * (max(x, x0) - x), y + slope * (min(u, x1) - x)
            # Abstain if any clipped segment touches the dot's box. Its
            # highest point alone would miss a crossing on the lower side.
            if min(y, v) <= y1 and max(y, v) >= y0:
                return ""
            covered |= min(y, v) > y1
    if not overlaps:
        return ""
    root = parts.replace("丶", "")
    return root + "丶" if covered else "丶" + root


def sibling_order(tree, parts, paths, models, signature):
    """Return the checked order, or empty when no sibling span can be verified."""
    if not paths or "?" in parts or len(parts) < 2:
        return ""
    # Elementary strokes need no separate standalone glyph in a regional font.
    basic = {"一": ("h",), "丨": ("v",), "丿": ("p",), "丶": ("n",), "乀": ("n",)}
    expected = {r: signature(models[r]) if r in models else basic.get(r, ()) for r in parts}
    widths = {r: len(pattern) for r, pattern in expected.items()}
    if not all(widths.values()) or sum(widths[r] for r in parts) != len(paths):
        return ""

    offset = 0
    checked = False

    def visit(node):
        nonlocal offset, checked
        if isinstance(node, str):
            end = offset + widths.get(node, 0)
            if end == offset or signature(paths[offset:end]) != expected[node]:
                return None
            offset = end
            return node, node
        if not node or node[0] not in "⿰⿱⿲⿳⿻":
            return None
        start = offset
        children = [visit(c) for c in node[1:]]
        if None in children:
            return None
        raw, ordered = ("".join(group) for group in zip(*children))
        # Never compare a dot with the last root of a neighboring compound.
        if (node[0] == "⿲" or "丶" in node[1:]) and all(isinstance(c, str) for c in node[1:]):
            checked = True
            ordered = visual_order(raw, paths[start:offset], widths, levels=True) or raw
        return raw, ordered

    result = visit(tree)
    return result[1] if checked and result and result[0] == parts else ""


def visual_order(parts, paths, widths, enclosed=False, levels=False):
    """Return a changed order only when every stroke can be accounted for."""
    if not paths or len(parts) < 2 or "?" in parts:
        return ""
    if enclosed:
        # The frame begins before and finishes after the interior. It is a
        # single root, never three independent roots or an interior stroke.
        if parts[0] != "囗" or len(paths) < 4:
            return ""
        inner = visual_order(parts[1:], paths[2:-1], widths, levels=levels)
        return "囗" + inner if inner else ""
    sizes = [widths.get(root, 0) for root in parts]
    if not all(sizes) or sum(sizes) != len(paths):
        return ""
    cells = []
    start = 0
    for root, size in zip(parts, sizes, strict=True):
        cells.append((root, bounds(paths[start:start + size])))
        start += size

    # In a row of three, all roots must overlap vertically and be separate
    # horizontally. Equal tops read left-to-right. A raised root comes first.
    i = 0
    while i + 2 < len(cells):
        group = sorted(cells[i:i + 3], key=lambda pair: pair[1][0])
        a, b, c = (box for _, box in group)
        common = min(a[3], b[3], c[3]) - max(a[1], b[1], c[1])
        if common <= 0 or a[2] > b[0] or b[2] > c[0]:
            i += 1
            continue
        top = max(box[3] for _, box in group)
        slack = (top - min(box[1] for _, box in group)) / 10
        group.sort(key=lambda pair: top - pair[1][3] > slack)
        if levels:
            # Only the lower pair can still occupy distinct levels.
            second, third = (box[3] for _, box in group[1:])
            if third - second > slack:
                group[1], group[2] = group[2], group[1]
        cells[i:i + 3] = group
        i += 3

    # Only move a dot relative to its adjacent root. Never sort the entire
    # glyph by height, which would mix separate left/right compounds.
    for i in range(len(cells) - 1):
        left, right = cells[i:i + 2]
        if (left[0] == "丶") == (right[0] == "丶"):
            continue
        (_, dot), (_, root) = (left, right) if left[0] == "丶" else (right, left)
        above = dot[1] >= root[3]
        below = dot[3] <= root[1]
        inside = root[0] <= dot[0] <= dot[2] <= root[2] and root[1] <= dot[1] <= dot[3] <= root[3]
        if (above and right[0] == "丶") or ((below or inside) and left[0] == "丶"):
            cells[i], cells[i + 1] = right, left
    result = "".join(c for c, _ in cells)
    return result if result != parts else ""
