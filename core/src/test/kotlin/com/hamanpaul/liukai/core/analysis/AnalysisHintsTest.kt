package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.TableEntry
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

class AnalysisHintsTest {
    @Test
    fun `每一組配對的原因、實際與應為和共用測試資料相同`() {
        val rows = golden.getValue("pair")
        assertEquals(110, rows.size)
        for ((wrong, correct, reason, actual, expected) in rows) {
            val hint = hints.explain(wrong, correct)
            val name = hint?.reason?.name?.lowercase()?.replace('_', '-') ?: "-"
            assertEquals(
                listOf(reason, actual, expected),
                listOf(name, hint?.actual.orEmpty(), hint?.expected.orEmpty()),
                "「$wrong」→「$correct」",
            )
        }
        val covered = rows.mapTo(HashSet()) { it[2] }
        assertEquals(PairReason.entries.mapTo(hashSetOf("-")) { it.name.lowercase().replace('_', '-') }, covered)
    }

    @Test
    fun `每一個字碼可能的字與順序和共用測試資料相同`() {
        val rows = golden.getValue("code")
        assertEquals(114, rows.size)
        for (row in rows) {
            val expected = row.drop(2).chunked(2) { (text, code) -> CodeHint(text, code) }
            assertEquals(expected, hints.suggest(row[0], row[1] == "1"), "字碼 ${row[0]}，滿碼 ${row[1]}")
        }
        assertTrue(rows.any { it[1] == "1" && it.size > 2 })
    }

    @Test
    fun `字碼以 Unicode 碼點計算長度與按鍵`() {
        val table = CompiledTable.build(listOf(TableEntry("a", "甲"), TableEntry("b", "乙")))
        val hints = AnalysisHints(table, Readings.EMPTY)

        // 兩個碼點沒有超過最長碼的兩倍；多按的一鍵是整個 𠮷，不是半個代理字元
        assertEquals(listOf(CodeHint("甲", "a")), hints.suggest("a𠮷", overflow = false))
        assertEquals(emptyList(), hints.suggest("a𠮷𠮷", overflow = false))
    }

    @Test
    fun `相差不只一鍵或把空白鍵換成別的鍵時不推測`() {
        val table = CompiledTable.build(
            listOf(TableEntry("abc", "甲"), TableEntry("a", "子"), TableEntry("c", "丑"), TableEntry("ayzc", "丙")),
        )
        val hints = AnalysisHints(table, Readings.EMPTY)
        for ((wrong, correct) in listOf("甲" to "子丑", "子丑" to "甲", "甲" to "丙", "丙" to "甲")) {
            assertNull(hints.explain(wrong, correct), "「$wrong」→「$correct」")
        }
    }

    @Test
    fun `多個不同的字要每一個都同音，中間相同的字略過`() {
        assertEquals(PairHint(PairReason.HOMOPHONE, "", "ㄓㄨㄥ ㄉㄨㄥ"), hints.explain("中大冬", "鐘大東"))
        assertNull(hints.explain("中大冬", "鐘大木"))
    }

    @Test
    fun `配對的推測寫出分類與原因並以頁面的方式標示空白`() {
        val expected = mapOf(
            PairKey("甲", "乙") to "推測：選錯候選（兩字同碼 qw）",
            PairKey("乙", "丙") to "推測：錯字（按鍵順序相反：qw → wq）",
            PairKey("辛癸", "丑子") to "推測：錯字（空白鍵按太晚：gh_j → g_hj）",
            PairKey("丑子", "辛癸") to "推測：錯字（空白鍵按太早：g_hj → gh_j）",
            PairKey("丁", "戊") to "推測：漏打（少按一鍵：asd → asdf）",
            PairKey("天", "人日") to "推測：漏打（少按空白鍵：m,. → m_,.）",
            PairKey("申", "未") to "推測：錯字（重複按鍵：kk → k）",
            PairKey("戊", "丁") to "推測：錯字（多按一鍵：asdf → asd）",
            PairKey("寅", "卯") to "推測：錯字（按到鄰鍵：zxcv → zxcb）",
            PairKey("寅", "辰") to "推測：錯字（按錯一鍵：zxcv → zxcp）",
            PairKey("人日", "天") to "推測：錯字（多按空白鍵：m_,. → m,.）",
            PairKey("中", "仲") to "推測：錯字（同音：ㄓㄨㄥˋ）",
            PairKey("地", "低") to "推測：錯字（音近：ㄉㄧ）",
            PairKey("你好", "你好 ") to "推測：漏打（少了「_」）",
            PairKey("你 好", "你好") to "推測：錯字（多了「_」）",
            PairKey("是我", "我是") to "推測：錯字（文字順序相反）",
            PairKey("你好", "再見") to null,
        )
        for ((key, text) in expected) assertEquals(text, describe(pair(key)), key.toString())
    }

    @Test
    fun `觀察的推測依可能性列出全部字與字碼`() {
        assertEquals("推測想打：丁（asd）、戊（asdf）、丁丑（asd_g）", describe(observation("asdg")))
        assertNull(describe(observation("asdf")), "字表查得到的字碼不推測")
        assertNull(describe(observation("zzzz")), "沒有相近的字碼就不推測")
        assertEquals(
            "推測想打：火（rtyu）、水（rty）、𠮷（tyu）、土（rt）、土金（rt_yu）",
            describe(observation("rtyu", ObservationReason.MAX_CODE_LENGTH)),
        )
    }

    @Test
    fun `只有未分類的配對與可查的繁中字碼值得推測`() {
        val key = PairKey("甲", "乙")
        assertEquals(
            listOf(PairCategory.UNKNOWN),
            PairCategory.entries.filter { ConfirmedPair(key, it, 1L, 0L, 0L).hintable },
        )
        val reasons = ObservationReason.entries.filter { observation("ab", it).hintable }
        assertEquals(
            setOf(ObservationReason.MAX_CODE_LENGTH, ObservationReason.NO_MATCH_AT_CONFIRMATION),
            reasons.toSet(),
        )
        for (reason in reasons) {
            val base = observation("ab", reason)
            fun with(change: ObservationKey.() -> ObservationKey) = base.copy(key = base.key.change()).hintable
            val kinds = CodeKind.entries.filter { with { copy(codeKind = it) } }
            assertEquals(listOf(CodeKind.LIU, CodeKind.HOMOPHONE), kinds)
            assertEquals(listOf(Language.TRADITIONAL), Language.entries.filter { with { copy(language = it) } })
            assertFalse(with { copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.EMPTY) })
        }
    }

    private fun describe(record: AnalysisRecord<*>) = hints.describe(record) { it.replace(' ', '_') }

    private fun pair(key: PairKey) = ConfirmedPair(key, PairCategory.UNKNOWN, 1L, 0L, 0L)

    private fun observation(
        code: String, reason: ObservationReason = ObservationReason.NO_MATCH_AT_CONFIRMATION,
    ): EngineObservation {
        val kind = reason.kind ?: ObservationKind.NO_MATCH
        return EngineObservation(
            ObservationKey(kind, reason, CodeKind.LIU, Language.TRADITIONAL, code, null), 1L, 0L, 0L,
        )
    }

    private companion object {
        /** 列的種類 → 該種類各列的欄位。 */
        val golden: Map<String, List<List<String>>> =
            AnalysisHintsTest::class.java.getResource("/analysis/hints-v1.tsv")!!.readText().lines()
                .filterNot { it.isEmpty() || it.startsWith("#") }
                .map { it.split('\t') }.groupBy({ it[0] }, { it.drop(1) })

        val hints = AnalysisHints(
            CompiledTable.build(golden.getValue("table").map { (code, text) -> TableEntry(code, text) }),
            Readings.parse(golden.getValue("reading").asSequence().map { it.joinToString("\t") }),
        )
    }
}
