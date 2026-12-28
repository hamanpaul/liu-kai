package com.hamanpaul.liukai.decoder

import com.hamanpaul.liukai.core.table.CodeLookup

/** All four sections borrow the same NativeIndex. Its owner closes it after the last query. */
class NativeTable(private val index: NativeIndex, private val mode: Int) : CodeLookup {
    private val layout = index.layout(mode)
    private val symbols = NativeIndex.symbols()
    private fun symbolsIn(mask: Int) = symbols.filterIndexed { i, _ -> mask and (1 shl i) != 0 }.toSet()
    override val alphabet = symbolsIn(layout.toInt())
    override val maxCodeLength = (layout ushr 32).toInt()

    private fun text(cp: Int) = String(Character.toChars(cp))
    private fun single(text: String) = text.takeIf { it.codePointCount(0, it.length) == 1 }?.codePointAt(0)

    override fun candidates(code: String) = index.candidates(mode, code).map(::text)
    override fun isCode(code: String) = index.candidates(mode, code).isNotEmpty()
    override fun hasPrefix(prefix: String) = isCode(prefix) || index.nextMask(mode, prefix) != 0
    override fun nextChars(prefix: String) = symbolsIn(index.nextMask(mode, prefix))
    override fun codesOf(text: String) = single(text)?.let { index.codesOf(mode, it).asList() }.orEmpty()

    override fun readingRank(text: String): Pair<String, Long>? {
        val cp = single(text) ?: return null
        val code = index.codesOf(mode, cp).firstOrNull() ?: return null
        return code to index.maxFrequency(mode, cp).toLong()
    }

    override fun wildcard(pattern: String, limit: Int, many: Char): List<Pair<String, String>> {
        if (pattern.any { it != many && it !in alphabet }) return emptyList()
        return index.wildcard(mode, pattern.replace(many, '*'), limit).map { packed ->
            val code = buildString {
                for (shift in 15 downTo 0 step 5) {
                    val id = (packed.toInt() ushr shift) and 31
                    if (id == 0) break
                    append(symbols[id - 1])
                }
            }
            text((packed ushr 32).toInt()) to code
        }
    }
}
