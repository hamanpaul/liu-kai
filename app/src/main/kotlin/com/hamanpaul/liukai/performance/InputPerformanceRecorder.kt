package com.hamanpaul.liukai.performance

import java.util.ArrayDeque
import java.util.concurrent.atomic.AtomicReference
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * Fixed anonymous measurements using one elapsed-realtime nanosecond clock.
 * Actions, recording and all control calls belong to the single main producer. The writer may
 * drain/read concurrently, but must serialize disk writes with its clear/disable commands.
 */
internal class InputPerformanceRecorder(
    private val clockNs: () -> Long,
    private val limits: Limits = Limits(),
) {
    enum class Mode(val wireValue: String) {
        DOCTOR_ON("doctor_on"), BENCHMARK_ON("benchmark_on"), BENCHMARK_OFF("benchmark_off"),
    }

    enum class Phase(val wireValue: String) {
        DISPATCH("dispatch"), QUEUE_AFTER_DISPATCH("queue_after_dispatch"), OWNED_POST_QUEUE("owned_post_queue"),
        ENGINE_HANDLE("engine_handle"), LOOKUP("lookup"), CANDIDATE_BUILD("candidate_build"),
        CANDIDATE_UPDATE("candidate_update"), CANDIDATE_DRAW("candidate_draw"), IC_READ("ic_read"),
        IC_WRITE("ic_write"), COMMIT_RETURN("commit_return"), ACTION_RETURN("action_return"),
        TABLE_LOAD("table_load"), FOCUS_TRANSITION("focus_transition"),
    }

    enum class Result(val wireValue: String) {
        OK("ok"), FAILED("failed"), CANCELLED("cancelled"), COALESCED("coalesced"),
        MISSING("missing"), NOT_APPLICABLE("not_applicable"),
    }

    enum class Source { UI, HARDWARE }

    data class DoctorLink(val producerId: Long, val sessionId: Long, val epoch: Long, val operationId: Long) {
        init { require(producerId > 0L && sessionId > 0L && epoch >= 0L && operationId > 0L) }
    }

    data class Limits(
        val historyCapacity: Int = 128,
        val pendingSampleCapacity: Int = 512,
        val batchSize: Int = 256,
        val pendingBatchCapacity: Int = 8,
        val episodeSampleCapacity: Int = 256,
        val triggerCapacity: Int = 32,
        val pendingEpisodeCapacity: Int = 4,
        val beforeNs: Long = 250_000_000L,
        val afterNs: Long = 250_000_000L,
        val maxEpisodeNs: Long = 2_000_000_000L,
        val slowThresholdNs: Long = 16_000_000L,
        val severeThresholdNs: Long = 50_000_000L,
        val batchMaxDelayNs: Long = 500_000_000L,
    )

    class Action internal constructor(
        val actionSequence: Long,
        val startNs: Long,
        val doctorLink: DoctorLink?,
        val mode: Mode,
        internal val generation: Long,
        internal val fieldGeneration: Long,
        internal val uiGeneration: Long,
        internal val source: Source,
    )

    data class ResourceLease internal constructor(
        val runGeneration: Long,
        val fieldGeneration: Long,
        val mode: Mode,
    )

    // Exactly the exchange fields; lifecycle, contention and episode metadata stay outside Sample.
    data class Sample(
        val sequence: Long,
        val actionSequence: Long,
        val doctorLink: DoctorLink?,
        val phase: Phase,
        val startNs: Long,
        val durationNs: Long?,
        val result: Result,
    )

    data class SlowTrigger(val sequence: Long, val severe: Boolean)
    data class SlowEpisode(
        val startNs: Long,
        val endNs: Long,
        val samples: List<Sample>,
        val triggers: List<SlowTrigger>,
        val truncated: Boolean,
        val droppedSamples: Long,
        val droppedTriggers: Long,
    )

    data class Batch(
        val generation: Long,
        val mode: Mode,
        val samples: List<Sample>,
        val episodes: List<SlowEpisode>,
        val dropped: Long,
        val droppedEpisodes: Long,
        val contendedDropped: Long,
    )

    data class Snapshot(
        val pendingSamples: Int,
        val pendingBatches: Int,
        val historySamples: Int,
        val activeEpisodeSamples: Int,
        val pendingEpisodes: Int,
        val dropped: Long,
        val droppedEpisodes: Long,
        val contendedDropped: Long,
    )

    init {
        require(limits.historyCapacity in 1..1_024)
        require(limits.pendingSampleCapacity in 1..8_192)
        require(limits.batchSize in 1..256)
        require(limits.pendingBatchCapacity in 1..64)
        require(limits.pendingSampleCapacity.toLong() <= limits.batchSize.toLong() * limits.pendingBatchCapacity)
        require(limits.episodeSampleCapacity in 1..1_024)
        require(limits.triggerCapacity in 1..64)
        require(limits.pendingEpisodeCapacity in 1..8)
        require(limits.beforeNs in 0L..MAX_WINDOW_NS && limits.afterNs in 0L..MAX_WINDOW_NS)
        require(limits.maxEpisodeNs in 1L..MAX_WINDOW_NS)
        require(limits.slowThresholdNs in 0L..MAX_WINDOW_NS)
        require(limits.severeThresholdNs in limits.slowThresholdNs..MAX_WINDOW_NS)
        require(limits.batchMaxDelayNs in 1L..500_000_000L)
    }

    private data class Gate(
        val generation: Long = 0L,
        val mode: Mode = Mode.DOCTOR_ON,
        val enabled: Boolean = false,
        val ordinary: Boolean = false,
        val focused: Boolean = false,
        val fieldGeneration: Long = 0L,
        val uiGeneration: Long = 0L,
        val uiActive: Boolean = true,
        val contendedDropped: Long = 0L,
    )

    private val gate = AtomicReference(Gate())
    private val stateLock = ReentrantLock()
    private var actionSequence = 0L // main producer only; writer/clear never modify action IDs
    private var sequence = 0L
    private var dropped = 0L
    private var droppedEpisodes = 0L
    private var drainedDropped = 0L
    private var drainedDroppedEpisodes = 0L
    private var observedContention = 0L
    private var historyIncompleteUntilNs: Long? = null
    // One conservative observation timestamp for the existing pending batch, not span start.
    private var batchPendingSinceNs: Long? = null
    private val pending = ArrayDeque<Sample>()
    private val history = ArrayDeque<HistoryEntry>()
    private val completedEpisodes = ArrayDeque<SlowEpisode>()
    private var activeEpisode: ActiveEpisode? = null

    fun start(mode: Mode) {
        val old = gate.get()
        val disabled = Gate(generation = increment(old.generation), mode = mode)
        gate.set(disabled) // fail closed before waiting for a writer drain
        stateLock.withLock {
            resetCollections()
            if (old.generation != Long.MAX_VALUE) gate.compareAndSet(disabled, disabled.copy(enabled = true))
        }
    }

    /** Invoke for every editor, including ordinary-to-ordinary; no writer lock is needed. */
    fun onFieldChanged(ordinary: Boolean, focused: Boolean) {
        val old = gate.get()
        gate.set(old.copy(
            fieldGeneration = increment(old.fieldGeneration),
            ordinary = ordinary && old.fieldGeneration != Long.MAX_VALUE,
            focused = focused && old.fieldGeneration != Long.MAX_VALUE,
        ))
    }

    /** Hide/detach only invalidates UI. Repeating the same state preserves valid callbacks. */
    fun setUiActive(active: Boolean) {
        val old = gate.get()
        if (old.uiActive == active) return
        gate.set(old.copy(uiGeneration = increment(old.uiGeneration),
            uiActive = active && old.uiGeneration != Long.MAX_VALUE))
    }

    fun beginAction(source: Source, doctorLink: DoctorLink? = null): Action? {
        val current = gate.get()
        if (!canBegin(current, source, doctorLink) || actionSequence == Long.MAX_VALUE) return null
        val now = clockNs()
        if (now < 0L || gate.get() !== current) return null
        actionSequence++
        return Action(actionSequence, now, doctorLink, current.mode, current.generation,
            current.fieldGeneration, current.uiGeneration, source)
    }

    /** Acquire nested span starts from this clock, never MotionEvent uptime. */
    fun nowNs(): Long = clockNs()

    fun recordSpan(action: Action, phase: Phase, startNs: Long, result: Result = Result.OK): Boolean {
        val current = gate.get()
        if (!isActive(action, current)) return false
        if (result != Result.OK && result != Result.FAILED && result != Result.CANCELLED) return false
        if (!stateLock.tryLock()) return countContention(current, action)
        try {
            if (!isActive(action, gate.get())) return false
            val endNs = clockNs()
            if (!isActive(action, gate.get())) return false
            if (startNs < 0L || endNs < startNs || endNs < action.startNs) return dropAttempt(endNs.takeIf { it >= 0L })
            // Ordered nonnegative Long timestamps make subtraction and reconstructed end exact.
            return recordTimed(action, phase, startNs, endNs - startNs, result, endNs)
        } finally {
            stateLock.unlock()
        }
    }

    fun recordStatus(action: Action, phase: Phase, result: Result): Boolean {
        val current = gate.get()
        if (!isActive(action, current) || result == Result.OK || result == Result.FAILED) return false
        if (!stateLock.tryLock()) return countContention(current, action)
        try {
            if (!isActive(action, gate.get())) return false
            val now = clockNs()
            if (!isActive(action, gate.get())) return false
            if (now < 0L || now < action.startNs) return dropAttempt(now.takeIf { it >= 0L })
            return record(action, phase, now, null, result, now)
        } finally {
            stateLock.unlock()
        }
    }

    /** Preserve a pair already measured by the engine using this same clock domain. */
    fun recordMeasured(action: Action, phase: Phase, startNs: Long, durationNs: Long, result: Result = Result.OK): Boolean {
        val current = gate.get()
        if (!isActive(action, current)) return false
        if (result != Result.OK && result != Result.FAILED && result != Result.CANCELLED) return false
        if (!stateLock.tryLock()) return countContention(current, action)
        try {
            if (!isActive(action, gate.get())) return false
            val observedNs = clockNs()
            if (!isActive(action, gate.get())) return false
            return recordTimed(action, phase, startNs, durationNs, result, observedNs)
        } finally {
            stateLock.unlock()
        }
    }

    /** Bounded, nondestructive preview of already safe history; never call from the input path. */
    fun recentSamples(): List<Sample> = stateLock.withLock {
        val current = gate.get()
        if (!current.enabled) return@withLock emptyList()
        if (history.isNotEmpty()) {
            val now = clockNs()
            if (now >= 0L) expireHistory(now)
        }
        if (!sameRun(current, gate.get())) emptyList() else history.map { it.sample }
    }

    /** Coalesce finite copies; force is for current-generation writer barriers/resources. */
    fun drainBatch(force: Boolean = false): Batch? = stateLock.withLock {
        val current = gate.get()
        if (!current.enabled) return@withLock null
        val needsClock = activeEpisode != null || history.isNotEmpty() || pending.isNotEmpty() ||
            completedEpisodes.isNotEmpty() || totalDropped() != drainedDropped || droppedEpisodes != drainedDroppedEpisodes
        val now = if (needsClock) clockNs().takeIf { it >= 0L } else null
        if (!sameRun(current, gate.get())) return@withLock null
        if (now != null) {
            observeContention(now)
            expireEpisode(now)
            expireHistory(now)
        }
        val totalDropped = totalDropped()
        if (pending.isEmpty() && completedEpisodes.isEmpty() &&
            totalDropped == drainedDropped && droppedEpisodes == drainedDroppedEpisodes) {
            batchPendingSinceNs = null
            return@withLock null
        }
        noteBatchPending(now)
        val since = batchPendingSinceNs
        // Subtraction after ordering avoids overflow and does not saturate into an early flush.
        val ageReady = since != null && now != null && now >= since && now - since >= limits.batchMaxDelayNs
        if (!force && pending.size < limits.batchSize && !ageReady) return@withLock null
        val samples = ArrayList<Sample>(minOf(limits.batchSize, pending.size))
        repeat(minOf(limits.batchSize, pending.size)) { samples.add(pending.removeFirst()) }
        val episodes = completedEpisodes.toList()
        completedEpisodes.clear()
        val receiptGate = gate.get()
        if (!sameRun(current, receiptGate)) return@withLock null
        val receiptDropped = addBounded(dropped, receiptGate.contendedDropped)
        drainedDropped = receiptDropped
        drainedDroppedEpisodes = droppedEpisodes
        // Remaining samples keep the old deadline; an active episode alone is not drainable.
        if (pending.isEmpty()) batchPendingSinceNs = null
        Batch(current.generation, current.mode, samples.toList(), episodes,
            receiptDropped, droppedEpisodes, receiptGate.contendedDropped)
    }

    /** A current generation is necessary; disk clear/write ordering still belongs to the writer. */
    fun isCurrent(batch: Batch): Boolean {
        val current = gate.get()
        return current.enabled && batch.generation == current.generation && batch.mode == current.mode
    }

    fun isCurrent(action: Action): Boolean = isActive(action, gate.get())

    /** Process-resource reads need a safe field, but neither UI visibility nor a Doctor operation. */
    fun resourceLease(): ResourceLease? {
        val current = gate.get()
        if (!current.enabled || !current.ordinary || !current.focused) return null
        return ResourceLease(current.generation, current.fieldGeneration, current.mode)
    }

    fun isCurrent(lease: ResourceLease): Boolean {
        val current = gate.get()
        return current.enabled && current.ordinary && current.focused &&
            lease.runGeneration == current.generation && lease.fieldGeneration == current.fieldGeneration &&
            lease.mode == current.mode
    }

    fun clear() {
        val old = gate.get()
        val disabled = old.copy(generation = increment(old.generation), enabled = false, contendedDropped = 0L)
        gate.set(disabled)
        stateLock.withLock {
            resetCollections()
            if (old.generation != Long.MAX_VALUE) gate.compareAndSet(disabled, disabled.copy(enabled = old.enabled))
        }
    }

    fun stop() {
        val old = gate.get()
        gate.set(old.copy(generation = increment(old.generation), enabled = false,
            ordinary = false, focused = false, contendedDropped = 0L))
        stateLock.withLock { resetCollections() }
    }

    fun snapshot(): Snapshot = stateLock.withLock {
        val receiptGate = gate.get()
        Snapshot(pending.size, (pending.size + limits.batchSize - 1) / limits.batchSize,
            history.size, activeEpisode?.samples?.size ?: 0, completedEpisodes.size,
            addBounded(dropped, receiptGate.contendedDropped), droppedEpisodes, receiptGate.contendedDropped)
    }

    private fun canBegin(current: Gate, source: Source, link: DoctorLink?): Boolean =
        current.enabled && current.ordinary && current.focused && (source != Source.UI || current.uiActive) &&
            !(current.mode == Mode.DOCTOR_ON && link == null) && !(current.mode == Mode.BENCHMARK_OFF && link != null)

    private fun isActive(action: Action, current: Gate): Boolean =
        canBegin(current, action.source, action.doctorLink) && action.generation == current.generation &&
            action.fieldGeneration == current.fieldGeneration && action.mode == current.mode &&
            (action.source != Source.UI || action.uiGeneration == current.uiGeneration)

    private fun sameRun(before: Gate, after: Gate) = after.enabled && before.generation == after.generation

    private fun countContention(observed: Gate, action: Action): Boolean {
        // One main producer makes one CAS sufficient. A competing control transition wins by
        // invalidating the gate; no retry/spin or restricted/stale counter is created.
        if (isActive(action, observed)) gate.compareAndSet(observed,
            observed.copy(contendedDropped = increment(observed.contendedDropped)))
        return false
    }

    private fun resetCollections() {
        pending.clear()
        history.clear()
        completedEpisodes.clear()
        activeEpisode = null
        dropped = 0L
        droppedEpisodes = 0L
        drainedDropped = 0L
        drainedDroppedEpisodes = 0L
        observedContention = 0L
        historyIncompleteUntilNs = null
        batchPendingSinceNs = null
    }

    private fun totalDropped() = addBounded(dropped, gate.get().contendedDropped)

    private fun noteBatchPending(now: Long?) {
        if (batchPendingSinceNs == null && now != null && now >= 0L) batchPendingSinceNs = now
    }

    private fun markContextLoss(count: Long, now: Long?) {
        activeEpisode?.let {
            it.droppedSamples = addBounded(it.droppedSamples, count)
            it.truncated = true
        }
        // Unknown contention timing may also affect future prehistory: mark conservatively.
        val until = if (now == null) Long.MAX_VALUE else addBounded(now, limits.beforeNs)
        historyIncompleteUntilNs = maxOf(historyIncompleteUntilNs ?: 0L, until)
    }

    private fun observeContention(now: Long) {
        val current = gate.get().contendedDropped
        if (current > observedContention) {
            markContextLoss(current - observedContention, now)
            noteBatchPending(now)
        }
        observedContention = current
    }

    private fun dropAttempt(now: Long?): Boolean {
        if (sequence != Long.MAX_VALUE) sequence++
        dropped = increment(dropped)
        markContextLoss(1L, now)
        noteBatchPending(now)
        return false
    }

    private fun recordTimed(action: Action, phase: Phase, startNs: Long, durationNs: Long, result: Result, observedNs: Long): Boolean {
        if (startNs < 0L || durationNs < 0L || startNs > Long.MAX_VALUE - durationNs) {
            return dropAttempt(observedNs.takeIf { it >= 0L })
        }
        val measuredEnd = startNs + durationNs
        if (observedNs < 0L || measuredEnd > observedNs || measuredEnd < action.startNs) {
            return dropAttempt(observedNs.takeIf { it >= 0L })
        }
        // Retention follows observation order, while Sample retains the original measured pair.
        return record(action, phase, startNs, durationNs, result, observedNs)
    }

    private fun record(action: Action, phase: Phase, startNs: Long, durationNs: Long?, result: Result, now: Long): Boolean {
        observeContention(now)
        expireEpisode(now)
        expireHistory(now)
        if (sequence == Long.MAX_VALUE || pending.size == limits.pendingSampleCapacity) return dropAttempt(now)
        sequence++
        val sample = Sample(sequence, action.actionSequence, action.doctorLink, phase, startNs, durationNs, result)
        pending.addLast(sample)
        noteBatchPending(now)
        val slow = (result == Result.OK || result == Result.FAILED) && durationNs != null &&
            durationNs >= limits.slowThresholdNs
        var episode = activeEpisode
        if (episode == null && slow) {
            val context = history.map { it.sample } + sample
            val retained = context.takeLast(limits.episodeSampleCapacity)
            val omitted = (context.size - retained.size).toLong()
            val hardEnd = addBounded(now, limits.maxEpisodeNs)
            episode = ActiveEpisode(
                startNs = (now - limits.beforeNs).coerceAtLeast(0L), hardEndNs = hardEnd,
                endNs = minOf(addBounded(now, limits.afterNs), hardEnd), samples = retained.toMutableList(),
                droppedSamples = omitted,
                truncated = omitted > 0L || (historyIncompleteUntilNs?.let { now <= it } ?: false),
            )
            activeEpisode = episode
        } else if (episode != null) {
            if (episode.samples.size < limits.episodeSampleCapacity) episode.samples.add(sample)
            else {
                episode.droppedSamples = increment(episode.droppedSamples)
                episode.truncated = true
            }
        }
        if (slow && episode != null) {
            if (episode.triggers.size < limits.triggerCapacity) {
                episode.triggers.add(SlowTrigger(sequence, durationNs!! >= limits.severeThresholdNs))
            } else {
                episode.droppedTriggers = increment(episode.droppedTriggers)
                episode.truncated = true
            }
            val requestedEnd = addBounded(now, limits.afterNs)
            episode.endNs = maxOf(episode.endNs, minOf(requestedEnd, episode.hardEndNs))
            if (requestedEnd > episode.hardEndNs) episode.truncated = true
        }
        if (history.size == limits.historyCapacity) {
            val evicted = history.removeFirst()
            historyIncompleteUntilNs = maxOf(historyIncompleteUntilNs ?: 0L,
                addBounded(evicted.completedNs, limits.beforeNs))
        }
        history.addLast(HistoryEntry(sample, now))
        return true
    }

    private fun expireHistory(now: Long) {
        val cutoff = (now - limits.beforeNs).coerceAtLeast(0L)
        while (history.isNotEmpty() && history.first.completedNs < cutoff) history.removeFirst()
    }

    private fun expireEpisode(now: Long) {
        val episode = activeEpisode ?: return
        if (now < episode.endNs) return
        val completed = SlowEpisode(episode.startNs, episode.endNs, episode.samples.toList(),
            episode.triggers.toList(), episode.truncated, episode.droppedSamples, episode.droppedTriggers)
        if (completedEpisodes.size < limits.pendingEpisodeCapacity) completedEpisodes.addLast(completed)
        else droppedEpisodes = increment(droppedEpisodes)
        noteBatchPending(now)
        activeEpisode = null
    }

    private data class HistoryEntry(val sample: Sample, val completedNs: Long)
    private class ActiveEpisode(
        val startNs: Long,
        val hardEndNs: Long,
        var endNs: Long,
        val samples: MutableList<Sample>,
        val triggers: MutableList<SlowTrigger> = ArrayList(),
        var truncated: Boolean,
        var droppedSamples: Long,
        var droppedTriggers: Long = 0L,
    )

    companion object {
        private const val MAX_WINDOW_NS = 60_000_000_000L
        private fun increment(value: Long) = if (value == Long.MAX_VALUE) value else value + 1L
        private fun addBounded(value: Long, delta: Long) = if (value > Long.MAX_VALUE - delta) Long.MAX_VALUE else value + delta
    }
}
