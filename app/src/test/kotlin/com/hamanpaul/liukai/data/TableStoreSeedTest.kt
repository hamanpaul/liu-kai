package com.hamanpaul.liukai.data

import java.io.File
import java.io.IOException
import java.io.InputStream
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue
import org.junit.Rule
import org.junit.rules.TemporaryFolder

class TableStoreSeedTest {
    @get:Rule val folder = TemporaryFolder()

    private val table get() = File(folder.root, "table.liutb")
    private val marker get() = File(folder.root, "table.seeded")
    private val bundled get() = File(folder.root, "table.bundled")
    private val content = byteArrayOf(1, 2, 3)

    @Test
    fun `複製失敗後下次載入會重試`() {
        TableStore.seedBundled(folder.root) { throw IOException("空間不足") }
        assertFalse(table.exists())
        assertFalse(marker.exists())

        TableStore.seedBundled(folder.root) { content.inputStream() }
        assertContentEquals(content, table.readBytes())
        assertTrue(marker.exists() && bundled.exists())
    }

    @Test
    fun `讀到一半失敗時關閉來源且不留下字表`() {
        var closed = false
        val broken = object : InputStream() {
            private var left = 2
            override fun read(): Int = if (left-- > 0) 1 else throw IOException("讀取中斷")
            override fun close() { closed = true }
        }
        TableStore.seedBundled(folder.root) { broken }
        assertTrue(closed)
        assertFalse(table.exists() || marker.exists() || bundled.exists())
    }

    @Test
    fun `已有字表或已套用過時不再複製`() {
        var opened = 0
        val open = { opened++; content.inputStream() }
        table.writeText("使用者匯入")
        TableStore.seedBundled(folder.root, open)
        assertEquals("使用者匯入", table.readText())

        table.delete()
        marker.writeText("")
        TableStore.seedBundled(folder.root, open)
        assertFalse(table.exists())
        assertEquals(0, opened)
    }
}
