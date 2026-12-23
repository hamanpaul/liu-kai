package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class DoctorStatusThrottleTest {
    private val throttle = DoctorStatusThrottle(250L)
    private val base = DoctorRuntimeStatus(enabled = true, collecting = true, rawBytes = 1L)

    @Test
    fun `size and retention changes wait for the interval and keep a deadline`() {
        assertTrue(throttle.shouldSend(base, force = false, nowNs = 1_000L))
        assertEquals(Long.MAX_VALUE, throttle.deadlineNs)
        val changes = listOf(
            base.copy(rawBytes = 2L), base.copy(tempBytes = 2L),
            base.copy(oldestRetainedMs = 2L), base.copy(newestRetainedMs = 2L),
        )
        changes.forEach {
            assertFalse(throttle.shouldSend(it, force = false, nowNs = 1_249L))
            assertEquals(1_250L, throttle.deadlineNs)
        }
        assertTrue(throttle.shouldSend(changes.last(), force = false, nowNs = 1_250L))
        assertEquals(Long.MAX_VALUE, throttle.deadlineNs)
    }

    @Test
    fun `every other change is sent at once`() {
        val changes = listOf(
            base.copy(enabled = false), base.copy(collecting = false), base.copy(pendingClear = true),
            base.copy(epoch = 1L), base.copy(failure = DoctorStoreFailure.IO_ERROR), base.copy(sequenceGap = 1L),
            base.copy(ignoredLines = 1L), base.copy(interrupted = true), base.copy(dropped = 1L),
        )
        changes.forEach {
            assertTrue(throttle.shouldSend(base, force = true, nowNs = 1_000L))
            assertTrue(throttle.shouldSend(it, force = false, nowNs = 1_000L), "$it")
        }
    }

    @Test
    fun `the first status is sent even right after boot`() {
        assertTrue(throttle.shouldSend(base, force = false, nowNs = 0L))
    }

    @Test
    fun `an unchanged status is quiet inside the interval unless forced`() {
        assertTrue(throttle.shouldSend(base, force = false, nowNs = 1_000L))
        assertFalse(throttle.shouldSend(base.copy(rawBytes = 2L), force = false, nowNs = 1_001L))
        assertFalse(throttle.shouldSend(base, force = false, nowNs = 1_002L))
        assertEquals(Long.MAX_VALUE, throttle.deadlineNs)
        assertTrue(throttle.shouldSend(base, force = true, nowNs = 1_003L))
    }

    @Test
    fun `the last change always arrives by its deadline and never more often than the interval`() {
        repeat(200) { seed ->
            val random = Random(seed)
            val gate = DoctorStatusThrottle(250L)
            assertTrue(gate.shouldSend(base, force = false, nowNs = 1_000L))
            val sentNs = mutableListOf(1_000L)
            var delivered = base
            var current = base
            var changedNs = 1_000L
            for (now in 1_001L..6_000L) {
                val changed = now < 5_000L && random.nextInt(40) == 0
                if (changed) current = current.copy(rawBytes = current.rawBytes + 1L).also { changedNs = now }
                if ((changed || now >= gate.deadlineNs) && gate.shouldSend(current, force = false, nowNs = now)) {
                    delivered = current
                    sentNs += now
                }
                if (delivered != current) assertTrue(now < changedNs + 250L, "seed $seed: stale at $now")
            }
            assertEquals(current, delivered)
            assertTrue(sentNs.zipWithNext().all { (before, after) -> after - before >= 250L })
        }
    }
}
