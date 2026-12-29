"""Independent symbol proposals from Unicode compatibility decompositions.

https://tdtb.org/nvda-blog/99 describes the comma introducer and ordinary
root logic. The shape choices below are hypotheses for the blind generator.
No punctuation menu, candidate order or mode switch is inferred here.
"""
import unicodedata


def _shape(char):
    # Inspect only the direct decomposition. NFKC would erase the enclosure.
    kind, _, sequence = unicodedata.decomposition(char).partition(" ")
    if kind not in ("<wide>", "<circle>", "<compat>"):
        return None
    text = "".join(chr(int(token, 16)) for token in sequence.split())
    if kind == "<wide>":
        return "", text, ""
    if kind == "<circle>":
        return "o", text, ""
    # Approximate paired parentheses by the two available bracket keys.
    # Numbered list markers retain the visible stop or comma.
    if text.startswith("(") and text.endswith(")"):
        return "[", text[1:-1], "]"
    if text.endswith((".", ",")) and text[:-1].isascii() and text[:-1].isdigit():
        return "", text[:-1], text[-1]
    return None


def _body(text, primary, digits):
    if text.isascii() and text.isdigit():
        # Use a single number root through ten, then read printed decimal digits.
        value = int(text)
        numbers = (value,) if value <= 10 else tuple(map(int, text))
        roots = [digits.get(n, "") for n in numbers]
        return "".join(roots) if all(len(r) == 1 for r in roots) else ""
    if len(text) == 1:
        # A case-insensitive alphabet gives both cases the same spelling.
        if text.isascii() and text.isalpha():
            return text.lower()
        if unicodedata.name(text, "").startswith("CJK UNIFIED IDEOGRAPH-"):
            return primary.get(text, "")
    return ""


def pairs(primary, digits):
    """Return one (code, symbol) at most per scalar, in fixed block order."""
    result = []
    # Fullwidth forms, enclosed alphanumerics, enclosed CJK, and supplements.
    for start, stop in ((0xFF01, 0xFF5F), (0x2460, 0x2500), (0x3200, 0x3300),
                        (0x1F100, 0x1F200), (0x1F200, 0x1F300)):
        for cp in range(start, stop):
            char = chr(cp)
            shape = _shape(char)
            if shape is None:
                continue
            left, text, right = shape
            stem = _body(text, primary, digits)
            if not (stem.isascii() and stem.isalpha() and stem.islower()):
                continue
            # Count the introducer and enclosure in the ordinary four-key limit.
            code = "," + left + stem + right
            result.append((code if len(code) <= 4 else code[:3] + code[-1], char))
    return tuple(result)


def tests():
    """Synthetic number roots and a made-up Han spelling, independent of any IME."""
    digits = {n: chr(ord("a") + n) for n in range(11)}
    entries = pairs({"一": "kxwj"}, digits)
    by_char = {char: code for code, char in entries}
    assert isinstance(entries, tuple) and len(entries) == len(by_char)
    for code, char in entries:
        assert len(char) == 1 and 2 <= len(code) <= 4 and code.startswith(",")
        assert set(code) <= set("abcdefghijklmnopqrstuvwxyz,.'[]")
    assert by_char["Ｃ"] == by_char["ｃ"] == ",c"
    assert by_char["１"] == ",b" and by_char["①"] == ",ob"
    assert by_char["⑩"] == ",ok" and by_char["⑪"] == ",obb"
    assert by_char["⑴"] == ",[b]" and by_char["⒈"] == ",b."
    assert by_char[unicodedata.lookup("DIGIT ONE COMMA")] == ",b,"
    assert by_char["㊀"] == ",okj" and by_char["㈠"] == ",[k]"
    assert "㊁" not in by_char and "！" not in by_char
    missing = {char for _, char in pairs({"一": "k?"}, {1: "b"})}
    assert "㊀" not in missing and "⑩" not in missing and "⑫" not in missing
