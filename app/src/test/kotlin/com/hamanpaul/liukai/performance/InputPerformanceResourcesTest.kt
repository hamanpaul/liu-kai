package com.hamanpaul.liukai.performance

import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Mode
import com.hamanpaul.liukai.performance.InputPerformanceResources.Readings
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class InputPerformanceResourcesTest {
    @Test
    fun `first safe poll establishes baseline without exporting cumulative CPU or GC`() {
        val f = Fixture()
        assertNull(f.sampler.poll())
        assertEquals(1, f.readCalls)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `second safe poll reports exact deltas point PSS and actual read brackets`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.raw = Readings(125L, 3_072L, 12L, 27L)
        val sample = assertNotNull(f.sampler.poll())
        assertEquals(1L, sample.sequence)
        assertEquals(BASE + READ_NS, sample.intervalStartNs)
        assertEquals(BASE + PERIOD + READ_NS, sample.intervalEndNs)
        assertEquals(BASE + PERIOD, sample.readStartNs)
        assertEquals(BASE + PERIOD + READ_NS, sample.readEndNs)
        assertEquals(25L, sample.cpuMs)
        assertEquals(3_072L, sample.pssKb)
        assertEquals(2L, sample.gcCount)
        assertEquals(7L, sample.gcTimeMs)
        assertEquals(0L, sample.missingMask)
        assertEquals(0L, sample.gapPolls)
        assertEquals(f.recorder.resourceLease(), sample.lease)
    }

    @Test
    fun `platform polling is throttled to one reading per second without consuming sample sequence`() {
        val f = Fixture()
        f.baseline()
        f.now = BASE + PERIOD - 1L
        assertNull(f.sampler.poll())
        assertEquals(1, f.readCalls)
        f.at(1L)
        assertEquals(1L, assertNotNull(f.sampler.poll()).sequence)
        repeat(5) { assertNull(f.sampler.poll()) }
        assertEquals(2, f.readCalls)
        f.at(2L)
        assertEquals(2L, assertNotNull(f.sampler.poll()).sequence)
    }

    @Test
    fun `disabled unknown sensitive and unfocused scopes do not read clocks or platform`() {
        val f = Fixture(active = false)
        assertNull(f.sampler.poll())
        f.recorder.start(Mode.DOCTOR_ON)
        assertNull(f.sampler.poll())
        for ((ordinary, focused) in listOf(false to true, true to false, false to false)) {
            f.recorder.onFieldChanged(ordinary, focused)
            assertNull(f.sampler.poll())
        }
        assertEquals(0, f.clockCalls)
        assertEquals(0, f.readCalls)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `ordinary to ordinary change during read discards result and restarts baseline without burst`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.onRead = { f.recorder.onFieldChanged(ordinary = true, focused = true) }
        assertNull(f.sampler.poll())
        f.onRead = {}
        f.now = BASE + PERIOD + PERIOD / 2L
        assertNull(f.sampler.poll())
        assertEquals(2, f.readCalls)
        f.at(2L)
        f.raw = Readings(1_000L, 4_000L, 100L, 200L)
        assertNull(f.sampler.poll())
        f.at(3L)
        f.raw = Readings(1_003L, 4_100L, 101L, 202L)
        val sample = assertNotNull(f.sampler.poll())
        assertEquals(1L, sample.sequence)
        assertEquals(3L, sample.cpuMs)
        assertEquals(1L, sample.gcCount)
        assertEquals(2L, sample.gcTimeMs)
        assertEquals(0L, sample.gapPolls)
        assertEquals(BASE + 2L * PERIOD + READ_NS, sample.intervalStartNs)
    }

    @Test
    fun `sensitive transition during read emits no sample missing or implicit drop`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.onRead = { f.recorder.onFieldChanged(ordinary = false, focused = true) }
        assertNull(f.sampler.poll())
        val clockCalls = f.clockCalls
        val readCalls = f.readCalls
        f.at(20L)
        assertNull(f.sampler.poll())
        assertEquals(clockCalls, f.clockCalls)
        assertEquals(readCalls, f.readCalls)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `lease is checked again after start clock before invoking platform readings`() {
        val f = Fixture()
        f.onClock = { f.recorder.onFieldChanged(ordinary = false, focused = true) }
        assertNull(f.sampler.poll())
        assertEquals(0, f.readCalls)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `drain guard rejects sample after field stop clear or mode change without reading platform`() {
        for (change in 0..3) {
            val f = Fixture()
            f.baseline()
            f.at(1L)
            val sample = assertNotNull(f.sampler.poll())
            val clockCalls = f.clockCalls
            val readCalls = f.readCalls
            when (change) {
                0 -> f.recorder.onFieldChanged(ordinary = true, focused = true)
                1 -> f.recorder.stop()
                2 -> f.recorder.clear()
                else -> {
                    f.recorder.start(Mode.BENCHMARK_ON)
                    f.recorder.onFieldChanged(ordinary = true, focused = true)
                }
            }
            assertFalse(f.sampler.isCurrent(sample))
            assertEquals(clockCalls, f.clockCalls)
            assertEquals(readCalls, f.readCalls)
            assertEquals(0L, f.recorder.snapshot().dropped)
        }
    }

    @Test
    fun `view hide preserves resource sample lease and later hardware scope polling`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        val sample = assertNotNull(f.sampler.poll())
        f.recorder.setUiActive(false)
        assertTrue(f.sampler.isCurrent(sample))
        f.at(2L)
        assertEquals(sample.lease, assertNotNull(f.sampler.poll()).lease)
    }

    @Test
    fun `missing fields have fixed independent mask bits and counter baseline must recover`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.raw = Readings(130L, null, null, 25L)
        val missing = assertNotNull(f.sampler.poll())
        assertEquals(30L, missing.cpuMs)
        assertNull(missing.pssKb)
        assertNull(missing.gcCount)
        assertEquals(5L, missing.gcTimeMs)
        assertEquals(2L or 4L, missing.missingMask)
        f.at(2L)
        f.raw = Readings(150L, 3_000L, 20L, 30L)
        val rebaseline = assertNotNull(f.sampler.poll())
        assertNull(rebaseline.gcCount)
        assertEquals(4L, rebaseline.missingMask)
        f.at(3L)
        f.raw = Readings(151L, 3_100L, 21L, 31L)
        val recovered = assertNotNull(f.sampler.poll())
        assertEquals(1L, recovered.gcCount)
        assertEquals(0L, recovered.missingMask)
    }

    @Test
    fun `counter rollback is missing rather than zero and uses new baseline next interval`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.raw = Readings(90L, 44L, 8L, 7L)
        val rolledBack = assertNotNull(f.sampler.poll())
        assertNull(rolledBack.cpuMs)
        assertNull(rolledBack.gcCount)
        assertNull(rolledBack.gcTimeMs)
        assertEquals(44L, rolledBack.pssKb)
        assertEquals(1L or 4L or 8L, rolledBack.missingMask)
        f.at(2L)
        f.raw = Readings(95L, 45L, 9L, 14L)
        val next = assertNotNull(f.sampler.poll())
        assertEquals(5L, next.cpuMs)
        assertEquals(1L, next.gcCount)
        assertEquals(7L, next.gcTimeMs)
        assertEquals(0L, next.missingMask)
    }

    @Test
    fun `valid zero deltas and zero point PSS are preserved without missing mask`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.raw = f.raw.copy(pssKb = 0L)
        val sample = assertNotNull(f.sampler.poll())
        assertEquals(listOf(0L, 0L, 0L, 0L), listOf(sample.cpuMs, sample.pssKb, sample.gcCount, sample.gcTimeMs))
        assertEquals(0L, sample.missingMask)
    }

    @Test
    fun `negative readings are null with fixed mask and never retained as counter baseline`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.raw = Readings(-1L, -1L, -1L, -1L)
        val bad = assertNotNull(f.sampler.poll())
        assertEquals(listOf(null, null, null, null), listOf(bad.cpuMs, bad.pssKb, bad.gcCount, bad.gcTimeMs))
        assertEquals(15L, bad.missingMask)
        f.at(2L)
        f.raw = Readings(200L, 2_000L, 20L, 40L)
        val recovery = assertNotNull(f.sampler.poll())
        assertNull(recovery.cpuMs)
        assertNull(recovery.gcCount)
        assertNull(recovery.gcTimeMs)
        assertEquals(1L or 4L or 8L, recovery.missingMask)
    }

    @Test
    fun `supplier exception becomes fixed missing values without message or cumulative recovery leak`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.readFailure = IllegalStateException("private-resource-detail")
        val missing = assertNotNull(f.sampler.poll())
        assertEquals(15L, missing.missingMask)
        assertFalse(missing.toString().contains("private-resource-detail"))
        assertEquals(listOf(null, null, null, null), listOf(missing.cpuMs, missing.pssKb, missing.gcCount, missing.gcTimeMs))
        f.readFailure = null
        f.at(2L)
        f.raw = Readings(1_000L, 2_000L, 100L, 200L)
        val next = assertNotNull(f.sampler.poll())
        assertNull(next.cpuMs)
        assertNull(next.gcCount)
        assertNull(next.gcTimeMs)
    }

    @Test
    fun `long safe interval keeps actual timestamps deltas and explicit missed poll count`() {
        val f = Fixture()
        f.baseline()
        f.at(4L, 12_345L)
        val actualStart = f.now
        f.readDuration = 80L
        f.raw = Readings(170L, 3_000L, 14L, 29L)
        val sample = assertNotNull(f.sampler.poll())
        assertEquals(actualStart, sample.readStartNs)
        assertEquals(actualStart + 80L, sample.readEndNs)
        assertEquals(BASE + READ_NS, sample.intervalStartNs)
        assertEquals(actualStart + 80L, sample.intervalEndNs)
        assertEquals(3L, sample.gapPolls)
        assertEquals(70L, sample.cpuMs)
        assertEquals(4L, sample.gcCount)
        assertEquals(9L, sample.gcTimeMs)
    }

    @Test
    fun `long restricted interval contributes neither CPU GC delta nor gap to next ordinary field`() {
        val f = Fixture()
        f.baseline()
        f.recorder.onFieldChanged(ordinary = false, focused = true)
        f.at(100L)
        assertNull(f.sampler.poll())
        f.recorder.onFieldChanged(ordinary = true, focused = true)
        f.raw = Readings(10_000L, 4_000L, 1_000L, 2_000L)
        assertNull(f.sampler.poll())
        f.at(101L)
        f.raw = Readings(10_004L, 4_010L, 1_001L, 2_002L)
        val sample = assertNotNull(f.sampler.poll())
        assertEquals(4L, sample.cpuMs)
        assertEquals(1L, sample.gcCount)
        assertEquals(2L, sample.gcTimeMs)
        assertEquals(0L, sample.gapPolls)
        assertEquals(BASE + 100L * PERIOD + READ_NS, sample.intervalStartNs)
        assertEquals(0L, f.recorder.snapshot().dropped)
    }

    @Test
    fun `negative or backward poll clock rejects without platform read then requires fresh baseline`() {
        for (invalid in listOf(-1L, BASE - 1L, BASE + READ_NS - 1L)) {
            val f = Fixture()
            f.baseline()
            f.now = invalid
            assertNull(f.sampler.poll())
            assertEquals(1, f.readCalls)
            f.at(1L)
            f.raw = Readings(1_000L, 2_000L, 100L, 200L)
            assertNull(f.sampler.poll())
            f.at(2L)
            f.raw = Readings(1_001L, 2_001L, 101L, 201L)
            val sample = assertNotNull(f.sampler.poll())
            assertEquals(1L, sample.sequence)
            assertEquals(1L, sample.cpuMs)
        }
    }

    @Test
    fun `backward read end discards entire read rather than emitting a negative interval`() {
        val f = Fixture()
        f.baseline()
        f.at(1L)
        f.onRead = { f.now -= 50L }
        assertNull(f.sampler.poll())
        f.onRead = {}
        f.at(2L)
        f.raw = Readings(1_000L, 2_000L, 100L, 200L)
        assertNull(f.sampler.poll())
        f.at(3L)
        f.raw = Readings(1_001L, 2_001L, 101L, 201L)
        assertEquals(1L, assertNotNull(f.sampler.poll()).cpuMs)
    }

    @Test
    fun `nonnegative Long boundaries stay exact without timestamp or counter delta overflow`() {
        val f = Fixture()
        f.readDuration = 0L
        f.raw = Readings(0L, 0L, 0L, 0L)
        f.baseline()
        f.now = Long.MAX_VALUE
        f.raw = Readings(Long.MAX_VALUE, Long.MAX_VALUE, Long.MAX_VALUE, Long.MAX_VALUE)
        val sample = assertNotNull(f.sampler.poll())
        assertEquals(Long.MAX_VALUE, sample.intervalEndNs)
        assertEquals(Long.MAX_VALUE, sample.readStartNs)
        assertEquals(Long.MAX_VALUE, sample.readEndNs)
        assertEquals(Long.MAX_VALUE, sample.cpuMs)
        assertEquals(Long.MAX_VALUE, sample.pssKb)
        assertEquals(Long.MAX_VALUE, sample.gcCount)
        assertEquals(Long.MAX_VALUE, sample.gcTimeMs)
        assertEquals((Long.MAX_VALUE - BASE) / PERIOD - 1L, sample.gapPolls)
        assertEquals(0L, sample.missingMask)
    }

    private class Fixture(active: Boolean = true) {
        var now = BASE
        var raw = Readings(100L, 2_048L, 10L, 20L)
        var readDuration = READ_NS
        var onRead: () -> Unit = {}
        var onClock: () -> Unit = {}
        var readFailure: RuntimeException? = null
        var clockCalls = 0
        var readCalls = 0
        val recorder = InputPerformanceRecorder(clockNs = { now })
        init {
            if (active) {
                recorder.start(Mode.BENCHMARK_OFF)
                recorder.onFieldChanged(ordinary = true, focused = true)
            }
        }
        val sampler = InputPerformanceResources(
            clockNs = { clockCalls++; onClock(); now },
            readings = {
                readCalls++
                val captured = raw
                onRead()
                now += readDuration
                readFailure?.let { throw it }
                captured
            },
            currentLease = recorder::resourceLease,
        )
        fun baseline() { assertNull(sampler.poll()) }
        fun at(period: Long, offset: Long = 0L) { now = BASE + period * PERIOD + offset }
    }

    companion object {
        private const val BASE = 1_000L
        private const val PERIOD = 1_000_000_000L
        private const val READ_NS = 10L
    }
}
