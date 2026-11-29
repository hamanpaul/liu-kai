package com.hamanpaul.liukai.performance

/** One writer-owned baseline and at most one returned sample; no queue, platform API or I/O. */
internal class InputPerformanceResources(
    private val clockNs: () -> Long,
    private val readings: () -> Readings,
    private val currentLease: () -> InputPerformanceRecorder.ResourceLease?,
) {
    data class Readings(
        val cpuMs: Long?,
        val pssKb: Long?,
        val gcCount: Long?,
        val gcTimeMs: Long?,
    )

    data class Sample(
        val lease: InputPerformanceRecorder.ResourceLease,
        val sequence: Long,
        val intervalStartNs: Long,
        val intervalEndNs: Long,
        val readStartNs: Long,
        val readEndNs: Long,
        val cpuMs: Long?,
        val pssKb: Long?,
        val gcCount: Long?,
        val gcTimeMs: Long?,
        val missingMask: Long,
        val gapPolls: Long,
    )

    private data class Baseline(
        val lease: InputPerformanceRecorder.ResourceLease,
        val values: Readings,
        val readStartNs: Long,
        val readEndNs: Long,
    )

    private var baseline: Baseline? = null
    private var lastReadStartNs: Long? = null
    private var lastClockNs: Long? = null
    private var sequence = 0L

    fun poll(): Sample? {
        val lease = currentLease()
        if (lease == null) {
            baseline = null
            return null
        }
        if (baseline?.lease != lease) baseline = null
        val start = clockNs()
        if (start < 0L || lastClockNs?.let { start < it } == true) {
            baseline = null
            return null
        }
        lastClockNs = start
        // This global throttle also survives scope changes; changing fields cannot cause a burst.
        if (lastReadStartNs?.let { start - it < POLL_INTERVAL_NS } == true) return null
        if (currentLease() != lease) {
            baseline = null
            return null
        }
        lastReadStartNs = start
        val raw = try { readings() } catch (_: Exception) { Readings(null, null, null, null) }
        val end = clockNs()
        if (end < start || end < 0L) {
            baseline = null
            return null
        }
        lastClockNs = end
        if (currentLease() != lease) {
            baseline = null
            return null
        }
        val values = Readings(valid(raw.cpuMs), valid(raw.pssKb), valid(raw.gcCount), valid(raw.gcTimeMs))
        val previous = baseline
        baseline = Baseline(lease, values, start, end)
        // A fresh lease never exports cumulative counters or a cross-scope interval/gap.
        if (previous == null || sequence == Long.MAX_VALUE) return null
        val cpu = delta(previous.values.cpuMs, values.cpuMs)
        val gcCount = delta(previous.values.gcCount, values.gcCount)
        val gcTime = delta(previous.values.gcTimeMs, values.gcTimeMs)
        val mask = (if (cpu == null) CPU_MISSING else 0L) or
            (if (values.pssKb == null) PSS_MISSING else 0L) or
            (if (gcCount == null) GC_COUNT_MISSING else 0L) or
            (if (gcTime == null) GC_TIME_MISSING else 0L)
        val gap = ((start - previous.readStartNs) / POLL_INTERVAL_NS - 1L).coerceAtLeast(0L)
        sequence++
        return Sample(lease, sequence, previous.readEndNs, end, start, end,
            cpu, values.pssKb, gcCount, gcTime, mask, gap)
    }

    /** The writer must recheck immediately before persisting this same-round result. */
    fun isCurrent(sample: Sample): Boolean = currentLease() == sample.lease

    private fun valid(value: Long?): Long? = value?.takeIf { it >= 0L }
    private fun delta(before: Long?, after: Long?): Long? =
        if (before != null && after != null && after >= before) after - before else null

    companion object {
        private const val POLL_INTERVAL_NS = 1_000_000_000L
        private const val CPU_MISSING = 1L
        private const val PSS_MISSING = 2L
        private const val GC_COUNT_MISSING = 4L
        private const val GC_TIME_MISSING = 8L
    }
}
