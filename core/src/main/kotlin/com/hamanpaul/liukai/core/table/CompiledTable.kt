package com.hamanpaul.liukai.core.table

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.TreeSet

/**
 * 查詢用的唯讀字表：所有列依（碼長、字碼、來源順位）排序，另有依輸出字排序的索引，全部以二分搜尋。
 * 資料只放在幾個基本型別陣列，不還原成字串或物件；[data]（可為對應到記憶體的檔案）整塊複製即可使用，不需解析。
 *
 * [data] 配置（原生位元組順序）：列數、字元數（int）；各列頻率（long）；各列起點與總結尾、輸出字索引（int）；
 * 字元區先放字根集，之後每列為碼長、字碼、輸出字。
 */
class CompiledTable internal constructor(internal val data: ByteBuffer) : CodeLookup {
    private val size = part(0).getInt()
    private val freqs = part(8).asLongBuffer()
    private val starts = IntArray(size + 1).also { part(8 + size * 8).asIntBuffer().get(it) }
    private val byText = IntArray(size).also { part(12 + size * 12).asIntBuffer().get(it) }
    private val chars = CharArray(part(4).getInt()).also { part(12 + size * 16).asCharBuffer().get(it) }

    private fun part(offset: Int) = data.duplicate().position(offset).slice().order(ByteOrder.nativeOrder())

    override val alphabet: Set<Char> = (0 until starts[0]).mapTo(HashSet()) { chars[it] }
    override val maxCodeLength: Int = if (size == 0) 0 else codeLength(size - 1)

    internal fun codeLength(row: Int): Int = chars[starts[row]].code
    internal fun code(row: Int): String = String(chars, starts[row] + 1, codeLength(row))
    internal fun text(row: Int): String = textStart(row).let { String(chars, it, starts[row + 1] - it) }
    internal fun freq(row: Int): Long = freqs[row]
    private fun textStart(row: Int) = starts[row] + 1 + codeLength(row)

    /** 第一個不滿足 before 的位置（滿足者都在前面）。 */
    private inline fun first(before: (Int) -> Boolean): Int {
        var low = 0
        var high = size
        while (low < high) {
            val middle = (low + high) ushr 1
            if (before(middle)) low = middle + 1 else high = middle
        }
        return low
    }

    /** 列與「長度為 length、以 prefix 開頭的字碼」的先後；0 表示符合。 */
    internal fun compareCode(row: Int, length: Int, prefix: String): Int {
        val at = starts[row]
        var order = chars[at].code - length
        var i = 0
        while (order == 0 && i < prefix.length) order = chars[at + ++i] - prefix[i - 1]
        return order
    }

    private fun compareText(row: Int, text: String): Int {
        val at = textStart(row)
        val length = starts[row + 1] - at
        for (i in 0 until minOf(length, text.length)) (chars[at + i] - text[i]).let { if (it != 0) return it }
        return length - text.length
    }

    /** 依來源順位走訪長度為 length、以 prefix 開頭的字碼的所有列。 */
    internal inline fun eachRow(length: Int, prefix: String, action: (Int) -> Unit) {
        var row = first { compareCode(it, length, prefix) < 0 }
        while (row < size && compareCode(row, length, prefix) == 0) action(row++)
    }

    /** 依短碼優先走訪輸出字為 text 的所有列。 */
    internal inline fun eachRowOf(text: String, action: (Int) -> Unit) {
        var at = first { compareText(byText[it], text) < 0 }
        while (at < size && compareText(byText[at], text) == 0) action(byText[at++])
    }

    /** 候選順序即來源順位。 */
    override fun candidates(code: String): List<String> = ArrayList<String>().apply { eachRow(code.length, code) { add(text(it)) } }

    override fun isCode(code: String): Boolean {
        eachRow(code.length, code) { return true }
        return false
    }

    /** 是否有任何字碼以 prefix 開頭（含完全相等）。 */
    override fun hasPrefix(prefix: String): Boolean {
        for (length in prefix.length..maxCodeLength) eachRow(length, prefix) { return true }
        return false
    }

    /** 以 prefix 為前綴的較長字碼的下一個字根（智慧鍵盤用）。 */
    override fun nextChars(prefix: String): Set<Char> {
        val out = HashSet<Char>()
        for (length in prefix.length + 1..maxCodeLength) {
            var last = -1
            eachRow(length, prefix) {
                val next = chars[starts[it] + 1 + prefix.length]
                if (next.code != last) out += next
                last = next.code
            }
        }
        return out
    }

    fun containsText(text: String): Boolean = codesOf(text).any()

    fun freqOf(text: String): Long {
        var most = 0L
        eachRowOf(text) { most = maxOf(most, freq(it)) }
        return most
    }

    /** 字的所有字碼，短碼優先。 */
    override fun codesOf(text: String): List<String> = ArrayList<String>().apply { eachRowOf(text) { add(code(it)) } }

    override fun readingRank(text: String): Pair<String, Long>? {
        var shortest: String? = null
        var maximum = 0L
        eachRowOf(text) {
            if (shortest == null) shortest = code(it)
            maximum = maxOf(maximum, freq(it))
        }
        return shortest?.let { it to maximum }
    }

    /**
     * 萬用字元查字：`*`（many）比對零到多個字根。
     * 回傳 (輸出字, 字碼)，同字只留第一次（短碼優先），最多 limit 筆。
     */
    override fun wildcard(pattern: String, limit: Int, many: Char): List<Pair<String, String>> {
        val prefix = pattern.substringBefore(many)
        val out = LinkedHashMap<String, String>()
        (pattern.count { it != many }..maxCodeLength).forEach { length ->
            eachRow(length, prefix) {
                if (matches(it, length, pattern, many)) out.putIfAbsent(text(it), code(it))
                if (out.size >= limit) return out.toList()
            }
        }
        return out.toList()
    }

    /** 字碼是否整個符合 pattern（萬用字元之前的部分已由 eachRow 比對過）；遇到不符時讓最近一個萬用字元多吃一個字根再試。 */
    private fun matches(row: Int, length: Int, pattern: String, many: Char): Boolean {
        val at = starts[row] + 1
        var i = 0
        var p = 0
        var star = 0
        // 還沒遇到萬用字元前不能退回重試
        var eaten = length
        while (i < length || p < pattern.length) {
            when {
                p < pattern.length && pattern[p] == many -> { star = ++p; eaten = i }
                i < length && p < pattern.length && chars[at + i] == pattern[p] -> { i++; p++ }
                eaten >= length -> return false
                else -> { p = star; i = ++eaten }
            }
        }
        return true
    }

    companion object {
        fun build(entries: List<TableEntry>): CompiledTable {
            val rows = TableNormalizer.distinct(entries).sortedWith(compareBy({ it.code.length }, { it.code }))
            val chars = StringBuilder()
            rows.flatMapTo(TreeSet()) { it.code.toList() }.forEach(chars::append)
            val starts = rows.map { row ->
                chars.length.also { chars.append(row.code.length.toChar()).append(row.code).append(row.text) }
            } + chars.length
            val byText = rows.indices.sortedBy { rows[it].text }
            val data = ByteBuffer.allocate(12 + rows.size * 16 + chars.length * 2).order(ByteOrder.nativeOrder())
            data.putInt(rows.size).putInt(chars.length)
            rows.forEach { data.putLong(it.freq) }
            starts.forEach(data::putInt)
            byText.forEach(data::putInt)
            chars.forEach(data::putChar)
            return CompiledTable(data.rewind())
        }
    }
}
