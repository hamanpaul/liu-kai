package com.hamanpaul.liukai.core.table

private val WHITESPACE = Regex("\\s+")

private fun String.stripBom(): String = removePrefix("﻿")

/** 以 tab 為主、空白為輔切出「字碼 輸出字 [頻率]」三欄。 */
private fun splitColumns(line: String): List<String> =
    if ('\t' in line) line.split('\t').map { it.trim() } else line.trim().split(WHITESPACE)

/** 資料列；缺字碼或輸出字時為 null。 */
private fun entryOf(line: String): TableEntry? {
    val cols = splitColumns(line)
    if (cols.size < 2 || cols[0].isEmpty() || cols[1].isEmpty()) return null
    return TableEntry(cols[0], cols[1], cols.getOrNull(2)?.toLongOrNull() ?: 0)
}

/**
 * SCIM／IBus table 文字格式：只讀 BEGIN_TABLE 與 END_TABLE 之間的資料列，
 * 欄位為 code、phrase、freq（freq 可省略）。
 */
object IbusTableParser {
    fun parse(lines: Sequence<String>): List<TableEntry> {
        val out = ArrayList<TableEntry>()
        var inTable = false
        for (raw in lines) {
            val line = raw.stripBom()
            when (line.trim()) {
                "BEGIN_TABLE" -> inTable = true
                "END_TABLE" -> inTable = false
                else -> if (inTable && !line.startsWith("###")) entryOf(line)?.let(out::add)
            }
        }
        return out
    }
}

/**
 * CIN／LIME 文字格式中的一個區段（尚未判定用途）。
 * keynames 為 `%keyname begin…end` 內的按鍵顯示名稱（例如 a → Ａ），不是字碼。
 */
data class CinSection(
    val cname: String?,
    val ename: String?,
    val entries: List<TableEntry>,
    val keynames: List<TableEntry> = emptyList(),
)

/**
 * CIN／LIME 文字格式，可含多個串接區段：
 * - `%gen_inp` 開啟新區段（目前區段已有內容時）；檔案開頭可以沒有標頭。
 * - `%cname`／`%ename` 設定區段名稱；`%keyname begin…end` 內的行收進 keynames（不當字碼）。
 * - 其餘非 `%`、非 `#` 的非空行都視為「字碼 輸出字」資料列（`%chardef begin/end` 只是標記）。
 */
object CinParser {
    private val EMPTY = CinSection(null, null, emptyList())

    fun parse(lines: Sequence<String>): List<CinSection> {
        val sections = ArrayList<CinSection>()
        var names = EMPTY
        var entries = ArrayList<TableEntry>()
        var keynames = ArrayList<TableEntry>()
        var inKeyname = false

        for (raw in lines) {
            val line = raw.stripBom()
            val trimmed = line.trim()
            val directive = trimmed.split(' ', '\t', limit = 2)
            val arg = directive.getOrElse(1) { "" }.trim()
            when {
                trimmed.isEmpty() || trimmed.startsWith("#") -> Unit
                // 區塊內任何 %keyname 指令（正常為 %keyname end）都結束區塊
                inKeyname && trimmed.startsWith("%keyname") -> inKeyname = false
                inKeyname -> splitColumns(line).let { if (it.size >= 2) keynames += TableEntry(it[0], it[1]) }
                directive[0] == "%gen_inp" -> if (entries.isNotEmpty()) {
                    sections += names.copy(entries = entries, keynames = keynames)
                    names = EMPTY
                    entries = ArrayList()
                    keynames = ArrayList()
                }
                directive[0] == "%cname" -> names = names.copy(cname = arg)
                directive[0] == "%ename" -> names = names.copy(ename = arg)
                directive[0] == "%keyname" -> inKeyname = arg == "begin"
                !trimmed.startsWith("%") -> entryOf(line)?.let { entries += it.copy(freq = 0) }
            }
        }
        // 最後一段連名稱與資料都沒有時不算一段
        val last = names.copy(entries = entries)
        if (last != EMPTY) sections += last.copy(keynames = keynames)
        return sections
    }
}
