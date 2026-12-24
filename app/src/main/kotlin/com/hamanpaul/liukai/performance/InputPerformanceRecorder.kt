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
    /** 樣本剛湊滿一批、不必再等批次延遲時，在 main producer 上呼叫。 */
    private val onBatchReady: () -> Unit = {},
) {
    /** wireValue 是匯出格式的一部分：改列舉名稱就等於改格式。 */
    enum class Mode {
        DOCTOR_ON, BENCHMARK_ON, BENCHMARK_OFF;

        val wireValue = name.lowercase()
    }

    enum class Phase {
        DISPATCH, QUEUE_AFTER_DISPATCH, OWNED_POST_QUEUE, ENGINE_HANDLE, LOOKUP, CANDIDATE_BUILD, CANDIDATE_UPDATE,
        CANDIDATE_DRAW, IC_READ, IC_WRITE, COMMIT_RETURN, ACTION_RETURN, TABLE_LOAD, FOCUS_TRANSITION;

        val wireValue = name.lowercase()
    }

    /** completed 的結果一定有時間長度；CANCELLED 可有可無，其餘一定沒有。 */
    enum class Result(val completed: Boolean = false) {
        OK(true), FAILED(true), CANCELLED, COALESCED, MISSING, NOT_APPLICABLE;

        val wireValue = name.lowercase()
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

    data class ResourceLease internal constructor(val runGeneration: Long, val fieldGeneration: Long, val mode: Mode)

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
        with(limits) {
            require(historyCapacity in 1..1_024 && pendingSampleCapacity in 1..8_192)
            require(batchSize in 1..256 && pendingBatchCapacity in 1..64)
            require(pendingSampleCapacity <= batchSize * pendingBatchCapacity)
            require(episodeSampleCapacity in 1..1_024 && triggerCapacity in 1..64 && pendingEpisodeCapacity in 1..8)
            require(beforeNs in 0L..MAX_WINDOW_NS && afterNs in 0L..MAX_WINDOW_NS)
            require(maxEpisodeNs in 1L..MAX_WINDOW_NS && batchMaxDelayNs in 1L..500_000_000L)
            require(slowThresholdNs in 0L..MAX_WINDOW_NS && severeThresholdNs in slowThresholdNs..MAX_WINDOW_NS)
        }
    }

    /** 每次控制轉換都換新的 generation，所以世代相同就表示啟用狀態、欄位與模式都沒有變過。 */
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

    private enum class Timing { SPAN, STATUS, MEASURED }

    private val gate = AtomicReference(Gate())
    private val stateLock = ReentrantLock()
    private var actionSequence = 0L // main producer only; writer/clear never modify action IDs
    private var sequence = 0L // guarded by stateLock; never restarts, so samples stay ordered across runs
    private var state = State()

    fun start(mode: Mode) = restart(Gate(gate.get().generation + 1L, mode), enabled = true)

    fun clear() {
        val old = gate.get()
        restart(old.copy(generation = old.generation + 1L, contendedDropped = 0L), old.enabled)
    }

    fun stop() {
        val old = gate.get()
        val stopped = old.copy(
            generation = old.generation + 1L, ordinary = false, focused = false, contendedDropped = 0L,
        )
        restart(stopped, enabled = false)
    }

    private fun restart(next: Gate, enabled: Boolean) {
        val disabled = next.copy(enabled = false)
        gate.set(disabled) // fail closed before waiting for a writer drain
        stateLock.withLock {
            state = State()
            gate.compareAndSet(disabled, disabled.copy(enabled = enabled))
        }
    }

    /** Invoke for every editor, including ordinary-to-ordinary; no writer lock is needed. */
    fun onFieldChanged(ordinary: Boolean, focused: Boolean) {
        val old = gate.get()
        gate.set(old.copy(fieldGeneration = old.fieldGeneration + 1L, ordinary = ordinary, focused = focused))
    }

    /** Hide/detach only invalidates UI. Repeating the same state preserves valid callbacks. */
    fun setUiActive(active: Boolean) {
        val old = gate.get()
        if (old.uiActive != active) gate.set(old.copy(uiGeneration = old.uiGeneration + 1L, uiActive = active))
    }

    fun beginAction(source: Source, doctorLink: DoctorLink? = null): Action? {
        val current = gate.get()
        if (!current.enabled || !current.ordinary || !current.focused) return null
        if (source == Source.UI && !current.uiActive) return null
        if (current.mode == (if (doctorLink == null) Mode.DOCTOR_ON else Mode.BENCHMARK_OFF)) return null
        val now = clockNs()
        if (now < 0L || gate.get() !== current) return null
        actionSequence++
        return Action(
            actionSequence, now, doctorLink, current.mode, current.generation, current.fieldGeneration,
            current.uiGeneration, source,
        )
    }

    /** Acquire nested span starts from this clock, never MotionEvent uptime. */
    fun nowNs(): Long = clockNs()

    fun recordSpan(action: Action, phase: Phase, startNs: Long, result: Result = Result.OK): Boolean =
        record(action, phase, Timing.SPAN, startNs, 0L, result)

    fun recordStatus(action: Action, phase: Phase, result: Result): Boolean =
        record(action, phase, Timing.STATUS, 0L, 0L, result)

    /** Preserve a pair already measured by the engine using this same clock domain. */
    fun recordMeasured(
        action: Action,
        phase: Phase,
        startNs: Long,
        durationNs: Long,
        result: Result = Result.OK,
    ): Boolean = record(action, phase, Timing.MEASURED, startNs, durationNs, result)

    private fun record(
        action: Action,
        phase: Phase,
        timing: Timing,
        startNs: Long,
        durationNs: Long,
        result: Result,
    ): Boolean {
        val current = gate.get()
        val permitted =
            if (timing == Timing.STATUS) !result.completed else result.completed || result == Result.CANCELLED
        if (!permitted || !isActive(action, current)) return false
        if (!stateLock.tryLock()) {
            // One main producer makes one CAS sufficient. A competing control transition wins by
            // invalidating the gate; no retry/spin or restricted/stale counter is created.
            gate.compareAndSet(current, current.copy(contendedDropped = current.contendedDropped + 1L))
            return false
        }
        try {
            val now = observedNs()
            // 世代只增不減：取得鎖或讀時鐘時失效的 action 到這裡仍是失效的，檢查一次就夠。
            if (!isActive(action, gate.get())) return false
            return when (timing) {
                Timing.SPAN -> state.record(action, phase, startNs, now - startNs, result, now)
                Timing.STATUS -> state.record(action, phase, now, null, result, now)
                Timing.MEASURED -> state.record(action, phase, startNs, durationNs, result, now)
            }
        } finally {
            stateLock.unlock()
        }
    }

    /** Bounded, nondestructive preview of already safe history; never call from the input path. */
    fun recentSamples(): List<Sample> = stateLock.withLock {
        val current = gate.get()
        if (!current.enabled) return emptyList()
        if (state.history.isNotEmpty()) state.expireHistory(observedNs())
        if (sameRun(current, gate.get())) state.history.map { it.sample } else emptyList()
    }

    /** Coalesce finite copies; force is for current-generation writer barriers/resources. */
    fun drainBatch(force: Boolean = false): Batch? = stateLock.withLock {
        val current = gate.get()
        if (!current.enabled) return null
        val needsClock = state.activeEpisode != null || state.history.isNotEmpty() || state.hasUnreported()
        val now = if (needsClock) observedNs() else UNKNOWN_NS
        if (now >= 0L) state.advance(now)
        state.drain(current, force, now)
    }

    /** 寫入端最晚要再呼叫 [drainBatch] 的時刻；此後才出現的樣本，最快也要一個批次延遲才到期。 */
    fun nextDrainNs(): Long = stateLock.withLock {
        when {
            !gate.get().enabled -> Long.MAX_VALUE
            resourceLease() == null -> state.dueNs()
            else -> minOf(state.dueNs(), addBounded(observedNs(), limits.batchMaxDelayNs))
        }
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

    fun isCurrent(lease: ResourceLease): Boolean = lease == resourceLease()

    fun snapshot(): Snapshot = stateLock.withLock {
        val contended = gate.get().contendedDropped
        Snapshot(
            state.pending.size, (state.pending.size + limits.batchSize - 1) / limits.batchSize, state.history.size,
            state.activeEpisode?.sampleCount ?: 0, state.completedEpisodes.size, state.dropped + contended,
            state.droppedEpisodes, contended,
        )
    }

    private fun isActive(action: Action, current: Gate): Boolean =
        action.generation == current.generation && action.fieldGeneration == current.fieldGeneration &&
            (action.source != Source.UI || action.uiGeneration == current.uiGeneration)

    /** [before] 啟用時，世代相同就表示 [after] 也仍啟用。 */
    private fun sameRun(before: Gate, after: Gate) = before.generation == after.generation

    /** 時鐘讀壞時一律變成 UNKNOWN_NS，之後的相減才不會溢位。 */
    private fun observedNs() = clockNs().coerceAtLeast(UNKNOWN_NS)

    /** 一次收集期間的全部狀態，只在持有 stateLock 時存取；重新開始就整個換掉。 */
    private inner class State {
        val pending = ArrayDeque<Sample>()
        val history = ArrayDeque<HistoryEntry>()
        val completedEpisodes = ArrayDeque<SlowEpisode>()
        var activeEpisode: ActiveEpisode? = null
        var dropped = 0L
        var droppedEpisodes = 0L
        private var drainedDropped = 0L
        private var observedContention = 0L
        private var historyIncompleteUntilNs = UNKNOWN_NS

        // One conservative observation timestamp for the existing pending batch, not span start.
        private var batchPendingSinceNs = UNKNOWN_NS

        /** 只有 [completedEpisodes] 滿了才會略過片段，兩者又在同一次 [drain] 交出，所以不必另外比較略過的片段數。 */
        fun hasUnreported(): Boolean = pending.isNotEmpty() || completedEpisodes.isNotEmpty() ||
            dropped + gate.get().contendedDropped != drainedDropped

        /** 目前內容最早有事要做的時刻：片段結束、歷史全部過期，或批次湊滿、到期。 */
        fun dueNs(): Long {
            val episodeNs = activeEpisode?.endNs ?: Long.MAX_VALUE
            val newest = history.peekLast()
            val historyNs = if (newest == null) Long.MAX_VALUE else addBounded(newest.completedNs, limits.beforeNs + 1L)
            val batchNs = when {
                !hasUnreported() -> Long.MAX_VALUE
                pending.size >= limits.batchSize -> 0L
                else -> batchPendingSinceNs + limits.batchMaxDelayNs
            }
            return minOf(episodeNs, historyNs, batchNs)
        }

        fun advance(now: Long) {
            val contended = gate.get().contendedDropped
            if (contended > observedContention) loseContext(contended - observedContention, now)
            observedContention = contended
            expireEpisode(now)
            expireHistory(now)
        }

        fun record(
            action: Action,
            phase: Phase,
            startNs: Long,
            durationNs: Long?,
            result: Result,
            now: Long,
        ): Boolean {
            sequence++
            val checkedNs = durationNs ?: 0L
            val endNs = startNs + checkedNs // 溢位會變成負數，落在 action 開始之前
            if (startNs < 0L || checkedNs < 0L || endNs < action.startNs || endNs > now) return drop(now)
            // Retention follows observation order, while Sample retains the original measured pair.
            advance(now)
            if (pending.size == limits.pendingSampleCapacity) return drop(now)
            val sample =
                Sample(sequence, action.actionSequence, action.doctorLink, phase, startNs, durationNs, result)
            pending.addLast(sample)
            noteBatchPending(now)
            val slow = result.completed && checkedNs >= limits.slowThresholdNs
            val episode = activeEpisode
            if (episode != null) {
                episode.add(sample)
            } else if (slow) {
                activeEpisode = ActiveEpisode(
                    now, history.map { it.sample } + sample, incompleteHistory = now <= historyIncompleteUntilNs,
                )
            }
            if (slow) activeEpisode!!.trigger(sequence, checkedNs >= limits.severeThresholdNs, now)
            if (history.size == limits.historyCapacity) markHistoryIncomplete(history.removeFirst().completedNs)
            history.addLast(HistoryEntry(sample, now))
            if (pending.size == limits.batchSize) onBatchReady()
            return true
        }

        fun drain(current: Gate, force: Boolean, now: Long): Batch? {
            if (!hasUnreported()) {
                batchPendingSinceNs = UNKNOWN_NS
                return null
            }
            noteBatchPending(now)
            val ageReady = now - batchPendingSinceNs >= limits.batchMaxDelayNs
            if (!force && pending.size < limits.batchSize && !ageReady) return null
            val samples = List(minOf(limits.batchSize, pending.size)) { pending.removeFirst() }
            val episodes = completedEpisodes.toList()
            completedEpisodes.clear()
            // 控制轉換先換世代再等鎖：這份狀態即將整個丟棄，取出的內容也不交出去。
            val receiptGate = gate.get()
            if (!sameRun(current, receiptGate)) return null
            drainedDropped = dropped + receiptGate.contendedDropped
            // Remaining samples keep the old deadline; an active episode alone is not drainable.
            if (pending.isEmpty()) batchPendingSinceNs = UNKNOWN_NS
            return Batch(
                current.generation, current.mode, samples, episodes, drainedDropped, droppedEpisodes,
                receiptGate.contendedDropped,
            )
        }

        fun expireHistory(now: Long) {
            val cutoff = now - limits.beforeNs
            while (history.isNotEmpty() && history.first.completedNs < cutoff) history.removeFirst()
        }

        private fun expireEpisode(now: Long) {
            val episode = activeEpisode ?: return
            if (now < episode.endNs) return
            if (completedEpisodes.size < limits.pendingEpisodeCapacity) {
                completedEpisodes.addLast(episode.complete())
            } else {
                droppedEpisodes++
            }
            noteBatchPending(now)
            activeEpisode = null
        }

        private fun drop(now: Long): Boolean {
            dropped++
            loseContext(1L, now)
            return false
        }

        private fun loseContext(count: Long, now: Long) {
            activeEpisode?.let { it.droppedSamples += count }
            markHistoryIncomplete(now)
            noteBatchPending(now)
        }

        private fun markHistoryIncomplete(from: Long) {
            // Unknown contention timing may also affect future prehistory: mark conservatively.
            val until = if (from < 0L) Long.MAX_VALUE else addBounded(from, limits.beforeNs)
            historyIncompleteUntilNs = maxOf(historyIncompleteUntilNs, until)
        }

        private fun noteBatchPending(now: Long) {
            if (batchPendingSinceNs < 0L) batchPendingSinceNs = now
        }
    }

    private class HistoryEntry(val sample: Sample, val completedNs: Long)

    private inner class ActiveEpisode(now: Long, context: List<Sample>, private val incompleteHistory: Boolean) {
        private val startNs = (now - limits.beforeNs).coerceAtLeast(0L)
        private val hardEndNs = addBounded(now, limits.maxEpisodeNs)
        var endNs = 0L
        val samples = context.takeLast(limits.episodeSampleCapacity).toMutableList()
        val sampleCount get() = samples.size
        var droppedSamples = (context.size - samples.size).toLong()
        private val triggers = ArrayList<SlowTrigger>()
        private var droppedTriggers = 0L
        private var cutShort = false

        fun add(sample: Sample) {
            if (samples.size < limits.episodeSampleCapacity) samples.add(sample) else droppedSamples++
        }

        fun trigger(sequence: Long, severe: Boolean, now: Long) {
            if (triggers.size < limits.triggerCapacity) {
                triggers.add(SlowTrigger(sequence, severe))
            } else {
                droppedTriggers++
            }
            val requestedEnd = addBounded(now, limits.afterNs)
            endNs = maxOf(endNs, minOf(requestedEnd, hardEndNs))
            if (requestedEnd > hardEndNs) cutShort = true
        }

        fun complete() = SlowEpisode(
            startNs, endNs, samples, triggers,
            incompleteHistory || cutShort || droppedSamples > 0L || droppedTriggers > 0L,
            droppedSamples, droppedTriggers,
        )
    }

    companion object {
        private const val MAX_WINDOW_NS = 60_000_000_000L
        private const val UNKNOWN_NS = -1L

        private fun addBounded(value: Long, delta: Long) =
            if (value > Long.MAX_VALUE - delta) Long.MAX_VALUE else value + delta
    }
}
