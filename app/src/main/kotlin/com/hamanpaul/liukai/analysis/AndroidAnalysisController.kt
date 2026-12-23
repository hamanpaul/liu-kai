package com.hamanpaul.liukai.analysis

import com.hamanpaul.liukai.core.analysis.*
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

    /** 沒有儲存的原因與輸入分析頁顯示的說明。 */
    enum class Failure(val message: String = "讀寫失敗，操作未儲存。請重試操作。") {
        BUSY("操作未儲存。處理完成後請重試。"),
        INVALID_CONSENT("同意設定未儲存。請重新檢閱同意書。"),
        NOT_READY("操作未儲存。請先重試讀取。"),
        GENERATION_LIMIT("已達設定更新上限，無法儲存此操作。"),
        NOT_ENABLED("操作未儲存。輸入分析目前已停止。"),
        INVALID_COMMAND("操作未儲存。請確認兩欄均有文字、沒有控制字元，且各不超過 64 個 Unicode 字元。"),
        UNSAFE_PATH, INCOMPLETE, INVALID_CONTENT, IO, ANALYSIS,
    }

    private val mainThread = Thread.currentThread()
    var state = State()
        get() {
            checkMain()
            return field
        }
        private set

    private var editor: DoctorEditorState? = null
    private var focused = false
    private var startupResumeAllowed = true
    /** 每次發布都是新的物件：以物件本身是否相同判斷先前取得的許可是否仍有效。 */
    private class Permit(val generation: Long, val enabled: Boolean)
    private data class Fault(val generation: Long, val failure: Failure)
    private val permit = AtomicReference(Permit(1L, false))
    private val fault = AtomicReference<Fault?>()

    // This lock protects bounded queues and wakeup bookkeeping, never records or filesystem I/O.
    private val coordination = Any()
    private class Observation(val generation: Long, val key: ObservationKey, val eventUtcMs: Long)
    private val observations = ArrayDeque<Observation>()
    private var dropped = 0L
    /** [run] 在 worker 執行並負責回覆；丟出的例外由 [runCommand] 轉成失敗回覆。 */
    private class Command(val generation: Long, val reply: (Reply) -> Unit, val run: (Command) -> Unit)
    private var pendingCommand: Command? = null
    private var scheduled: AnalysisWorker.Cancellation? = null
    private var scheduledDelayMs: Long? = null
    private var records: AnalysisRecords? = null // worker only
    private var persisted: AnalysisSnapshot? = null // worker only：磁碟上的內容（排行順序），不確定時為 null

    private val AnalysisRecords.generation get() = control.generation

    // ---- 主執行緒 ----

    fun start(reply: (Reply) -> Unit) {
        if (state.pending || !state.ready) return submit(reply, state.lastNotSaved, ::load)
        update { copy(pending = true) }
        mainExecutor.execute {
            update { copy(pending = false) }
            reply(Reply.Viewed(state.savedSnapshot ?: AnalysisSnapshot()))
        }
    }

    fun editorChanged(editor: DoctorEditorState?, focused: Boolean) {
        checkMain()
        this.editor = editor
        this.focused = focused
        publishPermit()
    }

    fun finishInput() = editorChanged(null, focused = false)

    /** The action is synchronous IME computation; InputConnection and UI work belong outside it. */
    fun <T> withEngineObservation(engine: LiuEngine, action: () -> T): T {
        checkMain()
        val lease = permit.get()
        engine.analysisObserver = if (!lease.enabled || isFaulted(lease.generation)) null else { key ->
            try {
                offer(lease, key)
            } catch (_: Throwable) {
                failAnalysis(lease.generation, Failure.ANALYSIS)
            }
        }
        return try {
            action()
        } finally {
            engine.analysisObserver = null
        }
    }

    fun enable(consentVersion: Int, reply: (Reply) -> Unit) {
        val failure = when {
            state.pending -> Failure.BUSY
            consentVersion != 1 -> Failure.INVALID_CONSENT
            !state.ready -> Failure.NOT_READY
            state.generation == Long.MAX_VALUE -> Failure.GENERATION_LIMIT
            else -> null
        }
        if (failure != null) return notSaved(failure, reply)
        advanceGeneration()
        submit(reply) { switchCapture(it, enabled = true) }
    }

    fun disable(reply: (Reply) -> Unit) {
        advanceGeneration()
        startupResumeAllowed = false
        if (!state.ready) return notSaved(Failure.NOT_READY, reply)
        submit(reply) { switchCapture(it, enabled = false) }
    }

    fun clearAndDisable(reply: (Reply) -> Unit) {
        val knownGeneration = state.generation
        advanceGeneration()
        startupResumeAllowed = false
        submit(reply) { clear(it, knownGeneration) }
    }

    fun inspect(reply: (Reply) -> Unit) {
        val failure = unavailable()
        if (failure == null) submitManual(reply, ::inspect) else notSaved(failure, reply)
    }

    fun confirmPair(key: PairKey, reply: (Reply) -> Unit) {
        val denied = !state.captureEnabled || isFaulted(state.generation) ||
            state.savedSnapshot?.control?.consentVersion != 1
        val failure = unavailable() ?: Failure.NOT_ENABLED.takeIf { denied } ?: rejection { deletePair(key) }
        if (failure != null) return notSaved(failure, reply)
        val eventUtcMs = try {
            nowUtcMs()
        } catch (_: Throwable) {
            failAnalysis(state.generation, Failure.ANALYSIS)
            return notSaved(Failure.ANALYSIS, reply)
        }
        change(reply) { confirmPair(key, eventUtcMs) }
    }

    fun editCategory(key: PairKey, category: PairCategory, reply: (Reply) -> Unit) =
        change(reply) { editCategory(key, category) }

    fun deletePair(key: PairKey, reply: (Reply) -> Unit) = change(reply) { deletePair(key) }

    fun deleteObservation(key: ObservationKey, reply: (Reply) -> Unit) = change(reply) { deleteObservation(key) }

    /** 檢查參數後交給 worker 修改真正的紀錄。 */
    private fun change(reply: (Reply) -> Unit, action: AnalysisRecords.() -> Unit) {
        val failure = unavailable() ?: rejection(action)
        if (failure != null) return notSaved(failure, reply)
        submitManual(reply) { command ->
            val current = records!!
            val unresolved = applicableFault(current.generation, command.generation)
            if (unresolved == null) {
                settleAccepted(current)
                current.action()
                save(command, current)
            } else {
                finishFailure(command, unresolved.failure)
            }
        }
    }

    /** 在空的紀錄上試做 [action]，檢查參數是否有效。 */
    private fun rejection(action: AnalysisRecords.() -> Unit): Failure? = try {
        AnalysisRecords().action()
        null
    } catch (_: IllegalArgumentException) {
        Failure.INVALID_COMMAND
    }

    private fun unavailable(): Failure? =
        if (state.pending) Failure.BUSY else if (state.ready) null else Failure.NOT_READY

    private fun submitManual(reply: (Reply) -> Unit, run: (Command) -> Unit) {
        val savedGeneration = state.savedSnapshot?.control?.generation ?: state.generation
        submit(reply, applicableFault(savedGeneration, state.generation)?.failure, run)
    }

    private fun submit(reply: (Reply) -> Unit, lastNotSaved: Failure? = null, run: (Command) -> Unit) {
        if (state.pending) return notSaved(Failure.BUSY, reply)
        update { copy(pending = true, lastNotSaved = lastNotSaved) }
        val command = Command(state.generation, reply, run)
        try {
            synchronized(coordination) {
                pendingCommand = command
                wakeLocked(0L)
            }
        } catch (_: Throwable) {
            synchronized(coordination) { pendingCommand = null }
            update { copy(captureEnabled = false, pending = false) }
            publishPermit()
            notSaved(Failure.ANALYSIS, reply)
        }
    }

    private inline fun update(change: State.() -> State) {
        state = state.change()
    }

    /** 立即停止收集並換到新的世代；先前世代的許可與回覆都不能再開啟收集。 */
    private fun advanceGeneration() {
        update { copy(captureEnabled = false, generation = nextGeneration(generation)) }
        publishPermit()
    }

    private fun nextGeneration(generation: Long): Long =
        if (generation == Long.MAX_VALUE) generation else generation + 1L

    private fun checkMain() {
        check(Thread.currentThread() === mainThread) { "analysis controller requires its main owner" }
    }

    private fun publishPermit() {
        val ordinary = DoctorEventProjector.classify(editor) == DoctorInputScope.ORDINARY
        permit.set(Permit(state.generation, state.captureEnabled && focused && ordinary))
    }

    private fun notSaved(reason: Failure, reply: (Reply) -> Unit) {
        update { copy(lastNotSaved = reason) }
        reply(Reply.NotSaved(reason))
    }

    // ---- 佇列與排程 ----

    private fun offer(lease: Permit, key: ObservationKey) {
        fun revoked() = permit.get() !== lease || isFaulted(lease.generation)
        if (revoked()) return
        val eventUtcMs = nowUtcMs()
        require(eventUtcMs >= 0L)
        synchronized(coordination) {
            if (revoked()) return
            if (observations.size < 64) {
                observations.addLast(Observation(lease.generation, key, eventUtcMs))
            } else if (dropped < Long.MAX_VALUE) {
                dropped++
            }
            wakeLocked(if (observations.size >= BATCH) 0L else 250L)
        }
    }

    private fun wakeLocked(delayMs: Long) {
        if (scheduledDelayMs?.let { it <= delayMs } == true) return
        scheduled?.cancel()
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
        val generation = records?.generation
        fun healthy() = generation != null && applicableFault(generation, permit.get().generation) == null
        if (healthy()) {
            val (events, loss) = takeBatch()
            saveBatch(events, loss)
        }
        try {
            synchronized(coordination) {
                val waiting = observations.isNotEmpty() || dropped != 0L
                if (pendingCommand != null || waiting && healthy()) wakeLocked(0L)
            }
        } catch (_: Throwable) {
            failAnalysis(generation ?: permit.get().generation, Failure.ANALYSIS)
        }
    }

    private fun takeBatch(): Pair<List<Observation>, Long> = takeBatch(BATCH)

    private fun takeBatch(limit: Int): Pair<List<Observation>, Long> = synchronized(coordination) {
        val events = List(minOf(limit, BATCH, observations.size)) { observations.removeFirst() }
        events to dropped.also { dropped = 0L }
    }

    // ---- worker：紀錄與存檔 ----

    private fun runCommand(command: Command) {
        try {
            command.run(command)
        } catch (failure: Throwable) {
            val reason = reason(failure)
            failAnalysis(command.generation, reason)
            finishFailure(command, reason)
        }
    }

    /** 併入一批仍屬於目前世代的事件；回傳紀錄是否有變動。 */
    private fun AnalysisRecords.fold(events: List<Observation>, loss: Long): Boolean {
        val generation = generation
        val current = events.filter { it.generation == generation }
        noteDropped(loss)
        current.forEach { observe(it.key, it.eventUtcMs) }
        return current.isNotEmpty() || loss != 0L
    }

    private fun saveBatch(events: List<Observation>, loss: Long) {
        val current = records!!
        val generation = current.generation
        try {
            if (!current.fold(events, loss)) return
            val snapshot = current.boundedSnapshot(nowUtcMs())
            if (applicableFault(generation, permit.get().generation) != null) return
            persist(snapshot)
            mainExecutor.execute { update { copy(savedSnapshot = snapshot) } }
        } catch (failure: Throwable) {
            failAnalysis(generation, reason(failure))
        }
    }

    /** 存檔要同步到磁碟兩次，所以內容與磁碟上相同時不重寫；路徑不安全仍會丟出失敗，檔案不完整則照常補存。 */
    private fun persist(snapshot: AnalysisSnapshot) {
        if (snapshot == persisted && store.isComplete()) return
        persisted = null
        store.save(snapshot)
        persisted = snapshot
    }

    /** Fold a bounded cohort of accepted DTOs without granting a lease or doing filesystem I/O. */
    private fun settleAccepted(current: AnalysisRecords) {
        current.prune(nowUtcMs())
        var remaining = synchronized(coordination) { observations.size }
        do {
            val (events, loss) = takeBatch(remaining)
            if (events.isEmpty() && loss == 0L) return
            current.fold(events, loss)
            current.prune(nowUtcMs())
            remaining -= events.size
        } while (remaining > 0)
    }

    private fun load(command: Command) {
        val saved = store.load()
        val snapshot = saved ?: AnalysisSnapshot()
        val control = snapshot.control
        val loaded = AnalysisRecords(snapshot)
        records = loaded
        persisted = if (saved == null) null else loaded.ranked()
        // 讀取前留下、世代較舊的失敗改記在讀到的世代上，不因此失效
        val unresolved = fault.updateAndGet {
            if (it == null || it.generation >= control.generation) it else it.copy(generation = control.generation)
        }
        mainExecutor.execute {
            val resume = state.generation == command.generation && startupResumeAllowed
            val revoked = maxOf(state.generation, nextGeneration(control.generation))
            update {
                copy(
                    ready = true, pending = false, savedSnapshot = saved,
                    generation = if (resume) control.generation else revoked,
                    captureEnabled = resume && unresolved == null && control.enabled &&
                        control.consentVersion == 1 && control.generation < Long.MAX_VALUE,
                    lastNotSaved = lastNotSaved ?: unresolved?.failure,
                )
            }
            publishPermit()
            command.reply(Reply.Viewed(snapshot))
        }
    }

    private fun switchCapture(command: Command, enabled: Boolean) {
        val current = records!!
        settleAccepted(current)
        val before = current.snapshot()
        val oldFault = applicableFault(before.control.generation, command.generation)
        val consent = if (enabled) 1 else before.control.consentVersion
        val control = before.control.copy(enabled = enabled, consentVersion = consent, generation = command.generation)
        save(command, AnalysisRecords(before.copy(control = control)), enabled, oldFault)
    }

    private fun clear(command: Command, knownGeneration: Long) {
        synchronized(coordination) {
            observations.clear()
            dropped = 0L
        }
        val stored = records?.generation ?: storedGeneration(knownGeneration)
        val oldFault = applicableFault(stored, command.generation)
        val control = AnalysisControl(generation = maxOf(knownGeneration, stored))
        val cleared = AnalysisRecords(AnalysisSnapshot(control = control))
        val result = cleared.clearAndDisable()
        save(command, cleared, captureEnabled = false, oldFault, result)
    }

    /** 清除前還沒讀過檔案時的世代；內容不完整或損壞仍可清除，其他讀取失敗則不可當作已清除。 */
    private fun storedGeneration(knownGeneration: Long): Long = try {
        store.load()?.control?.generation ?: 1L
    } catch (failure: AnalysisStore.StoreException) {
        if (reason(failure) != Failure.INCOMPLETE && reason(failure) != Failure.INVALID_CONTENT) throw failure
        knownGeneration
    }

    private fun inspect(command: Command) {
        val current = records!!
        val generation = current.generation
        if (applicableFault(generation, command.generation) == null) settleAccepted(current)
        val snapshot = current.boundedSnapshot(nowUtcMs())
        val healthy = applicableFault(generation, command.generation) == null
        if (healthy) persist(snapshot)
        mainExecutor.execute {
            update { copy(pending = false, savedSnapshot = if (healthy) snapshot else savedSnapshot) }
            command.reply(Reply.Viewed(snapshot))
        }
    }

    /** 存檔並回覆；[captureEnabled] 為 null 時不改變收集狀態，[oldFault] 是這次存檔成功後可解除的失敗。 */
    private fun save(
        command: Command,
        updated: AnalysisRecords,
        captureEnabled: Boolean? = null,
        oldFault: Fault? = null,
        clearResult: ClearResult? = null,
    ) {
        records = updated
        val snapshot = updated.boundedSnapshot(nowUtcMs())
        persist(snapshot)
        val retired = oldFault?.takeIf { fault.compareAndSet(it, null) }
        mainExecutor.execute {
            val matching = state.generation == command.generation
            val saved = snapshot.control.generation
            val recovered = retired != null && matching && state.lastNotSaved == retired.failure &&
                applicableFault(saved, state.generation) == null
            update {
                copy(
                    ready = true, pending = false, savedSnapshot = snapshot,
                    generation = maxOf(generation, if (matching) saved else nextGeneration(saved)),
                    captureEnabled = if (captureEnabled == null) this.captureEnabled
                    else captureEnabled && matching && !isFaulted(command.generation),
                    lastNotSaved = if (recovered) null else lastNotSaved,
                )
            }
            publishPermit()
            command.reply(Reply.Saved(snapshot, clearResult))
        }
    }

    private fun finishFailure(command: Command, failure: Failure) = mainExecutor.execute {
        update { copy(pending = false, lastNotSaved = if (generation == command.generation) failure else lastNotSaved) }
        command.reply(Reply.NotSaved(failure))
    }

    // ---- 失敗鎖定 ----

    private fun isFaulted(generation: Long) = fault.get()?.generation == generation

    private fun applicableFault(recordGeneration: Long, commandGeneration: Long): Fault? =
        fault.get()?.takeIf { it.generation in recordGeneration..commandGeneration }

    private fun failAnalysis(generation: Long, failure: Failure) {
        val notice = Fault(generation, failure)
        val latched = fault.updateAndGet { if (it != null && it.generation >= generation) it else notice }
        if (latched !== notice) return
        mainExecutor.execute {
            if (fault.get() === notice && state.generation == generation) {
                update { copy(captureEnabled = false, lastNotSaved = failure) }
                publishPermit()
            }
        }
    }

    private fun reason(failure: Throwable): Failure {
        val name = (failure as? AnalysisStore.StoreException)?.failure?.name
        return Failure.entries.find { it.name == name } ?: Failure.ANALYSIS
    }

    private companion object {
        /** 一次併入與存檔的事件上限。 */
        const val BATCH = 16
    }
}
