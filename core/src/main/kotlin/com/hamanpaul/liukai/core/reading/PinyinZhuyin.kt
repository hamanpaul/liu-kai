package com.hamanpaul.liukai.core.reading

/** 帶聲調符號的漢語拼音（Unihan kMandarin 格式）轉注音符號；無法轉換時回傳 null。 */
object PinyinZhuyin {
    /** 依序為一到四聲；每聲的字元與 [TONE_BASES] 對齊。 */
    private val TONED = listOf("āēīōūǖ", "áéíóúǘńḿ", "ǎěǐǒǔǚň", "àèìòùǜǹ")
    private const val TONE_BASES = "aeiouünm"
    private val TONE_MARKS = listOf("", "ˊ", "ˇ", "ˋ")

    private val INITIALS = listOf(
        "zh" to "ㄓ", "ch" to "ㄔ", "sh" to "ㄕ",
        "b" to "ㄅ", "p" to "ㄆ", "m" to "ㄇ", "f" to "ㄈ", "d" to "ㄉ", "t" to "ㄊ", "n" to "ㄋ", "l" to "ㄌ",
        "g" to "ㄍ", "k" to "ㄎ", "h" to "ㄏ", "j" to "ㄐ", "q" to "ㄑ", "x" to "ㄒ", "r" to "ㄖ",
        "z" to "ㄗ", "c" to "ㄘ", "s" to "ㄙ",
    )

    private val FINALS = mapOf(
        "a" to "ㄚ", "o" to "ㄛ", "e" to "ㄜ", "ê" to "ㄝ", "ai" to "ㄞ", "ei" to "ㄟ", "ao" to "ㄠ", "ou" to "ㄡ",
        "an" to "ㄢ", "en" to "ㄣ", "ang" to "ㄤ", "eng" to "ㄥ", "er" to "ㄦ", "ong" to "ㄨㄥ",
        "i" to "ㄧ", "ia" to "ㄧㄚ", "io" to "ㄧㄛ", "ie" to "ㄧㄝ", "iai" to "ㄧㄞ", "iao" to "ㄧㄠ", "iu" to "ㄧㄡ",
        "ian" to "ㄧㄢ", "in" to "ㄧㄣ", "iang" to "ㄧㄤ", "ing" to "ㄧㄥ", "iong" to "ㄩㄥ",
        "u" to "ㄨ", "ua" to "ㄨㄚ", "uo" to "ㄨㄛ", "uai" to "ㄨㄞ", "ui" to "ㄨㄟ", "uan" to "ㄨㄢ", "un" to "ㄨㄣ",
        "uang" to "ㄨㄤ", "ueng" to "ㄨㄥ",
        "ü" to "ㄩ", "üe" to "ㄩㄝ", "üan" to "ㄩㄢ", "ün" to "ㄩㄣ",
    )

    private val Y_W = mapOf(
        "yi" to "i", "ya" to "ia", "yo" to "io", "ye" to "ie", "yai" to "iai", "yao" to "iao", "you" to "iu",
        "yan" to "ian", "yin" to "in", "yang" to "iang", "ying" to "ing", "yong" to "iong",
        "yu" to "ü", "yue" to "üe", "yuan" to "üan", "yun" to "ün",
        "wu" to "u", "wa" to "ua", "wo" to "uo", "wai" to "uai", "wei" to "ui", "wan" to "uan", "wen" to "un",
        "wang" to "uang", "weng" to "ueng",
    )

    /** 這些聲母後的 i 是空韻，不寫注音。 */
    private val SYLLABIC_INITIALS = setOf("zh", "ch", "sh", "r", "z", "c", "s")

    fun convert(pinyin: String): String? {
        var tone = -1
        val base = buildString {
            for (c in pinyin.lowercase().trim()) {
                val row = TONED.indexOfFirst { c in it }
                if (row >= 0) tone = row
                append(if (row >= 0) TONE_BASES[TONED[row].indexOf(c)] else c)
            }
        }.replace("u:", "ü").replace('v', 'ü')
        val body = when (base) {
            "n" -> "ㄣ"
            "m" -> "ㄇ"
            "ng" -> "ㄫ"
            else -> syllable(base) ?: return null
        }
        return if (tone < 0) "˙$body" else body + TONE_MARKS[tone]
    }

    private fun syllable(base: String): String? {
        Y_W[base]?.let { return FINALS[it] }
        val (initial, glyph) = INITIALS.firstOrNull { base.startsWith(it.first) } ?: return FINALS[base]
        val rest = base.removePrefix(initial)
        if (rest == "i" && initial in SYLLABIC_INITIALS) return glyph
        val umlaut = initial in "jqx" && rest.startsWith("u")
        return FINALS[if (umlaut) "ü" + rest.drop(1) else rest]?.let { glyph + it }
    }
}
