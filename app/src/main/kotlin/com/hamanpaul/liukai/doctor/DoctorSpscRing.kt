package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.*
import java.util.concurrent.atomic.AtomicLong

internal class DoctorQueueSlot {
    var epoch = 0L
    var operationId = 0L
    var sequence = 0L
    var monotonicNs = 0L
    var wallUtcMs = 0L
    var timezoneOffsetMinutes = 0
    var eventCode = DoctorEventCode.HEALTH
    var callbackSource = DoctorCallbackSource.NONE
    var scope = DoctorInputScope.UNKNOWN
    var mode = DoctorEventMode.NONE
    var phase = DoctorEventPhase.HEALTH
    var focus = false
    var handled = false
    var resultCode = DoctorResultCode.NONE
    var durationUs = 0L
    var gestureToken = 0L
    var hasGestureToken = false
    var pointerCount = 0
    var hasPointerCount = false
    var pressed = false
    var hasPressed = false
    var dropCount = 0L
    var hasDropCount = false
    var gapFromSequence = 0L
    var hasGapFromSequence = false

    fun toEventRecord(producerId: Long, sessionId: Long) = DoctorEventRecord(
        producerId, sessionId, epoch, operationId, sequence, monotonicNs, wallUtcMs, timezoneOffsetMinutes,
        eventCode, callbackSource, scope, mode, phase, focus, handled, resultCode, durationUs,
        gestureToken.takeIf { hasGestureToken },
        pointerCount.takeIf { hasPointerCount },
        pressed.takeIf { hasPressed },
        dropCount.takeIf { hasDropCount },
        gapFromSequence.takeIf { hasGapFromSequence },
    )
}

internal class DoctorSpscRing(capacity: Int) {
    private val slots = Array(capacity.coerceAtLeast(1)) { DoctorQueueSlot() }
    private val published = AtomicLong()
    private val consumed = AtomicLong()

    val depth: Long
        get() = (published.get() - consumed.get()).coerceAtLeast(0L)

    /** 生產端的下一個空槽，已滿時為 null；填好後以 publish 發布。 */
    fun claim(): DoctorQueueSlot? {
        val index = published.get()
        return if (index - consumed.get() < slots.size) slots[position(index)] else null
    }

    /** 把填好的槽換進環中並發布；換出的空槽由生產端重用，不必逐欄複製。 */
    fun publish(slot: DoctorQueueSlot): DoctorQueueSlot {
        val index = published.get()
        val position = position(index)
        val free = slots[position]
        slots[position] = slot
        // 生產端接著會看寫入端是否停住；這兩步不能對調，所以不能用 lazySet。
        published.set(index + 1L)
        return free
    }

    inline fun tryWrite(write: (DoctorQueueSlot) -> Unit): Boolean {
        val slot = claim() ?: return false
        write(slot)
        publish(slot)
        return true
    }

    inline fun poll(read: (DoctorQueueSlot) -> Unit): Boolean {
        val index = consumed.get()
        if (index >= published.get()) return false
        read(slots[position(index)])
        consumed.lazySet(index + 1L)
        return true
    }

    inline fun discard(read: (DoctorQueueSlot) -> Unit) {
        while (poll(read)) Unit
    }

    private fun position(index: Long) = (index % slots.size).toInt()
}
