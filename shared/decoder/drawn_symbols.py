"""Stroke hypotheses for Unicode box drawings and plain arrows.

https://tdtb.org/nvda-blog/99 describes the introducer, four line
directions and arrow root. The composition below is experimental.
"""
import unicodedata


def _lines(description):
    words = set(description.split())
    if "DASH" in words or "ARC" in words:
        return ""
    if "DIAGONAL" in words:
        return "pn" if "CROSS" in words else "p" if "RIGHT TO LOWER LEFT" in description else "n"
    # Count an axis once even if the description names its opposite arms.
    # A mixed single/double junction has one width per arm group.
    axes = {}
    for group in description.split(" AND "):
        terms = set(group.split())
        width = 2 if "DOUBLE" in (terms if "SINGLE" in words else words) else 1
        if terms & {"HORIZONTAL", "LEFT", "RIGHT"}:
            axes["e"] = width
        if terms & {"VERTICAL", "UP", "DOWN"}:
            axes["i"] = width
    return "".join(key * axes.get(key, 0) for key in "ei")


def _arrow(name):
    direction, _, kind = name.partition(" ")
    if kind not in ("ARROW", "DOUBLE ARROW"):
        return ""
    if direction in ("UPWARDS", "DOWNWARDS"):
        shaft = "i"
    elif direction in ("LEFTWARDS", "RIGHTWARDS"):
        shaft = "e"
    else:
        return ""
    shaft *= 2 if kind.startswith("DOUBLE") else 1
    return "z" + shaft if direction in ("UPWARDS", "LEFTWARDS") else shaft + "z"


def pairs():
    for cp in range(0x2190, 0x2200):
        code = _arrow(unicodedata.name(chr(cp), ""))
        if code:
            yield "," + code, chr(cp)
    for cp in range(0x2500, 0x2580):
        name = unicodedata.name(chr(cp), "")
        if name.startswith("BOX DRAWINGS "):
            code = _lines(name)
            if code:
                yield "," + (code if len(code) <= 3 else code[:2] + code[-1]), chr(cp)


def tests():
    codes = {c: k for k, c in pairs()}
    assert codes["─"] == ",e" and codes["║"] == ",ii"
    assert codes["╪"] == ",eei" and codes["╫"] == ",eii"
    assert codes["╱"] == ",p" and codes["╲"] == ",n"
    assert codes["→"] == ",ez" and codes["⇐"] == ",zee"
    assert codes["↑"] == ",zi" and codes["⇓"] == ",iiz"
    assert "╯" not in codes and "┄" not in codes and "↔" not in codes
