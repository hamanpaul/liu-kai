package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class AnalysisMaintenanceTest {
    @Test
    fun `earlier events increment rollback only for their existing pair or complete observation key`() {
        val pair = pair("wrong", count = 5L, last = 100L).copy(firstSeenUtcMs = 10L)
        val observation = observation("ab", count = 7L, last = 200L).copy(firstSeenUtcMs = 20L)
        val control = AnalysisControl(true, 1, 7L, 2L, 3L, 4L)
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair), listOf(observation), control))

        records.confirmPair(pair.key, 50L)
        records.observe(observation.key, 150L)

        assertEquals(6L, records.snapshot().control.clockRollback)
        assertEquals(control.copy(clockRollback = 6L), records.snapshot().control)
        assertEquals(pair.copy(count = 6L), records.snapshot().pairs.single())
        assertEquals(observation.copy(count = 8L), records.snapshot().observations.single())
    }

    @Test
    fun `new keys equal or later events category edits and maintenance are not clock rollbacks`() {
        val pair = pair("wrong", last = 100L)
        val observation = observation("ab", last = 200L)
        val control = AnalysisControl(false, 1, 9L, 2L, 3L, 4L)
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair), listOf(observation), control))
        records.confirmPair(pair.key, 100L)
        records.observe(observation.key, 200L)
        records.confirmPair(pair.key, 101L)
        records.observe(observation.key, 201L)
        records.confirmPair(PairKey("another", "right"), 0L)
        records.observe(observation.key.copy(language = Language.JAPANESE), 0L)
        assertTrue(records.editCategory(pair.key, PairCategory.TYPO))

        val result = records.boundedSnapshot(300L)
        assertEquals(control, result.control)
        assertEquals(3L, result.pairs.single { it.key == pair.key }.count)
        assertEquals(3L, result.observations.single { it.key == observation.key }.count)
    }

    @Test
    fun `rollback counter restored near Long max saturates even when occurrence counts are already full`() {
        val pair = pair("wrong", count = Long.MAX_VALUE, last = 100L)
        val observation = observation("ab", count = Long.MAX_VALUE, last = 200L)
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair), listOf(observation),
            AnalysisControl(clockRollback = Long.MAX_VALUE - 1L)))

        records.confirmPair(pair.key, 99L)
        assertEquals(Long.MAX_VALUE, records.snapshot().control.clockRollback)
        records.observe(observation.key, 199L)
        assertEquals(Long.MAX_VALUE, records.snapshot().control.clockRollback)
        assertEquals(listOf(pair), records.snapshot().pairs)
        assertEquals(listOf(observation), records.snapshot().observations)
    }

    @Test
    fun `dropped observations count default and bulk losses without inventing records or prune events`() {
        val initial = AnalysisSnapshot(listOf(pair("wrong")), listOf(observation("ab")),
            AnalysisControl(true, 1, 4L, 5L, 6L, 7L))
        val records = AnalysisRecords(initial)
        records.noteDropped(0L)
        assertEquals(initial, records.snapshot())
        records.noteDropped()
        records.noteDropped(7L)

        assertEquals(initial.copy(control = initial.control.copy(dropped = 13L)), records.snapshot())
    }

    @Test
    fun `negative dropped deltas reject without modifying any records or control metadata`() {
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair("wrong")), listOf(observation("ab")),
            AnalysisControl(dropped = 5L)))
        val before = records.snapshot()
        for (invalid in listOf(-1L, Long.MIN_VALUE)) {
            assertFailsWith<IllegalArgumentException> { records.noteDropped(invalid) }
            assertEquals(before, records.snapshot())
        }
    }

    @Test
    fun `dropped counter uses saturating addition for a bulk delta and repeated losses`() {
        val records = AnalysisRecords(AnalysisSnapshot(control = AnalysisControl(dropped = Long.MAX_VALUE - 1L)))
        records.noteDropped(2L)
        assertEquals(Long.MAX_VALUE, records.snapshot().control.dropped)
        records.noteDropped(Long.MAX_VALUE)
        records.noteDropped()
        assertEquals(Long.MAX_VALUE, records.snapshot().control.dropped)
        assertTrue(records.snapshot().pairs.isEmpty())
        assertTrue(records.snapshot().observations.isEmpty())
    }

    @Test
    fun `TTL removes exact thirty day boundary and older keys once rather than their occurrence counts`() {
        val now = TTL_MS + 100L
        val edge = pair("edge", count = Long.MAX_VALUE, last = 100L)
        val fresh = pair("fresh", count = 2L, last = 101L)
        val old = observation("old", count = Long.MAX_VALUE, last = 99L)
        val future = observation("future", last = now + 1L)
        val control = AnalysisControl(true, 1, 9L, 11L, 7L, 13L)
        val records = AnalysisRecords(AnalysisSnapshot(listOf(edge, fresh), listOf(old, future), control))

        val bounded = records.boundedSnapshot(now)
        assertEquals(listOf(fresh), bounded.pairs)
        assertEquals(listOf(future), bounded.observations)
        assertEquals(control.copy(pruned = 9L), bounded.control)
        assertEquals(bounded, records.boundedSnapshot(now), "a second pass must not count removed keys again")
        assertTrue(AnalysisCodec.encode(bounded).isNotEmpty())
    }

    @Test
    fun `TTL clamps future age at epoch and safely handles Long max clock boundaries`() {
        val pairs = listOf(pair("epoch", last = 0L), pair("edge", last = Long.MAX_VALUE - TTL_MS),
            pair("fresh", last = Long.MAX_VALUE - TTL_MS + 1L), pair("future", last = Long.MAX_VALUE))
        val records = AnalysisRecords(AnalysisSnapshot(pairs = pairs))
        assertEquals(pairs.toSet(), records.boundedSnapshot(0L).pairs.toSet())
        assertEquals(0L, records.snapshot().control.pruned)

        val bounded = records.boundedSnapshot(Long.MAX_VALUE)
        assertEquals(setOf(pairs[2], pairs[3]), bounded.pairs.toSet())
        assertEquals(2L, bounded.control.pruned)
    }

    @Test
    fun `future only records survive wall clock rollback but still obey the combined capacity budget`() {
        val control = AnalysisControl(true, 1, 9L, 4L, 7L, 5L)
        val future = AnalysisSnapshot(listOf(pair("future-pair", last = 1000L)),
            listOf(observation("future-code", last = Long.MAX_VALUE)), control)
        val retained = AnalysisRecords(future).boundedSnapshot(0L)
        assertEquals(future, retained, "a future lastSeen has age zero rather than expiring")
        assertEquals(future, AnalysisCodec.decode(AnalysisCodec.encode(retained)))

        val fullFuture = AnalysisSnapshot(
            pairs = (0 until 1024).map { pair("w${it.toString().padStart(4, '0')}", last = 1001L + 2L * it) },
            observations = (0 until 1025).map { observation("c${it.toString().padStart(4, '0')}", last = 1000L + 2L * it) },
            control = control,
        )
        val bounded = AnalysisRecords(fullFuture).boundedSnapshot(0L)
        assertEquals(2048, bounded.pairs.size + bounded.observations.size)
        assertEquals(fullFuture.pairs.associateBy { it.key }, bounded.pairs.associateBy { it.key })
        assertEquals(fullFuture.observations.drop(1).associateBy { it.key }, bounded.observations.associateBy { it.key })
        assertEquals(control.copy(pruned = 8L), bounded.control, "wall clock rollback is not a same-key event rollback")
        val encoded = AnalysisCodec.encode(bounded)
        assertTrue(encoded.size <= MAX_BYTES)
        val decoded = AnalysisCodec.decode(encoded)
        assertEquals(bounded.control, decoded.control)
        assertEquals(bounded.pairs.associateBy { it.key }, decoded.pairs.associateBy { it.key })
        assertEquals(bounded.observations.associateBy { it.key }, decoded.observations.associateBy { it.key })
    }

    @Test
    fun `negative maintenance time rejects before pruning maps or counters`() {
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair("old", last = 0L)),
            listOf(observation("old", last = 0L)), AnalysisControl(pruned = 7L)))
        val before = records.snapshot()
        for (invalid in listOf(-1L, Long.MIN_VALUE)) {
            assertFailsWith<IllegalArgumentException> { records.boundedSnapshot(invalid) }
            assertEquals(before, records.snapshot())
        }
    }

    @Test
    fun `pruned key counter saturates while all expired records are still removed`() {
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair("old", count = Long.MAX_VALUE, last = 0L)),
            listOf(observation("old", count = Long.MAX_VALUE, last = 0L)), AnalysisControl(pruned = Long.MAX_VALUE - 1L)))
        val bounded = records.boundedSnapshot(TTL_MS)
        assertTrue(bounded.pairs.isEmpty())
        assertTrue(bounded.observations.isEmpty())
        assertEquals(Long.MAX_VALUE, bounded.control.pruned)
        assertEquals(bounded, records.boundedSnapshot(TTL_MS + 1L))
    }

    @Test
    fun `initial combined working limit rejects before copying either caller collection`() {
        var pairReads = 0
        var observationReads = 0
        val pairs = object : AbstractList<ConfirmedPair>() {
            override val size: Int = 1032
            override fun get(index: Int): ConfirmedPair {
                pairReads++
                return pair("w$index")
            }
        }
        val observations = object : AbstractList<EngineObservation>() {
            override val size: Int = 1033
            override fun get(index: Int): EngineObservation {
                observationReads++
                return observation("c$index")
            }
        }

        assertFailsWith<IllegalArgumentException> { AnalysisRecords(AnalysisSnapshot(pairs, observations)) }
        assertEquals(0, pairReads)
        assertEquals(0, observationReads)
    }

    @Test
    fun `full working state rejects a new pair without loss counters and accepts it after an explicit deletion`() {
        val records = AnalysisRecords(workingSnapshot())
        val before = records.snapshot()
        val newKey = PairKey("new-wrong", "new-right")

        assertFailsWith<IllegalStateException> { records.confirmPair(newKey, 5000L) }
        assertEquals(before, records.snapshot(), "working capacity is not a bounded observation offer drop")
        assertTrue(records.deletePair(before.pairs.first().key))
        records.confirmPair(newKey, 5000L)
        assertEquals(2064, records.snapshot().pairs.size + records.snapshot().observations.size)
        assertEquals(before.control, records.snapshot().control)
        assertEquals(1L, records.snapshot().pairs.single { it.key == newKey }.count)
    }

    @Test
    fun `full working state rejects a new observation without mutation and recovers after observation deletion`() {
        val records = AnalysisRecords(workingSnapshot())
        val before = records.snapshot()
        val newKey = observation("new-code").key

        assertFailsWith<IllegalStateException> { records.observe(newKey, 5000L) }
        assertEquals(before, records.snapshot())
        assertTrue(records.deleteObservation(before.observations.first().key))
        records.observe(newKey, 5000L)
        assertEquals(2064, records.snapshot().pairs.size + records.snapshot().observations.size)
        assertEquals(before.control, records.snapshot().control)
        assertEquals(1L, records.snapshot().observations.single { it.key == newKey }.count)
    }

    @Test
    fun `existing keys remain updatable at the working limit while raw snapshot stays nonpersistable`() {
        val initial = workingSnapshot()
        val records = AnalysisRecords(initial)
        records.confirmPair(initial.pairs.first().key, 10000L)
        records.observe(initial.observations.first().key, 10000L)

        val working = records.snapshot()
        assertEquals(2064, working.pairs.size + working.observations.size)
        assertEquals(2L, working.pairs.first().count)
        assertEquals(2L, working.observations.first().count)
        assertEquals(initial.control, working.control)
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(working) }
    }

    @Test
    fun `sixteen new keys converge with both typed maps sharing the persisted key budget`() {
        val initial = AnalysisSnapshot(
            pairs = (0 until 1024).map { pair("w${it.toString().padStart(4, '0')}", last = 1000L + 2L * it) },
            observations = (0 until 1024).map { observation("c${it.toString().padStart(4, '0')}", last = 1001L + 2L * it) },
            control = AnalysisControl(true, 1, 9L, 4L, 7L, 5L),
        )
        val records = AnalysisRecords(initial)
        val newPairs = (0 until 8).map { pair("newP$it", last = 4000L).copy(firstSeenUtcMs = 4000L) }
        val newObservations = (0 until 8).map { observation("newC$it", last = 4000L).copy(firstSeenUtcMs = 4000L) }
        newPairs.forEach { records.confirmPair(it.key, 4000L) }
        newObservations.forEach { records.observe(it.key, 4000L) }
        assertEquals(2064, records.snapshot().pairs.size + records.snapshot().observations.size)
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(records.snapshot()) }

        val bounded = records.boundedSnapshot(5000L)
        assertEquals(2048, bounded.pairs.size + bounded.observations.size)
        assertEquals((initial.pairs.drop(8) + newPairs).associateBy { it.key }, bounded.pairs.associateBy { it.key })
        assertEquals((initial.observations.drop(8) + newObservations).associateBy { it.key }, bounded.observations.associateBy { it.key })
        assertEquals(initial.control.copy(pruned = 23L), bounded.control)
        assertTrue(AnalysisCodec.encode(bounded).size <= MAX_BYTES)
    }

    @Test
    fun `oldest ties evict OBS before PAIR and every full key field uses literal ordinal order`() {
        val oldObservations = orderedObservations(1000L).mapIndexed { index, value -> value.copy(count = if (index % 2 == 0) Long.MAX_VALUE else 1L) }
        val oldPairs = listOf(pair("A", "z", count = Long.MAX_VALUE, last = 1000L),
            pair("A ", "a", last = 1000L).copy(category = PairCategory.TYPO))
        for (removed in 1..9) {
            val fillers = (0 until 2048 + removed - 10).map { pair("f${it.toString().padStart(4, '0')}", last = 2000L) }
            val records = AnalysisRecords(AnalysisSnapshot(fillers + oldPairs.reversed(), oldObservations.reversed()))

            val bounded = records.boundedSnapshot(3000L)
            assertEquals(2048, bounded.pairs.size + bounded.observations.size)
            assertEquals(oldObservations.drop(minOf(removed, 8)).associateBy { it.key }, bounded.observations.associateBy { it.key })
            assertEquals((fillers + oldPairs.drop((removed - 8).coerceAtLeast(0))).associateBy { it.key }, bounded.pairs.associateBy { it.key })
            assertEquals(removed.toLong(), bounded.control.pruned)
        }
    }

    @Test
    fun `a valid exact MiB snapshot survives maintenance without unnecessary eviction`() {
        val initial = byteSizedSnapshot(MAX_BYTES)
        assertEquals(MAX_BYTES, literalBytes(initial).size)
        val bounded = AnalysisRecords(initial).boundedSnapshot(1000L)

        assertEquals(initial, bounded)
        assertEquals(MAX_BYTES, AnalysisCodec.encode(bounded).size)
    }

    @Test
    fun `byte pressure alone evicts the oldest whole key without truncating valid Unicode text`() {
        val initial = byteSizedSnapshot(MAX_BYTES + 1)
        assertEquals(2000, initial.pairs.size)
        assertEquals(MAX_BYTES + 1, literalBytes(initial).size)
        val bounded = AnalysisRecords(initial).boundedSnapshot(1000L)

        assertEquals(1999, bounded.pairs.size)
        assertEquals(initial.pairs.drop(1), bounded.pairs)
        assertEquals(1L, bounded.control.pruned)
        assertTrue(AnalysisCodec.encode(bounded).size <= MAX_BYTES)
    }

    @Test
    fun `pruned counter digit growth is included in byte budget before stopping eviction`() {
        val control = AnalysisControl(false, 1, 7L, 8L, 9L, 6L)
        val probe = byteSizedSnapshot(MAX_BYTES, control)
        val firstRowBytes = pairRow(probe.pairs.first()).toByteArray(Charsets.UTF_8).size + 1
        val initial = byteSizedSnapshot(MAX_BYTES + firstRowBytes, control)
        assertEquals(firstRowBytes, pairRow(initial.pairs.first()).toByteArray(Charsets.UTF_8).size + 1)
        assertEquals(MAX_BYTES + firstRowBytes, literalBytes(initial).size)

        val bounded = AnalysisRecords(initial).boundedSnapshot(1000L)
        assertEquals(11L, bounded.control.pruned, "9 to 10 adds a header byte and requires the second victim")
        assertEquals(initial.pairs.drop(2), bounded.pairs)
        assertEquals(control.copy(pruned = 11L), bounded.control)
        assertTrue(AnalysisCodec.encode(bounded).size <= MAX_BYTES)
    }

    @Test
    fun `pair ranking uses count descending last seen descending and exact complete key ascending`() {
        val expected = listOf(
            pair("priority", count = Long.MAX_VALUE, last = 0L), pair("newer", count = 5L, last = 200L),
            pair("A", "z", 5L, 100L), pair("A ", "a", 5L, 100L),
            pair("B", "Q", 5L, 100L), pair("B", "Q ", 5L, 100L),
            pair("𠀀", "r", 5L, 100L), pair("\uE000", "r", 5L, 100L),
            pair("older", count = 5L, last = 50L), pair("low-count-recent", count = 1L, last = 4999L),
        )
        val bounded = AnalysisRecords(AnalysisSnapshot(pairs = expected.reversed())).boundedSnapshot(5000L)
        assertEquals(expected, bounded.pairs)
        assertEquals(0L, bounded.control.pruned)
    }

    @Test
    fun `observation ranking uses counts times and all six key fields without merging typed nulls`() {
        val expected = listOf(observation("priority", count = Long.MAX_VALUE, last = 0L),
            observation("newer", count = 5L, last = 200L)) + orderedObservations(100L) +
            observation("low-count-recent", count = 1L, last = 4999L)
        val bounded = AnalysisRecords(AnalysisSnapshot(observations = expected.reversed())).boundedSnapshot(5000L)
        assertEquals(expected, bounded.observations)
        assertEquals(0L, bounded.control.pruned)
    }

    @Test
    fun `bounded snapshot is immutable and remains detached after subsequent aggregation and category edits`() {
        val initial = AnalysisSnapshot(listOf(pair("wrong")), listOf(observation("ab")), AnalysisControl(true, 1, 3L, 4L, 5L, 6L))
        val records = AnalysisRecords(initial)
        val bounded = records.boundedSnapshot(1000L)
        records.confirmPair(initial.pairs.single().key, 1001L)
        records.observe(initial.observations.single().key, 1002L)
        records.editCategory(initial.pairs.single().key, PairCategory.TYPO)

        assertEquals(initial, bounded)
        assertFailsWith<UnsupportedOperationException> { (bounded.pairs as MutableList<ConfirmedPair>).clear() }
        assertFailsWith<UnsupportedOperationException> { (bounded.observations as MutableList<EngineObservation>).clear() }
        assertEquals(2L, records.snapshot().pairs.single().count)
        assertEquals(2L, records.snapshot().observations.single().count)
    }

    @Test
    fun `manual pair deletion acknowledges existence and does not count as pruning or change other records`() {
        val initial = AnalysisSnapshot(listOf(pair("wrong")), listOf(observation("ab")), AnalysisControl(true, 1, 3L, 4L, 5L, 6L))
        val records = AnalysisRecords(initial)
        assertFalse(records.deletePair(PairKey("absent", "right")))
        assertTrue(records.deletePair(initial.pairs.single().key))
        assertFalse(records.deletePair(initial.pairs.single().key))
        assertEquals(initial.copy(pairs = emptyList()), records.snapshot())
        val before = records.snapshot()
        assertFailsWith<IllegalArgumentException> { records.deletePair(PairKey("same", "same")) }
        assertEquals(before, records.snapshot())
        assertEquals(1, initial.pairs.size)
    }

    @Test
    fun `manual observation deletion uses its complete key and leaves loss prune counters untouched`() {
        val first = observation("ab")
        val otherLanguage = first.copy(key = first.key.copy(language = Language.JAPANESE))
        val initial = AnalysisSnapshot(listOf(pair("wrong")), listOf(first, otherLanguage), AnalysisControl(true, 1, 3L, 4L, 5L, 6L))
        val records = AnalysisRecords(initial)
        assertFalse(records.deleteObservation(first.key.copy(codeSnapshot = "absent")))
        assertTrue(records.deleteObservation(first.key))
        assertFalse(records.deleteObservation(first.key))
        assertEquals(initial.copy(observations = listOf(otherLanguage)), records.snapshot())
        val before = records.snapshot()
        assertFailsWith<IllegalArgumentException> { records.deleteObservation(first.key.copy(codeSnapshot = null)) }
        assertEquals(before, records.snapshot())
        assertEquals(2, initial.observations.size)
    }

    @Test
    fun `clear disables revokes consent clears records and counters and advances generation even when repeated`() {
        val initial = AnalysisSnapshot(listOf(pair("wrong")), listOf(observation("ab")), AnalysisControl(true, 1, 7L, 8L, 9L, 10L))
        val records = AnalysisRecords(initial)
        val captured = records.snapshot()

        assertEquals(ClearResult.CLEARED, records.clearAndDisable())
        assertEquals(AnalysisSnapshot(control = AnalysisControl(generation = 8L)), records.snapshot())
        assertEquals(initial, captured)
        assertEquals(ClearResult.CLEARED, records.clearAndDisable())
        assertEquals(AnalysisSnapshot(control = AnalysisControl(generation = 9L)), records.snapshot())
        assertTrue(AnalysisCodec.encode(records.snapshot()).isNotEmpty())
    }

    @Test
    fun `clear can advance from penultimate generation to Long max without wrapping`() {
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair("wrong")), listOf(observation("ab")),
            AnalysisControl(true, 1, Long.MAX_VALUE - 1L, 8L, 9L, 10L)))

        assertEquals(ClearResult.CLEARED, records.clearAndDisable())
        assertEquals(AnalysisSnapshot(control = AnalysisControl(generation = Long.MAX_VALUE)), records.snapshot())
    }

    @Test
    fun `generation limit result explicitly reports cleared state while remaining disabled at Long max`() {
        val records = AnalysisRecords(AnalysisSnapshot(listOf(pair("wrong")), listOf(observation("ab")),
            AnalysisControl(true, 1, Long.MAX_VALUE, Long.MAX_VALUE, Long.MAX_VALUE, Long.MAX_VALUE)))

        assertEquals(ClearResult.CLEARED_AT_GENERATION_LIMIT, records.clearAndDisable())
        val expected = AnalysisSnapshot(control = AnalysisControl(generation = Long.MAX_VALUE))
        assertEquals(expected, records.snapshot())
        assertEquals(ClearResult.CLEARED_AT_GENERATION_LIMIT, records.clearAndDisable())
        assertEquals(expected, records.snapshot())
        assertEquals(expected, AnalysisCodec.decode(AnalysisCodec.encode(expected)))
    }

    private fun pair(wrong: String, correct: String = "right", count: Long = 1L, last: Long = 1000L) =
        ConfirmedPair(PairKey(wrong, correct), PairCategory.UNKNOWN, count, 0L, last)

    private fun observation(code: String, count: Long = 1L, last: Long = 1000L) = EngineObservation(
        ObservationKey(ObservationKind.REJECTED, ObservationReason.UNKNOWN, CodeKind.LIU, Language.TRADITIONAL, code, null),
        count, 0L, last,
    )

    private fun workingSnapshot() = AnalysisSnapshot(
        pairs = (0 until 1032).map { pair("w${it.toString().padStart(4, '0')}") },
        observations = (0 until 1032).map { observation("c${it.toString().padStart(4, '0')}") },
        control = AnalysisControl(true, 1, 9L, 4L, 7L, 5L),
    )

    private fun orderedObservations(last: Long): List<EngineObservation> {
        val base = observation("A", count = 5L, last = last)
        return listOf(
            base.copy(key = base.key.copy(kind = ObservationKind.NO_MATCH)),
            base.copy(key = base.key.copy(reason = ObservationReason.INVALID_CODE_KEY)),
            base.copy(key = base.key.copy(codeKind = CodeKind.HOMOPHONE)),
            base.copy(key = base.key.copy(language = Language.JAPANESE)),
            base.copy(key = base.key.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.EMPTY)),
            base.copy(key = base.key.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.TOO_LONG)),
            base,
            base.copy(key = base.key.copy(codeSnapshot = "A ")),
        )
    }

    private fun pairRow(pair: ConfirmedPair): String = listOf("PAIR", pair.key.wrong, pair.key.correct, pair.category.name,
        pair.count.toString(), pair.firstSeenUtcMs.toString(), pair.lastSeenUtcMs.toString()).joinToString("\t")

    private fun literalBytes(snapshot: AnalysisSnapshot): ByteArray = with(snapshot.control) {
        val header = "LIUKAI_ANALYSIS\t1\n" + listOf("CONTROL", if (enabled) "1" else "0", consentVersion.toString(),
            generation.toString(), dropped.toString(), pruned.toString(), clockRollback.toString()).joinToString("\t") + "\n"
        (header + snapshot.pairs.joinToString(separator = "") { pairRow(it) + "\n" }).toByteArray(Charsets.UTF_8)
    }

    // 合成大小邊界用獨立 literal TSV 算 bytes；所有文字保持 64 code points 與唯一 key。
    private fun byteSizedSnapshot(targetBytes: Int, control: AnalysisControl = AnalysisControl()): AnalysisSnapshot {
        val base = AnalysisSnapshot(pairs = (0 until 2000).map {
            pair(it.toString().padStart(4, '0') + "a".repeat(60), "b".repeat(64), Long.MAX_VALUE)
        }, control = control)
        var remaining = targetBytes - literalBytes(base).size
        require(remaining >= 0)
        fun expand(text: String, protectedPrefix: Int): String = buildString {
            text.forEachIndexed { index, char ->
                when {
                    index < protectedPrefix || remaining == 0 -> append(char)
                    remaining >= 3 -> { append("𠀀"); remaining -= 3 }
                    remaining == 2 -> { append("中"); remaining = 0 }
                    else -> { append("¢"); remaining = 0 }
                }
            }
        }
        val result = base.copy(pairs = base.pairs.map { it.copy(key = PairKey(expand(it.key.wrong, 4), expand(it.key.correct, 0))) })
        check(remaining == 0)
        return result
    }

    private companion object {
        const val TTL_MS = 30L * 24L * 60L * 60L * 1000L
        const val MAX_BYTES = 1024 * 1024
    }
}
