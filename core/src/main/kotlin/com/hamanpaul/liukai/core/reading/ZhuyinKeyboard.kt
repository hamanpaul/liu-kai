package com.hamanpaul.liukai.core.reading

/** A Zhuyin symbol produced by a physical key on the standard Taiwanese layout. */
data class ZhuyinKey(val physicalKey: Char, val glyph: String, internal val category: Int)

/** Physical-key mapping and reading composition shared by input routing and the soft keyboard. */
object ZhuyinKeyboard {
    private const val INITIAL = 0
    private const val MEDIAL = 1
    private const val FINAL = 2
    private const val TONE = 3

    /** All physical symbols and tone keys from the pinned Windows layout; ㄦ is edited in the initial-class slot. */
    val layout: List<ZhuyinKey> = keys(INITIAL, "1qaz2wsxedcrfv5tgbyhn", "ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ") +
        keys(MEDIAL, "ujm", "ㄧㄨㄩ") + keys(FINAL, "8ik,9ol.0p;/", "ㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥ") +
        keys(INITIAL, "-", "ㄦ") + keys(TONE, "6347", "ˊˇˋ˙")

    private val byKey = layout.associateBy { it.physicalKey }

    private fun keys(category: Int, physicalKeys: String, glyphs: String) =
        physicalKeys.zip(glyphs) { key, glyph -> ZhuyinKey(key, glyph.toString(), category) }

    private fun find(key: Char): ZhuyinKey? = byKey[key.lowercaseChar()]

    fun glyphForKey(key: Char): String? = if (key == ' ') "ˉ" else find(key)?.glyph

    fun isTone(key: Char): Boolean = find(key)?.category == TONE

    fun isSymbol(key: Char): Boolean = find(key) != null && !isTone(key)

    /** Add a physical key while keeping one symbol per category in initial/medial/final/tone order. */
    fun appendCanonical(input: String, key: Char): String {
        val added = find(key) ?: return input
        var at = 0
        while (at < input.length && find(input[at])!!.category < added.category) at++
        val replaces = at < input.length && find(input[at])!!.category == added.category
        return input.substring(0, at) + added.physicalKey + input.substring(if (replaces) at + 1 else at)
    }

    /** Render canonical physical keys as Zhuyin glyphs. Neutral tone displays after the syllable. */
    fun display(input: String): String = buildString {
        for (key in input) append(glyphForKey(key).orEmpty())
    }

    /** Convert a canonical physical-key sequence to its normalized reading index key. */
    fun reading(input: String): String? {
        val keys = input.map { find(it) ?: return null }
        val ordered = keys.zipWithNext().all { (left, right) -> left.category < right.category }
        if (keys.isEmpty() || keys[0].category == TONE || !ordered) return null
        val glyphs = keys.joinToString("") { it.glyph }
        // 輕聲寫在讀音前面
        return if (glyphs.endsWith("˙")) "˙" + glyphs.dropLast(1) else glyphs
    }
}
