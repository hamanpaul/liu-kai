package com.hamanpaul.liukai.decoder

import com.hamanpaul.liukai.core.table.CodeLookup
import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.UserPhrase
import com.hamanpaul.liukai.core.table.UserPhrases

/** All four sections borrow the same NativeIndex. Its owner closes it after the last query. */
class NativeTable(private val index: NativeIndex, private val mode: Int) : CodeLookup {
    private val layout = index.layout(mode)
    private val symbols = NativeIndex.symbols()
    private fun symbolsIn(mask: Int) = symbols.filterIndexed { i, _ -> mask and (1 shl i) != 0 }.toSet()
    override val alphabet = symbolsIn(layout.toInt())
    override val maxCodeLength = (layout ushr 32).toInt()

    fun withUserPhrases(phrases: List<UserPhrase>): CodeLookup =
        if (phrases.isEmpty()) this else WithPhrases(this, CompiledTable.build(UserPhrases.merge(emptyList(), phrases)))

    private fun text(cp: Int) = String(Character.toChars(cp))
    private fun single(text: String) = text.takeIf { it.codePointCount(0, it.length) == 1 }?.codePointAt(0)

    override fun candidates(code: String) = index.candidates(mode, code).map(::text)
    internal fun primaryCandidates(code: String) = index.primaryCandidates(mode, code).map(::text)
    override fun selectionCount(code: String) = index.primaryCandidates(mode, code).size
    override fun hasSelectionPrefix(prefix: String) =
        selectionCount(prefix) != 0 || index.primaryNextMask(mode, prefix) != 0
    override fun isCode(code: String) = index.candidates(mode, code).isNotEmpty()
    override fun hasPrefix(prefix: String) = isCode(prefix) || index.nextMask(mode, prefix) != 0
    override fun nextChars(prefix: String) = symbolsIn(index.nextMask(mode, prefix))
    override fun codesOf(text: String) = single(text)?.let { index.codesOf(mode, it).asList() }.orEmpty()
    internal fun primaryCodesOf(text: String) = single(text)?.let { index.primaryCodesOf(mode, it).asList() }.orEmpty()

    override fun readingRank(text: String) = readingRank(text, primaryOnly = false)

    internal fun readingRank(text: String, primaryOnly: Boolean): Pair<String, Long>? {
        val cp = single(text) ?: return null
        val codes = if (primaryOnly) index.primaryCodesOf(mode, cp) else index.codesOf(mode, cp)
        val code = codes.firstOrNull() ?: return null
        return code to index.maxFrequency(mode, cp).toLong()
    }

    override fun wildcard(pattern: String, limit: Int, many: Char): List<Pair<String, String>> {
        if (pattern.any { it != many && it !in alphabet }) return emptyList()
        return index.wildcard(mode, pattern.replace(many, '*'), limit).map { packed ->
            val code = buildString {
                // A2 packs four 5-bit symbols, high slot first. Zero ends a short code.
                for (slot in 0 until 4) {
                    val id = (packed.toInt() ushr (15 - slot * 5)) and 31
                    if (id == 0) break
                    append(symbols[id - 1])
                }
            }
            text((packed ushr 32).toInt()) to code
        }
    }
}

/** Merge a small editable overlay, never expand or rewrite the built-in table. */
private class WithPhrases(private val base: NativeTable, private val user: CodeLookup) : CodeLookup {
    private val byCode = compareBy<String>({ it.length }, { it })
    override val alphabet = base.alphabet + user.alphabet
    override val maxCodeLength = maxOf(base.maxCodeLength, user.maxCodeLength)

    override fun candidates(code: String): List<String> {
        val custom = user.candidates(code)
        val builtIn = base.candidates(code)
        return if (custom.isEmpty()) builtIn else (custom + builtIn).distinct()
    }

    override fun selectionCount(code: String): Int {
        val custom = user.candidates(code)
        return if (custom.isEmpty()) base.selectionCount(code) else (custom + base.primaryCandidates(code)).distinct().size
    }

    override fun hasSelectionPrefix(prefix: String) = user.hasPrefix(prefix) || base.hasSelectionPrefix(prefix)
    override fun isCode(code: String) = user.isCode(code) || base.isCode(code)
    override fun hasPrefix(prefix: String) = user.hasPrefix(prefix) || base.hasPrefix(prefix)
    override fun nextChars(prefix: String) = base.nextChars(prefix) + user.nextChars(prefix)
    override fun codesOf(text: String): List<String> {
        val custom = user.codesOf(text)
        if (custom.isEmpty()) return base.codesOf(text)
        return (custom + base.primaryCodesOf(text)).distinct().sortedWith(byCode)
    }

    override fun readingRank(text: String): Pair<String, Long>? {
        val custom = user.readingRank(text) ?: return base.readingRank(text)
        val primary = base.readingRank(text, primaryOnly = true) ?: return custom
        return minOf(primary.first, custom.first, byCode) to maxOf(primary.second, custom.second)
    }

    override fun wildcard(pattern: String, limit: Int, many: Char): List<Pair<String, String>> {
        // The stable sort keeps user phrases first for the same code. Each
        // source already returns distinct texts in shortest-code order.
        val hits = user.wildcard(pattern, limit, many) + base.wildcard(pattern, limit, many)
        return hits.sortedWith(compareBy(byCode) { it.second }).distinctBy { it.first }.take(limit)
    }
}
