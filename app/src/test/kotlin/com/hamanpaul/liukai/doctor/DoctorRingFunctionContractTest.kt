package com.hamanpaul.liukai.doctor

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertSame
import kotlin.test.assertTrue

/** Kotlin function values and Java JVM callers must obey the same publication contract. */
class DoctorRingFunctionContractTest {
    @Test
    fun `function writer publishes only completed callbacks and rejects full rings without invoking them`() = forEachCaller(2) { calls ->
        val ring = calls.ring
        val write = calls.write
        val read = calls.read
        val failure = IllegalStateException("synthetic writer failure")

        assertTrue(write { it.sequence = 17L })
        assertEquals(1L, ring.depth)
        assertSame(failure, assertFailsWith<IllegalStateException> {
            write {
                it.sequence = 999L
                throw failure
            }
        })
        assertEquals(1L, ring.depth, "a failed callback must not publish its partial slot")

        assertTrue(write { it.sequence = 18L })
        assertEquals(2L, ring.depth)
        var fullCallbackCalled = false
        assertFalse(write { fullCallbackCalled = true })
        assertFalse(fullCallbackCalled)
        assertEquals(2L, ring.depth)

        val actual = mutableListOf<Long>()
        assertTrue(read { actual += it.sequence })
        assertTrue(read { actual += it.sequence })
        assertEquals(listOf(17L, 18L), actual)
        assertEquals(0L, ring.depth)
        var emptyCallbackCalled = false
        assertFalse(read { emptyCallbackCalled = true })
        assertFalse(emptyCallbackCalled)
    }

    @Test
    fun `function reader keeps a failed head available for retry and preserves FIFO through wraparound`() = forEachCaller(2) { calls ->
        val ring = calls.ring
        val write = calls.write
        val read = calls.read
        val failure = IllegalStateException("synthetic reader failure")
        assertTrue(write { it.sequence = 41L })
        assertTrue(write { it.sequence = 42L })

        var attempted: Long? = null
        assertSame(failure, assertFailsWith<IllegalStateException> {
            read {
                attempted = it.sequence
                throw failure
            }
        })
        assertEquals(41L, attempted)
        assertEquals(2L, ring.depth, "a failed reader must not consume its head")

        val actual = mutableListOf<Long>()
        assertTrue(read { actual += it.sequence })
        assertEquals(1L, ring.depth)
        assertTrue(write { it.sequence = 43L })
        assertEquals(2L, ring.depth)
        assertTrue(read { actual += it.sequence })
        assertTrue(read { actual += it.sequence })
        assertEquals(listOf(41L, 42L, 43L), actual)
        assertEquals(0L, ring.depth)
        var emptyCallbackCalled = false
        assertFalse(read { emptyCallbackCalled = true })
        assertFalse(emptyCallbackCalled)
    }

    @Test
    fun `function discard consumes successful callbacks only and explicit retry clears the remaining FIFO`() = forEachCaller(3) { calls ->
        val ring = calls.ring
        val write = calls.write
        val discard = calls.discard
        for (sequence in 101L..103L) assertTrue(write { it.sequence = sequence })
        val failure = IllegalStateException("synthetic discard failure")
        val attempted = mutableListOf<Long>()

        assertSame(failure, assertFailsWith<IllegalStateException> {
            discard {
                attempted += it.sequence
                if (it.sequence == 102L) throw failure
            }
        })
        assertEquals(listOf(101L, 102L), attempted)
        assertEquals(2L, ring.depth)

        val remaining = mutableListOf<Long>()
        discard { remaining += it.sequence }
        assertEquals(listOf(102L, 103L), remaining)
        assertEquals(0L, ring.depth)
        var emptyCallbackCalled = false
        discard { emptyCallbackCalled = true }
        assertFalse(emptyCallbackCalled)

        assertTrue(write { it.sequence = 104L })
        val reused = mutableListOf<Long>()
        discard { reused += it.sequence }
        assertEquals(listOf(104L), reused)
        assertEquals(0L, ring.depth)
    }

    private fun forEachCaller(capacity: Int, contract: (RingCalls) -> Unit) {
        val kotlinRing = DoctorSpscRing(capacity)
        contract(RingCalls(kotlinRing, kotlinRing::tryWrite, kotlinRing::poll, kotlinRing::discard))

        val javaRing = DoctorSpscRing(capacity)
        contract(RingCalls(javaRing,
            { DoctorRingJavaCaller.tryWrite(javaRing, it) },
            { DoctorRingJavaCaller.poll(javaRing, it) },
            { DoctorRingJavaCaller.discard(javaRing, it) },
        ))
    }

    private class RingCalls(
        val ring: DoctorSpscRing,
        val write: ((DoctorQueueSlot) -> Unit) -> Boolean,
        val read: ((DoctorQueueSlot) -> Unit) -> Boolean,
        val discard: ((DoctorQueueSlot) -> Unit) -> Unit,
    )
}
