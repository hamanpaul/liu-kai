package com.hamanpaul.liukai.performance

import com.hamanpaul.liukai.performance.InputPerformanceRecorder.DoctorLink
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Limits
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Mode
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Phase
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Result
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Source
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertNotEquals
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class InputPerformanceRecorderTest {
    @Test
    fun `default disabled and restricted fields do not read clock or create statistics`() {
        var clockReads = 0
        val recorder = InputPerformanceRecorder(clockNs = { clockReads++; 100L })
        assertNull(recorder.beginAction(Source.HARDWARE))
        recorder.start(Mode.BENCHMARK_OFF)
        assertNull(recorder.beginAction(Source.HARDWARE))
        recorder.onFieldChanged(ordinary = false, focused = true)
        assertNull(recorder.beginAction(Source.UI))
        recorder.onFieldChanged(ordinary = true, focused = false)
        assertNull(recorder.beginAction(Source.HARDWARE))
        assertEquals(0, clockReads)
        assertEquals(0L, recorder.snapshot().dropped)
        assertNull(recorder.drainBatch(force = true))
    }

    @Test
    fun `actions capture independent immutable clock and actual doctor group`() {
        val f = Fixture(mode = Mode.DOCTOR_ON)
        val firstLink = DoctorLink(11L, 12L, 0L, 31L)
        val first = f.action(link = firstLink)
        f.time = 200L
        val secondLink = DoctorLink(11L, 12L, 0L, 32L)
        val second = f.action(link = secondLink)
        f.time = 210L
        assertTrue(f.recorder.recordSpan(second, Phase.LOOKUP, second.startNs))
        f.time = 220L
        assertTrue(f.recorder.recordSpan(first, Phase.ACTION_RETURN, first.startNs))
        val samples = assertNotNull(f.recorder.drainBatch(force = true)).samples
        assertEquals(listOf(1L, 2L), samples.map { it.sequence })
        assertEquals(listOf(second.actionSequence, first.actionSequence), samples.map { it.actionSequence })
        assertEquals(listOf(200L, 100L), samples.map { it.startNs })
        assertEquals(listOf(10L, 120L), samples.map { it.durationNs })
        assertEquals(listOf(secondLink, firstLink), samples.map { it.doctorLink })
    }

    @Test
    fun `mode doctor link contract rejects stale off links and never fabricates IDs`() {
        val ids = DoctorLink(1L, 2L, 0L, 3L)
        val off = Fixture()
        assertNull(off.recorder.beginAction(Source.UI, ids))
        assertNull(off.action().doctorLink)
        val doctor = Fixture(mode = Mode.DOCTOR_ON)
        assertNull(doctor.recorder.beginAction(Source.HARDWARE))
        assertEquals(ids, doctor.action(link = ids).doctorLink)
        val on = Fixture(mode = Mode.BENCHMARK_ON)
        assertNull(on.action().doctorLink)
        assertEquals(ids, on.action(link = ids).doctorLink)
    }

    @Test
    fun `each new ordinary field invalidates old callbacks but retains already safe samples`() {
        val f = Fixture()
        val old = f.action()
        f.record(duration = 1L, action = old)
        f.recorder.onFieldChanged(ordinary = true, focused = true)
        f.time += 1L
        assertFalse(f.recorder.recordSpan(old, Phase.ACTION_RETURN, old.startNs))
        f.record(duration = 1L)
        assertEquals(2, assertNotNull(f.recorder.drainBatch(force = true)).samples.size)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `scope or focus loss invalidates callbacks without collecting implicit restricted stats`() {
        for ((ordinary, focused) in listOf(false to true, true to false, false to false)) {
            val f = Fixture()
            val old = f.action()
            f.recorder.onFieldChanged(ordinary, focused)
            assertFalse(f.recorder.recordSpan(old, Phase.LOOKUP, old.startNs))
            assertFalse(f.recorder.recordStatus(old, Phase.CANDIDATE_DRAW, Result.MISSING))
            assertNull(f.recorder.beginAction(Source.HARDWARE))
            assertEquals(0L, f.recorder.snapshot().dropped)
            assertNull(f.recorder.drainBatch(force = true))
        }
    }

    @Test
    fun `hide invalidates only UI and queue tokens while valid hardware keeps recording`() {
        val f = Fixture()
        val ui = f.action(Source.UI)
        val hardware = f.action(Source.HARDWARE)
        f.recorder.setUiActive(false)
        f.time += 1L
        assertFalse(f.recorder.recordSpan(ui, Phase.QUEUE_AFTER_DISPATCH, ui.startNs))
        assertNull(f.recorder.beginAction(Source.UI))
        assertTrue(f.recorder.recordSpan(hardware, Phase.ENGINE_HANDLE, hardware.startNs))
        assertNotNull(f.recorder.beginAction(Source.HARDWARE))
        f.recorder.setUiActive(true)
        assertFalse(f.recorder.recordStatus(ui, Phase.CANDIDATE_DRAW, Result.CANCELLED))
        assertNotNull(f.recorder.beginAction(Source.UI))
        assertEquals(1, assertNotNull(f.recorder.drainBatch(force = true)).samples.size)
    }

    @Test
    fun `setting an already active view active preserves valid UI callback tokens`() {
        val f = Fixture()
        val ui = f.action(Source.UI)
        f.recorder.setUiActive(true)
        f.time += 1L
        assertTrue(f.recorder.recordSpan(ui, Phase.QUEUE_AFTER_DISPATCH, ui.startNs))
        assertEquals(1, assertNotNull(f.recorder.drainBatch(force = true)).samples.size)
    }

    @Test
    fun `queue saturation drops with a sequence gap and bounded sample and batch counts`() {
        val f = Fixture(limits = smallLimits(pendingSampleCapacity = 2, batchSize = 1, pendingBatchCapacity = 2))
        f.record(1L)
        f.record(1L)
        assertFalse(f.tryRecord(1L))
        val full = f.recorder.snapshot()
        assertEquals(2, full.pendingSamples)
        assertEquals(2, full.pendingBatches)
        assertEquals(1L, full.dropped)
        val first = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(listOf(1L), first.samples.map { it.sequence })
        f.record(1L)
        assertEquals(listOf(2L), assertNotNull(f.recorder.drainBatch(force = true)).samples.map { it.sequence })
        val last = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(listOf(4L), last.samples.map { it.sequence })
        assertEquals(1L, last.dropped)
        assertEquals(listOf(1L), first.samples.map { it.sequence })
        assertNull(f.recorder.drainBatch(force = true))
    }

    @Test
    fun `recent samples are bounded immutable snapshots independent of writer drain and clear`() {
        val f = Fixture(limits = smallLimits(historyCapacity = 2))
        repeat(3) { f.record(1L) }
        val saved = f.recorder.recentSamples()
        assertEquals(listOf(2L, 3L), saved.map { it.sequence })
        assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(listOf(2L, 3L), f.recorder.recentSamples().map { it.sequence })
        f.record(1L)
        assertEquals(listOf(3L, 4L), f.recorder.recentSamples().map { it.sequence })
        assertEquals(listOf(2L, 3L), saved.map { it.sequence })
        f.recorder.clear()
        assertTrue(f.recorder.recentSamples().isEmpty())
        f.record(1L)
        f.time += 101L
        assertTrue(f.recorder.recentSamples().isEmpty())
        f.record(1L)
        f.recorder.stop()
        assertTrue(f.recorder.recentSamples().isEmpty())
        assertEquals(listOf(2L, 3L), saved.map { it.sequence })
    }

    @Test
    fun `clear and stop invalidate returned batches pending samples episodes and old tokens`() {
        for (stop in listOf(false, true)) {
            val f = Fixture()
            val action = f.action()
            f.record(10L, action = action)
            val batch = assertNotNull(f.recorder.drainBatch(force = true))
            assertTrue(f.recorder.isCurrent(batch))
            if (stop) f.recorder.stop() else f.recorder.clear()
            assertFalse(f.recorder.isCurrent(batch))
            assertFalse(f.recorder.recordSpan(action, Phase.LOOKUP, action.startNs))
            assertNull(f.recorder.drainBatch(force = true))
            assertEquals(0, f.recorder.snapshot().historySamples)
            assertEquals(0, f.recorder.snapshot().activeEpisodeSamples)
            if (stop) {
                assertNull(f.recorder.beginAction(Source.HARDWARE))
                f.recorder.start(Mode.BENCHMARK_OFF)
                f.recorder.onFieldChanged(ordinary = true, focused = true)
            }
            f.record(1L)
            val fresh = assertNotNull(f.recorder.drainBatch(force = true))
            assertNotEquals(batch.generation, fresh.generation)
            assertFalse(f.recorder.isCurrent(batch))
            assertTrue(f.recorder.isCurrent(fresh))
        }
    }

    @Test
    fun `null duration status and inclusive repeated spans preserve fixed schema semantics`() {
        val f = Fixture()
        val action = f.action()
        for (result in listOf(Result.COALESCED, Result.MISSING, Result.NOT_APPLICABLE, Result.CANCELLED)) {
            assertTrue(f.recorder.recordStatus(action, Phase.CANDIDATE_DRAW, result))
        }
        assertFalse(f.recorder.recordStatus(action, Phase.CANDIDATE_DRAW, Result.OK))
        assertFalse(f.recorder.recordSpan(action, Phase.LOOKUP, action.startNs, Result.MISSING))
        f.time = 105L
        assertTrue(f.recorder.recordSpan(action, Phase.LOOKUP, 104L, Result.FAILED))
        f.time = 110L
        assertTrue(f.recorder.recordSpan(action, Phase.LOOKUP, 102L, Result.OK))
        assertTrue(f.recorder.recordSpan(action, Phase.ACTION_RETURN, action.startNs, Result.CANCELLED))
        val samples = assertNotNull(f.recorder.drainBatch(force = true)).samples
        assertEquals(7, samples.size)
        assertTrue(samples.take(4).all { it.durationNs == null })
        assertEquals(listOf(1L, 8L, 10L), samples.drop(4).map { it.durationNs })
        assertEquals(listOf(104L, 102L, 100L), samples.drop(4).map { it.startNs })
    }

    @Test
    fun `negative backward and future clocks cannot emit invalid durations`() {
        val f = Fixture()
        val action = f.action()
        f.time = 99L
        assertFalse(f.recorder.recordSpan(action, Phase.LOOKUP, action.startNs))
        f.time = 101L
        assertFalse(f.recorder.recordSpan(action, Phase.LOOKUP, -1L))
        assertFalse(f.recorder.recordSpan(action, Phase.LOOKUP, Long.MAX_VALUE))
        f.time = -1L
        assertNull(f.recorder.beginAction(Source.HARDWARE))
        assertFalse(f.recorder.recordStatus(action, Phase.CANDIDATE_DRAW, Result.MISSING))
        assertEquals(0, f.recorder.snapshot().pendingSamples)
    }

    @Test
    fun `signed Long boundary stays exact without end overflow`() {
        val f = Fixture()
        f.time = Long.MAX_VALUE - 5L
        val action = f.action()
        f.time = Long.MAX_VALUE
        assertTrue(f.recorder.recordSpan(action, Phase.LOOKUP, action.startNs))
        val sample = assertNotNull(f.recorder.drainBatch(force = true)).samples.single()
        assertEquals(Long.MAX_VALUE - 5L, sample.startNs)
        assertEquals(5L, sample.durationNs)
    }

    @Test
    fun `measured engine spans preserve original duration when observer runs later`() {
        val f = Fixture()
        val action = f.action()
        f.time = 150L
        assertTrue(f.recorder.recordMeasured(action, Phase.LOOKUP, 110L, 5L))
        assertTrue(f.recorder.recordMeasured(action, Phase.CANDIDATE_BUILD, 120L, 0L, Result.FAILED))
        assertTrue(f.recorder.recordMeasured(action, Phase.ENGINE_HANDLE, 125L, 2L, Result.CANCELLED))
        val samples = assertNotNull(f.recorder.drainBatch(force = true)).samples
        assertEquals(listOf(110L, 120L, 125L), samples.map { it.startNs })
        assertEquals(listOf(5L, 0L, 2L), samples.map { it.durationNs })
        assertEquals(listOf(Result.OK, Result.FAILED, Result.CANCELLED), samples.map { it.result })
    }

    @Test
    fun `measured pairs validate signed Long end clock and lifecycle without replacing duration`() {
        val f = Fixture()
        val action = f.action()
        f.time = 150L
        for ((start, duration) in listOf(-1L to 1L, 110L to -1L,
            Long.MAX_VALUE to 1L, 149L to 2L, 0L to Long.MAX_VALUE)) {
            assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, start, duration))
        }
        assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, 110L, 5L, Result.MISSING))
        f.time = Long.MAX_VALUE
        assertTrue(f.recorder.recordMeasured(action, Phase.LOOKUP, Long.MAX_VALUE - 5L, 5L))
        assertTrue(f.recorder.recordMeasured(action, Phase.LOOKUP, Long.MAX_VALUE, 0L))
        val samples = assertNotNull(f.recorder.drainBatch(force = true)).samples
        assertEquals(listOf(Long.MAX_VALUE - 5L, Long.MAX_VALUE), samples.map { it.startNs })
        assertEquals(listOf(5L, 0L), samples.map { it.durationNs })
        f.recorder.onFieldChanged(ordinary = false, focused = true)
        val before = f.recorder.snapshot().dropped
        assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, 110L, 5L))
        assertEquals(before, f.recorder.snapshot().dropped)
    }

    @Test
    fun `overlapping slow triggers share one window and one copy of before and after context`() {
        val f = Fixture()
        f.record(1L)
        f.record(10L)
        f.record(10L)
        f.record(1L)
        assertEquals(4, f.recorder.snapshot().activeEpisodeSamples)
        f.time += 101L
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        val episode = batch.episodes.single()
        assertEquals(listOf(1L, 2L, 3L, 4L), episode.samples.map { it.sequence })
        assertEquals(listOf(2L, 3L), episode.triggers.map { it.sequence })
        assertTrue(episode.triggers.none { it.severe })
        assertFalse(episode.truncated)
        assertEquals(0, f.recorder.snapshot().activeEpisodeSamples)
    }

    @Test
    fun `history and time horizon are finite and severe trigger is explicit`() {
        val f = Fixture(limits = smallLimits(historyCapacity = 2, beforeNs = 10L))
        repeat(4) { f.record(1L) }
        assertEquals(2, f.recorder.snapshot().historySamples)
        f.time += 11L
        f.record(60L)
        f.time += 101L
        val episode = assertNotNull(f.recorder.drainBatch(force = true)).episodes.single()
        assertEquals(listOf(5L), episode.samples.map { it.sequence })
        assertTrue(episode.triggers.single().severe)
    }

    @Test
    fun `episode sample and trigger caps truncate visibly without multiplying windows`() {
        val f = Fixture(limits = smallLimits(episodeSampleCapacity = 3, triggerCapacity = 1))
        f.record(1L)
        f.record(10L)
        f.record(10L)
        f.record(1L)
        assertEquals(3, f.recorder.snapshot().activeEpisodeSamples)
        f.time += 101L
        val episode = assertNotNull(f.recorder.drainBatch(force = true)).episodes.single()
        assertEquals(3, episode.samples.size)
        assertEquals(1, episode.triggers.size)
        assertEquals(1L, episode.droppedSamples)
        assertEquals(1L, episode.droppedTriggers)
        assertTrue(episode.truncated)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `pending queue overflow marks active slow context incomplete without double counting dropped`() {
        val f = Fixture(limits = smallLimits(pendingSampleCapacity = 2, batchSize = 2, pendingBatchCapacity = 1))
        f.record(1L)
        f.record(10L)
        assertFalse(f.tryRecord(1L))
        f.time += 101L
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(1L, batch.dropped)
        val episode = batch.episodes.single()
        assertEquals(listOf(1L, 2L), episode.samples.map { it.sequence })
        assertEquals(1L, episode.droppedSamples)
        assertTrue(episode.truncated)
        assertEquals(1L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `capacity evicted prehistory inside requested before window is explicitly incomplete`() {
        val f = Fixture(limits = smallLimits(historyCapacity = 2))
        repeat(3) { f.record(1L) }
        f.record(10L)
        f.time += 101L
        val episode = assertNotNull(f.recorder.drainBatch(force = true)).episodes.single()
        assertEquals(listOf(2L, 3L, 4L), episode.samples.map { it.sequence })
        assertTrue(episode.truncated)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `hard episode deadline cannot be extended forever by overlapping slow triggers`() {
        val f = Fixture(limits = smallLimits(maxEpisodeNs = 25L))
        f.record(10L)
        f.record(10L)
        f.record(10L)
        f.time = 136L
        val episode = assertNotNull(f.recorder.drainBatch(force = true)).episodes.single()
        assertEquals(135L, episode.endNs)
        assertEquals(3, episode.triggers.size)
        assertTrue(episode.truncated)
    }

    @Test
    fun `completed episode queue is capped and dropped episodes remain visible`() {
        val f = Fixture(limits = smallLimits(pendingEpisodeCapacity = 1))
        f.record(10L)
        f.time += 101L
        f.record(1L)
        f.record(10L)
        f.time += 101L
        f.record(1L)
        assertEquals(1, f.recorder.snapshot().pendingEpisodes)
        assertEquals(1L, f.recorder.snapshot().droppedEpisodes)
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(1, batch.episodes.size)
        assertEquals(1L, batch.droppedEpisodes)
    }

    @Test
    fun `enum wire values stay fixed and outside episode metadata no schema fields are added`() {
        assertEquals(listOf("doctor_on", "benchmark_on", "benchmark_off"), Mode.values().map { it.wireValue })
        assertEquals(listOf("dispatch", "queue_after_dispatch", "owned_post_queue", "engine_handle", "lookup",
            "candidate_build", "candidate_update", "candidate_draw", "ic_read", "ic_write", "commit_return",
            "action_return", "table_load", "focus_transition"), Phase.values().map { it.wireValue })
        assertEquals(listOf("ok", "failed", "cancelled", "coalesced", "missing", "not_applicable"),
            Result.values().map { it.wireValue })
    }

    @Test
    fun `defensive off thread clear stress does not corrupt bounded producer and drain data`() {
        // Production marshals controls to the producer. This deliberately harsher stress only
        // checks data integrity, not multi-control ordering or exact off-thread loss accounting.
        val time = AtomicLong(100L)
        val recorder = InputPerformanceRecorder(
            clockNs = { time.incrementAndGet() },
            limits = smallLimits(historyCapacity = 4, pendingSampleCapacity = 16,
                batchSize = 4, pendingBatchCapacity = 4),
        )
        recorder.start(Mode.BENCHMARK_OFF)
        recorder.onFieldChanged(ordinary = true, focused = true)
        val startGate = CountDownLatch(1)
        val actionCaptured = CountDownLatch(1)
        val cleared = CountDownLatch(1)
        val done = CountDownLatch(3)
        val errors = ConcurrentLinkedQueue<Throwable>()
        val batches = ConcurrentLinkedQueue<InputPerformanceRecorder.Batch>()
        fun worker(block: () -> Unit) = Thread {
            try {
                check(startGate.await(5L, TimeUnit.SECONDS))
                block()
            } catch (error: Throwable) {
                errors.add(error)
            } finally {
                done.countDown()
            }
        }.apply { start() }
        val producer = worker {
            val old = assertNotNull(recorder.beginAction(Source.HARDWARE))
            actionCaptured.countDown()
            check(cleared.await(5L, TimeUnit.SECONDS))
            assertFalse(recorder.recordSpan(old, Phase.LOOKUP, old.startNs))
            repeat(500) {
                recorder.beginAction(Source.HARDWARE)?.let { action ->
                    recorder.recordSpan(action, Phase.LOOKUP, action.startNs)
                }
            }
        }
        val writer = worker {
            repeat(500) {
                recorder.drainBatch(force = true)?.let { batches.add(it) }
                val state = recorder.snapshot()
                assertTrue(state.pendingSamples in 0..16)
                assertTrue(state.pendingBatches in 0..4)
                assertTrue(state.historySamples in 0..4)
                assertTrue(state.activeEpisodeSamples in 0..8)
                assertTrue(state.pendingEpisodes in 0..2)
            }
        }
        val lifecycle = worker {
            check(actionCaptured.await(5L, TimeUnit.SECONDS))
            recorder.clear()
            recorder.onFieldChanged(ordinary = true, focused = true)
            cleared.countDown()
            repeat(100) { recorder.clear() }
        }
        startGate.countDown()
        assertTrue(done.await(10L, TimeUnit.SECONDS), "concurrent recorder workers did not finish")
        listOf(producer, writer, lifecycle).forEach { it.join() }
        assertTrue(errors.isEmpty(), errors.joinToString())
        while (true) batches.add(recorder.drainBatch(force = true) ?: break)
        for (batch in batches) {
            assertTrue(batch.samples.size <= 4)
            assertTrue(batch.contendedDropped in 0L..batch.dropped)
            assertTrue(batch.samples.zipWithNext().all { (a, b) -> a.sequence < b.sequence })
            assertTrue(batch.samples.all { it.startNs >= 0L && it.durationNs != null && it.durationNs >= 0L })
            assertTrue(batch.samples.all { it.doctorLink == null })
        }
        recorder.clear()
        assertTrue(batches.all { !recorder.isCurrent(it) })
        assertNull(recorder.drainBatch(force = true))
    }

    @Test
    fun `producer returns during a blocked writer and counts ordinary contention loss once`() {
        val f = BlockedWriterFixture()
        val returned = CountDownLatch(1)
        val errors = ConcurrentLinkedQueue<Throwable>()
        val producer = Thread {
            try {
                assertFalse(f.recorder.recordSpan(f.action, Phase.LOOKUP, f.action.startNs))
            } catch (error: Throwable) {
                errors.add(error)
            } finally {
                returned.countDown()
            }
        }
        f.start()
        try {
            val readsBeforeProducer = f.clockReads.get()
            producer.start()
            assertTrue(returned.await(1L, TimeUnit.SECONDS), "producer waited behind writer")
            assertEquals(readsBeforeProducer, f.clockReads.get())
        } finally {
            f.close()
            producer.join(5_000L)
        }
        assertTrue(errors.isEmpty(), errors.joinToString())
        assertEquals(1L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `measured producer returns during blocked writer without reading clock or losing drop receipt`() {
        val f = BlockedWriterFixture()
        val returned = CountDownLatch(1)
        val errors = ConcurrentLinkedQueue<Throwable>()
        val producer = Thread {
            try {
                assertFalse(f.recorder.recordMeasured(f.action, Phase.LOOKUP, f.action.startNs, 1L))
            } catch (error: Throwable) {
                errors.add(error)
            } finally {
                returned.countDown()
            }
        }
        f.start()
        try {
            val readsBeforeProducer = f.clockReads.get()
            producer.start()
            assertTrue(returned.await(1L, TimeUnit.SECONDS), "measured producer waited behind writer")
            assertEquals(readsBeforeProducer, f.clockReads.get())
        } finally {
            f.close()
            producer.join(5_000L)
        }
        assertTrue(errors.isEmpty(), errors.joinToString())
        assertEquals(1L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `scope invalidation during blocked writer fails closed without implicit restricted drops`() {
        val f = BlockedWriterFixture()
        val invalidated = CountDownLatch(1)
        val returned = CountDownLatch(1)
        val errors = ConcurrentLinkedQueue<Throwable>()
        val lifecycle = Thread {
            try {
                f.recorder.onFieldChanged(ordinary = false, focused = true)
            } catch (error: Throwable) {
                errors.add(error)
            } finally {
                invalidated.countDown()
            }
        }
        val producer = Thread {
            try {
                assertFalse(f.recorder.recordSpan(f.action, Phase.LOOKUP, f.action.startNs))
                assertNull(f.recorder.beginAction(Source.HARDWARE))
            } catch (error: Throwable) {
                errors.add(error)
            } finally {
                returned.countDown()
            }
        }
        f.start()
        try {
            lifecycle.start()
            assertTrue(invalidated.await(1L, TimeUnit.SECONDS), "scope invalidation waited behind writer")
            val readsBeforeProducer = f.clockReads.get()
            producer.start()
            assertTrue(returned.await(1L, TimeUnit.SECONDS), "restricted producer waited behind writer")
            assertEquals(readsBeforeProducer, f.clockReads.get())
        } finally {
            f.close()
            lifecycle.join(5_000L)
            if (producer.state != Thread.State.NEW) producer.join(5_000L)
        }
        assertTrue(errors.isEmpty(), errors.joinToString())
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `invalid numeric links and unbounded or inconsistent limits fail at construction`() {
        assertFailsWith<IllegalArgumentException> { DoctorLink(0L, 1L, 0L, 1L) }
        assertFailsWith<IllegalArgumentException> { DoctorLink(1L, -1L, 0L, 1L) }
        assertFailsWith<IllegalArgumentException> { DoctorLink(1L, 1L, -1L, 1L) }
        assertFailsWith<IllegalArgumentException> { DoctorLink(1L, 1L, 0L, 0L) }
        for (limits in listOf(
            smallLimits(historyCapacity = 0), smallLimits(pendingSampleCapacity = 0),
            smallLimits(batchSize = 0), smallLimits(pendingBatchCapacity = 0),
            smallLimits(episodeSampleCapacity = 0), smallLimits(triggerCapacity = 0),
            smallLimits(pendingEpisodeCapacity = 0), smallLimits(beforeNs = -1L),
            smallLimits(afterNs = -1L), smallLimits(maxEpisodeNs = 0L),
            smallLimits(slowThresholdNs = -1L), smallLimits(severeThresholdNs = 1L),
            smallLimits(pendingSampleCapacity = 33, batchSize = 4, pendingBatchCapacity = 8),
            smallLimits(historyCapacity = Int.MAX_VALUE), smallLimits(pendingSampleCapacity = Int.MAX_VALUE),
            smallLimits(batchSize = Int.MAX_VALUE), smallLimits(pendingBatchCapacity = Int.MAX_VALUE),
            smallLimits(episodeSampleCapacity = Int.MAX_VALUE), smallLimits(triggerCapacity = Int.MAX_VALUE),
            smallLimits(pendingEpisodeCapacity = Int.MAX_VALUE), smallLimits(beforeNs = Long.MAX_VALUE),
            smallLimits(afterNs = Long.MAX_VALUE), smallLimits(maxEpisodeNs = Long.MAX_VALUE),
            smallLimits(slowThresholdNs = Long.MAX_VALUE, severeThresholdNs = Long.MAX_VALUE),
        )) {
            assertFailsWith<IllegalArgumentException> { InputPerformanceRecorder({ 100L }, limits) }
        }
    }

    @Test
    fun `resource lease requires enabled ordinary focus and does not read clocks or allocate drop stats`() {
        var clockReads = 0
        val recorder = InputPerformanceRecorder(clockNs = { clockReads++; 100L })
        assertNull(recorder.resourceLease())
        recorder.start(Mode.DOCTOR_ON)
        assertNull(recorder.resourceLease())
        recorder.onFieldChanged(ordinary = false, focused = true)
        assertNull(recorder.resourceLease())
        recorder.onFieldChanged(ordinary = true, focused = false)
        assertNull(recorder.resourceLease())
        recorder.onFieldChanged(ordinary = true, focused = true)
        val lease = assertNotNull(recorder.resourceLease())
        assertTrue(lease.runGeneration > 0L && lease.fieldGeneration > 0L)
        assertEquals(Mode.DOCTOR_ON, lease.mode)
        assertTrue(recorder.isCurrent(lease))
        assertEquals(0, clockReads)
        assertEquals(0L, recorder.snapshot().dropped)
    }

    @Test
    fun `resource lease survives hide and reattach because it belongs to hardware safe scope`() {
        val f = Fixture()
        val lease = assertNotNull(f.recorder.resourceLease())
        f.recorder.setUiActive(false)
        assertTrue(f.recorder.isCurrent(lease))
        assertEquals(lease, f.recorder.resourceLease())
        f.recorder.setUiActive(true)
        assertTrue(f.recorder.isCurrent(lease))
        assertEquals(lease, f.recorder.resourceLease())
    }

    @Test
    fun `each new field or focus classification revokes resource lease including ordinary to ordinary`() {
        for ((ordinary, focused) in listOf(true to true, false to true, true to false, false to false)) {
            val f = Fixture()
            val old = assertNotNull(f.recorder.resourceLease())
            f.recorder.onFieldChanged(ordinary, focused)
            assertFalse(f.recorder.isCurrent(old))
            if (ordinary && focused) {
                val fresh = assertNotNull(f.recorder.resourceLease())
                assertNotEquals(old.fieldGeneration, fresh.fieldGeneration)
            } else assertNull(f.recorder.resourceLease())
            assertEquals(0L, f.recorder.snapshot().dropped)
        }
    }

    @Test
    fun `stop clear and new run mode revoke resource lease without carrying old generation`() {
        for (stop in listOf(false, true)) {
            val f = Fixture()
            val old = assertNotNull(f.recorder.resourceLease())
            if (stop) f.recorder.stop() else f.recorder.clear()
            assertFalse(f.recorder.isCurrent(old))
            if (stop) assertNull(f.recorder.resourceLease())
            else assertNotEquals(old.runGeneration, assertNotNull(f.recorder.resourceLease()).runGeneration)
            f.recorder.start(Mode.BENCHMARK_ON)
            assertNull(f.recorder.resourceLease())
            f.recorder.onFieldChanged(ordinary = true, focused = true)
            val fresh = assertNotNull(f.recorder.resourceLease())
            assertEquals(Mode.BENCHMARK_ON, fresh.mode)
            assertNotEquals(old.runGeneration, fresh.runGeneration)
            assertFalse(f.recorder.isCurrent(old))
            assertEquals(0L, f.recorder.snapshot().dropped)
        }
    }

    @Test
    fun `production coalescing keeps original capacities with a 256 sample and 500 ms policy`() {
        val limits = Limits()
        assertEquals(256, limits.batchSize)
        assertEquals(500_000_000L, limits.batchMaxDelayNs)
        assertEquals(512, limits.pendingSampleCapacity)
        assertEquals(128, limits.historyCapacity)
        assertEquals(8, limits.pendingBatchCapacity)
    }

    @Test
    fun `normal partial drain waits for exact deadline and a fresh group starts a fresh deadline`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        f.record(0L)
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 119L
        assertNull(f.recorder.drainBatch(force = false))
        assertEquals(1, f.recorder.snapshot().pendingSamples)
        f.time = 120L
        assertEquals(listOf(1L), assertNotNull(f.recorder.drainBatch(force = false)).samples.map { it.sequence })
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 200L
        f.record(0L)
        f.time = 219L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 220L
        assertEquals(listOf(2L), assertNotNull(f.recorder.drainBatch(force = false)).samples.map { it.sequence })
    }

    @Test
    fun `normal count threshold flushes without waiting for deadline`() {
        val f = Fixture(limits = smallLimits(pendingSampleCapacity = 6, batchSize = 3, batchMaxDelayNs = 20L))
        repeat(2) { f.record(0L) }
        assertNull(f.recorder.drainBatch(force = false))
        f.record(0L)
        val batch = assertNotNull(f.recorder.drainBatch(force = false))
        assertEquals(listOf(1L, 2L, 3L), batch.samples.map { it.sequence })
        assertEquals(100L, f.time)
        assertEquals(0L, batch.dropped)
    }

    @Test
    fun `coalescing uses observation time rather than an older measured span start`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        val action = f.action()
        f.time = 1000L
        assertTrue(f.recorder.recordMeasured(action, Phase.LOOKUP, 100L, 1L))
        f.time = 1019L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 1020L
        val span = assertNotNull(f.recorder.drainBatch(force = false)).samples.single()
        assertEquals(100L, span.startNs)
        assertEquals(1L, span.durationNs)
    }

    @Test
    fun `additional records and poll attempts do not extend the oldest pending deadline`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        f.record(0L)
        f.time = 110L
        assertNull(f.recorder.drainBatch(force = false))
        f.record(0L)
        f.time = 119L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 120L
        assertEquals(listOf(1L, 2L), assertNotNull(f.recorder.drainBatch(force = false)).samples.map { it.sequence })
    }

    @Test
    fun `forced partial drain bypasses deadline without fabricating an active episode completion`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        f.record(10L)
        val partial = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(listOf(1L), partial.samples.map { it.sequence })
        assertTrue(partial.episodes.isEmpty())
        assertEquals(1, f.recorder.snapshot().activeEpisodeSamples)
        assertNull(f.recorder.drainBatch(force = true))
        assertEquals(1, f.recorder.snapshot().activeEpisodeSamples)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `episode only receipt waits for its own finite completion observation deadline`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        f.record(10L)
        assertTrue(assertNotNull(f.recorder.drainBatch(force = true)).episodes.isEmpty())
        f.time = 211L
        assertNull(f.recorder.drainBatch(force = false))
        assertEquals(1, f.recorder.snapshot().pendingEpisodes)
        f.time = 230L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 231L
        val batch = assertNotNull(f.recorder.drainBatch(force = false))
        assertTrue(batch.samples.isEmpty())
        assertEquals(210L, batch.episodes.single().endNs)
        assertEquals(listOf(1L), batch.episodes.single().samples.map { it.sequence })
        assertNull(f.recorder.drainBatch(force = false))
    }

    @Test
    fun `loss only receipt is coalesced and emitted exactly once without a fake sample`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        val action = f.action()
        assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, -1L, 1L))
        assertEquals(1L, f.recorder.snapshot().dropped)
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 119L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 120L
        val receipt = assertNotNull(f.recorder.drainBatch(force = false))
        assertTrue(receipt.samples.isEmpty())
        assertTrue(receipt.episodes.isEmpty())
        assertEquals(1L, receipt.dropped)
        assertEquals(0L, receipt.contendedDropped)
        assertNull(f.recorder.drainBatch(force = false))
        assertNull(f.recorder.drainBatch(force = true))
    }

    @Test
    fun `unknown loss time waits for a valid clock anchor while force can still emit its receipt`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        val action = f.action()
        f.time = -1L
        assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, -1L, 1L))
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 1000L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 1019L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 1020L
        assertEquals(1L, assertNotNull(f.recorder.drainBatch(force = false)).dropped)
        f.time = -1L
        assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, -1L, 1L))
        val forced = assertNotNull(f.recorder.drainBatch(force = true))
        assertTrue(forced.samples.isEmpty())
        assertEquals(2L, forced.dropped)
    }

    @Test
    fun `partial remaining queue retains its conservative old deadline and each batch stays bounded`() {
        val f = Fixture(limits = smallLimits(pendingSampleCapacity = 8, batchSize = 3,
            pendingBatchCapacity = 3, batchMaxDelayNs = 20L))
        repeat(7) { f.record(0L) }
        f.time = 110L
        val first = assertNotNull(f.recorder.drainBatch(force = false))
        val second = assertNotNull(f.recorder.drainBatch(force = false))
        assertEquals(listOf(1L, 2L, 3L), first.samples.map { it.sequence })
        assertEquals(listOf(4L, 5L, 6L), second.samples.map { it.sequence })
        assertEquals(1, f.recorder.snapshot().pendingSamples)
        assertEquals(1, f.recorder.snapshot().pendingBatches)
        f.time = 119L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = 120L
        assertEquals(listOf(7L), assertNotNull(f.recorder.drainBatch(force = false)).samples.map { it.sequence })
        assertEquals(listOf(1L, 2L, 3L), first.samples.map { it.sequence })
        assertNull(f.recorder.drainBatch(force = true))
    }

    @Test
    fun `production full pending queue force drains in two bounded copies with unchanged history cap`() {
        val recorder = InputPerformanceRecorder({ 100L })
        recorder.start(Mode.BENCHMARK_OFF)
        recorder.onFieldChanged(ordinary = true, focused = true)
        val action = assertNotNull(recorder.beginAction(Source.HARDWARE))
        repeat(512) { assertTrue(recorder.recordMeasured(action, Phase.LOOKUP, 100L, 0L)) }
        assertEquals(512, recorder.snapshot().pendingSamples)
        assertEquals(128, recorder.snapshot().historySamples)
        val first = assertNotNull(recorder.drainBatch(force = true))
        assertEquals(256, first.samples.size)
        assertEquals(256, recorder.snapshot().pendingSamples)
        val second = assertNotNull(recorder.drainBatch(force = true))
        assertEquals(256, second.samples.size)
        assertEquals((1L..512L).toList(), (first.samples + second.samples).map { it.sequence })
        assertNull(recorder.drainBatch(force = true))
        assertEquals(0L, recorder.snapshot().dropped)
    }

    @Test
    fun `clear stop and new run discard delayed pending state rather than flushing an old generation`() {
        for (transition in listOf("clear", "stop", "start")) {
            val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
            val oldAction = f.action()
            f.record(0L, oldAction)
            val oldBatch = assertNotNull(f.recorder.drainBatch(force = true))
            f.record(0L)
            when (transition) {
                "clear" -> f.recorder.clear()
                "stop" -> f.recorder.stop()
                else -> f.recorder.start(Mode.BENCHMARK_OFF)
            }
            assertFalse(f.recorder.isCurrent(oldBatch))
            assertFalse(f.recorder.recordMeasured(oldAction, Phase.LOOKUP, 100L, 0L))
            assertNull(f.recorder.drainBatch(force = true))
            assertEquals(0, f.recorder.snapshot().pendingSamples)
            if (transition == "stop") f.recorder.start(Mode.BENCHMARK_OFF)
            f.recorder.onFieldChanged(ordinary = true, focused = true)
            f.time = 1000L
            f.record(0L)
            assertNull(f.recorder.drainBatch(force = false))
            f.time = 1019L
            assertNull(f.recorder.drainBatch(force = false))
            f.time = 1020L
            val fresh = assertNotNull(f.recorder.drainBatch(force = false))
            assertNotEquals(oldBatch.generation, fresh.generation)
            assertEquals(1, fresh.samples.size)
            assertEquals(0L, fresh.dropped)
        }
    }

    @Test
    fun `field changes revoke callbacks but preserve safe queued observations and their deadline`() {
        for ((ordinary, focused) in listOf(true to true, false to true, true to false)) {
            val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
            val old = f.action()
            f.record(0L, old)
            f.time = 110L
            f.recorder.onFieldChanged(ordinary, focused)
            assertFalse(f.recorder.recordMeasured(old, Phase.LOOKUP, 100L, 0L))
            if (ordinary && focused) f.record(0L)
            else assertNull(f.recorder.beginAction(Source.HARDWARE))
            f.time = 119L
            assertNull(f.recorder.drainBatch(force = false))
            f.time = 120L
            val batch = assertNotNull(f.recorder.drainBatch(force = false))
            assertEquals(if (ordinary && focused) 2 else 1, batch.samples.size)
            assertEquals(0L, batch.dropped)
            assertEquals(0L, batch.contendedDropped)
        }
    }

    @Test
    fun `negative or backward drain clocks do not release early or invent loss on retained samples`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        f.record(0L)
        f.time = 99L
        assertNull(f.recorder.drainBatch(force = false))
        f.time = -1L
        assertNull(f.recorder.drainBatch(force = false))
        assertEquals(1, f.recorder.snapshot().pendingSamples)
        assertEquals(0L, f.recorder.snapshot().dropped)
        val forced = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(100L, forced.samples.single().startNs)
        assertEquals(0L, forced.samples.single().durationNs)
    }

    @Test
    fun `deadline comparison near Long max never wraps or saturates into an early drain`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        f.time = Long.MAX_VALUE - 5L
        f.record(0L)
        f.time = Long.MAX_VALUE
        assertNull(f.recorder.drainBatch(force = false))
        assertEquals(1, f.recorder.snapshot().pendingSamples)
        val forced = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(Long.MAX_VALUE - 5L, forced.samples.single().startNs)
        assertEquals(0L, forced.dropped)
    }

    @Test
    fun `batch delay limit is positive and cannot exceed the fixed half second ceiling`() {
        for (delay in listOf(-1L, 0L, 500_000_001L, Long.MAX_VALUE)) {
            assertFailsWith<IllegalArgumentException> {
                InputPerformanceRecorder({ 100L }, smallLimits(batchMaxDelayNs = delay))
            }
        }
        for (delay in listOf(1L, 500_000_000L)) {
            InputPerformanceRecorder({ 100L }, smallLimits(batchMaxDelayNs = delay))
        }
    }

    @Test
    fun `bad observation clocks and spans ending before their action create only visible loss receipts`() {
        val f = Fixture()
        val action = f.action()
        f.time = 99L
        assertFalse(f.recorder.recordStatus(action, Phase.CANDIDATE_DRAW, Result.CANCELLED))
        assertFalse(f.recorder.recordSpan(action, Phase.LOOKUP, 99L))
        f.time = -1L
        assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, 100L, 0L))
        assertEquals(0, f.recorder.snapshot().pendingSamples)
        assertEquals(3L, f.recorder.snapshot().dropped)
        val receipt = assertNotNull(f.recorder.drainBatch(force = true))
        assertTrue(receipt.samples.isEmpty())
        assertEquals(3L, receipt.dropped)
    }

    @Test
    fun `failed timed work triggers a slow window while a longer cancelled span does not`() {
        val f = Fixture()
        val cancelled = f.action()
        f.time = 160L
        assertTrue(f.recorder.recordMeasured(cancelled, Phase.LOOKUP, 100L, 60L, Result.CANCELLED))
        assertEquals(0, f.recorder.snapshot().activeEpisodeSamples)
        val failed = f.action()
        f.time = 170L
        assertTrue(f.recorder.recordMeasured(failed, Phase.ENGINE_HANDLE, 160L, 10L, Result.FAILED))
        f.time = 271L
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(listOf(Result.CANCELLED, Result.FAILED), batch.samples.map { it.result })
        assertEquals(listOf(2L), batch.episodes.single().triggers.map { it.sequence })
        assertFalse(batch.episodes.single().triggers.single().severe)
    }

    @Test
    fun `preview retains valid history during a negative clock without fabricating samples or loss`() {
        val f = Fixture()
        f.record(1L)
        f.time = -1L
        assertEquals(listOf(1L), f.recorder.recentSamples().map { it.sequence })
        assertEquals(0L, f.recorder.snapshot().dropped)
        f.time = 202L
        assertTrue(f.recorder.recentSamples().isEmpty())
    }

    @Test
    fun `severe threshold independently obeys the fixed horizon even when slow threshold is valid`() {
        assertFailsWith<IllegalArgumentException> {
            InputPerformanceRecorder({ 100L }, smallLimits(slowThresholdNs = 1L, severeThresholdNs = 60_000_000_001L))
        }
    }

    @Test
    fun `status producer returns during writer contention without reading a clock or hiding its loss`() {
        val f = BlockedWriterFixture()
        val returned = CountDownLatch(1)
        val errors = ConcurrentLinkedQueue<Throwable>()
        val producer = Thread {
            try { assertFalse(f.recorder.recordStatus(f.action, Phase.CANDIDATE_DRAW, Result.MISSING)) }
            catch (error: Throwable) { errors.add(error) }
            finally { returned.countDown() }
        }
        f.start()
        try {
            val reads = f.clockReads.get()
            producer.start()
            assertTrue(returned.await(1L, TimeUnit.SECONDS), "status producer waited behind writer")
            assertEquals(reads, f.clockReads.get())
        } finally { f.close(); producer.join(5_000L) }
        assertTrue(errors.isEmpty(), errors.joinToString())
        assertEquals(1L, f.recorder.snapshot().dropped)
        assertEquals(1L, f.recorder.snapshot().contendedDropped)
    }

    @Test
    fun `numeric batch and resource receipts cannot cross modes within otherwise matching context`() {
        val f = Fixture()
        f.record(1L)
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        val lease = assertNotNull(f.recorder.resourceLease())
        assertTrue(f.recorder.isCurrent(batch))
        assertTrue(f.recorder.isCurrent(lease))
        assertFalse(f.recorder.isCurrent(batch.copy(mode = Mode.BENCHMARK_ON)))
        assertFalse(f.recorder.isCurrent(lease.copy(mode = Mode.BENCHMARK_ON)))
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `slow window near Long max remains ordered when its future horizon saturates`() {
        val f = Fixture(limits = smallLimits(slowThresholdNs = 1L, severeThresholdNs = 1L))
        f.time = Long.MAX_VALUE - 2L
        val action = f.action()
        f.time++
        assertTrue(f.recorder.recordMeasured(action, Phase.ENGINE_HANDLE, action.startNs, 1L, Result.FAILED))
        f.time = Long.MAX_VALUE
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        val episode = batch.episodes.single()
        assertEquals(Long.MAX_VALUE, episode.endNs)
        assertTrue(episode.startNs >= 0L && episode.startNs <= episode.endNs)
        assertTrue(episode.triggers.single().severe)
        assertEquals(1L, batch.samples.single().durationNs)
    }

    @Test
    fun `no argument drain retains the normal deadline policy rather than silently forcing partial data`() {
        val f = Fixture(limits = smallLimits(batchMaxDelayNs = 20L))
        f.record(0L)
        assertNull(f.recorder.drainBatch())
        f.time = 119L
        assertNull(f.recorder.drainBatch())
        f.time = 120L
        assertEquals(listOf(1L), assertNotNull(f.recorder.drainBatch()).samples.map { it.sequence })
        assertNull(f.recorder.drainBatch())
    }

    @Test
    fun `failed status requires a measured duration and cannot create a fake untimed failure`() {
        val f = Fixture()
        val action = f.action()
        assertFalse(f.recorder.recordStatus(action, Phase.ENGINE_HANDLE, Result.FAILED))
        assertEquals(0, f.recorder.snapshot().pendingSamples)
        assertEquals(0L, f.recorder.snapshot().dropped)
        assertTrue(f.recorder.recordMeasured(action, Phase.ENGINE_HANDLE, 100L, 0L, Result.FAILED))
        val span = assertNotNull(f.recorder.drainBatch(force = true)).samples.single()
        assertEquals(Result.FAILED, span.result)
        assertEquals(0L, span.durationNs)
    }

    @Test
    fun `negative span end clock produces only a loss receipt and the next valid span remains usable`() {
        val f = Fixture()
        val action = f.action()
        f.time = -1L
        assertFalse(f.recorder.recordSpan(action, Phase.LOOKUP, 100L))
        assertEquals(0, f.recorder.snapshot().pendingSamples)
        f.time = 200L
        assertTrue(f.recorder.recordMeasured(f.action(), Phase.LOOKUP, 200L, 0L))
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(listOf(2L), batch.samples.map { it.sequence })
        assertEquals(1L, batch.dropped)
        assertEquals(0L, batch.samples.single().durationNs)
    }

    @Test
    fun `measured pair from before its captured action is rejected even when its end is in the past`() {
        val f = Fixture()
        val action = f.action()
        f.time = 150L
        assertFalse(f.recorder.recordMeasured(action, Phase.LOOKUP, 0L, 0L))
        assertTrue(f.recorder.recordMeasured(action, Phase.LOOKUP, 100L, 0L))
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        assertEquals(1L, batch.dropped)
        assertEquals(listOf(2L), batch.samples.map { it.sequence })
        assertEquals(100L, batch.samples.single().startNs)
    }

    @Test
    fun `initial slow window explicitly counts prehistory omitted before its trigger`() {
        val f = Fixture(limits = smallLimits(historyCapacity = 8, episodeSampleCapacity = 2))
        repeat(3) { f.record(1L) }
        f.record(10L)
        f.time = 214L
        val batch = assertNotNull(f.recorder.drainBatch(force = true))
        val episode = batch.episodes.single()
        assertEquals(listOf(3L, 4L), episode.samples.map { it.sequence })
        assertEquals(listOf(4L), episode.triggers.map { it.sequence })
        assertEquals(2L, episode.droppedSamples)
        assertTrue(episode.truncated)
        assertEquals(0L, batch.dropped) // The ordinary queue still retains all four observations.
        assertEquals(listOf(1L, 2L, 3L, 4L), batch.samples.map { it.sequence })
    }

    @Test
    fun `clear invalidates a writer preview in progress before waiting for its read lock`() {
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        val errors = ConcurrentLinkedQueue<Throwable>()
        val blocked = AtomicBoolean(false)
        val result = AtomicReference<List<InputPerformanceRecorder.Sample>?>(null)
        val recorder = InputPerformanceRecorder({
            if (blocked.get() && Thread.currentThread().name == "performance-preview-reader") {
                entered.countDown()
                check(release.await(5L, TimeUnit.SECONDS))
            }
            100L
        })
        recorder.start(Mode.BENCHMARK_OFF)
        recorder.onFieldChanged(ordinary = true, focused = true)
        val action = assertNotNull(recorder.beginAction(Source.HARDWARE))
        assertTrue(recorder.recordMeasured(action, Phase.LOOKUP, 100L, 0L))
        blocked.set(true)
        val writer = Thread({
            try { result.set(recorder.recentSamples()) } catch (failure: Throwable) { errors.add(failure) }
        }, "performance-preview-reader")
        val releaser = Thread {
            try {
                val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5L)
                while (recorder.resourceLease() != null && System.nanoTime() < deadline) Thread.sleep(1L)
                check(recorder.resourceLease() == null) { "clear did not revoke the field before taking the writer lock" }
            } catch (failure: Throwable) { errors.add(failure) }
            finally { release.countDown() }
        }
        writer.start()
        try {
            assertTrue(entered.await(5L, TimeUnit.SECONDS))
            releaser.start()
            recorder.clear() // Same producer/control thread; the second worker only observes/release.
        } finally {
            release.countDown()
            writer.join(5_000L)
            if (releaser.state != Thread.State.NEW) releaser.join(5_000L)
        }
        assertFalse(writer.isAlive || releaser.isAlive)
        assertTrue(errors.isEmpty(), errors.joinToString())
        assertTrue(assertNotNull(result.get()).isEmpty())
        assertFalse(recorder.isCurrent(action))
        assertEquals(0L, recorder.snapshot().dropped)
    }

    @Test
    fun `clear and stop during a drain discard its contents without returning them`() {
        for (stop in listOf(false, true)) {
            val f = BlockedWriterFixture()
            f.start()
            val control = Thread { if (stop) f.recorder.stop() else f.recorder.clear() }.apply { start() }
            try {
                // The transition replaces the gate first and then waits for the draining writer.
                val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5L)
                while (f.recorder.resourceLease() != null && System.nanoTime() < deadline) Thread.sleep(1L)
                assertNull(f.recorder.resourceLease())
            } finally {
                f.close()
                control.join(5_000L)
            }
            assertFalse(control.isAlive)
            assertNull(f.drained.get(), "stop=$stop returned a batch of the discarded run")
            assertEquals(0, f.recorder.snapshot().pendingSamples)
            assertEquals(0L, f.recorder.snapshot().dropped)
            assertNull(f.recorder.drainBatch(force = true))
        }
    }

    @Test
    fun `a field change while the action clock is read does not hand out an action of the old field`() {
        var duringRead = {}
        val recorder = InputPerformanceRecorder({ duringRead(); 100L }, smallLimits())
        recorder.start(Mode.BENCHMARK_OFF)
        recorder.onFieldChanged(ordinary = true, focused = true)
        duringRead = { recorder.onFieldChanged(ordinary = true, focused = true) }
        assertNull(recorder.beginAction(Source.HARDWARE))
        duringRead = {}
        assertEquals(1L, assertNotNull(recorder.beginAction(Source.HARDWARE)).actionSequence)
    }

    @Test
    fun `a transition while the span clock is read keeps the old span out of the new field and run`() {
        val transitions = listOf<(InputPerformanceRecorder) -> Unit>(
            { it.onFieldChanged(ordinary = true, focused = true) }, { it.setUiActive(false) }, { it.clear() }, { it.stop() },
        )
        transitions.forEachIndexed { index, transition ->
            var duringRead = {}
            val recorder = InputPerformanceRecorder({ duringRead(); 100L }, smallLimits())
            recorder.start(Mode.BENCHMARK_OFF)
            recorder.onFieldChanged(ordinary = true, focused = true)
            val action = assertNotNull(recorder.beginAction(Source.UI))
            duringRead = { transition(recorder) }
            assertFalse(recorder.recordSpan(action, Phase.LOOKUP, action.startNs), "transition $index")
            assertEquals(0, recorder.snapshot().pendingSamples, "transition $index")
            assertEquals(0L, recorder.snapshot().dropped, "transition $index")
        }
    }

    private class Fixture(
        limits: Limits = smallLimits(),
        mode: Mode = Mode.BENCHMARK_OFF,
    ) {
        var time = 100L
        val recorder = InputPerformanceRecorder(clockNs = { time }, limits = limits)
        init {
            recorder.start(mode)
            recorder.onFieldChanged(ordinary = true, focused = true)
        }
        fun action(source: Source = Source.HARDWARE, link: DoctorLink? = null) =
            assertNotNull(recorder.beginAction(source, link))
        fun tryRecord(duration: Long, action: InputPerformanceRecorder.Action = action()): Boolean {
            val start = time
            time += duration
            return recorder.recordSpan(action, Phase.LOOKUP, start)
        }
        fun record(duration: Long, action: InputPerformanceRecorder.Action = action()) {
            assertTrue(tryRecord(duration, action))
        }
    }

    private class BlockedWriterFixture {
        val clockReads = AtomicInteger()
        val drained = AtomicReference<InputPerformanceRecorder.Batch?>()
        private val time = AtomicLong(100L)
        private val blockWriter = AtomicBoolean(false)
        private val enteredClock = CountDownLatch(1)
        private val releaseClock = CountDownLatch(1)
        private val errors = ConcurrentLinkedQueue<Throwable>()
        val recorder = InputPerformanceRecorder(clockNs = {
            clockReads.incrementAndGet()
            if (blockWriter.get() && Thread.currentThread().name == "performance-writer-probe") {
                enteredClock.countDown()
                check(releaseClock.await(5L, TimeUnit.SECONDS))
            }
            time.incrementAndGet()
        }, limits = smallLimits())
        val action: InputPerformanceRecorder.Action
        private val writer: Thread
        init {
            recorder.start(Mode.BENCHMARK_OFF)
            recorder.onFieldChanged(ordinary = true, focused = true)
            action = assertNotNull(recorder.beginAction(Source.HARDWARE))
            assertTrue(recorder.recordSpan(action, Phase.LOOKUP, action.startNs))
            blockWriter.set(true)
            writer = Thread({
                try { drained.set(recorder.drainBatch(force = true)) } catch (error: Throwable) { errors.add(error) }
            }, "performance-writer-probe")
        }
        fun start() {
            writer.start()
            check(enteredClock.await(5L, TimeUnit.SECONDS))
        }
        fun close() {
            releaseClock.countDown()
            writer.join(5_000L)
            assertFalse(writer.isAlive)
            assertTrue(errors.isEmpty(), errors.joinToString())
        }
    }

    companion object {
        private fun smallLimits(
            historyCapacity: Int = 8, pendingSampleCapacity: Int = 32, batchSize: Int = 32,
            pendingBatchCapacity: Int = 8, episodeSampleCapacity: Int = 8, triggerCapacity: Int = 4,
            pendingEpisodeCapacity: Int = 2, beforeNs: Long = 100L, afterNs: Long = 100L,
            maxEpisodeNs: Long = 300L, slowThresholdNs: Long = 10L, severeThresholdNs: Long = 50L,
            batchMaxDelayNs: Long = 500_000_000L,
        ) = Limits(historyCapacity, pendingSampleCapacity, batchSize, pendingBatchCapacity,
            episodeSampleCapacity, triggerCapacity, pendingEpisodeCapacity, beforeNs, afterNs,
            maxEpisodeNs, slowThresholdNs, severeThresholdNs, batchMaxDelayNs)
    }
}
