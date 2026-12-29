"""Recognize complete root subtrees within one region's public IDS."""
from functools import lru_cache


def parse(text):
    tokens = iter(text)

    def node(depth):
        token = next(tokens)
        if depth > 24 or token in "⿼⿽⿾⿿㇯&;？" or token.isascii():
            raise ValueError
        if "⿰" <= token <= "⿻":
            arity = 3 if token in "⿲⿳" else 2
            return (token, *[node(depth + 1) for _ in range(arity)])
        return token

    try:
        tree = node(0)
        return tree if next(tokens, None) is None else None
    except (StopIteration, ValueError):
        return None


def children(tree):
    op, *items = tree
    if op == "⿺" and items[0] in ("辶", "廴", "辵"):
        items.reverse()
    return items


def regional(form, parts, expressions, flatten, mainland):
    """Apply local variants only when every component agrees with the root stream."""
    if "?" in parts or not ("凵" in parts or
            mainland and (any(c in parts for c in "鱼鸟马") or "勹一" in parts)):
        return parts, parts

    def visit(item, path):
        if isinstance(item, str):
            original = parts if not path else flatten(item) or "?"
            if mainland and item in "鱼鸟马乌":
                # Only a complete simplified component can denote compressed 灬.
                # 乌 already has a separate horizontal in the primitive stream.
                if item == "乌" and original.endswith("一"):
                    return original, original[:-1] + "灬", original[:-1] + "灬"
                if item != "乌" and original == item:
                    return original, item + "灬", item + "灬"
            if item in path or len(path) >= 16 or original == item:
                return (original,) * 3
            branch = parse(expressions.get(item, ""))
            if isinstance(branch, tuple):
                result = visit(branch, path + (item,))
                if result[0] == original:
                    return result
            return (original,) * 3

        streams = [visit(child, path) for child in children(item)]
        raw, fire, ordered = zip(*streams)
        if item[0] == "⿶" and item[1] == "凵" and ordered[0] == "凵":
            ordered = ordered[::-1]
        return "".join(raw), "".join(fire), "".join(ordered)

    return visit(form, ())[1:]


def completion(before, after, last, ends):
    return last if before[-1] == after[-1] else ends.get(after[-1], "?")


def _tree_lookup(expressions):
    @lru_cache(None)
    def tree(char):
        return parse(expressions.get(char, ""))

    return tree


def short_reader(expressions, roots, fallback, endings):
    """Keep short readings that share keys but need distinct final strokes."""
    @lru_cache(None)
    def trees(char):
        return tuple(dict.fromkeys(tree for expr in expressions.get(char, ())
                                   if (tree := parse(expr)) and tree != char))

    def expand(char, room, path):
        if not isinstance(char, str) or char in path or "①" <= char <= "⑳":
            return ()
        if char in roots:
            return (char,)
        if len(path) >= 16:
            return ()
        shapes = trees(char)
        if not shapes:
            parts = fallback.get(char, "")
            return (parts,) if 0 < len(parts) <= room and all(r in roots for r in parts) else ()
        path += (char,)
        found = {}
        for tree in shapes:
            if isinstance(tree, str):
                options = expand(tree, room, path)
            elif room == 2 and len(tree) == 3:
                # A binary split spends both slots. Never truncate a longer
                # child to make it look eligible for a supplementary stroke.
                left, right = children(tree)
                first, last = expand(left, 1, path), expand(right, 1, path)
                options = (a + b for a in first for b in last)
            else:
                continue
            for parts in options:
                keys = "".join(roots[r] for r in parts)
                # Keep an unknown ending for a possible left child. It must
                # not consume a slot needed by a known ending.
                group = found.setdefault(keys, {})
                tail = endings.get(parts[-1]) or "?"
                if len(group) < 3 + ("?" in group):
                    group.setdefault(tail, parts)
        return tuple(parts for group in found.values() for parts in group.values())

    def read(char):
        groups = {}
        for parts in expand(char, 2, ()):
            tail = endings.get(parts[-1])
            if tail and tail != "?":
                keys = "".join(roots[r] for r in parts)
                groups.setdefault(keys, []).append(parts)
        return next((tuple(group) for group in groups.values() if len(group) > 1), ())

    return read


def short_tests():
    roots = dict(木="t", 心="h", 手="h", 忄="h", 禾="h", 乎="h", 口="o", 辶="w")
    ends = dict(心="a", 忄="a", 手="j", 禾="n", 乎="?", 口="o", 辶="n")
    forms = {"甲": ("⿰木心", "⿰木忄", "⿰木口", "⿰木乎", "⿰木手"),
             "乙": ("心", "手", "禾", "乎"), "丙": ("⿰木乙",),
             "丁": ("⿰木心", "⿰木乎", "⿰木口"), "戊": ("⿰木心", "⿰木己"),
             "庚": ("⿰木心", "⿲木手口", "⿰木⿱手口", "⿰木辛"),
             "壬": ("癸", "心"), "癸": ("壬",), "手": ("心", "禾"),
             "子": ("⿺辶心", "⿺辶手")}
    read = short_reader(forms, roots, {"己": "手", "辛": "手口"}, ends)
    assert read("甲") == ("木心", "木手")
    assert read("乙") == ("心", "手", "禾") and read("丙") == ("木心", "木手", "木禾")
    assert read("戊") == ("木心", "木手")
    assert all(read(c) == () for c in "丁庚壬癸手子丑")


def shortcut_reader(expressions, roots, fallback, abbreviations):
    """Emit untruncated keys only when a named IDS component was shortened."""
    tree = _tree_lookup(expressions)

    def read(char):
        shortened = False

        def visit(item, path):
            nonlocal shortened
            if isinstance(item, str):
                if item in path or "①" <= item <= "⑳":
                    return "?"
                if path and item in abbreviations:
                    shortened = True
                    return abbreviations[item]
                if item in roots:
                    return roots[item]
                if len(path) >= 16:
                    return "?"
                shape = tree(item)
                if not isinstance(shape, tuple):
                    return "".join(roots.get(r, "?") for r in (fallback.get(item) or "?"))
                path += (item,)
                item = shape
            return "".join(visit(child, path) for child in children(item))

        keys = visit(char, ())
        return keys if shortened else ""

    return read


def analyzer(expressions, roots, fallback):
    tree = _tree_lookup(expressions)
    # Match the operator and all its ordered children before applying writing
    # order. Identical leaves alone do not distinguish stacks from columns.
    index = {}
    for root in roots:
        shape = tree(root)
        if isinstance(shape, tuple) and not any("①" <= c <= "⑳" for c in expressions[root]):
            index[shape] = None if shape in index else root

    def read(char):
        def visit(item, fold, recursive, path):
            if isinstance(item, str):
                if item in roots:
                    return item
                if item in path or len(path) >= 16 or "①" <= item <= "⑳":
                    return "?"
                shape = tree(item)
                if (path and not recursive) or not isinstance(shape, tuple):
                    return fallback.get(item) or "?"
                path += (item,)
                item = shape
            if fold and index.get(item):
                return index[item]
            return "".join(visit(child, fold, recursive, path) for child in children(item))

        return tuple(visit(char, fold, deep, ()) for fold, deep in
                     ((False, False), (True, False), (True, True)))

    return read


def maximal_reader(local, roots, fallback, widths, *, unique_roots=False, parse_tree=parse):
    """Prefer intact roots, then larger roots at the first differing position."""
    axes = {"⿰": "⿰", "⿲": "⿰", "⿱": "⿱", "⿳": "⿱"}

    @lru_cache(None)
    def trees(char):
        return tuple(dict.fromkeys(tree for expr in local.get(char, ())
                                   if not any("①" <= c <= "⑳" for c in expr)
                                   and (tree := parse_tree(expr)) and tree != char))

    @lru_cache(None)
    def signature(item, depth=12):
        # Open an unambiguous name only for comparison. Never use its
        # expanded leaves as a substitute for the named root in the output.
        if isinstance(item, str):
            forms = trees(item)
            if len(forms) != 1:
                return item
            return signature(forms[0], depth - 1) if depth else None
        op = axes.get(item[0], item[0])
        parts = []
        for child in item[1:]:
            shape = signature(child, depth)
            if shape is None:
                return None
            if op in axes and isinstance(shape, tuple) and shape[0] == op:
                parts.extend(shape[1:])
            else:
                parts.append(shape)
        return (op, *parts)

    index = {}
    for root in roots:
        for tree in trees(root):
            shape = signature(tree)
            if isinstance(shape, tuple) and index.setdefault(shape, root) != root:
                index[shape] = None

    def prefer(options):
        if unique_roots:
            choices = tuple(dict.fromkeys(options))
            if not choices:
                return ()
            if any(parts is None or not parts or any(widths.get(r, 0) <= 0 for r in parts)
                   for parts in choices):
                return None
            best = choose_largest(choices[0], choices[1:], widths)
            # A tie returns the caller's original stream. Every other base
            # must independently select the same winner before it is unique.
            return (best,) if all(choose_largest(other, (best,), widths) == best
                                 for other in choices) else None
        best, kept, unranked = (), {}, {}
        for parts in options:
            keys = "".join(roots[r] for r in parts)
            rank = tuple(widths.get(r, 0) for r in parts)
            if not all(rank):
                # Unknown stroke counts cannot defeat a measured alternative.
                if len(unranked) < 3:
                    unranked.setdefault(keys, parts)
                continue
            if rank > best:
                best, kept = rank, {}
            if rank == best and len(kept) < 3:
                kept.setdefault(keys, parts)
        for keys, parts in unranked.items():
            kept.setdefault(keys, parts)
        return tuple(kept.values())[:3]

    def join(items, path):
        # Bound ties after each child, before combining with the next.
        options = ("",)
        for child in items:
            suffixes = visit(child, path)
            if not suffixes:
                return suffixes
            options = prefer(a + b for a in options for b in suffixes)
            if options is None:
                return None
        return options

    @lru_cache(8192)
    def visit(item, path):
        if isinstance(item, str):
            if item in path or "①" <= item <= "⑳":
                return ()
            if item in roots:
                return (item,)
            if len(path) >= 12:
                return ()
            forms = trees(item)
            if not forms:
                parts = fallback.get(item, "")
                if any(expr != item for expr in local.get(item, ())):
                    return ()
                return (parts,) if parts and all(r in roots for r in parts) else ()
            results = (visit(tree, path + (item,)) for tree in forms)
            return prefer(seq for result in results for seq in ((None,) if result is None else result))

        root = index.get(signature(item))
        if root:
            return (root,)
        items = children(item)
        options = join(items, path)
        if options is None:
            return None
        if item[0] in "⿲⿳":
            # Only the two adjacent pairs are legal in a three-part row or stack.
            for i in (0, 1):
                pair = (axes[item[0]], *items[i:i + 2])
                root = index.get(signature(pair))
                if root:
                    joined = join([*items[:i], root, *items[i + 2:]], path)
                    if joined is None:
                        return None
                    options += joined
            return prefer(options)
        return options

    def read(char):
        result = visit(char, ())
        return (prefer(result) if unique_roots and result else result) or ()

    return read


def fills_gap(form, parts, choice, local, widths):
    """Prove a single missing span using the literal roots of one local IDS."""
    if parts.count("?") != 1 or len(choice) < len(parts) or "?" in choice or form in choice:
        return False
    before, after = parts.split("?")
    if not choice.startswith(before) or not choice.endswith(after):
        return False
    forms = local.get(form, ())
    if len(forms) != 1 or any("①" <= c <= "⑳" for c in forms[0]):
        return False
    tree = parse(forms[0])
    if not isinstance(tree, tuple):
        return False

    # Open anonymous groups only. Expanding a named component could split
    # an intact root or silently import a fallback from another region.
    def leaves(node):
        if isinstance(node, str):
            return node
        return "".join(leaves(child) for child in children(node))

    sizes = [widths.get(root, 0) for root in choice]
    return leaves(tree) == choice and all(n > 0 for n in sizes) and sum(sizes) == widths.get(form)


def covers_roots(parts, proposed, expansions, *, widths=None):
    """Each merged root must expand to the very next whole input roots."""
    if not parts or not proposed or "?" in parts + proposed or len(proposed) >= len(parts):
        return False
    offset = 0

    def consume(item, path):
        nonlocal offset
        if isinstance(item, str):
            if item in path or len(path) >= 12 or "①" <= item <= "⑳" or offset >= len(parts):
                return False
            if item == parts[offset]:
                offset += 1
                return True
            forms = set(expansions.get(item, ()))
            if len(forms) != 1:
                return False
            tree = parse(forms.pop())
            return tree is not None and consume(tree, path + (item,))
        return all(consume(child, path) for child in children(item))

    for root in proposed:
        start = offset
        if not consume(root, ()):
            return False
        if widths is not None:
            # Equal totals for the glyph can hide two opposite boundary errors.
            span = [widths.get(r, 0) for r in parts[start:offset]]
            if any(n <= 0 for n in span) or sum(span) != widths.get(root):
                return False
    return offset == len(parts)


def choose_largest(parts, candidates, widths):
    """Choose a uniquely larger root stream without changing its stroke total."""
    options = set(candidates)

    def known(sequence):
        return bool(sequence) and "?" not in sequence and all(widths.get(r, 0) > 0 for r in sequence)

    if "?" in parts:
        complete = {sequence for sequence in options if known(sequence)}
        return next(iter(complete)) if len(complete) == 1 else parts
    if not known(parts) or any(not known(sequence) for sequence in options):
        return parts
    total = sum(widths[r] for r in parts)
    options = {sequence for sequence in options if sum(widths[r] for r in sequence) == total} | {parts}

    def larger(left, right):
        # Equal-width but differently named roots are a tie at this boundary.
        return next((widths[a] > widths[b] for a, b in zip(left, right) if a != b), False)

    winners = [sequence for sequence in options
               if all(sequence == other or larger(sequence, other) for other in options)]
    return winners[0] if len(winners) == 1 else parts


def special_enclosure(local, roots, fallback):
    """Read above a 戈-like enclosure first, then its wall and lower corner."""
    @lru_cache(None)
    def forms(char):
        return tuple(dict.fromkeys(parse(s) for s in local.get(char, ()) if s != char))

    # Each result carries the stream, whether a boundary was used, and
    # whether this subtree can still enclose a lower corner.
    @lru_cache(4096)
    def visit(item, path):
        if item is None:
            return None
        if isinstance(item, str):
            if item in path or len(path) >= 12 or "①" <= item <= "⑳":
                return None
            if item in roots:
                return item, False, item == "𭠍"
            if item == "戈":
                return "丶𭠍", False, True
            options = forms(item)
            if not options:
                raw = fallback.get(item)
                return (raw, False, False) if raw else None
            results = {visit(tree, path + (item,)) for tree in options}
            if len(results) != 1 or None in results:
                return None
            stream, used, wall = results.pop()
            if not used and not wall:
                stream = fallback.get(item) or stream
            return stream, used, wall

        if item == ("⿺", "𭠍", "丶"):
            return "丶𭠍", False, True
        parts = [visit(child, path) for child in children(item)]
        if None in parts:
            return None
        if parts[0][2] and item[0] == "⿶":
            return parts[1][0] + parts[0][0], True, True
        if parts[0][2] and item[0] == "⿹":
            return parts[0][0] + parts[1][0], True, False
        return "".join(p[0] for p in parts), any(p[1] for p in parts), False

    def read(form):
        result = visit(form, ())
        if result and result[1] and all(r in roots for r in result[0]):
            return result[0]
        return ""

    return read


def sibling_tree(expr):
    """Give three anonymous siblings the same boundaries under either bracketing."""
    def group(node):
        if not isinstance(node, tuple):
            return node
        op = node[0]
        children = tuple(group(c) for c in node[1:])
        if op in "⿰⿱":
            items = tuple(part for c in children for part in
                          (c[1:] if isinstance(c, tuple) and c[0] == op else (c,)))
            if len(items) == 3:
                return ("⿲" if op == "⿰" else "⿳", *items)
        return (op, *children)

    return group(parse(expr))


def independent_sections(local, roots, projections):
    """Keep complete section boundaries, including opaque IDS leaves.

    Shape representatives are used for the mirrored three-sided frame (匚),
    the folded upper part of 彑 (夕) and the level-topped 禾. These are
    component identities, not terminal strokes or final key sequences.
    """
    cuts = dict(projections)
    for leaf, parts in (("己", "匚乚"), ("疋", "乛龰"), ("彑", "夕一"), ("年", "𠂉㐄")):
        if local.get(leaf) == (leaf,) and all(c in roots for c in parts):
            cuts[leaf] = parts
    # The horizontal following 人 belongs to the lower section. Only
    # the complete vertical arrangement licenses moving that boundary.
    # Match it after larger-root selection, including when it has a name.
    if "人" in roots and "禾" in roots:
        cuts[("⿱", "亼", "朩")] = "人禾"
    return cuts


def dot_sections(local, roots, fallback, paths, signature, optics, read, sections):
    """Verify the whole local two-root component before reusing its dot order."""
    orders = {}
    for c, strokes in paths.items():
        raw = fallback.get(c, "")
        if c in roots or len(raw) != 2 or raw.count("丶") != 1 or not all(p in roots for p in raw):
            continue
        forms = local.get(c, ())
        if len(forms) != 1:
            continue
        tree = parse(forms[0])
        if tree != c and (not isinstance(tree, tuple) or tree[1:] not in (tuple(raw), tuple(reversed(raw)))):
            continue
        model = paths.get(raw.replace("丶", ""))
        order = optics.dot_position(raw, strokes, model, signature)
        if order and read(c, sections) == raw:
            orders[c] = order
    return orders


def fish_sections(local, roots, fallback, read, sections):
    """The hooked field is a single U shape. Keep any following dots separate."""
    if "月" not in roots:
        return {}
    body = ("⿱", "𠂊", "田")
    groups = {body: "月"}
    if "灬" in roots:
        groups[("⿳", "𠂊", "田", "灬")] = "月灬"
    # An older expansion uses the alternate hook 勹. Require the complete
    # local arrangement and the original stream, never a substring match.
    for c, forms in local.items():
        if c in roots or forms not in (("⿱𠂊田",), ("⿳𠂊田灬",)):
            continue
        shape = parse(forms[0])
        raw = fallback.get(c, "")
        if shape in groups and raw in ("𠂊" + forms[0][2:], "勹" + forms[0][2:]) and read(c, sections) == raw:
            groups[c] = groups[shape]
    return groups


def section_reader(single, roots, flatten, cuts, clusters):
    """Account for the entire original subtree before splitting its stems."""
    compact = {parse(expr): parts for expr, parts in clusters.items()}

    @lru_cache(8192)
    def tree(c):
        return parse(single.get(c, ""))

    def visit(node, path, sections):
        # Return both the source and revised root stream. Never replace a
        # matching substring across neighboring components.
        if isinstance(node, str):
            raw = flatten(node)
            if sections and node in sections and raw:
                return raw, sections[node]
            if node not in roots and node not in path and len(path) < 12 and tree(node):
                before, after = visit(tree(node), path + (node,), sections)
                if before and (not raw or raw == before):
                    return before, after
            return (raw or "?",) * 2
        if not node:
            return "?", "?"
        if node in compact:
            return (compact[node],) * 2
        if node[0] == "⿻":
            centre, pair = node[1:]
            sides = tree(pair) if isinstance(pair, str) else pair
            if centre not in cuts or not isinstance(sides, tuple) or sides[0] != "⿰":
                return "?", "?"
            left, right = sides[1:]
            if left == right:
                before, after = visit(left, path, sections)
                before, after = before * 2, after * 2
            elif pair == "北" and (left, right) == ("③", "匕") and flatten(pair) == "爿匕":
                # The opposed hooks are a mirrored pair only in this named
                # component. A free-standing stroke count has no root identity.
                before, after = "爿匕", "匕匕"
            else:
                return "?", "?"
            top, bottom = cuts[centre]
            return centre + before, top + after + bottom
        children_parts = [visit(child, path, sections) for child in children(node)]
        before, after = ("".join(seq) for seq in zip(*children_parts))
        return before, sections.get(node, after) if sections else after

    def split(form, parts, sections):
        if "?" in parts or len(parts) < (2 if sections else 3):
            return ""
        before, after = visit(tree(form), (form,), sections)
        return after if before == parts and before != after else ""

    return split


def primary_reader(local, roots, fallback, widths, paths, signature, optics, clusters=None):
    """Decide one root stream per written form, before assigning any keys."""
    special = special_enclosure(local, roots, fallback)
    largest = maximal_reader(local, roots, fallback, widths, unique_roots=True, parse_tree=sibling_tree)
    single = {c: forms[0] for c, forms in local.items() if len(forms) == 1}

    def flatten(c):
        return c if c in roots else fallback.get(c, "")

    split_sections = section_reader(single, roots, flatten, optics.STEM_CUTS, clusters or {})

    def read(form, sections=None):
        if sections and form in sections and all(c in roots for c in sections[form]):
            return sections[form]
        if form in roots:
            return form
        angled = special(form)
        if angled:
            return angled
        parts = flatten(form) or "?"
        choice = choose_largest(parts, largest(form), widths)
        if choice != parts and (fills_gap(form, parts, choice, local, widths)
                                or covers_roots(parts, choice, local, widths=widths)):
            parts = choice

        expr = single.get(form)
        if not expr:
            return parts
        split = split_sections(form, parts, sections)
        if not split and "?" in parts:
            split = optics.enclosure(expr, flatten)
        if split and all(c in roots for c in split):
            return split
        if form in paths:
            ordered = optics.sibling_order(sibling_tree(expr), parts, paths[form], paths, signature)
            if ordered:
                return ordered
        return parts

    return read


def special_tests():
    roots = dict.fromkeys("木口十耳丶𭠍辶", "a")
    local = {"甲": ("⿶戈十",), "乙": ("⿹甲木",), "丙": ("⿰耳乙",),
             "丁": ("⿹⿶𭠍十木",), "戊": ("⿹⿺𭠍丶口",), "己": ("⿺辶丙",),
             "庚": ("⿹戈口", "⿹戈木"), "辛": ("⿹戈辛",), "壬": ("⿹戈①",),
             "癸": ("⿰耳戈",), "口": ("⿹戈十",), "子": ("⿹戈丑",)}
    read = special_enclosure(local, roots, {"丑": "木口"})
    assert read("甲") == "十丶𭠍" and read("乙") == "十丶𭠍木"
    assert read("丙") == "耳十丶𭠍木" and read("己") == "耳十丶𭠍木辶"
    assert read("丁") == "十𭠍木" and read("戊") == "丶𭠍口"
    assert read("子") == "丶𭠍木口"
    assert not any(map(read, "庚辛壬癸口"))
