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


def analyzer(expressions, roots, fallback):
    @lru_cache(None)
    def tree(char):
        return parse(expressions.get(char, ""))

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
            op, *children = item
            if op == "⿺" and children[0] in ("辶", "廴", "辵"):
                children.reverse()
            return "".join(visit(child, fold, recursive, path) for child in children)

        return tuple(visit(char, fold, deep, ()) for fold, deep in
                     ((False, False), (True, False), (True, True)))

    return read
