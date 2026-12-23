package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEventCode
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorEventPhase
import com.hamanpaul.liukai.core.doctor.DoctorEventRecord
import com.hamanpaul.liukai.core.doctor.DoctorInputScope
import com.hamanpaul.liukai.core.doctor.DoctorResultCode
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class DoctorPerformanceProducerTest {
    @Test
    fun `actual nested producer contexts give recorder independent immutable operation groups`() {
        val f = Fixture()
        val recorder = InputPerformanceRecorder({ 100L })
        recorder.start(InputPerformanceRecorder.Mode.DOCTOR_ON)
        recorder.onFieldChanged(ordinary = true, focused = true)
        val outer = f.producer.beginOperation()
        val inner = f.producer.beginOperation()
        f.producer.withOperation(outer, outer, 2, true) {
            val outerAction = assertNotNull(recorder.beginAction(InputPerformanceRecorder.Source.UI,
                f.producer.performanceLink(f.producer.activeOperationId)))
            assertFailsWith<IllegalStateException> {
                f.producer.withOperation(inner, inner, 1, false) {
                    val innerAction = assertNotNull(recorder.beginAction(InputPerformanceRecorder.Source.HARDWARE,
                        f.producer.performanceLink(f.producer.activeOperationId)))
                    assertTrue(recorder.recordMeasured(innerAction, InputPerformanceRecorder.Phase.LOOKUP, 100L, 0L))
                    throw IllegalStateException("owned callback failure")
                }
            }
            assertEquals(outer, f.producer.activeOperationId)
            assertEquals(outer, f.producer.activeGesture)
            assertEquals(2, f.producer.activePointers)
            assertTrue(f.producer.activeIsPressed)
            assertTrue(recorder.recordMeasured(outerAction, InputPerformanceRecorder.Phase.ACTION_RETURN, 100L, 0L))
        }
        assertEquals(0L, f.producer.activeOperationId)
        assertEquals(0L, f.producer.activeGesture)
        assertEquals(0, f.producer.activePointers)
        assertFalse(f.producer.activeIsPressed)
        val samples = assertNotNull(recorder.drainBatch(force = true)).samples
        assertEquals(listOf(inner, outer), samples.map { it.doctorLink!!.operationId })
        assertTrue(samples.all { it.doctorLink!!.producerId == 11L && it.doctorLink!!.sessionId == 12L && it.doctorLink!!.epoch == 3L })
        assertEquals(2L, f.metrics.snapshot().operationsStarted)
    }

    @Test
    fun `performance links require current ordinary focused owner and closed consent supplies no IDs`() {
        val f = Fixture()
        val operation = f.producer.beginOperation()
        val valid = assertNotNull(f.producer.performanceLink(operation))
        assertNull(f.producer.performanceLink(0L))
        assertNull(f.producer.performanceLink(-1L))
        f.producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, false)
        assertNull(f.producer.performanceLink(operation))
        for (scope in listOf(DoctorInputScope.UNKNOWN, DoctorInputScope.SENSITIVE)) {
            f.producer.setInputState(scope, DoctorEventMode.NONE, true)
            assertNull(f.producer.performanceLink(operation))
            assertEquals(0L, f.producer.beginOperation())
        }
        f.producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.ENGLISH, true)
        var wrongThreadLink: InputPerformanceRecorder.DoctorLink? = valid
        val thread = Thread { wrongThreadLink = f.producer.performanceLink(operation) }
        thread.start(); thread.join(5_000L)
        assertFalse(thread.isAlive)
        assertNull(wrongThreadLink)
        assertEquals(1L, f.metrics.snapshot().producerViolations)
        f.producer.close()
        assertNull(f.producer.performanceLink(operation))
        assertFalse(f.producer.isCollecting)
        assertEquals(11L, valid.producerId) // Closing does not mutate an already captured numeric group.
        assertEquals(0L, f.metrics.snapshot().dropped)
    }

    @Test
    fun `pending combined clear blocks link allocation activation and callback collection until explicit retry`() {
        val f = Fixture()
        val operation = f.producer.beginOperation()
        f.pending.set(true)
        assertFalse(f.producer.isCollecting)
        assertNull(f.producer.performanceLink(operation))
        assertEquals(0L, f.producer.beginOperation())
        assertFalse(f.producer.recordHealth())
        f.producer.activate(3L, 11L, 12L, 0)
        f.pending.set(false)
        assertFalse(f.producer.isCollecting)
        f.producer.activate(4L, 11L, 12L, 0)
        val fresh = f.producer.beginOperation()
        assertTrue(fresh > operation)
        assertEquals(4L, assertNotNull(f.producer.performanceLink(fresh)).epoch)
        assertEquals(0L, f.ring.depth)
        assertEquals(0L, f.metrics.snapshot().dropped)
    }

    @Test
    fun `a gate reopened by the writer while a link is assembled never yields a link`() {
        val f = Fixture()
        var reopen = false
        var stale: InputPerformanceRecorder.DoctorLink? = null
        var fresh: InputPerformanceRecorder.DoctorLink? = null
        val owner = Thread.currentThread().id
        // 確認執行緒的當下正好插進寫入端的清除：關閉舊 epoch，並在新 epoch 重新開啟。
        val thread = object : Thread() {
            override fun getId(): Long {
                if (reopen) {
                    reopen = false
                    f.producer.close()
                    f.producer.activate(4L, 11L, 12L, 0)
                }
                return owner
            }

            override fun run() {
                val operation = f.producer.beginOperation()
                reopen = true
                stale = f.producer.performanceLink(operation)
                fresh = f.producer.performanceLink(operation)
            }
        }
        thread.start(); thread.join(5_000L)
        assertFalse(thread.isAlive || reopen)
        assertNull(stale, "the operation began before the writer closed its epoch")
        assertEquals(4L, assertNotNull(fresh).epoch)
        assertTrue(f.producer.isCollecting)
    }

    @Test
    fun `fresh callback after writer close cannot publish an old staged operation in the same epoch`() {
        for (newChain in listOf(false, true)) {
            val f = Fixture()
            val old = f.producer.beginOperation()
            assertTrue(f.producer.beginTouchChain(old, old, 1, true))
            f.producer.close()
            f.producer.activate(3L, 11L, 12L, 0)
            val fresh = f.producer.beginOperation()
            if (newChain) assertTrue(f.producer.beginTouchChain(fresh, fresh, 1, false))
            assertTrue(f.producer.recordStage(fresh, DoctorEventCode.EDIT_APPLIED,
                DoctorEventPhase.CANDIDATE, true, DoctorResultCode.OK, 7L))
            f.producer.finishTouchChain(handled = true, durationUs = 9L)
            val records = f.records()
            assertEquals(if (newChain) 2 else 1, records.size)
            assertTrue(records.all { it.operationId == fresh })
            assertEquals(DoctorEventPhase.CANDIDATE, records.last().phase)
            assertEquals(DoctorCallbackSource.KEY_ACTION, records.last().callbackSource)
            assertEquals(0L, f.metrics.snapshot().producerViolations)
            assertEquals(0L, f.metrics.snapshot().dropped)
        }
    }

    @Test
    fun `reused ring slot cannot carry touch or drop correlation into restricted health`() {
        val f = Fixture(capacity = 1)
        val operation = f.producer.beginOperation()
        assertTrue(f.producer.recordTouch(operation, operation, 2, true, DoctorCallbackSource.DISPATCH, true, 4L))
        assertFalse(f.producer.recordTouch(operation, operation, 1, false, DoctorCallbackSource.KEY_ACTION, true, 4L))
        f.records()
        f.producer.recordDiscarded(2L, hasSequenceGap = true, resetEpoch = false)
        f.producer.setInputState(DoctorInputScope.SENSITIVE, DoctorEventMode.NONE, false)
        assertTrue(f.producer.recordHealth())
        val restricted = f.records().single()
        assertEquals(0L, restricted.operationId)
        assertNull(restricted.gestureToken)
        assertNull(restricted.pointerCount)
        assertNull(restricted.pressed)
        assertNull(restricted.dropCount)
        assertNull(restricted.gapFromSequence)
        f.producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, true)
        assertTrue(f.producer.recordLifecycle(DoctorEventCode.FOCUS))
        val ordinary = f.records().single()
        assertEquals(1L, ordinary.dropCount)
        assertEquals(1L, ordinary.gapFromSequence)
        assertEquals(3L, f.metrics.snapshot().dropped)
    }

    @Test
    fun `direct rejected touch remains a real correlated record rather than an ordinary drop`() {
        val f = Fixture(capacity = 1)
        val operation = f.producer.beginOperation()
        assertTrue(f.producer.recordTouch(operation, operation, 1, false,
            DoctorCallbackSource.DISPATCH, handled = false, durationUs = 3L))
        val record = f.records().single()
        assertEquals(operation, record.operationId)
        assertEquals(operation, record.gestureToken)
        assertFalse(record.handled)
        assertEquals(DoctorResultCode.REJECTED, record.resultCode)
        assertEquals(3L, record.durationUs)
        assertEquals(0L, f.metrics.snapshot().dropped)
    }

    @Test
    fun `restricted staged health omitted by a full ring is not an ordinary drop`() {
        // Positive control: an ordinary staged callback that cannot publish is one loss,
        // reported once on the next ordinary record after the dispatch frees the ring.
        val ordinary = Fixture(capacity = 1)
        val ordinaryOperation = ordinary.producer.beginOperation()
        assertTrue(ordinary.producer.beginTouchChain(ordinaryOperation, ordinaryOperation, 1, true))
        assertTrue(ordinary.producer.recordStage(ordinaryOperation, DoctorEventCode.EDIT_APPLIED,
            DoctorEventPhase.CANDIDATE, true, DoctorResultCode.OK, 5L))
        ordinary.producer.finishTouchChain(handled = true, durationUs = 6L)
        assertEquals(1L, ordinary.metrics.snapshot().dropped)
        assertEquals(ordinaryOperation, ordinary.records().single().operationId)
        assertTrue(ordinary.producer.recordHealth())
        assertEquals(1L, ordinary.records().single().dropCount)
        assertTrue(ordinary.producer.recordHealth())
        assertNull(ordinary.records().single().dropCount)
        assertEquals(1L, ordinary.metrics.snapshot().dropped)

        // Independent privacy oracle: health may be staged with restricted scope. Returning
        // to ordinary before finish does not retroactively turn that omitted health into a drop.
        val restricted = Fixture(capacity = 1)
        val restrictedOperation = restricted.producer.beginOperation()
        assertTrue(restricted.producer.beginTouchChain(restrictedOperation, restrictedOperation, 1, true))
        restricted.producer.setInputState(DoctorInputScope.SENSITIVE, DoctorEventMode.NONE, false)
        assertTrue(restricted.producer.recordHealth())
        assertEquals(0L, restricted.ring.depth)
        restricted.producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, true)
        restricted.producer.finishTouchChain(handled = true, durationUs = 6L)
        val dispatch = restricted.records().single()
        assertEquals(restrictedOperation, dispatch.operationId)
        assertEquals(DoctorInputScope.ORDINARY, dispatch.scope)
        assertEquals(1L, restricted.metrics.snapshot().enqueued)
        assertEquals(0L, restricted.metrics.snapshot().dropped)
        assertTrue(restricted.producer.recordHealth())
        val next = restricted.records().single()
        assertNull(next.dropCount)
        assertNull(next.gapFromSequence)
        assertEquals(0L, restricted.metrics.snapshot().dropped)
    }

    private class Fixture(capacity: Int = 8) {
        val ring = DoctorSpscRing(capacity)
        val metrics = DoctorInstrumentation()
        val pending = AtomicBoolean()
        val producer = DoctorInputProducer(ring, metrics, object : DoctorClock {
            override fun monotonicNs() = 100L
            override fun wallUtcMs() = 1000L
        }, Thread.currentThread().id, {}, pending)
        init {
            producer.activate(3L, 11L, 12L, 0)
            producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, true)
        }
        fun records(): List<DoctorEventRecord> = buildList {
            while (ring.poll { add(it.toEventRecord(11L, 12L)) }) Unit
        }
    }
}
