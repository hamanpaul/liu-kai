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


def extended():
    """Additional single-letter proposals to append after the frozen pairs."""
    # General romanization variants (comparison chart, p. 7) and ordinary
    # Japanese keyboard spellings for small, historical and nasal kana.
    # https://www.bunka.go.jp/kokugo_nihongo/sisaku/joho/joho/kijun/naikaku/pdf/94303201_01.pdf
    # https://support.apple.com/en-kz/guide/japanese-input-method/jpim10277/mac
    aliases = {"di": ("ji", "zi"), "du": ("zu",), "wo": ("o",),
               "wi": ("wyi",), "we": ("wye",), "n": ("nn", "xn")}
    frozen = set(pairs())
    extra = []
    # Stop before combining marks, punctuation and digraphs. Katakana
    # includes four additional precomposed voiced letters VA, VI, VE, VO.
    for first, last, suffix in (("ぁ", "ゖ", ","), ("ァ", "ヺ", ".")):
        for cp in range(ord(first), ord(last) + 1):
            char = chr(cp)
            name = unicodedata.name(char).split(" LETTER ")[1]
            syllable = name.removeprefix("SMALL ").lower()
            spellings = [syllable, *aliases.get(syllable, ())]
            if name.startswith("SMALL "):
                # Extend the vowel-row shared selection to all small letters.
                spellings.extend(("x" + syllable, "l" + syllable))
                if syllable == "tu":
                    spellings.append("tsu")
            for spelling in spellings:
                entry = (spelling + suffix, char)
                if 1 <= len(spelling) <= 3 and entry not in frozen:
                    extra.append(entry)
    return tuple(extra)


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

    extra = extended()
    assert len(extra) == len(set(extra)) and set(entries).isdisjoint(extra)
    for key, char in extra:
        assert 2 <= len(key) <= 4 and key[-1] in ",." and len(char) == 1
        assert key[:-1].isascii() and key[:-1].isalpha() and key[:-1].islower()
        grouped.setdefault(key, []).append(char)
        if key.endswith(","):
            assert (key[:-1] + ".", chr(ord(char) + 0x60)) in extra
    assert grouped["ya,"] == ["や", "ゃ"] and grouped["ka."] == ["カ", "ヵ"]
    assert grouped["tu,"] == grouped["tsu,"] == ["つ", "っ"]
    assert grouped["xtu."] == grouped["ltu."] == ["ッ"]
    assert grouped["wi,"] == grouped["wyi,"] == ["ゐ"]
    assert grouped["nn."] == grouped["xn."] == ["ン"]
    assert grouped["ji,"] == grouped["zi,"] == ["じ", "ぢ"]
    assert grouped["zu."] == ["ズ", "ヅ"]
    for vowel in "aiueo":
        base = grouped[("u" if vowel == "u" else "w" + vowel) + "."][0]
        assert grouped["v" + vowel + "."] == [unicodedata.normalize("NFC", base + "\u3099")]
