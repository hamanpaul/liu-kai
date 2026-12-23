package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.*
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.DoctorLink
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

internal class DoctorInputProducer(
    private val ring: DoctorSpscRing,
    private val metrics: DoctorInstrumentation,
    private val clock: DoctorClock,
    private val producerThreadId: Long,
    private val wakeWriter: () -> Unit,
    private val combinedClearPending: AtomicBoolean,
) {
    constructor(
        ring: DoctorSpscRing,
        metrics: DoctorInstrumentation,
        clock: DoctorClock,
        producerThreadId: Long,
        wakeWriter: () -> Unit,
    ) : this(ring, metrics, clock, producerThreadId, wakeWriter, AtomicBoolean())

    @Volatile private var collecting = false
    @Volatile private var epoch = 0L
    @Volatile private var producerId = 0L
    @Volatile private var sessionId = 0L
    @Volatile private var timezoneOffsetMinutes = 0
    private val pendingDrops = AtomicLong()
    private val pendingGap = AtomicBoolean()
    private val sequence = AtomicLong()
    private val closeGeneration = AtomicLong()
    private val staged = Array(STAGED_CHAIN_CAPACITY) { DoctorQueueSlot() }
    private var staging = false
    private var stagedCount = 0
    private var stagedEpoch = 0L
    private var stagedCloseGeneration = 0L
    private var operation = 0L

    @Volatile var inputScope = DoctorInputScope.UNKNOWN
        private set
    @Volatile var inputMode = DoctorEventMode.NONE
        private set
    @Volatile var inputFocus = false
        private set
    var activeOperationId = 0L
        private set
    var activeGesture = 0L
        private set
    var activePointers = 0
        private set
    var activeIsPressed = false
        private set

    val isCollecting: Boolean
        get() = collecting && !combinedClearPending.get()

    val isOrdinaryCollecting: Boolean
        get() = isCollecting && inputScope == DoctorInputScope.ORDINARY

    /** An immutable link to the actual anonymous operation group, never a fabricated ID. */
    fun performanceLink(operationId: Long): DoctorLink? {
        if (operationId <= 0L || !isProducerThread() || !isOrdinaryCollecting || !inputFocus) return null
        val generation = closeGeneration.get()
        val link = DoctorLink(producerId, sessionId, epoch, operationId)
        return link.takeIf { isOrdinaryCollecting && generation == closeGeneration.get() && link.epoch == epoch }
    }

    fun activate(epoch: Long, producerId: Long, sessionId: Long, timezoneOffsetMinutes: Int) {
        if (combinedClearPending.get() || epoch < 0L || producerId <= 0L || sessionId <= 0L) return close()
        if (this.epoch != epoch) {
            sequence.set(0L)
            pendingDrops.set(0L)
            pendingGap.set(false)
        }
        this.epoch = epoch
        this.producerId = producerId
        this.sessionId = sessionId
        this.timezoneOffsetMinutes = timezoneOffsetMinutes
        collecting = true
        if (combinedClearPending.get()) close()
    }

    fun close() {
        // The writer only invalidates generation; staging remains producer-thread-owned.
        collecting = false
        closeGeneration.incrementAndGet()
    }

    fun setInputState(inputScope: DoctorInputScope, inputMode: DoctorEventMode, focus: Boolean) {
        this.inputScope = inputScope
        this.inputMode = inputMode
        inputFocus = focus
    }

    fun beginOperation(): Long {
        if (!isOrdinaryCollecting || !isProducerThread()) return 0L
        operation = if (operation == Long.MAX_VALUE) 1L else operation + 1L
        metrics.recordOperationStarted()
        return operation
    }

    fun recordTouch(
        operationId: Long,
        gestureToken: Long,
        pointerCount: Int,
        pressed: Boolean,
        source: DoctorCallbackSource,
        handled: Boolean,
        durationUs: Long,
    ): Boolean = gestureToken >= 0L && pointerCount >= 0 && canRecord(operationId) && enqueue(
        DoctorEventCode.TOUCH, source, DoctorEventPhase.TOUCH, operationId, handled, touchResult(handled), durationUs,
        true, gestureToken, pointerCount, pressed,
    )

    fun beginTouchChain(operationId: Long, gestureToken: Long, pointerCount: Int, pressed: Boolean): Boolean {
        if (!canRecord(operationId)) return false
        if (staging && stagedCloseGeneration == closeGeneration.get()) {
            metrics.recordProducerViolation()
            return false
        }
        staging = true
        stagedCount = 0
        stagedEpoch = epoch
        stagedCloseGeneration = closeGeneration.get()
        val started = recordTouch(
            operationId, gestureToken, pointerCount, pressed, DoctorCallbackSource.DISPATCH, false, 0L,
        )
        if (!started) staging = false
        return started
    }

    fun finishTouchChain(handled: Boolean, durationUs: Long) {
        if (!staging) return
        staging = false
        if (!isOrdinaryCollecting || stagedEpoch != epoch || stagedCloseGeneration != closeGeneration.get()) return
        val dispatch = staged[0]
        dispatch.handled = handled
        dispatch.resultCode = touchResult(handled)
        dispatch.durationUs = durationUs.coerceAtLeast(0L)
        var accepted = true
        for (index in 0 until stagedCount) {
            val slot = staged[index]
            // 一旦滿了就整段捨棄後續事件，不讓寫入端中途騰出的空槽打亂順序。
            accepted = accepted && ring.claim() != null
            if (accepted) staged[index] = publish(slot) else recordLoss(slot.scope)
        }
        wakeWriter()
    }

    fun recordStage(
        operationId: Long,
        eventCode: DoctorEventCode,
        phase: DoctorEventPhase,
        handled: Boolean,
        resultCode: DoctorResultCode,
        durationUs: Long,
    ): Boolean = canRecord(operationId) &&
        enqueue(eventCode, DoctorCallbackSource.KEY_ACTION, phase, operationId, handled, resultCode, durationUs)

    fun recordLifecycle(eventCode: DoctorEventCode): Boolean = recordMarker(eventCode, DoctorEventPhase.LIFECYCLE)

    fun recordHealth(): Boolean = recordMarker(DoctorEventCode.HEALTH, DoctorEventPhase.HEALTH)

    private fun recordMarker(eventCode: DoctorEventCode, phase: DoctorEventPhase) =
        isCollecting && isProducerThread() &&
            enqueue(eventCode, DoctorCallbackSource.NONE, phase, 0L, true, DoctorResultCode.OK, 0L)

    inline fun <T> withOperation(
        operationId: Long,
        gestureToken: Long,
        pointerCount: Int,
        pressed: Boolean,
        block: () -> T,
    ): T {
        val previousOperation = activeOperationId
        val previousGesture = activeGesture
        val previousPointers = activePointers
        val previousPressed = activeIsPressed
        activeOperationId = operationId
        activeGesture = gestureToken
        activePointers = pointerCount
        activeIsPressed = pressed
        return try {
            block()
        } finally {
            activeOperationId = previousOperation
            activeGesture = previousGesture
            activePointers = previousPointers
            activeIsPressed = previousPressed
        }
    }

    fun recordDiscarded(ordinary: Long, hasSequenceGap: Boolean, resetEpoch: Boolean) {
        metrics.recordDrop(ordinary)
        if (resetEpoch) {
            pendingGap.set(false)
            pendingDrops.set(0L)
        } else if (hasSequenceGap) {
            pendingGap.set(true)
        }
    }

    private fun enqueue(
        eventCode: DoctorEventCode,
        source: DoctorCallbackSource,
        phase: DoctorEventPhase,
        operationId: Long,
        handled: Boolean,
        resultCode: DoctorResultCode,
        durationUs: Long,
        touch: Boolean = false,
        gestureToken: Long = 0L,
        pointerCount: Int = 0,
        pressed: Boolean = false,
    ): Boolean {
        if (stagedCloseGeneration != closeGeneration.get()) staging = false
        val slot = if (staging) staged.getOrNull(stagedCount) else ring.claim()
        if (slot == null) {
            recordLoss(inputScope)
            return false
        }
        slot.epoch = epoch
        slot.operationId = operationId
        slot.monotonicNs = clock.monotonicNs().coerceAtLeast(0L)
        slot.wallUtcMs = clock.wallUtcMs().coerceAtLeast(0L)
        slot.timezoneOffsetMinutes = timezoneOffsetMinutes
        slot.eventCode = eventCode
        slot.callbackSource = source
        slot.scope = inputScope
        slot.mode = inputMode
        slot.phase = phase
        slot.focus = inputFocus
        slot.handled = handled
        slot.resultCode = resultCode
        slot.durationUs = durationUs.coerceAtLeast(0L)
        slot.gestureToken = gestureToken
        slot.hasGestureToken = touch
        slot.pointerCount = pointerCount
        slot.hasPointerCount = touch
        slot.pressed = pressed
        slot.hasPressed = touch
        slot.hasDropCount = false
        slot.hasGapFromSequence = false
        if (staging) {
            stagedCount += 1
        } else {
            publish(slot)
            wakeWriter()
        }
        return true
    }

    /** 序號與遺失註記只在真正發布時配發，因此暫存中的事件不會佔用序號。 */
    private fun publish(slot: DoctorQueueSlot): DoctorQueueSlot {
        slot.sequence = sequence.getAndIncrement()
        if (slot.scope == DoctorInputScope.ORDINARY) {
            slot.dropCount = pendingDrops.getAndSet(0L)
            slot.hasDropCount = slot.dropCount > 0L
            slot.gapFromSequence = slot.sequence - 1L
            slot.hasGapFromSequence = pendingGap.getAndSet(false)
        }
        metrics.recordEnqueued()
        return ring.publish(slot)
    }

    private fun recordLoss(scope: DoctorInputScope) {
        if (scope != DoctorInputScope.ORDINARY) return
        pendingDrops.incrementAndGet()
        metrics.recordDrop()
    }

    private fun canRecord(operationId: Long) = operationId > 0L && isOrdinaryCollecting && isProducerThread()

    private fun touchResult(handled: Boolean) = if (handled) DoctorResultCode.OK else DoctorResultCode.REJECTED

    private fun isProducerThread(): Boolean {
        val owned = Thread.currentThread().id == producerThreadId
        if (!owned) metrics.recordProducerViolation()
        return owned
    }

    companion object {
        private const val STAGED_CHAIN_CAPACITY = 32
    }
}
