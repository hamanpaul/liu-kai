"""Order independently segmented roots by their occupied regions."""


# A root crossing two matching flanks is read above them, then below.
# These are cuts of primitive shapes, not encodings of the surrounding glyph.
_CUTS = {"木": "十八", "禾": "千八", "大": "一人", "土": "十一",
         "工": "丅一", "王": "干一", "夫": "二人"}


def interleaved(expressions, shape, parts, decompose):
    """Respect a symmetry boundary only if it accounts for the existing roots."""
    if "⿻" not in shape:
        return ""
    tokens = iter(shape)

    def read():
        op = next(tokens, "")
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
        children = [read() for _ in range(3 if op in "⿲⿳" else 2)]
        return tuple("".join(column) for column in zip(*children))

    original, split = read()
    return split if original == parts and "?" not in original and not next(tokens, "") else ""


def bounds(paths):
    xs, ys = zip(*(p for path in paths for p in path))
    return min(xs), min(ys), max(xs), max(ys)


def visual_order(parts, paths, widths, enclosed=False):
    """Return a changed order only when every stroke can be accounted for."""
    if not paths or len(parts) < 2 or "?" in parts:
        return ""
    if enclosed:
        # The frame begins before and finishes after the interior. It is a
        # single root, never three independent roots or an interior stroke.
        if parts[0] != "囗" or len(paths) < 4:
            return ""
        inner = visual_order(parts[1:], paths[2:-1], widths)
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
