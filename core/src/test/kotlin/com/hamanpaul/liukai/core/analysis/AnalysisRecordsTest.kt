package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class AnalysisRecordsTest {
    @Test
    fun `two explicit confirmations count twice while first accepted event time survives clock rollback`() {
        val records = AnalysisRecords()
        val key = PairKey("合成誤字", "合成正字")
        records.confirmPair(key, eventUtcMs = 2000L)
        records.confirmPair(key, eventUtcMs = 1000L)

        val pair = records.snapshot().pairs.singleOrNull()
        assertEquals(2L, pair?.count, "same pair must retain both explicit confirmations")
        assertEquals(1, records.snapshot().pairs.size)
        assertEquals(key, pair?.key)
        assertEquals(PairCategory.UNKNOWN, pair?.category)
        assertEquals(2000L, pair?.firstSeenUtcMs, "firstSeen is the first accepted event, not minimum or ACK time")
        assertEquals(2000L, pair?.lastSeenUtcMs, "lastSeen cannot move backward")
    }

    @Test
    fun `category editing changes metadata without adding confirmation count or event time`() {
        val initial = ConfirmedPair(PairKey("誤", "正"), PairCategory.UNKNOWN, 7L, 100L, 200L)
        val records = AnalysisRecords(AnalysisSnapshot(pairs = listOf(initial)))

        records.editCategory(initial.key, PairCategory.CANDIDATE_SELECTION)

        val pairs = records.snapshot().pairs
        val edited = pairs.singleOrNull()
        assertEquals(1, pairs.size, "category is not part of the pair key")
        assertEquals(7L, edited?.count)
        assertEquals(100L, edited?.firstSeenUtcMs)
        assertEquals(200L, edited?.lastSeenUtcMs)
        assertEquals(PairCategory.CANDIDATE_SELECTION, edited?.category)
        assertEquals(initial.key, edited?.key)
    }

    @Test
    fun `observation aggregation uses every key field including language and typed unavailable reason`() {
        val records = AnalysisRecords()
        val base = ObservationKey(ObservationKind.REJECTED, ObservationReason.UNKNOWN,
            CodeKind.LIU, Language.TRADITIONAL, "ab", null)
        val keys = listOf(
            base,
            base.copy(kind = ObservationKind.NO_MATCH),
            base.copy(reason = ObservationReason.INVALID_CODE_KEY),
            base.copy(codeKind = CodeKind.WILDCARD),
        ) + Language.entries.filter { it != Language.TRADITIONAL }.map { base.copy(language = it) } + listOf(
            base.copy(codeSnapshot = "Ab"),
            base.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.EMPTY),
            base.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.TOO_LONG),
            base.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.INVALID_TEXT),
        )
        keys.forEachIndexed { index, key -> records.observe(key, eventUtcMs = 1000L + index) }
        records.observe(base, eventUtcMs = 2000L)

        val observations = records.snapshot().observations
        val expected = keys.associateWith { if (it == base) 2L else 1L }
        assertEquals(expected, observations.associate { it.key to it.count }, "distinct full keys must not merge")
        assertEquals(11, observations.size)
        assertEquals(EngineObservation(base, 2L, 1000L, 2000L), observations.singleOrNull { it.key == base })
        assertEquals(3, observations.count { it.key.codeSnapshot == null })
        assertTrue(observations.filter { it.key.codeSnapshot == null }.all { it.key.unavailableReason != null })
        assertTrue(records.snapshot().pairs.isEmpty(), "engine facts must not invent confirmed corrections")
    }

    @Test
    fun `pair keys preserve leading and trailing spaces in both wrong and correct text`() {
        val records = AnalysisRecords()
        val keys = listOf(
            PairKey(" 合成 ", "正"), PairKey("合成", "正"),
            PairKey("合成 ", "正"), PairKey("合成", " 正 "),
        )
        keys.forEachIndexed { index, key -> records.confirmPair(key, eventUtcMs = 1000L + index) }

        val pairs = records.snapshot().pairs
        assertEquals(keys.toSet(), pairs.map { it.key }.toSet(), "text must not be trimmed")
        assertEquals(4, pairs.size)
        assertTrue(pairs.all { it.count == 1L })
    }

    @Test
    fun `pair keys preserve case width and traditional simplified distinctions`() {
        val records = AnalysisRecords()
        val keys = listOf(
            PairKey("Aa", "對"), PairKey("aa", "對"), PairKey("Ａa", "對"),
            PairKey("臺", "對"), PairKey("台", "對"), PairKey("国", "對"), PairKey("國", "對"),
            PairKey("same", "Right"), PairKey("same", "right"),
        )
        keys.forEachIndexed { index, key -> records.confirmPair(key, eventUtcMs = 1000L + index) }

        val pairs = records.snapshot().pairs
        assertEquals(keys.toSet(), pairs.map { it.key }.toSet(), "text must not be case folded or converted")
        assertEquals(9, pairs.size)
        assertTrue(pairs.all { it.count == 1L })
    }

    @Test
    fun `pair keys preserve canonical compatibility and supplementary Unicode representation`() {
        val records = AnalysisRecords()
        val keys = listOf(
            PairKey("\u00e9", "示例"), PairKey("e\u0301", "示例"),
            PairKey("𝔄", "示例"), PairKey("A", "示例"),
            PairKey("𠀀", "示例"), PairKey("𠀁", "示例"),
        )
        keys.forEachIndexed { index, key -> records.confirmPair(key, eventUtcMs = 1000L + index) }

        val pairs = records.snapshot().pairs
        assertEquals(keys.toSet(), pairs.map { it.key }.toSet(), "text must not be normalized or split into UTF-16 halves")
        assertEquals(6, pairs.size)
        assertTrue(pairs.all { it.count == 1L })
    }
    @Test
    fun `restored near max counts saturate without changing category first event or last max time`() {
        val pair = pairRecord(count = Long.MAX_VALUE - 1L, category = PairCategory.TYPO)
        val observation = observationRecord(count = Long.MAX_VALUE - 1L)
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair), listOf(observation)))

        records.confirmPair(pair.key, 300L)
        records.observe(observation.key, 310L)
        assertEquals(pair.copy(count = Long.MAX_VALUE, lastSeenUtcMs = 300L), records.snapshot().pairs.single())
        assertEquals(observation.copy(count = Long.MAX_VALUE, lastSeenUtcMs = 310L), records.snapshot().observations.single())
        records.confirmPair(pair.key, 250L)
        records.observe(observation.key, 260L)
        assertEquals(pair.copy(count = Long.MAX_VALUE, lastSeenUtcMs = 300L), records.snapshot().pairs.single())
        assertEquals(observation.copy(count = Long.MAX_VALUE, lastSeenUtcMs = 310L), records.snapshot().observations.single())
    }

    @Test
    fun `previous snapshot stays immutable after later confirmation observation and category edits`() {
        val pair = pairRecord(count = 1L)
        val observation = observationRecord(count = 1L)
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair), listOf(observation)))
        val old = records.snapshot()

        records.confirmPair(pair.key, 300L)
        records.observe(observation.key, 310L)
        records.editCategory(pair.key, PairCategory.MISSED_INPUT)

        assertEquals(AnalysisSnapshot(listOf(pair), listOf(observation)), old)
        assertEquals(2L, records.snapshot().pairs.single().count)
        assertEquals(PairCategory.MISSED_INPUT, records.snapshot().pairs.single().category)
        assertFailsWith<UnsupportedOperationException> { (old.pairs as MutableList<ConfirmedPair>).clear() }
        assertFailsWith<UnsupportedOperationException> { (old.observations as MutableList<EngineObservation>).clear() }
    }

    @Test
    fun `initial mutable collections are captured rather than kept as live aggregation state`() {
        val pair = pairRecord()
        val observation = observationRecord()
        val pairs = mutableListOf(pair)
        val observations = mutableListOf(observation)
        val records = AnalysisRecords(AnalysisSnapshot(pairs, observations))

        pairs.clear()
        pairs.add(pair.copy(key = PairKey("另一誤字", "另一正字")))
        observations.clear()
        observations.add(observation.copy(key = observation.key.copy(codeSnapshot = "different")))

        assertEquals(AnalysisSnapshot(listOf(pair), listOf(observation)), records.snapshot())
    }

    @Test
    fun `initial duplicate pair keys are rejected even when category and counts differ`() {
        val pair = pairRecord()
        assertFailsWith<IllegalArgumentException> {
            AnalysisRecords(AnalysisSnapshot(pairs = listOf(pair, pair.copy(category = PairCategory.TYPO, count = 2L))))
        }
    }

    @Test
    fun `initial duplicate complete observation keys are rejected rather than overwritten`() {
        val observation = observationRecord()
        assertFailsWith<IllegalArgumentException> {
            AnalysisRecords(AnalysisSnapshot(observations = listOf(observation, observation.copy(count = 2L))))
        }
    }

    @Test
    fun `pair confirmation rejects blank wrong or correct text without changing prior state`() {
        for (blank in listOf("", " ", "　", "\u00a0")) {
            assertPairRejected(PairKey(blank, "正"))
            assertPairRejected(PairKey("誤", blank))
        }
    }

    @Test
    fun `pair confirmation rejects exactly identical wrong and correct text`() {
        for (same in listOf("同", " same ", "𠀀")) assertPairRejected(PairKey(same, same))
    }

    @Test
    fun `pair confirmation rejects unpaired high low and reversed surrogates in either text`() {
        for (bad in listOf("\uD800", "\uDC00", "A\uD800B", "\uDC00\uD800")) {
            assertPairRejected(PairKey(bad, "正"))
            assertPairRejected(PairKey("誤", bad))
        }
    }

    @Test
    fun `pair confirmation rejects C0 DEL and C1 controls in either text`() {
        for (bad in listOf("A\tB", "A\nB", "A\rB", "A\u0000B", "A\u001fB", "A\u007fB", "A\u0085B", "A\u009fB")) {
            assertPairRejected(PairKey(bad, "正"))
            assertPairRejected(PairKey("誤", bad))
        }
    }

    @Test
    fun `pair cap counts code points rather than UTF16 units or grapheme clusters`() {
        for (tooLong in listOf("x".repeat(65), "𠀀".repeat(65), "e\u0301".repeat(33))) {
            assertPairRejected(PairKey(tooLong, "正"))
            assertPairRejected(PairKey("誤", tooLong))
        }
    }

    @Test
    fun `valid pair boundaries retain spaces representation and 64 supplementary code points`() {
        val supplementary = "𠀀".repeat(64)
        val keys = listOf(PairKey(supplementary, "正"), PairKey("誤", supplementary),
            PairKey(" e\u0301 ", "é"), PairKey("Ａ", "A"), PairKey(" left ", "right "))
        val records = AnalysisRecords()
        keys.forEach { records.confirmPair(it, Long.MAX_VALUE) }
        assertEquals(keys.toSet(), records.snapshot().pairs.map { it.key }.toSet())
        assertTrue(records.snapshot().pairs.all { it.firstSeenUtcMs == Long.MAX_VALUE && it.lastSeenUtcMs == Long.MAX_VALUE })
    }

    @Test
    fun `observation requires exactly one raw code or typed unavailable reason`() {
        val base = observationRecord().key
        assertObservationRejected(base.copy(codeSnapshot = null, unavailableReason = null))
        assertObservationRejected(base.copy(unavailableReason = CodeUnavailableReason.EMPTY))
    }

    @Test
    fun `observation kind rejects reasons reserved for the other fact kind`() {
        val noMatchReasons = listOf(ObservationReason.NO_MATCH_AT_CONFIRMATION, ObservationReason.ZHUYIN_NO_MATCH)
        val rejectedReasons = ObservationReason.entries.filter { it != ObservationReason.UNKNOWN && it !in noMatchReasons }
        val base = observationRecord().key
        noMatchReasons.forEach { assertObservationRejected(base.copy(kind = ObservationKind.REJECTED, reason = it)) }
        rejectedReasons.forEach { assertObservationRejected(base.copy(kind = ObservationKind.NO_MATCH, reason = it)) }
    }

    @Test
    fun `retained raw code rejects blank controls broken surrogates and over cap text`() {
        for (bad in listOf("", " ", "　", "\u00a0", "A\tB", "A\u007fB", "A\u0085B",
            "\uD800", "\uDC00", "𠀀".repeat(65), "x".repeat(65))) {
            assertObservationRejected(observationRecord().key.copy(codeSnapshot = bad))
        }
    }

    @Test
    fun `valid observation reasons modes exact raw text and typed null alternatives stay distinct`() {
        val base = observationRecord().key
        val noMatch = listOf(ObservationReason.NO_MATCH_AT_CONFIRMATION, ObservationReason.ZHUYIN_NO_MATCH)
        val keys = (ObservationReason.entries.filter { it !in noMatch }.map { base.copy(reason = it) } +
            (noMatch + ObservationReason.UNKNOWN).map { base.copy(kind = ObservationKind.NO_MATCH, reason = it) } +
            CodeKind.entries.map { base.copy(codeKind = it) } +
            Language.entries.map { base.copy(language = it) } +
            CodeUnavailableReason.entries.map { base.copy(codeSnapshot = null, unavailableReason = it) } +
            listOf(" ab ", "é", "e\u0301", "𠀀".repeat(64)).map { base.copy(codeSnapshot = it) }).distinct()
        val records = AnalysisRecords()
        keys.forEachIndexed { index, key -> records.observe(key, index.toLong()) }
        assertEquals(keys.toSet(), records.snapshot().observations.map { it.key }.toSet())
        assertTrue(records.snapshot().observations.all { it.count == 1L })
        assertEquals(3, records.snapshot().observations.count { it.key.codeSnapshot == null })
    }

    @Test
    fun `initial pair content is validated just like a new confirmation`() {
        val pair = pairRecord()
        for (key in listOf(PairKey("", "正"), PairKey("同", "同"), PairKey("誤", "\uD800"),
            PairKey("A\tB", "正"), PairKey("誤", "𠀀".repeat(65)))) {
            assertFailsWith<IllegalArgumentException> { AnalysisRecords(AnalysisSnapshot(pairs = listOf(pair.copy(key = key)))) }
        }
    }

    @Test
    fun `initial observation key is validated just like a new observation`() {
        val observation = observationRecord()
        for (key in listOf(observation.key.copy(codeSnapshot = null),
            observation.key.copy(unavailableReason = CodeUnavailableReason.INVALID_TEXT),
            observation.key.copy(reason = ObservationReason.NO_MATCH_AT_CONFIRMATION),
            observation.key.copy(codeSnapshot = "A\nB"))) {
            assertFailsWith<IllegalArgumentException> {
                AnalysisRecords(AnalysisSnapshot(observations = listOf(observation.copy(key = key))))
            }
        }
    }

    @Test
    fun `restored counts must be positive for both record types`() {
        for (count in listOf(0L, -1L, Long.MIN_VALUE)) {
            assertFailsWith<IllegalArgumentException> { AnalysisRecords(AnalysisSnapshot(pairs = listOf(pairRecord(count = count)))) }
            assertFailsWith<IllegalArgumentException> {
                AnalysisRecords(AnalysisSnapshot(observations = listOf(observationRecord(count = count))))
            }
        }
    }

    @Test
    fun `negative event times reject existing and new keys without any state mutation`() {
        val pair = pairRecord()
        val observation = observationRecord()
        val mutations: List<(AnalysisRecords, Long) -> Unit> = listOf(
            { records, time -> records.confirmPair(pair.key, time) },
            { records, time -> records.confirmPair(PairKey("新誤", "新正"), time) },
            { records, time -> records.observe(observation.key, time) },
            { records, time -> records.observe(observation.key.copy(codeSnapshot = "new"), time) },
        )
        for (time in listOf(-1L, Long.MIN_VALUE)) for (mutate in mutations) {
            val records = AnalysisRecords(AnalysisSnapshot(listOf(pair), listOf(observation)))
            val before = records.snapshot()
            assertFailsWith<IllegalArgumentException> { mutate(records, time) }
            assertEquals(before, records.snapshot())
        }
    }

    @Test
    fun `initial event ranges reject negative or reversed times and accept nonnegative Long boundaries`() {
        val pair = pairRecord()
        val observation = observationRecord()
        for ((first, last) in listOf(-1L to 10L, -1L to -1L, 10L to -1L, 20L to 10L)) {
            assertFailsWith<IllegalArgumentException> {
                AnalysisRecords(AnalysisSnapshot(pairs = listOf(pair.copy(firstSeenUtcMs = first, lastSeenUtcMs = last))))
            }
            assertFailsWith<IllegalArgumentException> {
                AnalysisRecords(AnalysisSnapshot(observations = listOf(observation.copy(firstSeenUtcMs = first, lastSeenUtcMs = last))))
            }
        }
        val boundary = AnalysisSnapshot(listOf(pair.copy(firstSeenUtcMs = 0L, lastSeenUtcMs = Long.MAX_VALUE)),
            listOf(observation.copy(firstSeenUtcMs = 0L, lastSeenUtcMs = Long.MAX_VALUE)))
        assertEquals(boundary, AnalysisRecords(boundary).snapshot())
    }

    @Test
    fun `missing category key is a false result and cannot create or mutate a record`() {
        val records = AnalysisRecords(AnalysisSnapshot(pairs = listOf(pairRecord())))
        val before = records.snapshot()
        assertFalse(records.editCategory(PairKey("未有誤", "未有正"), PairCategory.TYPO))
        assertEquals(before, records.snapshot())
    }

    @Test
    fun `successful category edit returns true with unchanged confirmation metadata`() {
        val pair = pairRecord()
        val records = AnalysisRecords(AnalysisSnapshot(pairs = listOf(pair)))
        assertTrue(records.editCategory(pair.key, PairCategory.MISSED_INPUT), "an actual edit must be acknowledged")
        assertEquals(pair.copy(category = PairCategory.MISSED_INPUT), records.snapshot().pairs.single())
    }

    private fun pairRecord(count: Long = 1L, category: PairCategory = PairCategory.UNKNOWN) =
        ConfirmedPair(PairKey("誤", "正"), category, count, 100L, 200L)

    private fun observationRecord(count: Long = 1L) = EngineObservation(
        ObservationKey(ObservationKind.REJECTED, ObservationReason.UNKNOWN, CodeKind.LIU,
            Language.TRADITIONAL, "ab", null), count, 110L, 210L,
    )

    private fun assertPairRejected(key: PairKey) {
        val records = AnalysisRecords(AnalysisSnapshot(pairs = listOf(pairRecord()), observations = listOf(observationRecord())))
        val before = records.snapshot()
        assertFailsWith<IllegalArgumentException> { records.confirmPair(key, 300L) }
        assertEquals(before, records.snapshot())
    }

    private fun assertObservationRejected(key: ObservationKey) {
        val records = AnalysisRecords(AnalysisSnapshot(pairs = listOf(pairRecord()), observations = listOf(observationRecord())))
        val before = records.snapshot()
        assertFailsWith<IllegalArgumentException> { records.observe(key, 300L) }
        assertEquals(before, records.snapshot())
    }
}
