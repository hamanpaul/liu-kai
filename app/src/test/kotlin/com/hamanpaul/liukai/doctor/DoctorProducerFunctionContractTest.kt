package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorEventRecord
import com.hamanpaul.liukai.core.doctor.DoctorInputScope
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertSame
import kotlin.test.assertTrue

class DoctorProducerFunctionContractTest {
    @Test
    fun `Kotlin and Java callers preserve nested context results exceptions and inactive callbacks`() {
        for (caller in 0..2) {
            val f = Fixture()
            val invoke: (Long, Long, Int, Boolean, () -> String) -> String = when (caller) {
                0 -> { op, gesture, pointers, pressed, block ->
                    f.producer.withOperation(op, gesture, pointers, pressed, block) }
                1 -> f.producer::withOperation
                else -> { op, gesture, pointers, pressed, block ->
                    DoctorRingJavaCaller.withOperation(f.producer, op, gesture, pointers, pressed, block) }
            }
            val outer = f.producer.beginOperation()
            val inner = f.producer.beginOperation()
            assertTrue(outer > 0L && inner > outer)
            val failure = IllegalStateException("synthetic operation callback failure")
            assertEquals("outer-result", invoke(outer, 101L, 2, true) {
                f.context(outer, 101L, 2, true)
                f.emit()
                assertSame(failure, assertFailsWith<IllegalStateException> {
                    invoke(inner, 202L, 1, false) {
                        f.context(inner, 202L, 1, false)
                        f.emit()
                        throw failure
                    }
                })
                f.context(outer, 101L, 2, true)
                f.emit()
                "outer-result"
            })
            f.context(0L, 0L, 0, false)
            assertSame(failure, assertFailsWith<IllegalStateException> {
                invoke(outer, 303L, 3, true) { throw failure }
            })
            f.context(0L, 0L, 0, false)
            val events = buildList<DoctorEventRecord> {
                while (f.ring.poll { add(it.toEventRecord(11L, 12L)) }) Unit
            }
            assertEquals(listOf(outer, inner, outer), events.map { it.operationId })
            assertEquals(listOf(101L, 202L, 101L), events.map { it.gestureToken })
            assertEquals(listOf(2, 1, 2), events.map { it.pointerCount })
            assertEquals(listOf(true, false, true), events.map { it.pressed })
            assertEquals(0L, f.ring.depth)
            f.producer.close()
            assertEquals(0L, f.producer.beginOperation())
            var ran = false
            assertEquals("inactive-result", invoke(0L, 0L, 0, false) {
                ran = true
                f.context(0L, 0L, 0, false)
                "inactive-result"
            })
            assertTrue(ran, "operation context must not suppress the application callback")
            f.context(0L, 0L, 0, false)
            assertEquals(0L, f.ring.depth)
        }
    }

    private class Fixture {
        val ring = DoctorSpscRing(4)
        val producer = DoctorInputProducer(ring, DoctorInstrumentation(), object : DoctorClock {
            override fun monotonicNs() = 100L
            override fun wallUtcMs() = 1000L
        }, Thread.currentThread().id, {})
        init {
            producer.activate(3L, 11L, 12L, 0)
            producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, true)
        }
        fun context(operation: Long, gesture: Long, pointers: Int, pressed: Boolean) {
            assertEquals(operation, producer.activeOperationId)
            assertEquals(gesture, producer.activeGesture)
            assertEquals(pointers, producer.activePointers)
            assertEquals(pressed, producer.activeIsPressed)
        }
        fun emit() {
            assertTrue(producer.recordTouch(producer.activeOperationId, producer.activeGesture,
                producer.activePointers, producer.activeIsPressed, DoctorCallbackSource.KEY_ACTION, true, 0L))
        }
    }
}
