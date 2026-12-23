package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/** 以隨機操作序列對照「每次整理都把全部紀錄序列化」的原始做法；略過精算不得改變任何快照。 */
class AnalysisRecordsEquivalenceTest {
    @Test
    fun `隨機操作後的快照與逐列精算相同`() {
        var pruned = 0L
        for (seed in 0 until 60) {
            val random = Random(seed)
            val operations = Operations(random, initial(random, random.nextInt(20)), texts = 6, step = TTL_MS / 40)
            repeat(200) { operations.next() }
            pruned += operations.records.control.pruned
        }
        assertTrue(pruned > 0L, "操作序列必須真的有過期的紀錄")
    }

    @Test
    fun `筆數或大小在上限附近時移除的紀錄與逐列精算相同`() {
        // 每列文字越長，越早由大小而不是筆數決定移除哪些紀錄
        for ((seed, length) in listOf(1, 20, 40, 64).withIndex()) {
            val random = Random(1_000 + seed)
            val operations = Operations(random, initial(random, 2_040, length), texts = 400, step = 3L, length)
            repeat(60) { operations.next() }
            val control = operations.records.control
            assertTrue(control.pruned > 0L, "長度 $length 的操作序列必須超過上限")
        }
    }

    @Test
    fun `略過精算所用的估計不小於任何一列或檔頭的實際大小`() {
        val most = Long.MAX_VALUE
        val pairs = PairCategory.entries.map { ConfirmedPair(PairKey("a", "b"), it, most, most, most) }
        val observations = ObservationReason.entries.flatMap { reason ->
            CodeKind.entries.flatMap { codeKind ->
                Language.entries.flatMap { language ->
                    (CodeUnavailableReason.entries + null).map { unavailable ->
                        val kind = reason.kind ?: ObservationKind.REJECTED
                        val code = if (unavailable == null) "ab" else null
                        val key = ObservationKey(kind, reason, codeKind, language, code, unavailable)
                        EngineObservation(key, most, most, most)
                    }
                }
            }
        }
        val rows = pairs.map(AnalysisCodec::pairRow) + observations.map(AnalysisCodec::observationRow) +
            AnalysisCodec.header(AnalysisControl(true, 1, most, most, most, most))
        assertTrue(rows.maxOf { it.toByteArray().size } <= ANALYSIS_ROW_OVERHEAD)
        for (text in listOf("a", "é", "字", "𠮷", "\uFFFD")) assertTrue(text.toByteArray().size <= 3 * text.length, text)
    }

    /** 對新舊兩份紀錄做同一個操作，並比較結果。 */
    private class Operations(
        private val random: Random, initial: AnalysisSnapshot, private val texts: Int, private val step: Long,
        private val length: Int = 2,
    ) {
        val records = AnalysisRecords(initial)
        private val reference = Reference(initial)
        private var now = START

        fun next() {
            // 時鐘偶爾倒退
            now = maxOf(0L, now + random.nextLong(-step, 4 * step))
            when (random.nextInt(8)) {
                0, 1 -> pairKey(random, texts, length).let { records.confirmPair(it, now); reference.confirm(it, now) }
                2, 3 -> repeat(random.nextInt(1, 16)) {
                    val key = observationKey(random, texts, length)
                    records.observe(key, now)
                    reference.observe(key, now)
                }
                4 -> somePair()?.let { key ->
                    val category = PairCategory.entries.random(random)
                    records.editCategory(key, category)
                    reference.edit(key, category)
                }
                5 -> random.nextLong(3L).let { records.noteDropped(it); reference.drop(it) }
                6 -> somePair()?.let { assertEquals(reference.pairs.remove(it) != null, records.deletePair(it)) }
                else -> reference.observations.keys.randomOrNull(random)?.let {
                    reference.observations.remove(it)
                    assertTrue(records.deleteObservation(it))
                }
            }
            if (random.nextInt(3) == 0) {
                // 先整理一次不影響之後的快照
                records.prune(now)
                reference.bounded(now)
                assertEquals(reference.control, records.control)
            }
            val expected = reference.bounded(now)
            val actual = records.boundedSnapshot(now)
            assertEquals(expected, actual)
            assertEquals(actual, records.ranked())
            assertEquals(reference.pairs.values.toList(), records.snapshot().pairs)
            assertEquals(reference.observations.values.toList(), records.snapshot().observations)
            assertContentEquals(AnalysisCodec.encode(expected), AnalysisCodec.encode(actual))
        }

        private fun somePair(): PairKey? = reference.pairs.keys.randomOrNull(random)
    }

    private class Reference(initial: AnalysisSnapshot) {
        val pairs = initial.pairs.associateByTo(LinkedHashMap()) { it.key }
        val observations = initial.observations.associateByTo(LinkedHashMap()) { it.key }
        var control = initial.control

        fun confirm(key: PairKey, at: Long) {
            val old = pairs[key]
            rollback(old, at)
            pairs[key] = old?.copy(count = old.count + 1L, lastSeenUtcMs = maxOf(old.lastSeenUtcMs, at))
                ?: ConfirmedPair(key, PairCategory.UNKNOWN, 1L, at, at)
        }

        fun observe(key: ObservationKey, at: Long) {
            val old = observations[key]
            rollback(old, at)
            observations[key] = old?.copy(count = old.count + 1L, lastSeenUtcMs = maxOf(old.lastSeenUtcMs, at))
                ?: EngineObservation(key, 1L, at, at)
        }

        private fun rollback(old: AnalysisRecord<*>?, at: Long) {
            if (old == null || at >= old.lastSeenUtcMs) return
            control = control.copy(clockRollback = control.clockRollback + 1L)
        }

        fun edit(key: PairKey, category: PairCategory) {
            pairs[key] = pairs.getValue(key).copy(category = category)
        }

        fun drop(count: Long) {
            control = control.copy(dropped = control.dropped + count)
        }

        fun bounded(now: Long): AnalysisSnapshot {
            val rows = pairs.values.map { it to AnalysisCodec.pairRow(it) } +
                observations.values.map { it to AnalysisCodec.observationRow(it) }
            var keys = rows.size
            var bytes = rows.sumOf { it.second.toByteArray().size }
            for ((record, text) in rows.sortedWith(compareBy({ it.first.lastSeenUtcMs }, { it.second }))) {
                val header = AnalysisCodec.header(control).toByteArray().size
                val fits = keys <= ANALYSIS_MAX_KEYS && bytes + header <= ANALYSIS_MAX_BYTES
                if (fits && now - record.lastSeenUtcMs < TTL_MS) break
                pairs.keys.remove(record.key)
                observations.keys.remove(record.key)
                keys--
                bytes -= text.toByteArray().size
                control = control.copy(pruned = control.pruned + 1L)
            }
            return AnalysisSnapshot(
                pairs.values.sortedWith(compareBy({ -it.count }, { -it.lastSeenUtcMs }, AnalysisCodec::pairRow)),
                observations.values
                    .sortedWith(compareBy({ -it.count }, { -it.lastSeenUtcMs }, AnalysisCodec::observationRow)),
                control,
            )
        }
    }

    private companion object {
        const val TTL_MS = 30L * 24L * 60L * 60L * 1000L
        const val START = 2L * TTL_MS

        fun initial(random: Random, size: Int, length: Int = 2) = AnalysisSnapshot(
            List(size) { pairKey(random, size * 4, length) }.distinct().map {
                val last = START - random.nextLong(TTL_MS / 2)
                ConfirmedPair(it, PairCategory.entries.random(random), random.nextLong(1L, 4L), last - 1L, last)
            },
            control = AnalysisControl(enabled = true, consentVersion = 1, generation = 7L, pruned = 0L),
        )

        /** 同一個編號一定是同一段文字；[length] 是碼點數。 */
        fun text(index: Int, length: Int) =
            index.toString(36).padStart(3, '0') + (if (index % 2 == 0) "𠮷" else "字").repeat(maxOf(0, length - 3))

        fun pairKey(random: Random, texts: Int, length: Int) =
            PairKey("w" + text(random.nextInt(texts), minOf(length, 63)), text(random.nextInt(texts), length))

        fun observationKey(random: Random, texts: Int, length: Int): ObservationKey {
            val reason = ObservationReason.entries.random(random)
            val unavailable = CodeUnavailableReason.entries.random(random).takeIf { random.nextInt(4) == 0 }
            val code = if (unavailable == null) text(random.nextInt(texts), length) else null
            return ObservationKey(
                reason.kind ?: ObservationKind.entries.random(random), reason, CodeKind.entries.random(random),
                Language.entries.random(random), code, unavailable,
            )
        }
    }
}
