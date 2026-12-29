"""Single-code-point kana for the romaji suffixes documented in README.md.

Unicode §18.4 describes the paired syllabaries. Standard Unicode letter
names supply the systematic Japanese spellings, including distinct d-row
spellings used for keyboard input. See the Agency for Cultural Affairs,
Q13, and its romanization guidance for the common Hepburn alternatives.
https://www.unicode.org/versions/Unicode16.0.0/core-spec/chapter-18/
https://www.bunka.go.jp/seisaku/kokugo_nihongo/kokugo_shisaku/pdf/94340701_01.pdf#page=10
https://www.bunka.go.jp/kokugo_nihongo/sisaku/joho/joho/kijun/naikaku/roma/index2.html
"""
import unicodedata


def pairs():
    """Return (code, text) proposals in candidate order, independent of mode."""
    ordinary, small = [], []
    # Retain d-row and w-row spellings so homophones remain distinguishable.
    hepburn = {"si": "shi", "zi": "ji", "ti": "chi", "tu": "tsu", "hu": "fu"}
    for start, suffix in ((0x3041, ","), (0x30A1, ".")):
        # Both contiguous ranges end at the moraic nasal. Omit historic wi/we,
        # digraphs, foreign-sound extensions, punctuation and iteration marks.
        for cp in range(start, start + 0x53):
            char = chr(cp)
            name = unicodedata.name(char).split(" LETTER ")[1]
            syllable = name.removeprefix("SMALL ").lower()
            if name.startswith("SMALL "):
                # Generalize the ordinary-before-small vowel selection exercised
                # by the synthetic LiuEngineTest only within the vowel row.
                if len(syllable) == 1 and syllable in "aiueo":
                    small.append((syllable + suffix, char))
            elif syllable not in ("wi", "we"):
                ordinary.append((syllable + suffix, char))
                if syllable in hepburn:
                    ordinary.append((hepburn[syllable] + suffix, char))
    return tuple(ordinary + small)


def tests():
    """Check the synthetic keyboard contract and symmetry of both scripts."""
    entries = pairs()
    assert len(entries) == len(set(entries))
    grouped = {}
    for key, char in entries:
        assert 2 <= len(key) <= 4 and key[-1] in ",."
        assert key[:-1].isascii() and key[:-1].isalpha() and key[:-1].islower()
        assert len(char) == 1
        grouped.setdefault(key, []).append(char)
    assert grouped["ka,"] == ["か"] and grouped["ka."] == ["カ"]
    assert grouped["a,"] == ["あ", "ぁ"]
    for key, chars in grouped.items():
        assert len(chars) == (2 if len(key) == 2 and key[0] in "aiueo" else 1)
        if key.endswith(","):
            assert grouped[key[:-1] + "."] == [chr(ord(c) + 0x60) for c in chars]
    # 46 basic kana + 25 voiced/semi-voiced forms + five spelling variants.
    assert len(grouped) == 2 * (46 + 25 + 5)
    assert len(entries) == len(grouped) + 2 * 5
