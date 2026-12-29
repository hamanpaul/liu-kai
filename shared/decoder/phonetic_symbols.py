"""Proposed direct symbol spellings, separate from Zhuyin lookup."""
import unicodedata


def _short(name):
    # The leading comma uses one of the four positions.
    return name if len(name) <= 3 else name[:2] + name[-1]


def pairs():
    """Use Unicode letter names and one ASCII transliteration per letter."""
    # Classical Greek with vowel length dropped. Most letters use the
    # initial of the Unicode name. Both cases share the same spellings.
    greek = {"theta": "th", "upsilon": "y", "phi": "ph", "chi": "ch", "psi": "ps"}
    # Basic Mandarin initials and finals. Spell standalone high vowels
    # with their Pinyin glides and omit the circumflex in ê.
    pinyin = {"eh": "e", "au": "ao", "i": "yi", "u": "wu", "iu": "yu"}
    result = []
    for start, stop in ((0x0391, 0x03AA), (0x03B1, 0x03CA), (0x3105, 0x312A)):
        for cp in range(start, stop):
            char = chr(cp)
            script, _, name = unicodedata.name(char, "").partition(" LETTER ")
            if not name.isalpha():  # Unassigned slot and contextual FINAL SIGMA.
                continue
            name = name.lower()
            latin = pinyin.get(name, name) if script == "BOPOMOFO" else greek.get(name, name[0])
            for stem in dict.fromkeys((_short(name), latin)):
                result.append(("," + stem, char))
    return tuple(result)


def tests():
    assert _short("ab") == "ab" and _short("abc") == "abc" and _short("abcdef") == "abf"
    entries = pairs()
    assert len(entries) == len(set(entries))
    codes = {}
    for code, char in entries:
        assert 2 <= len(code) <= 4 and code.startswith(",")
        assert code.isascii() and code[1:].isalpha() and code.islower()
        codes.setdefault(char, set()).add(code)
    assert len(codes) == 2 * 24 + 37
    assert all(codes[c] == codes[c.lower()] for c in codes if c.isupper())
    assert codes["Θ"] == {",tha", ",th"} and codes["ㄠ"] == {",au", ",ao"}
    assert codes["ㄩ"] == {",iu", ",yu"} and codes["ㄅ"] == {",b"}
