package com.hamanpaul.liukai.analysis

import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisRecords
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.ClearResult
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventProjector
import com.hamanpaul.liukai.core.doctor.DoctorInputScope
import com.hamanpaul.liukai.core.engine.LiuEngine
import java.util.concurrent.Executor
import java.util.concurrent.atomic.AtomicReference

/** Main owns collection permission; only the serial worker owns records and Store calls. */
internal class AndroidAnalysisController(
    private val store: AnalysisStore,
    private val mainExecutor: Executor,
    private val worker: AnalysisWorker,
    private val nowUtcMs: () -> Long,
) {
    data class State(
        val ready: Boolean = false,
        val captureEnabled: Boolean = false,
        val pending: Boolean = false,
        val generation: Long = 1L,
        val savedSnapshot: AnalysisSnapshot? = null,
        val lastNotSaved: Failure? = null,
    )

    sealed interface Reply {
        data class Viewed(val snapshot: AnalysisSnapshot) : Reply
        data class Saved(val snapshot: AnalysisSnapshot, val clearResult: ClearResult? = null) : Reply
        data class NotSaved(val reason: Failure) : Reply
    }

    enum class Failure {
        BUSY, INVALID_CONSENT, NOT_READY, GENERATION_LIMIT, NOT_ENABLED, INVALID_COMMAND,
        UNSAFE_PATH, INCOMPLETE, INVALID_CONTENT, IO, ANALYSIS,
    }

    private val mainThread = Thread.currentThread()
    private var currentState = State()
    val state: State
        get() { checkMain(); return currentState }

    private var editor: DoctorEditorState? = null
    private var focused = false
    private var scope: Any? = null
    private var startupResumeAllowed = true
    private data class Permit(val generation: Long, val scope: Any?, val enabled: Boolean)
    private data class Fault(val generation: Long, val failure: Failure)
    private val permit = AtomicReference(Permit(1L, null, false))
    private val fault = AtomicReference<Fault?>()

    // This lock protects bounded queues and wakeup bookkeeping, never records or filesystem I/O.
    private val coordination = Any()
    private data class Observation(val generation: Long, val key: ObservationKey, val eventUtcMs: Long)
    private val observations = ArrayDeque<Observation>()
    private var dropped = 0L
    private var pendingCommand: Command? = null
    private var scheduled: AnalysisWorker.Cancellation? = null
    private var scheduledDelayMs: Long? = null
    private var records: AnalysisRecords? = null // worker only

    private sealed class Command(val generation: Long, val reply: (Reply) -> Unit) {
        class Start(generation: Long, reply: (Reply) -> Unit) : Command(generation, reply)
        class Enable(generation: Long, reply: (Reply) -> Unit) : Command(generation, reply)
        class Disable(generation: Long, reply: (Reply) -> Unit) : Command(generation, reply)
        class Clear(generation: Long, val knownGeneration: Long, reply: (Reply) -> Unit) : Command(generation, reply)
        class Inspect(generation: Long, reply: (Reply) -> Unit) : Command(generation, reply)
        class Confirm(generation: Long, val key: PairKey, val eventUtcMs: Long, reply: (Reply) -> Unit) : Command(generation, reply)
        class Edit(generation: Long, val key: PairKey, val category: PairCategory, reply: (Reply) -> Unit) : Command(generation, reply)
        class DeletePair(generation: Long, val key: PairKey, reply: (Reply) -> Unit) : Command(generation, reply)
        class DeleteObservation(generation: Long, val key: ObservationKey, reply: (Reply) -> Unit) : Command(generation, reply)
    }

    fun start(reply: (Reply) -> Unit) {
        checkMain()
        if (currentState.pending) return notSaved(Failure.BUSY, reply)
        if (currentState.ready) {
            currentState = currentState.copy(pending = true)
            mainExecutor.execute {
                checkMain()
                currentState = currentState.copy(pending = false)
                reply(Reply.Viewed(currentState.savedSnapshot ?: AnalysisSnapshot()))
            }
            return
        }
        enqueue(Command.Start(currentState.generation, reply)) {
            currentState = currentState.copy(pending = true)
        }
    }

    fun editorChanged(editor: DoctorEditorState?, focused: Boolean) {
        checkMain()
        this.editor = editor
        this.focused = focused
        scope = Any()
        publishPermit()
    }

    fun finishInput() {
        checkMain()
        editor = null
        focused = false
        scope = null
        publishPermit()
    }

    /** The action is synchronous IME computation; InputConnection and UI work belong outside it. */
    fun <T> withEngineObservation(engine: LiuEngine, action: () -> T): T {
        checkMain()
        val lease = permit.get().takeIf { it.enabled && !isFaulted(it.generation) }
        engine.analysisObserver = lease?.let { captured ->
            { key: ObservationKey ->
                try {
                    offer(captured, key)
                } catch (_: Throwable) {
                    failAnalysis(captured.generation, Failure.ANALYSIS)
                }
            }
        }
        return try {
            action()
        } finally {
            engine.analysisObserver = null
        }
    }

    fun enable(consentVersion: Int, reply: (Reply) -> Unit) {
        checkMain()
        if (currentState.pending) return notSaved(Failure.BUSY, reply)
        if (consentVersion != 1) return notSaved(Failure.INVALID_CONSENT, reply)
        if (!currentState.ready) return notSaved(Failure.NOT_READY, reply)
        if (currentState.generation == Long.MAX_VALUE) return notSaved(Failure.GENERATION_LIMIT, reply)
        val generation = currentState.generation + 1L
        enqueue(Command.Enable(generation, reply)) {
            currentState = currentState.copy(captureEnabled = false, pending = true,
                generation = generation, lastNotSaved = null)
            publishPermit()
        }
    }

    fun disable(reply: (Reply) -> Unit) {
        checkMain()
        startupResumeAllowed = false
        val generation = nextGeneration(currentState.generation)
        currentState = currentState.copy(captureEnabled = false, generation = generation)
        publishPermit()
        if (!currentState.ready) return notSaved(Failure.NOT_READY, reply)
        enqueue(Command.Disable(generation, reply)) {
            currentState = currentState.copy(pending = true, lastNotSaved = null)
        }
    }

    fun clearAndDisable(reply: (Reply) -> Unit) {
        checkMain()
        startupResumeAllowed = false
        val knownGeneration = currentState.generation
        val generation = nextGeneration(knownGeneration)
        currentState = currentState.copy(captureEnabled = false, generation = generation)
        publishPermit()
        enqueue(Command.Clear(generation, knownGeneration, reply)) {
            currentState = currentState.copy(pending = true, lastNotSaved = null)
        }
    }

    fun inspect(reply: (Reply) -> Unit) {
        checkMain()
        if (!readyForCommand(reply)) return
        enqueueManual(Command.Inspect(currentState.generation, reply))
    }

    fun confirmPair(key: PairKey, reply: (Reply) -> Unit) {
        checkMain()
        if (!readyForCommand(reply)) return
        if (!currentState.captureEnabled || isFaulted(currentState.generation) ||
            currentState.savedSnapshot?.control?.consentVersion != 1) return notSaved(Failure.NOT_ENABLED, reply)
        if (!validPairKey(key)) return notSaved(Failure.INVALID_COMMAND, reply)
        val eventUtcMs = try {
            nowUtcMs()
        } catch (_: Throwable) {
            failAnalysis(currentState.generation, Failure.ANALYSIS)
            return notSaved(Failure.ANALYSIS, reply)
        }
        if (eventUtcMs < 0L) return notSaved(Failure.INVALID_COMMAND, reply)
        enqueueManual(Command.Confirm(currentState.generation, key, eventUtcMs, reply))
    }

    fun editCategory(key: PairKey, category: PairCategory, reply: (Reply) -> Unit) {
        checkMain()
        if (!readyForCommand(reply)) return
        if (!validPairKey(key)) return notSaved(Failure.INVALID_COMMAND, reply)
        enqueueManual(Command.Edit(currentState.generation, key, category, reply))
    }

    fun deletePair(key: PairKey, reply: (Reply) -> Unit) {
        checkMain()
        if (!readyForCommand(reply)) return
        if (!validPairKey(key)) return notSaved(Failure.INVALID_COMMAND, reply)
        enqueueManual(Command.DeletePair(currentState.generation, key, reply))
    }

    fun deleteObservation(key: ObservationKey, reply: (Reply) -> Unit) {
        checkMain()
        if (!readyForCommand(reply)) return
        val valid = try { AnalysisRecords().deleteObservation(key); true } catch (_: IllegalArgumentException) { false }
        if (!valid) return notSaved(Failure.INVALID_COMMAND, reply)
        enqueueManual(Command.DeleteObservation(currentState.generation, key, reply))
    }

    private fun readyForCommand(reply: (Reply) -> Unit): Boolean {
        if (currentState.pending) { notSaved(Failure.BUSY, reply); return false }
        if (!currentState.ready) { notSaved(Failure.NOT_READY, reply); return false }
        return true
    }

    private fun validPairKey(key: PairKey): Boolean = try {
        AnalysisRecords().deletePair(key)
        true
    } catch (_: IllegalArgumentException) { false }

    private fun enqueueManual(command: Command) {
        enqueue(command) {
            val savedGeneration = currentState.savedSnapshot?.control?.generation ?: currentState.generation
            val failure = applicableFault(savedGeneration, currentState.generation)?.failure
            currentState = currentState.copy(pending = true, lastNotSaved = failure)
        }
    }

    private fun nextGeneration(generation: Long): Long = if (generation == Long.MAX_VALUE) generation else generation + 1L

    private fun checkMain() {
        check(Thread.currentThread() === mainThread) { "analysis controller requires its main owner" }
    }

    private fun publishPermit() {
        val safe = focused && scope != null && DoctorEventProjector.classify(editor) == DoctorInputScope.ORDINARY
        permit.set(Permit(currentState.generation, scope, currentState.captureEnabled && safe))
    }

    private fun notSaved(reason: Failure, reply: (Reply) -> Unit) {
        currentState = currentState.copy(lastNotSaved = reason)
        reply(Reply.NotSaved(reason))
    }

    private fun enqueue(command: Command, accepted: () -> Unit) {
        val queued = try {
            synchronized(coordination) {
                if (currentState.pending || pendingCommand != null) false else {
                    accepted()
                    pendingCommand = command
                    wakeLocked(0L)
                    true
                }
            }
        } catch (_: Throwable) {
            synchronized(coordination) {
                if (pendingCommand === command) pendingCommand = null
            }
            currentState = currentState.copy(captureEnabled = false, pending = false)
            publishPermit()
            return notSaved(Failure.ANALYSIS, command.reply)
        }
        if (!queued) notSaved(Failure.BUSY, command.reply)
    }

    private fun offer(captured: Permit, key: ObservationKey) {
        if (permit.get() !== captured || isFaulted(captured.generation)) return
        val eventUtcMs = nowUtcMs()
        require(eventUtcMs >= 0L)
        synchronized(coordination) {
            if (permit.get() !== captured || isFaulted(captured.generation)) return
            if (observations.size == 64) {
                if (dropped < Long.MAX_VALUE) dropped++
            } else {
                observations.addLast(Observation(captured.generation, key, eventUtcMs))
            }
            wakeLocked(if (observations.size >= 16) 0L else 250L)
        }
    }

    private fun wakeLocked(delayMs: Long) {
        if (scheduledDelayMs?.let { it <= delayMs } == true) return
        scheduled?.cancel()
        scheduled = null
        scheduledDelayMs = null
        scheduled = worker.schedule(delayMs) { drain() }
        scheduledDelayMs = delayMs
    }

    private fun drain() {
        val command = synchronized(coordination) {
            scheduled = null
            scheduledDelayMs = null
            pendingCommand.also { pendingCommand = null }
        }
        if (command != null) runCommand(command)
        val generation = records?.snapshot()?.control?.generation
        if (generation != null && applicableFault(generation, permit.get().generation) == null) {
            val batch = takeBatch()
            if (batch.first.isNotEmpty() || batch.second != 0L) saveBatch(batch.first, batch.second)
        }
        try {
            synchronized(coordination) {
                val automatic = generation != null && applicableFault(generation, permit.get().generation) == null &&
                    (observations.isNotEmpty() || dropped != 0L)
                if (pendingCommand != null || automatic) wakeLocked(0L)
            }
        } catch (_: Throwable) {
            failAnalysis(generation ?: permit.get().generation, Failure.ANALYSIS)
        }
    }

    private fun takeBatch(): Pair<List<Observation>, Long> = takeBatch(16)

    private fun takeBatch(limit: Int): Pair<List<Observation>, Long> = synchronized(coordination) {
        val events = ArrayList<Observation>(16)
        repeat(minOf(limit, observations.size)) { events.add(observations.removeFirst()) }
        val loss = dropped
        dropped = 0L
        events to loss
    }

    /** Fold a bounded cohort of accepted DTOs without granting a lease or doing filesystem I/O. */
    private fun settleAccepted(current: AnalysisRecords) {
        current.boundedSnapshot(nowUtcMs())
        val generation = current.snapshot().control.generation
        var remaining = synchronized(coordination) { observations.size }
        do {
            val (events, loss) = takeBatch(minOf(16, remaining))
            if (events.isEmpty() && loss == 0L) return
            remaining -= events.size
            for (event in events) {
                if (event.generation == generation) current.observe(event.key, event.eventUtcMs)
            }
            if (loss != 0L) current.noteDropped(loss)
            current.boundedSnapshot(nowUtcMs())
        } while (remaining > 0)
    }

    private fun runCommand(command: Command) {
        try {
            when (command) {
                is Command.Start -> {
                    val loaded = store.load()
                    records = AnalysisRecords(loaded ?: AnalysisSnapshot())
                    val unresolvedFault = rebindLoadFault(loaded?.control?.generation ?: 1L)
                    mainExecutor.execute {
                        checkMain()
                        val matching = currentState.generation == command.generation && startupResumeAllowed
                        currentState = if (matching) {
                            currentState.copy(ready = true, pending = false, savedSnapshot = loaded,
                                generation = loaded?.control?.generation ?: currentState.generation,
                                captureEnabled = loaded?.control?.let {
                                    it.enabled && it.consentVersion == 1 && it.generation < Long.MAX_VALUE && unresolvedFault == null
                                } == true)
                        } else {
                            val loadedGeneration = loaded?.control?.generation ?: 1L
                            val revokedGeneration = if (loadedGeneration == Long.MAX_VALUE) Long.MAX_VALUE
                                else maxOf(currentState.generation, loadedGeneration + 1L)
                            currentState.copy(ready = true, pending = false, savedSnapshot = loaded,
                                generation = revokedGeneration, captureEnabled = false)
                        }
                        if (currentState.lastNotSaved == null && unresolvedFault != null) {
                            currentState = currentState.copy(lastNotSaved = unresolvedFault.failure)
                        }
                        publishPermit()
                        command.reply(Reply.Viewed(loaded ?: AnalysisSnapshot()))
                    }
                }
                is Command.Enable, is Command.Disable -> {
                    val current = records ?: throw IllegalStateException("analysis records are unavailable")
                    settleAccepted(current)
                    val before = current.snapshot()
                    val oldFault = applicableFault(before.control.generation, command.generation)
                    val control = before.control.copy(enabled = command is Command.Enable,
                        consentVersion = if (command is Command.Enable) 1 else before.control.consentVersion,
                        generation = command.generation)
                    val updated = AnalysisRecords(before.copy(control = control))
                    records = updated
                    val snapshot = updated.boundedSnapshot(nowUtcMs())
                    store.save(snapshot)
                    finishSaved(command, snapshot, retiredFault = retireFault(oldFault))
                }
                is Command.Clear -> {
                    synchronized(coordination) {
                        observations.clear()
                        dropped = 0L
                    }
                    val current = records ?: loadForClear(command.knownGeneration)
                    val before = current.snapshot()
                    val oldFault = applicableFault(before.control.generation, command.generation)
                    val basis = maxOf(command.knownGeneration, before.control.generation)
                    val cleared = AnalysisRecords(before.copy(control = before.control.copy(generation = basis)))
                    val result = cleared.clearAndDisable()
                    records = cleared
                    val snapshot = cleared.boundedSnapshot(nowUtcMs())
                    store.save(snapshot)
                    finishSaved(command, snapshot, result, retireFault(oldFault))
                }
                is Command.Inspect -> {
                    val current = records ?: throw IllegalStateException("analysis records are unavailable")
                    val generation = current.snapshot().control.generation
                    if (applicableFault(generation, command.generation) == null) settleAccepted(current)
                    val snapshot = current.boundedSnapshot(nowUtcMs())
                    val saved = if (applicableFault(generation, command.generation) == null) {
                        store.save(snapshot)
                        snapshot
                    } else null
                    mainExecutor.execute {
                        checkMain()
                        currentState = currentState.copy(pending = false,
                            savedSnapshot = saved ?: currentState.savedSnapshot)
                        command.reply(Reply.Viewed(snapshot))
                    }
                }
                is Command.Confirm, is Command.Edit, is Command.DeletePair, is Command.DeleteObservation -> {
                    val current = records ?: throw IllegalStateException("analysis records are unavailable")
                    val currentGeneration = current.snapshot().control.generation
                    val applicable = applicableFault(currentGeneration, command.generation)
                    if (applicable != null) {
                        finishFailure(command, applicable.failure)
                        return
                    }
                    settleAccepted(current)
                    when (command) {
                        is Command.Confirm -> current.confirmPair(command.key, command.eventUtcMs)
                        is Command.Edit -> current.editCategory(command.key, command.category)
                        is Command.DeletePair -> current.deletePair(command.key)
                        is Command.DeleteObservation -> current.deleteObservation(command.key)
                        else -> error("analysis mutation command required")
                    }
                    val snapshot = current.boundedSnapshot(nowUtcMs())
                    store.save(snapshot)
                    finishSaved(command, snapshot)
                }
            }
        } catch (failure: Throwable) {
            val reason = reason(failure)
            failAnalysis(command.generation, reason)
            finishFailure(command, reason)
        }
    }

    private fun loadForClear(knownGeneration: Long): AnalysisRecords = try {
        AnalysisRecords(store.load() ?: AnalysisSnapshot())
    } catch (failure: AnalysisStore.StoreException) {
        if (failure.failure != AnalysisStore.Failure.INCOMPLETE && failure.failure != AnalysisStore.Failure.INVALID_CONTENT) throw failure
        AnalysisRecords(AnalysisSnapshot(control = AnalysisControl(generation = knownGeneration)))
    }

    private fun finishSaved(command: Command, snapshot: AnalysisSnapshot, clearResult: ClearResult? = null, retiredFault: Fault? = null) {
        mainExecutor.execute {
            checkMain()
            val matching = currentState.generation == command.generation
            val generation = if (command is Command.Clear) {
                if (matching) snapshot.control.generation else maxOf(currentState.generation, nextGeneration(snapshot.control.generation))
            } else currentState.generation
            val enabled = when {
                command is Command.Enable && matching -> !isFaulted(command.generation)
                command is Command.Disable || command is Command.Clear -> false
                else -> currentState.captureEnabled
            }
            val recoveredFailure = retiredFault != null && matching && currentState.lastNotSaved == retiredFault.failure &&
                applicableFault(snapshot.control.generation, currentState.generation) == null
            currentState = currentState.copy(ready = true, savedSnapshot = snapshot, pending = false,
                generation = generation, captureEnabled = enabled,
                lastNotSaved = if (recoveredFailure) null else currentState.lastNotSaved)
            publishPermit()
            command.reply(Reply.Saved(snapshot, clearResult))
        }
    }

    private fun finishFailure(command: Command, failure: Failure) {
        mainExecutor.execute {
            checkMain()
            currentState = currentState.copy(pending = false,
                lastNotSaved = if (currentState.generation == command.generation) failure else currentState.lastNotSaved)
            command.reply(Reply.NotSaved(failure))
        }
    }

    private fun saveBatch(events: List<Observation>, loss: Long) {
        val current = records ?: return
        val generation = current.snapshot().control.generation
        try {
            var changed = loss != 0L
            if (loss != 0L) current.noteDropped(loss)
            for (event in events) {
                if (event.generation != generation) continue
                current.observe(event.key, event.eventUtcMs)
                changed = true
            }
            if (!changed) return
            val snapshot = current.boundedSnapshot(nowUtcMs())
            if (applicableFault(generation, permit.get().generation) != null) return
            store.save(snapshot)
            mainExecutor.execute {
                checkMain()
                currentState = currentState.copy(savedSnapshot = snapshot)
            }
        } catch (failure: Throwable) {
            failAnalysis(generation, reason(failure))
        }
    }

    private fun isFaulted(generation: Long) = fault.get()?.generation == generation

    private fun applicableFault(recordGeneration: Long, commandGeneration: Long): Fault? =
        fault.get()?.takeIf { it.generation >= recordGeneration && it.generation <= commandGeneration }

    private fun retireFault(captured: Fault?): Fault? =
        if (captured != null && fault.compareAndSet(captured, null)) captured else null

    private fun rebindLoadFault(loadedGeneration: Long): Fault? {
        while (true) {
            val unresolved = fault.get() ?: return null
            if (unresolved.generation >= loadedGeneration) return unresolved
            val rebound = Fault(loadedGeneration, unresolved.failure)
            if (fault.compareAndSet(unresolved, rebound)) return rebound
        }
    }

    private fun failAnalysis(generation: Long, failure: Failure) {
        val notice = Fault(generation, failure)
        while (true) {
            val previous = fault.get()
            if (previous != null && previous.generation >= generation) return
            if (fault.compareAndSet(previous, notice)) break
        }
        mainExecutor.execute {
            checkMain()
            if (fault.get() === notice && currentState.generation == generation) {
                currentState = currentState.copy(captureEnabled = false, lastNotSaved = failure)
                publishPermit()
            }
        }
    }

    private fun reason(failure: Throwable): Failure = when ((failure as? AnalysisStore.StoreException)?.failure) {
        AnalysisStore.Failure.UNSAFE_PATH -> Failure.UNSAFE_PATH
        AnalysisStore.Failure.INCOMPLETE -> Failure.INCOMPLETE
        AnalysisStore.Failure.INVALID_CONTENT -> Failure.INVALID_CONTENT
        AnalysisStore.Failure.IO -> Failure.IO
        else -> Failure.ANALYSIS
    }
}
