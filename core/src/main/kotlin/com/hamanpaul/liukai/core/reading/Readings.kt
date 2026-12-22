package com.hamanpaul.liukai.core.reading

import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.TableEntry

/**
 * 字 → 注音讀音（第一個為主要讀音）。資料格式為每行「字<TAB>讀音1 讀音2…[<TAB>年級]」，
 * 年級取自 Unihan kGradeLevel（香港小學學習年級，1 最常用；缺漏表示非基礎常用字）。
 * 同音字以「主要讀音相同」判定，範圍限於字表中存在的單字，依常用度排序：
 * 年級 → 最短字碼長度（嘸蝦米常用字多有短碼）→ 字表頻率 → 字碼。
 * 字表的頻率欄不一定是使用頻率（自建表只記同碼內順位），所以不作為主要依據。
 *
 * [data] 借用字表的格式：字當字碼、讀音當輸出字、年級當頻率，兩個方向都能直接查；第一次查讀音時才展開。
 */
class Readings internal constructor(data: Lazy<CompiledTable>) {
    internal val data by data

    fun of(ch: String): List<String> = data.candidates(ch)

    fun homophones(ch: String, table: CompiledTable): List<String> =
        of(ch).firstOrNull()?.let { homophonesByReading(it, table) }.orEmpty()

    /** Look up characters whose first (primary) reading exactly matches [readingKey]. */
    fun homophonesByReading(readingKey: String, table: CompiledTable): List<String> {
        val found = ArrayList<Homophone>()
        data.eachRowOf(readingKey) { row ->
            val text = data.code(row)
            val primary = row == 0 || data.compareCode(row - 1, text.length, text) != 0
            if (primary) Homophone.of(text, data.freq(row), table)?.let(found::add)
        }
        found.sort()
        return found.map { it.text }
    }

    private class Homophone(val text: String, val grade: Long, val code: String, val freq: Long) : Comparable<Homophone> {
        override fun compareTo(other: Homophone): Int {
            if (grade != other.grade) return grade.compareTo(other.grade)
            if (code.length != other.code.length) return code.length - other.code.length
            return if (freq != other.freq) other.freq.compareTo(freq) else code.compareTo(other.code)
        }

        companion object {
            /** 字表沒有這個字時為 null。 */
            fun of(text: String, grade: Long, table: CompiledTable): Homophone? {
                var code: String? = null
                var freq = 0L
                table.eachRowOf(text) {
                    if (code == null) code = table.code(it)
                    freq = maxOf(freq, table.freq(it))
                }
                return code?.let { Homophone(text, grade, it, freq) }
            }
        }
    }

    companion object {
        val EMPTY = Readings(lazy { CompiledTable.build(emptyList()) })

        fun parse(lines: Sequence<String>): Readings {
            val rows = LinkedHashMap<String, List<TableEntry>>()
            for (line in lines) {
                val cols = line.split('\t')
                if (line.startsWith("#") || cols.size < 2 || cols[0].isEmpty()) continue
                val grade = cols.getOrNull(2)?.trim()?.toLongOrNull() ?: Long.MAX_VALUE
                rows[cols[0]] = cols[1].trim().split(' ').filter { it.isNotEmpty() }.map { TableEntry(cols[0], it, grade) }
            }
            return Readings(lazyOf(CompiledTable.build(rows.values.flatten())))
        }

        /** 讀取打包在 core 內的 `/readings.tsv`（由 cli gen-readings 產生，隨 core 一起發佈）。 */
        fun loadBundled(): Readings =
            Readings::class.java.getResourceAsStream("/readings.tsv")!!.bufferedReader().useLines(::parse)
    }
}
