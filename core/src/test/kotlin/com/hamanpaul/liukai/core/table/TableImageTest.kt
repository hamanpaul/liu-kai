package com.hamanpaul.liukai.core.table

import com.hamanpaul.liukai.core.Fixtures
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.reading.Readings
import java.io.File
import java.nio.file.Files
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

class TableImageTest {
    private val folder = Files.createTempDirectory("table-image").toFile()
    private val file = File(folder, "table.image")
    private val bundle = Fixtures.importResult.bundle
    private var compiled = 0

    @AfterTest
    fun cleanUp() {
        folder.deleteRecursively()
    }

    private fun open(target: File = file, stamp: Long = 7, source: TableBundle = bundle, phrases: List<UserPhrase> = emptyList()) =
        TableImage.open(target, stamp) {
            compiled++
            TableImage.compile(source, phrases, Fixtures.readings)
        }

    private fun assertComplete(image: TableImage) {
        assertEquals(bundle.report(), image.report)
        val expected = Fixtures.languageTables + (Language.TRADITIONAL to Fixtures.traditional)
        for ((language, table) in expected) {
            val actual = if (language == Language.TRADITIONAL) image.traditional else image.others.getValue(language)
            assertEquals(table.alphabet, actual.alphabet)
            assertEquals(table.wildcard("*", Int.MAX_VALUE), actual.wildcard("*", Int.MAX_VALUE))
        }
        assertEquals(Fixtures.languageTables.keys, image.others.keys)
        assertEquals(Fixtures.readings.of("日"), image.readings.of("日"))
        assertEquals(Fixtures.readings.homophones("日", Fixtures.traditional), image.readings.homophones("日", image.traditional))
    }

    @Test
    fun `第一次開啟會編譯存檔，之後直接對應檔案`() {
        assertComplete(open())
        assertComplete(open())
        assertEquals(1, compiled)
        assertEquals(listOf(file.name), folder.list()!!.toList())
    }

    @Test
    fun `戳記不同、識別碼不同、內容損壞或檔案不完整時重新編譯`() {
        open()
        open(stamp = 8)
        assertEquals(2, compiled)

        val whole = file.readBytes()
        file.writeBytes(byteArrayOf(0) + whole.drop(1))
        assertComplete(open(stamp = 8))
        assertEquals(3, compiled)

        for (length in listOf(0, 20, whole.size / 2, whole.size - 9)) {
            file.writeBytes(whole.copyOf(length))
            assertComplete(open(stamp = 8))
        }
        assertEquals(7, compiled)

        val damaged = whole.copyOf()
        damaged[whole.size / 2] = (damaged[whole.size / 2] + 1).toByte()
        file.writeBytes(damaged)
        assertComplete(open(stamp = 8))
        assertEquals(8, compiled)
        assertComplete(open(stamp = 8))
        assertEquals(8, compiled)
    }

    @Test
    fun `無法存檔時仍可使用記憶體中的字表`() {
        val unwritable = File(folder, "missing/table.image")
        assertComplete(open(unwritable))
        assertComplete(open(unwritable))
        assertEquals(2, compiled)
        assertFalse(unwritable.exists())
    }

    @Test
    fun `自訂字詞排在同碼候選前面`() {
        val image = open(phrases = listOf(UserPhrase("ba", "自訂")))
        assertEquals(listOf("自訂", "日", "月"), image.traditional.candidates("ba"))
    }

    @Test
    fun `沒有匯入的語言模式不提供字表`() {
        val traditionalOnly = bundle.copy(sections = bundle.sections.filter { it.kind == SectionKind.TRADITIONAL })
        val others = open(source = traditionalOnly).others
        assertTrue(others.isEmpty())
        assertFalse(Language.JAPANESE in others)
        assertNull(others[Language.JAPANESE])
    }

    @Test
    fun `報告列出來源與各區段統計`() {
        val report = bundle.report()
        for (source in bundle.sources) assertTrue("  ${source.name}\n  sha256 ${source.sha256.take(16)}…\n" in report)
        for (kind in bundle.sections.map { it.kind }) assertTrue("  $kind：" in report)
    }

    @Test
    fun `空字表與空讀音可以查詢`() {
        val empty = CompiledTable.build(emptyList())
        assertEquals(0, empty.maxCodeLength)
        assertFalse(empty.hasPrefix(""))
        assertEquals(emptyList(), Readings.EMPTY.homophones("日", empty))
    }

    @Test
    fun `同音字依年級、最短碼長、頻率、字碼排序`() {
        val table = CompiledTable.build(
            listOf(
                TableEntry("d", "丁", 0), TableEntry("dd", "丁", 0),
                TableEntry("bb", "乙", 5), TableEntry("ac", "丙", 5), TableEntry("aa", "甲", 9), TableEntry("a", "戊", 0),
            ),
        )
        val readings = Readings.parse(sequenceOf("甲\tㄐ\t1", "乙\tㄐ\t1", "丙\tㄐ\t1", "丁\tㄐ\t1", "戊\tㄐ", "己\tㄐ\t1", "庚\tㄍ ㄐ\t1"))
        assertEquals(listOf("丁", "甲", "丙", "乙", "戊"), readings.homophonesByReading("ㄐ", table))
    }

    @Test
    fun `依輸出字查詢與較長的萬用字元`() {
        val table = Fixtures.traditional
        assertTrue(table.containsText("日"))
        assertFalse(table.containsText("無此字"))
        assertEquals(0, table.freqOf("無此字"))
        assertEquals(emptyList(), table.wildcard("abcdefg*", 5))
        assertEquals(emptyList(), table.wildcard("a*zz", 5))
    }
}
