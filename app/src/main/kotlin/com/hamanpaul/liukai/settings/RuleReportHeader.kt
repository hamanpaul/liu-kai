package com.hamanpaul.liukai.settings

import java.io.IOException
import java.io.InputStream
import java.io.OutputStream

/** 規則差異報告（assets/rule-report.tsv）的檔頭解析與原樣匯出；數字一律取自檔案，不在程式重算。 */
internal object RuleReportHeader {
    const val ASSET = "rule-report.tsv"
    private const val MARK = "# "

    /** 檔頭第 1 行是用途，第 2～6 行是四個模式與合計，第 7 行是口徑。 */
    private const val PURPOSE_LINES = 1
    private const val SUMMARY_LINES = 5

    /** 回傳四個模式與合計共 5 行（去掉開頭的「# 」）；檔頭不完整時回傳 null。可容忍 CRLF。 */
    fun parse(text: String): List<String>? {
        val header = text.lineSequence().map { it.trimEnd('\r') }.takeWhile { it.startsWith(MARK) }.toList()
        if (header.size < PURPOSE_LINES + SUMMARY_LINES) return null
        return header.subList(PURPOSE_LINES, PURPOSE_LINES + SUMMARY_LINES).map { it.removePrefix(MARK) }
    }

    /** 只讀檔頭：遇到第一個不以「#」開頭的列就停止，不必載入整份報告。 */
    fun read(source: InputStream): List<String>? = source.bufferedReader(Charsets.UTF_8).useLines { lines ->
        parse(lines.takeWhile { it.startsWith("#") }.joinToString("\n"))
    }

    /** 把 [source] 位元組原樣寫入 [target]；任一端開不起來就丟出例外，呼叫端不得顯示成功。 */
    fun export(source: InputStream?, target: OutputStream?) {
        if (source == null) throw IOException("找不到內建的差異報告")
        if (target == null) throw IOException("無法開啟儲存位置")
        source.use { input -> target.use { output -> input.copyTo(output); output.flush() } }
    }
}
