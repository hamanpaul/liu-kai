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
