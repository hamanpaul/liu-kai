package com.hamanpaul.liukai.core.table

/** 唯讀查碼介面。輔助鍵、選字、翻頁與上屏由 LiuEngine 決定。 */
interface CodeLookup {
    val alphabet: Set<Char>
    val maxCodeLength: Int
    fun candidates(code: String): List<String>
    fun isCode(code: String): Boolean
    fun hasPrefix(prefix: String): Boolean
    fun nextChars(prefix: String): Set<Char>
    fun codesOf(text: String): List<String>
    fun wildcard(pattern: String, limit: Int, many: Char = '*'): List<Pair<String, String>>
    /** 同音候選只需要最短碼和所有字碼中的最高權重。 */
    fun readingRank(text: String): Pair<String, Long>?
}
