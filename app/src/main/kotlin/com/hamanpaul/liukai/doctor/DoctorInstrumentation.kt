package com.hamanpaul.liukai.doctor

import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicLongArray

internal data class DoctorNumericSnapshot(
    val enabled: Int,
    val collecting: Int,
    val interrupted: Int,
    val epoch: Long,
    val rawBytes: Long,
    val tempBytes: Long,
    val queueDepth: Long,
    val operationsStarted: Long,
    val producerViolations: Long,
    val enqueued: Long,
    val written: Long,
    val writtenBytes: Long,
    val dropped: Long,
    val dispatchOff: List<Long>,
    val dispatchOn: List<Long>,
    val hardwareOff: List<Long>,
    val hardwareOn: List<Long>,
    val commitAttempts: Long,
    val commitSuccesses: Long,
    val lastCommitAttempted: Int,
    val lastCommitCommitted: Int,
)

internal class DoctorInstrumentation {
    private val counters = mutableListOf<AtomicLong>()
    private val histograms = mutableListOf<AtomicLongArray>()
    private val operationsStarted = counter()
    private val producerViolations = counter()
    private val enqueued = counter()
    private val written = counter()
    private val writtenBytes = counter()
    private val dropped = counter()
    private val commitAttempts = counter()
    private val commitSuccesses = counter()
    private val lastCommitCommitted = counter()
    private val dispatchOff = histogram()
    private val dispatchOn = histogram()
    private val hardwareOff = histogram()
    private val hardwareOn = histogram()

    val droppedCount: Long get() = dropped.get()

    fun recordOperationStarted() = increment(operationsStarted)

    fun recordProducerViolation() = increment(producerViolations)

    fun recordEnqueued() = increment(enqueued)

    fun recordWritten(bytes: Long) {
        increment(written)
        if (bytes > 0L) increment(writtenBytes, bytes)
    }

    fun recordDrop(count: Long = 1L) = increment(dropped, count)

    fun recordDispatch(ordinary: Boolean = true, enabled: Boolean, durationUs: Long) {
        if (ordinary) recordHistogram(if (enabled) dispatchOn else dispatchOff, durationUs)
    }

    fun recordHardware(ordinary: Boolean = true, enabled: Boolean, durationUs: Long) {
        if (ordinary) recordHistogram(if (enabled) hardwareOn else hardwareOff, durationUs)
    }

    fun recordCommit(ordinary: Boolean, committed: Boolean) {
        if (!ordinary) return
        increment(commitAttempts)
        if (committed) increment(commitSuccesses)
        lastCommitCommitted.set(if (committed) 1L else 0L)
    }

    fun snapshot(status: DoctorRuntimeStatus = DoctorRuntimeStatus(), queueDepth: Long = 0L) = DoctorNumericSnapshot(
        status.enabled.toInt(), status.collecting.toInt(), status.interrupted.toInt(),
        status.epoch, status.rawBytes, status.tempBytes, queueDepth,
        operationsStarted.get(), producerViolations.get(), enqueued.get(), written.get(), writtenBytes.get(),
        dropped.get(), dispatchOff.toList(), dispatchOn.toList(), hardwareOff.toList(), hardwareOn.toList(),
        commitAttempts.get(), commitSuccesses.get(),
        (commitAttempts.get() > 0L).toInt(), lastCommitCommitted.toInt(),
    )

    fun resetForTest() {
        counters.forEach { it.set(0L) }
        for (histogram in histograms) {
            for (index in 0 until histogram.length()) histogram.set(index, 0L)
        }
    }

    private fun counter() = AtomicLong().also(counters::add)

    private fun histogram() = AtomicLongArray(HISTOGRAM_BUCKET_COUNT).also(histograms::add)

    private fun recordHistogram(histogram: AtomicLongArray, durationUs: Long) {
        val bucket = durationUs.coerceIn(0L, DURATION_OVERFLOW_US) / DURATION_BUCKET_WIDTH_US
        histogram.incrementAndGet(bucket.toInt())
    }

    private fun increment(counter: AtomicLong, amount: Long = 1L) {
        counter.addAndGet(amount)
    }

    private fun Boolean.toInt(): Int = if (this) 1 else 0

    private fun AtomicLongArray.toList(): List<Long> = List(length(), ::get)

    companion object {
        private const val DURATION_BUCKET_WIDTH_US = 100L
        private const val DURATION_OVERFLOW_US = 256_000L

        // 最後一格收納所有達到上限的時間。
        private const val HISTOGRAM_BUCKET_COUNT = 2_561
    }
}
