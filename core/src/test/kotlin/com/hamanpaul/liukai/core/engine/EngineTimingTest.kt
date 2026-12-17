package com.hamanpaul.liukai.core.engine

import com.hamanpaul.liukai.core.Fixtures
import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.TableEntry
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertFailsWith
import kotlin.test.assertNull
import kotlin.test.assertSame
import kotlin.test.assertTrue

/** Integration cases call actual engine/query paths; focused helper cases verify callback isolation. */
class EngineTimingTest {
    private data class Span(
        val phase: EngineTimingPhase,
        val startNs: Long,
        val durationNs: Long,
        val result: EngineTimingResult,
    )

    private class Probe {
        var clockReads = 0
        var nextNs = 0L
        val spans = mutableListOf<Span>()
        val timing = EngineTiming(
            clock = { clockReads++; nextNs.also { nextNs += 10L } },
            sink = { phase, start, duration, result -> spans += Span(phase, start, duration, result) },
        )

        fun clear() {
            clockReads = 0
            nextNs = 0L
            spans.clear()
        }
    }

    private fun smallEngine(config: EngineConfig = EngineConfig(vrsf = mapOf('v' to 1))): LiuEngine =
        LiuEngine(CompiledTable.build(listOf(
            TableEntry("a", "甲"), TableEntry("a", "乙"), TableEntry("ab", "丙"), TableEntry("x", "丁"),
        )), config = config)

    @Test
    fun `nullable off path runs original input and nextKeys without clock or sink`() {
        val engine = smallEngine()
        val probe = Probe()
        engine.timing = probe.timing
        engine.timing = null
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('a')))
        assertEquals(setOf('b', 'v'), engine.nextKeys)
        assertEquals(EngineResult(true, "乙"), engine.handle(ImeEvent.Key('v')))
        assertEquals(EngineResult.PASS, engine.handle(ImeEvent.Space))
        assertEquals(0, probe.clockReads)
        assertTrue(probe.spans.isEmpty())
    }

    @Test
    fun `actual candidate query produces nested inclusive lookup build and handle spans`() {
        val engine = smallEngine()
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('a')))
        assertEquals(listOf("甲", "乙"), engine.candidates.map { it.text })
        assertEquals(listOf(
            Span(EngineTimingPhase.LOOKUP, 20L, 10L, EngineTimingResult.OK),
            Span(EngineTimingPhase.CANDIDATE_BUILD, 10L, 30L, EngineTimingResult.OK),
            Span(EngineTimingPhase.ENGINE_HANDLE, 0L, 50L, EngineTimingResult.OK),
        ), probe.spans)
        assertEquals(6, probe.clockReads)
        // Nested durations intentionally overlap; adding them is not end-to-end latency.
        assertTrue(probe.spans.sumOf { it.durationNs } > probe.spans.last().durationNs)
    }

    @Test
    fun `nextKeys actual queries outside handle have lookup spans without a fake handle`() {
        val engine = smallEngine()
        engine.handle(ImeEvent.Key('a'))
        val probe = Probe()
        engine.timing = probe.timing
        assertEquals(setOf('b', 'v'), engine.nextKeys)
        assertEquals(listOf(
            Span(EngineTimingPhase.LOOKUP, 0L, 10L, EngineTimingResult.OK),
            Span(EngineTimingPhase.LOOKUP, 20L, 10L, EngineTimingResult.OK),
        ), probe.spans)
        assertEquals(4, probe.clockReads)
        engine.reset()
        probe.clear()
        assertNull(engine.nextKeys)
        assertEquals(0, probe.clockReads)
        assertTrue(probe.spans.isEmpty())
    }

    @Test
    fun `VRSF selection measures its actual prefix and exact-code queries once each`() {
        val engine = smallEngine()
        engine.handle(ImeEvent.Key('a'))
        val probe = Probe()
        engine.timing = probe.timing
        assertEquals(EngineResult(true, "乙"), engine.handle(ImeEvent.Key('v')))
        assertCounts(probe, lookups = 2, builds = 0, handles = 1)
        assertTrue(probe.spans.all { it.result == EngineTimingResult.OK })
        assertFalse(engine.isComposing)
    }

    @Test
    fun `digit selection measures actual prefix query while preserving chosen candidate`() {
        val engine = smallEngine()
        engine.handle(ImeEvent.Key('a'))
        val probe = Probe()
        engine.timing = probe.timing
        assertEquals(EngineResult(true, "乙"), engine.handle(ImeEvent.Key('1')))
        assertCounts(probe, lookups = 1, builds = 0, handles = 1)
    }

    @Test
    fun `digit which extends a valid code keeps query and candidate-building paths`() {
        val engine = LiuEngine(CompiledTable.build(listOf(TableEntry("a", "甲"), TableEntry("a1", "乙"))))
        engine.handle(ImeEvent.Key('a'))
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('1')))
        assertEquals("a1", engine.composing)
        assertEquals(listOf(Candidate("乙")), engine.candidates)
        assertCounts(probe, lookups = 2, builds = 1, handles = 1)
    }

    @Test
    fun `wildcard query and candidate annotations stay intact without redundant getter queries`() {
        val engine = smallEngine()
        engine.handle(ImeEvent.Key('a'))
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('*')))
        assertEquals(listOf(Candidate("甲", "a"), Candidate("乙", "a"), Candidate("丙", "ab")), engine.candidates)
        assertCounts(probe, lookups = 1, builds = 1, handles = 1)
        probe.clear()
        assertNull(engine.nextKeys)
        assertEquals(0, probe.clockReads)
        assertTrue(probe.spans.isEmpty())
    }

    @Test
    fun `homophone lookup and annotations are timed at the real reading calls`() {
        val engine = Fixtures.engine()
        engine.handle(ImeEvent.Key('q'))
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('`')))
        assertEquals(listOf("中", "鐘", "忠"), engine.candidates.map { it.text })
        assertCounts(probe, lookups = 4, builds = 1, handles = 1)
        probe.clear()
        assertEquals(EngineResult(true, "忠"), engine.handle(ImeEvent.Select(2)))
        assertEquals(CodeHint("忠", listOf("qa")), engine.codeHint)
        assertCounts(probe, lookups = 1, builds = 0, handles = 1)
    }

    @Test
    fun `homophone character without reading retains its own fallback with timing on or off`() {
        for (enabled in listOf(false, true)) {
            val engine = LiuEngine(CompiledTable.build(listOf(TableEntry("a", "未"))))
            engine.handle(ImeEvent.Key('a'))
            val probe = Probe()
            engine.timing = if (enabled) probe.timing else null
            assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.HomophoneKey))
            assertEquals("未", engine.homophoneOf)
            assertEquals(listOf(Candidate("未", "無讀音資料")), engine.candidates)
            assertFalse(engine.failed)
            if (enabled) {
                assertCounts(probe, lookups = 2, builds = 1, handles = 1)
                assertTrue(probe.spans.all { it.result == EngineTimingResult.OK })
            } else {
                assertEquals(0, probe.clockReads)
                assertTrue(probe.spans.isEmpty())
            }
        }
    }

    @Test
    fun `last Backspace really clears candidates without lookup with timing on or off`() {
        for (enabled in listOf(false, true)) {
            val engine = smallEngine()
            engine.handle(ImeEvent.Key('a'))
            assertEquals(listOf(Candidate("甲"), Candidate("乙")), engine.candidates)
            val probe = Probe()
            engine.timing = if (enabled) probe.timing else null
            assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Backspace))
            assertEquals("", engine.composing)
            assertTrue(engine.candidates.isEmpty())
            assertFalse(engine.isComposing)
            assertFalse(engine.failed)
            if (enabled) {
                assertEquals(listOf(
                    Span(EngineTimingPhase.CANDIDATE_BUILD, 10L, 10L, EngineTimingResult.OK),
                    Span(EngineTimingPhase.ENGINE_HANDLE, 0L, 30L, EngineTimingResult.OK),
                ), probe.spans)
                assertCounts(probe, lookups = 0, builds = 1, handles = 1)
            } else {
                assertEquals(0, probe.clockReads)
                assertTrue(probe.spans.isEmpty())
            }
        }
    }

    @Test
    fun `direct Zhuyin query times reading lookup and actual candidate construction`() {
        val engine = Fixtures.engine()
        engine.handle(ImeEvent.HomophoneKey)
        engine.handle(ImeEvent.HomophoneKey)
        "5j/".forEach { engine.handle(ImeEvent.Key(it)) }
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Space))
        assertEquals(ZhuyinStage.CANDIDATES, engine.zhuyinStage)
        assertEquals(listOf("中", "鐘", "忠"), engine.candidates.map { it.text })
        assertCounts(probe, lookups = 4, builds = 1, handles = 1)
    }

    @Test
    fun `incomplete and unmatched Zhuyin retain behavior without invented candidate work`() {
        val engine = Fixtures.engine()
        engine.handle(ImeEvent.HomophoneKey)
        engine.handle(ImeEvent.HomophoneKey)
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Space))
        assertCounts(probe, lookups = 0, builds = 0, handles = 1)
        engine.timing = null
        engine.handle(ImeEvent.Key('q'))
        probe.clear()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Space))
        assertEquals(ZhuyinStage.COMPOSING, engine.zhuyinStage)
        assertEquals("ㄆ", engine.zhuyinText)
        assertTrue(engine.candidates.isEmpty())
        assertCounts(probe, lookups = 1, builds = 0, handles = 1)
        assertTrue(probe.spans.all { it.result == EngineTimingResult.OK })
    }

    @Test
    fun `handle failure is current-call rejection while subsequent normal PASS is ok`() {
        val engine = smallEngine()
        engine.handle(ImeEvent.Key('a'))
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('!')))
        assertTrue(engine.failed)
        assertEquals(listOf(EngineTimingResult.FAILED), probe.spans.map { it.result })
        assertCounts(probe, lookups = 0, builds = 0, handles = 1)
        probe.clear()
        assertSame(EngineResult.PASS, engine.handle(ImeEvent.Space))
        assertFalse(engine.failed)
        assertEquals(listOf(Span(EngineTimingPhase.ENGINE_HANDLE, 0L, 10L, EngineTimingResult.OK)), probe.spans)
    }

    @Test
    fun `diagnostic sink failure never changes nested input output or callback completion`() {
        val engine = smallEngine()
        var ticks = 0L
        val attempts = mutableListOf<EngineTimingPhase>()
        engine.timing = EngineTiming(
            clock = { val at = ticks; ticks += 1L; at * 10L },
            sink = { phase, _, _, _ -> attempts += phase; throw AssertionError("diagnostic sink failure") },
        )
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('a')))
        assertEquals(listOf(Candidate("甲"), Candidate("乙")), engine.candidates)
        assertEquals(listOf(EngineTimingPhase.LOOKUP, EngineTimingPhase.CANDIDATE_BUILD, EngineTimingPhase.ENGINE_HANDLE), attempts)
        assertEquals(6L, ticks)
    }

    @Test
    fun `failed diagnostic callback cannot replace completed action or emit an untrusted span`() {
        val probe = Probe()
        var actionCalls = 0
        var failedCalls = 0
        val outcome = runCatching {
            probe.timing.measure(EngineTimingPhase.ENGINE_HANDLE, failed = {
                failedCalls++
                throw AssertionError("synthetic failed callback")
            }) {
                actionCalls++
                42
            }
        }

        assertEquals(1, actionCalls)
        assertEquals(1, failedCalls)
        assertNull(outcome.exceptionOrNull(), "diagnostic classification must not replace a completed action")
        assertEquals(42, outcome.getOrThrow())
        assertEquals(2, probe.clockReads)
        assertTrue(probe.spans.isEmpty(), "failed diagnostic classification must not emit a span")
    }

    @Test
    fun `throwing action keeps its original exception without consulting failed diagnostic callback`() {
        val probe = Probe()
        val original = IllegalStateException("synthetic action failure")
        var actionCalls = 0
        var failedCalls = 0
        val thrown = assertFailsWith<IllegalStateException> {
            probe.timing.measure<Int>(EngineTimingPhase.ENGINE_HANDLE, failed = {
                failedCalls++
                throw AssertionError("failed callback must not run after action failure")
            }) {
                actionCalls++
                throw original
            }
        }

        assertSame(original, thrown)
        assertEquals(1, actionCalls)
        assertEquals(0, failedCalls)
        assertEquals(listOf(Span(EngineTimingPhase.ENGINE_HANDLE, 0L, 10L, EngineTimingResult.FAILED)), probe.spans)
    }

    @Test
    fun `diagnostic clock failure never skips actual engine work`() {
        val engine = smallEngine()
        var calls = 0
        var records = 0
        engine.timing = EngineTiming(
            clock = { calls++; throw AssertionError("diagnostic clock failure") },
            sink = { _, _, _, _ -> records++ },
        )
        assertSame(EngineResult.CONSUMED, engine.handle(ImeEvent.Key('a')))
        assertEquals(listOf(Candidate("甲"), Candidate("乙")), engine.candidates)
        assertEquals(setOf('b', 'v'), engine.nextKeys)
        assertEquals(EngineResult(true, "乙"), engine.handle(ImeEvent.Key('v')))
        assertTrue(calls > 0)
        assertEquals(0, records)
    }

    @Test
    fun `original engine exception survives successful timing finally`() {
        val original = IllegalStateException("synthetic engine body failure")
        val engine = engineThrowingOnNextKey(original)
        val probe = Probe()
        engine.timing = probe.timing
        assertSame(original, assertFailsWith<IllegalStateException> { engine.handle(ImeEvent.Key('b')) })
        assertEquals(listOf(Span(EngineTimingPhase.ENGINE_HANDLE, 0L, 10L, EngineTimingResult.FAILED)), probe.spans)
    }

    @Test
    fun `diagnostic sink failure cannot replace original engine exception`() {
        val original = IllegalStateException("synthetic engine body failure")
        val engine = engineThrowingOnNextKey(original)
        var result: EngineTimingResult? = null
        engine.timing = EngineTiming(
            clock = { 10L },
            sink = { _, _, _, status -> result = status; throw AssertionError("diagnostic failure") },
        )
        assertSame(original, assertFailsWith<IllegalStateException> { engine.handle(ImeEvent.Key('b')) })
        assertEquals(EngineTimingResult.FAILED, result)
    }

    @Test
    fun `end-clock failure cannot replace original engine exception`() {
        val original = IllegalStateException("synthetic engine body failure")
        val engine = engineThrowingOnNextKey(original)
        var clockReads = 0
        var records = 0
        engine.timing = EngineTiming(
            clock = { if (++clockReads == 1) 10L else throw AssertionError("end-clock failure") },
            sink = { _, _, _, _ -> records++ },
        )
        assertSame(original, assertFailsWith<IllegalStateException> { engine.handle(ImeEvent.Key('b')) })
        assertEquals(2, clockReads)
        assertEquals(0, records)
    }

    @Test
    fun `invalid clock values never emit negative backwards or overflowing spans`() {
        val pairs = listOf(-1L to 0L, 10L to 9L, 0L to -1L,
            Long.MIN_VALUE to Long.MAX_VALUE, Long.MAX_VALUE to Long.MIN_VALUE)
        for ((start, end) in pairs) {
            val engine = LiuEngine(null)
            val spans = mutableListOf<Span>()
            var reads = 0
            engine.timing = EngineTiming(
                clock = { if (reads++ == 0) start else end },
                sink = { phase, at, duration, result -> spans += Span(phase, at, duration, result) },
            )
            assertSame(EngineResult.PASS, engine.handle(ImeEvent.Space))
            assertTrue(spans.isEmpty(), "invalid clock pair $start/$end emitted a sample")
        }
    }

    @Test
    fun `valid zero and Long boundary durations are preserved without clamping`() {
        for ((start, end) in listOf(0L to 0L, 0L to Long.MAX_VALUE, (Long.MAX_VALUE - 1L) to Long.MAX_VALUE)) {
            val engine = LiuEngine(null)
            var reads = 0
            val spans = mutableListOf<Span>()
            engine.timing = EngineTiming(
                clock = { if (reads++ == 0) start else end },
                sink = { phase, at, duration, result -> spans += Span(phase, at, duration, result) },
            )
            assertSame(EngineResult.PASS, engine.handle(ImeEvent.Space))
            assertEquals(listOf(Span(EngineTimingPhase.ENGINE_HANDLE, start, end - start, EngineTimingResult.OK)), spans)
        }
    }

    @Test
    fun `timed and untimed actual input sequences produce identical engine results and state`() {
        val plain = Fixtures.engine()
        val observed = Fixtures.engine()
        val probe = Probe()
        observed.timing = probe.timing
        val events = listOf(ImeEvent.Key('q'), ImeEvent.Key('`'), ImeEvent.Select(2),
            ImeEvent.Key('b'), ImeEvent.Key('a'), ImeEvent.Key('v'), ImeEvent.Key('x'),
            ImeEvent.Key('v'), ImeEvent.Space, ImeEvent.Select(999), EngineEvent.ToggleEnglish,
            ImeEvent.Key('z'), EngineEvent.ToggleEnglish, ImeEvent.HomophoneKey,
            ImeEvent.HomophoneKey, ImeEvent.Key('5'), ImeEvent.Key('j'), ImeEvent.Key('/'),
            ImeEvent.Space, ImeEvent.Select(0), ImeEvent.Key('a'), ImeEvent.Escape,
            ImeEvent.Key('a'), ImeEvent.Key('b'), EngineEvent.ToggleEnglish, EngineEvent.ToggleEnglish,
            ImeEvent.Key('q'), ImeEvent.HomophoneKey, EngineEvent.ToggleEnglish, EngineEvent.ToggleEnglish,
            ImeEvent.Key('a'), EngineEvent.EnterSymbols, EngineEvent.ToggleEnglish)
        for (event in events) {
            assertEquals(plain.handle(event), observed.handle(event))
            assertEquals(plain.mode, observed.mode)
            assertEquals(plain.composing, observed.composing)
            assertEquals(plain.candidates, observed.candidates)
            assertEquals(plain.failed, observed.failed)
            assertEquals(plain.codeHint, observed.codeHint)
            assertEquals(plain.zhuyinStage, observed.zhuyinStage)
            assertEquals(plain.nextKeys, observed.nextKeys)
        }
        assertEquals(events.size, probe.spans.count { it.phase == EngineTimingPhase.ENGINE_HANDLE })
        assertTrue(probe.spans.all { it.startNs >= 0L && it.durationNs >= 0L })
    }

    private fun engineThrowingOnNextKey(original: IllegalStateException): LiuEngine {
        val throwingVrsf = object : Map<Char, Int> by emptyMap() {
            override fun get(key: Char): Int? = throw original
        }
        return smallEngine(EngineConfig(vrsf = throwingVrsf)).also { it.handle(ImeEvent.Key('a')) }
    }

    private fun assertCounts(probe: Probe, lookups: Int, builds: Int, handles: Int) {
        assertEquals(lookups, probe.spans.count { it.phase == EngineTimingPhase.LOOKUP })
        assertEquals(builds, probe.spans.count { it.phase == EngineTimingPhase.CANDIDATE_BUILD })
        assertEquals(handles, probe.spans.count { it.phase == EngineTimingPhase.ENGINE_HANDLE })
        assertEquals((lookups + builds + handles) * 2, probe.clockReads)
    }
}
