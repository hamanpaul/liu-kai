package com.hamanpaul.liukai.performance

/** One writer-owned baseline and at most one returned sample; no queue, platform API or I/O. */
internal class InputPerformanceResources(
    private val clockNs: () -> Long,
    private val readings: () -> Readings,
    private val currentLease: () -> InputPerformanceRecorder.ResourceLease?,
) {
    data class Readings(
        val cpuMs: Long? = null,
        val pssKb: Long? = null,
        val gcCount: Long? = null,
        val gcTimeMs: Long? = null,
    )

    /** missingMask 的位元依 cpuMs、pssKb、gcCount、gcTimeMs 的順序標示缺值。 */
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

    private class Baseline(
        val lease: InputPerformanceRecorder.ResourceLease,
        val values: Readings,
        val readStartNs: Long,
        val readEndNs: Long,
    )

    private var baseline: Baseline? = null
    private var lastReadStartNs = NEVER_NS
    private var lastClockNs = 0L
    private var sequence = 0L

    fun poll(): Sample? {
        val lease = currentLease()
        val previous = baseline?.takeIf { it.lease == lease }
        // Every early exit but the throttle forgets the baseline.
        baseline = null
        if (lease == null) return null
        val start = clockNs()
        if (start < lastClockNs) return null
        lastClockNs = start
        // This global throttle also survives scope changes; changing fields cannot cause a burst.
        if (lastReadStartNs != NEVER_NS && start - lastReadStartNs < POLL_INTERVAL_NS) {
            baseline = previous
            return null
        }
        if (currentLease() != lease) return null
        lastReadStartNs = start
        val values = try {
            readings()
        } catch (_: Exception) {
            Readings()
        }
        val end = clockNs()
        if (end < start) return null
        lastClockNs = end
        if (currentLease() != lease) return null
        baseline = Baseline(lease, values, start, end)
        // A fresh lease never exports cumulative counters or a cross-scope interval/gap.
        if (previous == null) return null
        val cpuMs = delta(previous.values.cpuMs, values.cpuMs)
        val pssKb = values.pssKb?.takeIf { it >= 0L }
        val gcCount = delta(previous.values.gcCount, values.gcCount)
        val gcTimeMs = delta(previous.values.gcTimeMs, values.gcTimeMs)
        val missingMask = listOf(cpuMs, pssKb, gcCount, gcTimeMs).foldIndexed(0L) { bit, mask, value ->
            if (value == null) mask or (1L shl bit) else mask
        }
        val gapPolls = ((start - previous.readStartNs) / POLL_INTERVAL_NS - 1L).coerceAtLeast(0L)
        sequence++
        return Sample(
            lease, sequence, previous.readEndNs, end, start, end, cpuMs, pssKb, gcCount, gcTimeMs, missingMask,
            gapPolls,
        )
    }

    /** 下一次 [poll] 會真的讀取的時刻；沒有可取樣的欄位時為 Long.MAX_VALUE。 */
    fun nextPollNs(): Long =
        if (currentLease() == null) Long.MAX_VALUE else lastReadStartNs + POLL_INTERVAL_NS

    /** The writer must recheck immediately before persisting this same-round result. */
    fun isCurrent(sample: Sample): Boolean = currentLease() == sample.lease

    private fun delta(before: Long?, after: Long?): Long? =
        if (before != null && after != null && before in 0L..after) after - before else null

    companion object {
        private const val POLL_INTERVAL_NS = 1_000_000_000L
        private const val NEVER_NS = -1L
    }
}
