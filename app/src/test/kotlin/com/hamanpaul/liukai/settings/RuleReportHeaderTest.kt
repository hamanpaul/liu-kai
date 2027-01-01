package com.hamanpaul.liukai.settings

import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.OutputStream
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertNull

class RuleReportHeaderTest {
    private val summary = listOf(
        "繁中：字碼列數 3、覆蓋率 50.0%", "簡中：字碼列數 2、覆蓋率 100.0%", "打繁出簡：字碼列數 1、覆蓋率 0.0%",
        "日文：字碼列數 4、覆蓋率 75.0%", "合計：字碼列數 10、覆蓋率 70.0%",
    )
    private val lines = listOf("# 用途") + summary.map { "# $it" } + listOf("# 口徑：說明", "type\tsection\tcode\ttext\treason", "例外\tTRADITIONAL\ta\t字\tr")

    @Test
    fun `正常檔只取四個模式與合計並去掉開頭標記`() {
        assertEquals(summary, RuleReportHeader.parse(lines.joinToString("\n") + "\n"))
    }

    @Test
    fun `CRLF 換行與 LF 結果相同`() {
        assertEquals(summary, RuleReportHeader.parse(lines.joinToString("\r\n") + "\r\n"))
    }

    @Test
    fun `沒有檔頭或檔頭不完整時回傳 null`() {
        assertNull(RuleReportHeader.parse("type\tsection\tcode\ttext\treason\n"))
        assertNull(RuleReportHeader.parse(""))
        assertNull(RuleReportHeader.parse(lines.take(5).joinToString("\n")))
    }

    @Test
    fun `read 只依檔頭解析串流`() {
        val bytes = lines.joinToString("\n", postfix = "\n").toByteArray()
        assertEquals(summary, RuleReportHeader.read(ByteArrayInputStream(bytes)))
    }

    @Test
    fun `匯出內容與來源位元組相同`() {
        val bytes = (lines.joinToString("\r\n", postfix = "\r\n") + "\u0000\u00ff").toByteArray() + byteArrayOf(-1, 0, 13, 10)
        val out = ByteArrayOutputStream()
        RuleReportHeader.export(ByteArrayInputStream(bytes), out)
        assertContentEquals(bytes, out.toByteArray())
    }

    @Test
    fun `來源或目標開不起來時丟出例外`() {
        assertFailsWith<IOException> { RuleReportHeader.export(null, ByteArrayOutputStream()) }
        assertFailsWith<IOException> { RuleReportHeader.export(ByteArrayInputStream(ByteArray(1)), null) }
    }

    @Test
    fun `寫入中途失敗時例外往外傳`() {
        val failing = object : OutputStream() {
            override fun write(b: Int) = throw IOException("磁碟已滿")
        }
        assertFailsWith<IOException> { RuleReportHeader.export(ByteArrayInputStream(ByteArray(10)), failing) }
    }
}
