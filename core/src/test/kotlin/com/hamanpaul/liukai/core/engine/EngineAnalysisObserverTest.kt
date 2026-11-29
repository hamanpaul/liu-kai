package com.hamanpaul.liukai.core.engine

import com.hamanpaul.liukai.core.Fixtures
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.CodeUnavailableReason
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.TableEntry
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotSame
import kotlin.test.assertNull
import kotlin.test.assertSame
import kotlin.test.assertTrue

/** Only public input events reach the real rejection/lookup branches; all text is synthetic. */
class EngineAnalysisObserverTest {
    private fun smallEngine(): LiuEngine = LiuEngine(CompiledTable.build(listOf(
        TableEntry("a", "甲"), TableEntry("a", "乙"), TableEntry("ab", "丙"), TableEntry("x", "丁"),
    )))

    /** The independent default engine is an output/state oracle, never an observation oracle. */
    private class Trace(factory: () -> LiuEngine) {
        val original = factory()
        val observed = factory()
        val observations = mutableListOf<ObservationKey>()

        init {
            observed.analysisObserver = { observations += it }
        }

        fun step(event: EngineEvent, expected: EngineResult? = null): EngineResult {
            val before = original.handle(event)
            val after = observed.handle(event)
            assertEquals(before, after, "result changed for $event")
            if (expected != null) assertEquals(expected, after, "original output contract for $event")
            assertEquals(original.mode, observed.mode)
            assertEquals(original.language, observed.language)
            assertEquals(original.languages, observed.languages)
            assertEquals(original.composing, observed.composing)
            assertEquals(original.displayComposing, observed.displayComposing)
            assertEquals(original.isComposing, observed.isComposing)
            assertEquals(original.candidates, observed.candidates)
            assertEquals(original.pageStart, observed.pageStart)
            assertEquals(original.homophoneOf, observed.homophoneOf)
            assertEquals(original.failed, observed.failed)
            assertEquals(original.codeHint, observed.codeHint)
            assertEquals(original.zhuyinStage, observed.zhuyinStage)
            assertEquals(original.zhuyinText, observed.zhuyinText)
            assertEquals(original.nextKeys, observed.nextKeys)
            return after
        }

        fun type(keys: String) {
            keys.forEach { step(ImeEvent.Key(it)) }
        }

        fun enterZhuyin() {
            step(ImeEvent.HomophoneKey, EngineResult.CONSUMED)
            step(ImeEvent.HomophoneKey, EngineResult.CONSUMED)
            assertEquals(ZhuyinStage.COMPOSING, observed.zhuyinStage)
        }

        fun assertSilent() = assertEquals(emptyList(), observations)
    }

    private fun key(
        reason: ObservationReason,
        raw: String?,
        codeKind: CodeKind = CodeKind.LIU,
        kind: ObservationKind = ObservationKind.REJECTED,
        language: Language = Language.TRADITIONAL,
        unavailable: CodeUnavailableReason? = null,
    ) = ObservationKey(kind, reason, codeKind, language, raw, unavailable)

    private fun rejected(trace: Trace, trigger: Char, expected: ObservationKey) {
        trace.assertSilent()
        assertSame(EngineResult.CONSUMED, trace.step(ImeEvent.Key(trigger), EngineResult.CONSUMED))
        assertTrue(trace.observed.failed)
        assertFalse(trace.observed.isComposing)
        assertEquals("", trace.observed.composing)
        assertEquals("", trace.observed.zhuyinText)
        assertEquals(emptyList(), trace.observed.candidates)
        assertEquals(0, trace.observed.pageStart)
        assertNull(trace.observed.homophoneOf)
        assertNull(trace.observed.codeHint)
        assertEquals(ZhuyinStage.INACTIVE, trace.observed.zhuyinStage)
        assertEquals(listOf(expected), trace.observations)
    }

    @Test
    fun `uppercase rejection captures the accepted code before reset without the uppercase trigger`() {
        val trace = Trace(::smallEngine)
        trace.type("ax")
        assertTrue(trace.observed.candidates.isEmpty())
        rejected(trace, 'A', key(ObservationReason.SHIFT_UPPERCASE, "ax"))
    }

    @Test
    fun `unexpected homophone candidate key records original code without candidate text`() {
        val trace = Trace(Fixtures::engine)
        trace.type("q`")
        assertEquals("中", trace.observed.homophoneOf)
        rejected(trace, '!', key(ObservationReason.UNEXPECTED_CANDIDATE_KEY, "q", CodeKind.HOMOPHONE))
    }

    @Test
    fun `unexpected Zhuyin candidate key uses retained physical keys instead of display glyphs`() {
        val trace = Trace(Fixtures::engine)
        trace.enterZhuyin()
        trace.type("5j/")
        trace.step(ImeEvent.Space, EngineResult.CONSUMED)
        assertEquals(ZhuyinStage.CANDIDATES, trace.observed.zhuyinStage)
        rejected(trace, '!', key(ObservationReason.UNEXPECTED_CANDIDATE_KEY, "5j/", CodeKind.ZHUYIN))
    }

    @Test
    fun `invalid code key reports its own fail branch`() {
        val trace = Trace(::smallEngine)
        trace.type("a")
        rejected(trace, '!', key(ObservationReason.INVALID_CODE_KEY, "a"))
    }

    @Test
    fun `maximum length rejection excludes the unaccepted alphabet key`() {
        val trace = Trace(::smallEngine)
        trace.type("ab")
        assertEquals(listOf(Candidate("丙")), trace.observed.candidates)
        rejected(trace, 'x', key(ObservationReason.MAX_CODE_LENGTH, "ab"))
    }

    @Test
    fun `out of range digit reports rejection without inventing a selected candidate`() {
        val trace = Trace(::smallEngine)
        trace.type("a")
        rejected(trace, '9', key(ObservationReason.INVALID_CANDIDATE_DIGIT, "a"))
    }

    @Test
    fun `invalid Zhuyin key reports canonical accepted physical keys before reset`() {
        val trace = Trace(Fixtures::engine)
        trace.enterZhuyin()
        trace.type("/j5")
        assertEquals("ㄓㄨㄥ", trace.observed.zhuyinText)
        rejected(trace, '!', key(ObservationReason.INVALID_ZHUYIN_KEY, "5j/", CodeKind.ZHUYIN))
    }

    @Test
    fun `explicit empty candidate confirmation records no-match but preserves the original space commit`() {
        val trace = Trace(::smallEngine)
        trace.type("ax")
        trace.assertSilent()
        assertEquals("ax", trace.observed.composing)
        trace.step(ImeEvent.Space, EngineResult(true, " "))
        assertFalse(trace.observed.failed)
        assertFalse(trace.observed.isComposing)
        assertEquals(listOf(key(ObservationReason.NO_MATCH_AT_CONFIRMATION, "ax", kind = ObservationKind.NO_MATCH)), trace.observations)
    }

    @Test
    fun `wildcard no-match is recorded only when its nonempty code is confirmed`() {
        val trace = Trace(::smallEngine)
        trace.type("x*a")
        assertEquals("x*a", trace.observed.composing)
        trace.assertSilent()
        trace.step(ImeEvent.Space, EngineResult(true, " "))
        assertFalse(trace.observed.failed)
        assertFalse(trace.observed.isComposing)
        assertEquals(listOf(key(ObservationReason.NO_MATCH_AT_CONFIRMATION, "x*a", CodeKind.WILDCARD, ObservationKind.NO_MATCH)), trace.observations)
    }

    @Test
    fun `homophone prefix no-match excludes the entry marker from original code`() {
        val trace = Trace(::smallEngine)
        trace.step(ImeEvent.HomophoneKey)
        trace.type("ax")
        assertEquals("'ax", trace.observed.displayComposing)
        trace.assertSilent()
        trace.step(ImeEvent.Space, EngineResult(true, " "))
        assertFalse(trace.observed.failed)
        assertFalse(trace.observed.isComposing)
        assertEquals(listOf(key(ObservationReason.NO_MATCH_AT_CONFIRMATION, "ax", CodeKind.HOMOPHONE, ObservationKind.NO_MATCH)), trace.observations)
    }

    @Test
    fun `existing valid Zhuyin lookup with no matches retains reading and does not set failed`() {
        val trace = Trace(Fixtures::engine)
        trace.enterZhuyin()
        trace.type("q")
        trace.assertSilent()
        trace.step(ImeEvent.Space, EngineResult.CONSUMED)
        assertEquals(ZhuyinStage.COMPOSING, trace.observed.zhuyinStage)
        assertEquals("ㄆ", trace.observed.zhuyinText)
        assertTrue(trace.observed.candidates.isEmpty())
        assertFalse(trace.observed.failed)
        assertEquals(listOf(key(ObservationReason.ZHUYIN_NO_MATCH, "q", CodeKind.ZHUYIN, ObservationKind.NO_MATCH)), trace.observations)
    }

    @Test
    fun `confirming and repeated tone no-match use accepted tone without changing retained reading`() {
        val trace = Trace(Fixtures::engine)
        trace.enterZhuyin()
        trace.type("q")
        trace.assertSilent()
        trace.step(ImeEvent.Key('6'), EngineResult.CONSUMED)
        trace.step(ImeEvent.Key('6'), EngineResult.CONSUMED)
        assertEquals("ㄆˊ", trace.observed.zhuyinText)
        assertEquals(ZhuyinStage.COMPOSING, trace.observed.zhuyinStage)
        assertFalse(trace.observed.failed)
        val expected = key(ObservationReason.ZHUYIN_NO_MATCH, "q6", CodeKind.ZHUYIN, ObservationKind.NO_MATCH)
        assertEquals(listOf(expected, expected), trace.observations)
    }

    @Test
    fun `uppercase keeps precedence over unexpected key in both candidate stages`() {
        for (zhuyin in listOf(false, true)) {
            val trace = Trace(Fixtures::engine)
            if (zhuyin) {
                trace.enterZhuyin()
                trace.type("5j/")
                trace.step(ImeEvent.Space)
            } else {
                trace.type("q`")
            }
            rejected(trace, 'A', key(ObservationReason.SHIFT_UPPERCASE,
                if (zhuyin) "5j/" else "q", if (zhuyin) CodeKind.ZHUYIN else CodeKind.HOMOPHONE))
        }
    }

    @Test
    fun `candidate digit rejection records the actual wildcard homophone or Zhuyin kind`() {
        for (kind in listOf(CodeKind.WILDCARD, CodeKind.HOMOPHONE, CodeKind.ZHUYIN)) {
            val trace = Trace(Fixtures::engine)
            val raw = when (kind) {
                CodeKind.WILDCARD -> "q*".also { trace.type(it) }
                CodeKind.HOMOPHONE -> "q".also { trace.type("q`") }
                CodeKind.ZHUYIN -> "5j/".also { trace.enterZhuyin(); trace.type(it); trace.step(ImeEvent.Space) }
                else -> error("test scenario requires a candidate stage")
            }
            assertTrue(trace.observed.candidates.size in 1..9)
            rejected(trace, '9', key(ObservationReason.INVALID_CANDIDATE_DIGIT, raw, kind))
        }
    }

    @Test
    fun `all four languages are captured at the true rejection branch`() {
        for (language in Language.entries) {
            val trace = Trace {
                smallEngine().also { engine ->
                    val table = CompiledTable.build(listOf(TableEntry("a", "合成")))
                    engine.setTables(table, Readings.EMPTY, Language.entries.drop(1).associateWith { table })
                    assertTrue(engine.selectLanguage(language))
                }
            }
            trace.type("a")
            rejected(trace, '!', key(ObservationReason.INVALID_CODE_KEY, "a", language = language))
        }
    }

    @Test
    fun `true rejection with empty raw code records typed unavailable instead of an entry marker`() {
        for (zhuyin in listOf(false, true)) {
            val trace = Trace(::smallEngine)
            if (zhuyin) trace.enterZhuyin() else trace.step(ImeEvent.HomophoneKey)
            rejected(trace, if (zhuyin) '!' else 'A', key(
                if (zhuyin) ObservationReason.INVALID_ZHUYIN_KEY else ObservationReason.SHIFT_UPPERCASE,
                null, if (zhuyin) CodeKind.ZHUYIN else CodeKind.HOMOPHONE, unavailable = CodeUnavailableReason.EMPTY,
            ))
        }
    }

    @Test
    fun `more than 64 code points are unavailable without truncating distinct accepted codes`() {
        for (raw in listOf("*".repeat(65), "\uD83D\uDE00".repeat(65))) {
            val trace = Trace { LiuEngine(CompiledTable.build(listOf(TableEntry(raw, "合成候選")))) }
            trace.type(raw)
            assertEquals(raw, trace.observed.composing)
            rejected(trace, '!', key(ObservationReason.INVALID_CODE_KEY, null,
                if ('*' in raw) CodeKind.WILDCARD else CodeKind.LIU, unavailable = CodeUnavailableReason.TOO_LONG))
        }
    }

    @Test
    fun `malformed Unicode control and blank accepted code remain typed unavailable at rejection`() {
        for (raw in listOf("\uD800", "\uDC00", "a\u0000", "\t", " ", "\u00A0")) {
            val trace = Trace { LiuEngine(CompiledTable.build(listOf(TableEntry(raw, "合成候選")))) }
            trace.type(raw)
            assertEquals(raw, trace.observed.composing)
            rejected(trace, '!', key(ObservationReason.INVALID_CODE_KEY, null, unavailable = CodeUnavailableReason.INVALID_TEXT))
        }
    }

    @Test
    fun `64 supplementary code points preserve exact raw code rather than a UTF-16 truncation`() {
        val raw = "\uD83D\uDE00".repeat(64)
        val trace = Trace { LiuEngine(CompiledTable.build(listOf(TableEntry(raw, "合成候選")))) }
        trace.type(raw)
        rejected(trace, '!', key(ObservationReason.INVALID_CODE_KEY, raw))
    }

    @Test
    fun `emitted keys stay independent after reset and subsequent successful commit`() {
        val trace = Trace(::smallEngine)
        trace.type("a!")
        trace.type("x!")
        trace.type("a")
        trace.step(ImeEvent.Space, EngineResult(true, "甲"))
        assertFalse(trace.observed.isComposing)
        assertEquals(listOf(key(ObservationReason.INVALID_CODE_KEY, "a"), key(ObservationReason.INVALID_CODE_KEY, "x")), trace.observations)
        assertNotSame(trace.observations[0], trace.observations[1])
    }

    @Test
    fun `observer exceptions and errors preserve original input and close the observer gate`() {
        for (failure in listOf(IllegalStateException("synthetic observer failure"), AssertionError("synthetic observer failure"))) {
            val trace = Trace(::smallEngine)
            var attempts = 0
            trace.observed.analysisObserver = { attempts++; throw failure }
            trace.type("a!")
            assertTrue(trace.observed.failed)
            assertEquals("", trace.observed.composing)
            trace.type("x!")
            assertTrue(trace.observed.failed)
            assertEquals(1, attempts)
            assertNull(trace.observed.analysisObserver)
            trace.type("a")
            trace.step(ImeEvent.Space, EngineResult(true, "甲"))
            assertEquals(1, attempts)
        }
    }

    @Test
    fun `unconfirmed ordinary wildcard and homophone prefixes explicitly produce zero observations`() {
        for (kind in listOf(CodeKind.LIU, CodeKind.WILDCARD, CodeKind.HOMOPHONE)) {
            val trace = Trace(::smallEngine)
            if (kind == CodeKind.HOMOPHONE) trace.step(ImeEvent.HomophoneKey)
            trace.type(if (kind == CodeKind.WILDCARD) "x*a" else "ax")
            assertTrue(trace.observed.isComposing)
            assertTrue(trace.observed.candidates.isEmpty())
            assertFalse(trace.observed.failed)
            trace.assertSilent()
        }
    }

    @Test
    fun `empty Space and homophone entry only Space explicitly produce zero observations`() {
        val trace = Trace(::smallEngine)
        assertSame(EngineResult.PASS, trace.step(ImeEvent.Space, EngineResult.PASS))
        trace.step(ImeEvent.HomophoneKey, EngineResult.CONSUMED)
        assertEquals("'", trace.observed.displayComposing)
        trace.step(ImeEvent.Space, EngineResult(true, " "))
        assertFalse(trace.observed.isComposing)
        assertFalse(trace.observed.failed)
        trace.assertSilent()
    }

    @Test
    fun `empty tone-only and unconfirmed Zhuyin explicitly produce zero observations`() {
        for (keys in listOf("", "6", "q", "q7", "5j", "5j/", "Q")) {
            val trace = Trace(Fixtures::engine)
            trace.enterZhuyin()
            trace.type(keys)
            if (keys.isEmpty() || keys == "6") trace.step(ImeEvent.Space, EngineResult.CONSUMED)
            assertEquals(ZhuyinStage.COMPOSING, trace.observed.zhuyinStage)
            assertFalse(trace.observed.failed)
            assertTrue(trace.observed.candidates.isEmpty())
            trace.assertSilent()
        }
    }

    @Test
    fun `invalid Select Backspace and Escape explicitly produce zero observations in real stages`() {
        for (stage in listOf("ordinary", "homophone", "Zhuyin composing", "Zhuyin candidates")) {
            val trace = Trace(Fixtures::engine)
            when (stage) {
                "ordinary" -> trace.type("q")
                "homophone" -> trace.type("q`")
                else -> {
                    trace.enterZhuyin()
                    trace.type("5j/")
                    if (stage == "Zhuyin candidates") trace.step(ImeEvent.Space)
                }
            }
            trace.step(ImeEvent.Select(-1), EngineResult.CONSUMED)
            trace.step(ImeEvent.Select(999), EngineResult.CONSUMED)
            trace.step(ImeEvent.Backspace, EngineResult.CONSUMED)
            trace.step(ImeEvent.Escape)
            trace.step(ImeEvent.Backspace, EngineResult.PASS)
            assertFalse(trace.observed.isComposing)
            assertFalse(trace.observed.failed)
            trace.assertSilent()
        }
    }

    @Test
    fun `English and no table pass through without any observations`() {
        val english = Trace(::smallEngine)
        english.step(EngineEvent.ToggleEnglish, EngineResult.CONSUMED)
        val noTable = Trace { LiuEngine(null) }
        for (trace in listOf(english, noTable)) {
            for (event in listOf(ImeEvent.Key('a'), ImeEvent.Key('!'), ImeEvent.Key('A'), ImeEvent.Space,
                ImeEvent.HomophoneKey, ImeEvent.Select(999), ImeEvent.Enter)) {
                assertSame(EngineResult.PASS, trace.step(event, EngineResult.PASS))
            }
            assertFalse(trace.observed.failed)
            trace.assertSilent()
        }
    }

    @Test
    fun `successful selections raw Enter and paging explicitly produce zero observations`() {
        val trace = Trace(Fixtures::engine)
        trace.type("a")
        trace.step(ImeEvent.PageDown, EngineResult.CONSUMED)
        assertEquals(10, trace.observed.pageStart)
        trace.step(ImeEvent.PageUp, EngineResult.CONSUMED)
        trace.step(ImeEvent.Select(0), EngineResult(true, "甲"))
        trace.type("ba")
        trace.step(ImeEvent.Key('1'), EngineResult(true, "月"))
        trace.type("ba")
        trace.step(ImeEvent.Key('v'), EngineResult(true, "月"))
        trace.type("xv")
        trace.step(ImeEvent.Enter, EngineResult(true, "xv"))
        trace.type("q`")
        trace.step(ImeEvent.Key('='), EngineResult.CONSUMED)
        trace.step(ImeEvent.Key('-'), EngineResult.CONSUMED)
        trace.step(ImeEvent.Select(2), EngineResult(true, "忠"))
        assertEquals(CodeHint("忠", listOf("qa")), trace.observed.codeHint)
        trace.enterZhuyin()
        trace.type("5j/")
        trace.step(ImeEvent.Space, EngineResult.CONSUMED)
        trace.step(ImeEvent.Space, EngineResult(true, "中"))
        assertFalse(trace.observed.isComposing)
        trace.assertSilent()
    }

    @Test
    fun `observer is null by default and removal leaves original refusal and no-match behavior`() {
        val trace = Trace(::smallEngine)
        assertNull(trace.original.analysisObserver)
        trace.observed.analysisObserver = null
        trace.type("a!")
        assertTrue(trace.observed.failed)
        trace.type("ax")
        trace.step(ImeEvent.Space, EngineResult(true, " "))
        assertFalse(trace.observed.failed)
        assertFalse(trace.observed.isComposing)
        trace.assertSilent()
    }
}
