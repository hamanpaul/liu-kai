package com.hamanpaul.liukai.doctor

import android.content.Context
import android.os.Build
import android.os.Debug
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.os.SystemClock
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.core.doctor.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*
import com.hamanpaul.liukai.doctor.DoctorUiOperation.*
import com.hamanpaul.liukai.performance.*
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.*
import java.lang.ref.WeakReference
import java.io.File
import java.security.SecureRandom
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.TimeZone

internal enum class DoctorUiOperation { ENABLE, DISABLE, MARK, PREPARE, SAVE, CANCEL_EXPORT, CLEAR }

internal data class DoctorUiResult(
    val operation: DoctorUiOperation,
    val success: Boolean,
    val failure: DoctorStoreFailure?,
    val export: DoctorPreparedExport? = null,
)

internal enum class DoctorReportOperation { PREPARE, HANDOFF, PIN, CANCEL }

internal data class DoctorReportResult(
    val operation: DoctorReportOperation,
    val prepared: DoctorPreparedExport? = null,
    val failure: DoctorStoreFailure? = null,
)

internal interface DoctorRuntimeListener {
    fun onDoctorStatus(status: DoctorRuntimeStatus)
    fun onDoctorResult(result: DoctorUiResult)
    fun onDoctorReportResult(result: DoctorReportResult) = Unit
    fun onLocalReportChanged(draft: DoctorLocalReportDraft?) = Unit
}

internal class DoctorRuntimeSubscription(
    private val controller: AndroidDoctorController,
    listener: DoctorRuntimeListener,
) {
    private val active = AtomicBoolean(true)
    private val target = WeakReference(listener)

    fun deliverStatus(status: DoctorRuntimeStatus) = deliver { onDoctorStatus(status) }

    fun deliverResult(result: DoctorUiResult) = deliver { onDoctorResult(result) }

    fun deliverReportResult(result: DoctorReportResult) = deliver { onDoctorReportResult(result) }

    fun deliverLocalReport(draft: DoctorLocalReportDraft?) = deliver { onLocalReportChanged(draft) }

    private fun deliver(event: DoctorRuntimeListener.() -> Unit) {
        if (!active.get()) return
        try {
            target.get()?.event()
        } catch (_: Exception) {
            detach()
        }
    }

    fun detach() {
        if (active.compareAndSet(true, false)) controller.remove(this)
    }
}

internal class AndroidDoctorController private constructor(context: Context) {
    data class BenchmarkLease(val token: Long, val mode: Mode)

    // Collection follows current Doctor consent and a classified ordinary, focused editor.
    val performance = InputPerformanceRecorder(SystemClock::elapsedRealtimeNanos, onBatchReady = ::signalWriter)
    var performanceAction: Action? = null
        private set
    var performanceQueued = false
        private set
    @Volatile private var performancePermitted = false
    @Volatile private var performanceControlBlocked = false
    @Volatile private var performanceCollectionFailed = false
    @Volatile private var performanceClearSerial = 0L
    @Volatile private var cachedPerformance = PerformanceStatus()
    private val performanceClearRequested = AtomicBoolean()
    private val performanceControlSerial = AtomicLong()
    private var performanceEpoch = -1L // main producer/control thread only
    private var performanceOrdinary = false
    private var performanceFocused = false
    @Volatile private var benchmarkLease: BenchmarkLease? = null // MAIN writes only; never persisted
    private var nextBenchmarkToken = 0L

    private val appContext = context.applicationContext
    private val combinedClearIntent = PerformanceClearIntent(appContext.filesDir)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val commands = ConcurrentLinkedQueue<() -> Unit>()
    private val subscriptions = CopyOnWriteArrayList<DoctorRuntimeSubscription>()
    private val metrics = DoctorInstrumentation()
    private val ring = DoctorSpscRing(QUEUE_CAPACITY)
    private val writerThread = Thread(::writerLoop, "liu-kai-doctor-writer").apply { isDaemon = true }
    private val clock = object : DoctorClock {
        override fun wallUtcMs(): Long = System.currentTimeMillis()
        override fun monotonicNs(): Long = SystemClock.elapsedRealtimeNanos()
    }
    private val park = DoctorWriterPark(clock::monotonicNs)
    private val producer = DoctorInputProducer(
        ring, metrics, clock, Looper.getMainLooper().thread.id, ::signalWriter, performanceClearRequested,
    )
    @Volatile private var performanceSampling = false
    @Volatile private var runtime = DoctorRuntimeStatus()
    @Volatile private var cachedManualSave: DoctorManualSaveSnapshot? = null
    @Volatile private var cachedLocalReportHandoff: DoctorLocalReportHandoff? = null
    @Volatile private lateinit var reports: DoctorLocalReportSession

    // Writer thread only.
    private lateinit var doctor: DoctorWriterCore
    private lateinit var performanceWriter: PerformanceRuntime
    private lateinit var performanceResources: InputPerformanceResources
    private val memory = Debug.MemoryInfo()
    private val statusThrottle = DoctorStatusThrottle(PUBLISH_INTERVAL_NS)
    private var manualSaveErrorAtMs = 0L
    private var reportedCollectionFailure: Pair<Long, DoctorStoreFailure?>? = null

    init {
        writerThread.start()
        mainHandler.post(::recordHealth)
    }

    fun subscribe(listener: DoctorRuntimeListener): DoctorRuntimeSubscription {
        val subscription = DoctorRuntimeSubscription(this, listener)
        subscriptions += subscription
        val snapshot = runtime
        mainHandler.post {
            subscription.deliverStatus(snapshot)
            cachedManualSave?.result?.let(subscription::deliverResult)
            cachedLocalReportHandoff?.replay(localReportDraft()?.draftId)?.let(subscription::deliverReportResult)
            subscription.deliverLocalReport(localReportDraft())
        }
        return subscription
    }

    fun remove(subscription: DoctorRuntimeSubscription) {
        subscriptions.remove(subscription)
    }

    fun localReportDraft(): DoctorLocalReportDraft? = if (::reports.isInitialized) reports.snapshot() else null

    fun lastManualSave(): DoctorManualSaveSnapshot? = cachedManualSave

    fun dismissManualSave(handle: DoctorExportHandle) = enqueue { forgetManualSave(handle) }

    fun createLocalReport(handle: DoctorExportHandle, subscription: DoctorRuntimeSubscription) = enqueue {
        val offered = unlessClearing {
            val saved = cachedManualSave?.takeIf { it.handle == handle }?.result
            val failure = saved?.failure?.takeIf { saved.export?.handle == handle }
            if (failure == null) DoctorStoreResult.Error(INVALID_SNAPSHOT)
            else reports.offerManualFailure(handle, failure, manualSaveErrorAtMs)
        }
        deliver(subscription, DoctorReportOperation.HANDOFF, offered)
        if (offered is DoctorStoreResult.Ok) {
            cachedManualSave = null
            notifyLocalReport()
            pinDraft(offered.value.draftId, subscription)
        }
    }

    fun pinLocalReport(draftId: Long, subscription: DoctorRuntimeSubscription) =
        enqueue { pinDraft(draftId, subscription) }

    fun saveLocalReport(draftId: Long, target: DoctorExportTarget, subscription: DoctorRuntimeSubscription) = enqueue {
        val result = unlessClearing { reports.save(draftId, target) }
        notifyLocalReport()
        deliver(subscription, DoctorReportOperation.PIN, result)
    }

    fun discardLocalReport(draftId: Long, subscription: DoctorRuntimeSubscription) = enqueue {
        val result = reports.discard(draftId)
        notifyLocalReport()
        deliver(subscription, DoctorReportOperation.CANCEL, result)
    }

    fun offerRuntimeError(cause: DoctorLocalReportCause) = enqueue { prepareRuntimeReport(cause) }

    fun canReportInputError(): Boolean = producer.isOrdinaryCollecting

    fun isOrdinaryInputField(): Boolean = producer.inputScope == DoctorInputScope.ORDINARY

    fun setEnabled(enabled: Boolean, subscription: DoctorRuntimeSubscription) {
        val serial = performanceControlSerial.incrementAndGet()
        if (!enabled) {
            performanceControlBlocked = true
            performancePermitted = false
        }
        onMain {
            if (!enabled) producer.close()
            if (!enabled || benchmarkLease != null) stopPerformance()
            enqueue {
                if (enabled) enableDoctor(subscription, serial)
                else deliver(subscription, DISABLE, doctor.disable())
            }
        }
    }

    fun markIssue(
        selectedIssueTimeMs: Long,
        subscription: DoctorRuntimeSubscription,
        window: DoctorExportWindow = DoctorExportWindow.DEFAULT,
    ) = enqueue {
        deliver(subscription, MARK, unlessClearing { doctor.markIssue(selectedIssueTimeMs, window) })
    }

    fun prepareExport(subscription: DoctorRuntimeSubscription) = enqueue {
        val result = if (reports.snapshot()?.saved == false) DoctorStoreResult.Error(EXPORT_EXISTS)
            else unlessClearing(doctor::prepareExport)
        deliver(subscription, PREPARE, result)
    }

    fun saveExport(
        handle: DoctorExportHandle,
        target: DoctorExportTarget,
        subscription: DoctorRuntimeSubscription,
    ) = enqueue {
        cachedManualSave = DoctorManualSaveSnapshot(handle, null)
        val saved = unlessClearing { doctor.saveExport(handle, target) }
        // 寫入目標失敗時預覽仍有效，一併送回供重試或轉成本機回報。
        val prepared = if (saved.failure in DoctorLocalReportSession.SAVE_FAILURES) {
            doctor.validateManualExport(handle).valueOrNull
        } else {
            null
        }
        val result = DoctorUiResult(SAVE, saved.failure == null, saved.failure, prepared)
        manualSaveErrorAtMs = clock.wallUtcMs()
        cachedManualSave = DoctorManualSaveSnapshot(handle, result)
        mainHandler.post { subscription.deliverResult(result) }
    }

    fun cancelExport(handle: DoctorExportHandle, subscription: DoctorRuntimeSubscription?) = enqueue {
        forgetManualSave(handle)
        deliver(subscription, CANCEL_EXPORT, doctor.cancelExport(handle))
    }

    fun clear(subscription: DoctorRuntimeSubscription) {
        val serial = performanceControlSerial.incrementAndGet()
        performanceClearSerial = serial
        performanceClearRequested.set(true)
        performanceControlBlocked = true
        performancePermitted = false
        onMain {
            producer.close()
            stopPerformance()
            enqueue { clearStores(subscription, serial) }
        }
    }

    fun performanceStatus(): PerformanceStatus {
        val cached = cachedPerformance
        val pending = cached.pendingClear || performanceClearRequested.get()
        return cached.copy(
            pendingClear = pending,
            writerStale = cached.writerStale || pending,
            capturing = performanceCapturing && !performanceControlBlocked,
        )
    }

    fun preparePerformanceExport(callback: (PerformanceResult) -> Unit) = enqueuePerformance(callback) {
        drainPerformanceQueued()
        markPerformanceBusy()
        val result = performanceWriter.prepare(performanceClearSerial, performanceClearRequested.get())
        if (performanceWriter.collectionFailed) blockPerformanceCapture()
        result
    }

    fun savePerformanceExport(token: Long, target: DoctorExportTarget, callback: (PerformanceResult) -> Unit) =
        enqueuePerformance(callback) {
            performanceWriter.save(token, target, performanceClearSerial, performanceClearRequested.get())
        }

    fun cancelPerformanceExport(token: Long, callback: (PerformanceResult) -> Unit) = enqueuePerformance(callback) {
        performanceWriter.cancel(token, performanceClearSerial, performanceClearRequested.get())
    }

    /** Dedicated in-process runner capability. Primary Doctor consent is changed separately. */
    fun beginPerformanceBenchmark(mode: Mode): BenchmarkLease? {
        if (!isMainThread() || benchmarkLease != null || !benchmarkReady(mode)) return null
        nextBenchmarkToken += 1L
        val lease = BenchmarkLease(nextBenchmarkToken, mode)
        benchmarkLease = lease
        performancePermitted = false
        performanceControlBlocked = false
        startPerformance(mode)
        performancePermitted = true
        signalWriter()
        return lease
    }

    /** This is not a flush: the runner prepares its fixed export before ending the lease. */
    fun endPerformanceBenchmark(lease: BenchmarkLease): Boolean {
        if (!isMainThread() || benchmarkLease != lease) return false
        val valid = benchmarkReady(lease.mode) && !performanceControlBlocked
        stopPerformance()
        if (valid) synchronizePerformanceState()
        return valid
    }

    /** Call before any work for each new EditorInfo, including ordinary-to-ordinary. */
    fun performanceFieldChanged(editor: DoctorEditorState?, focused: Boolean) {
        performanceOrdinary = editor.doctorInputScope() == DoctorInputScope.ORDINARY
        performanceFocused = focused
        performance.onFieldChanged(performanceOrdinary, focused)
        signalWriter()
    }

    fun beginPerformanceAction(source: Source, operationId: Long = activeOperationId): Action? {
        if (!performancePermitted) return null
        val unlinked = benchmarkLease?.mode == Mode.BENCHMARK_OFF
        return performance.beginAction(source, if (unlinked) null else producer.performanceLink(operationId))
    }

    fun <T> withPerformanceAction(action: Action?, queued: Boolean = false, block: () -> T): T {
        val previous = performanceAction
        val previousQueued = performanceQueued
        performanceAction = action
        performanceQueued = queued
        return try {
            block()
        } finally {
            performanceAction = previous
            performanceQueued = previousQueued
        }
    }

    fun recordPerformance(action: Action, phase: Phase, startNs: Long, durationNs: Long, result: Result) {
        if (performancePermitted) performance.recordMeasured(action, phase, startNs, durationNs, result)
    }

    fun recordPerformanceStatus(action: Action, phase: Phase, result: Result) {
        if (performancePermitted) performance.recordStatus(action, phase, result)
    }

    val performanceCapturing: Boolean
        get() = performancePermitted && performanceFocused && performanceOrdinary

    fun updateInputState(editor: DoctorEditorState?, mode: DoctorEventMode, focus: Boolean) =
        producer.setInputState(editor.doctorInputScope(), mode, focus)

    fun updateMode(mode: DoctorEventMode) = producer.setInputState(producer.inputScope, mode, producer.inputFocus)

    fun recordInputStarted() {
        producer.recordLifecycle(DoctorEventCode.ACTIVATE_BEGIN)
        producer.recordLifecycle(DoctorEventCode.FOCUS)
    }

    fun recordInputFinished() {
        producer.recordLifecycle(DoctorEventCode.DEACTIVATE)
    }

    fun beginOperation(): Long = producer.beginOperation()

    inline fun <T> withOperation(
        operationId: Long,
        gestureToken: Long,
        pointerCount: Int,
        pressed: Boolean,
        block: () -> T,
    ): T = producer.withOperation(operationId, gestureToken, pointerCount, pressed, block)

    val activeOperationId: Long
        get() = producer.activeOperationId

    fun recordTouch(
        operationId: Long,
        gestureToken: Long,
        pointerCount: Int,
        pressed: Boolean,
        source: DoctorCallbackSource,
        handled: Boolean,
        durationUs: Long,
    ) {
        producer.recordTouch(operationId, gestureToken, pointerCount, pressed, source, handled, durationUs)
    }

    fun beginTouchChain(operationId: Long, gestureToken: Long, pointerCount: Int, pressed: Boolean): Boolean =
        producer.beginTouchChain(operationId, gestureToken, pointerCount, pressed)

    fun finishTouchChain(handled: Boolean, durationUs: Long) = producer.finishTouchChain(handled, durationUs)

    fun recordComposition(handled: Boolean, durationUs: Long) =
        recordStage(DoctorEventCode.EDIT_REQUEST, DoctorEventPhase.COMPOSITION, handled, durationUs)

    fun recordCandidate(handled: Boolean, durationUs: Long) =
        recordStage(DoctorEventCode.EDIT_REQUEST, DoctorEventPhase.CANDIDATE, handled, durationUs)

    fun recordCommit(committed: Boolean, durationUs: Long) {
        if (!ordinaryMetricsAllowed()) return
        metrics.recordCommit(ordinary = true, committed)
        recordStage(DoctorEventCode.EDIT_APPLIED, DoctorEventPhase.COMMIT, committed, durationUs)
    }

    fun recordDispatch(startedNs: Long) {
        if (ordinaryMetricsAllowed()) metrics.recordDispatch(true, producer.isCollecting, elapsedUs(startedNs))
    }

    fun recordHardware(startedNs: Long) {
        if (ordinaryMetricsAllowed()) metrics.recordHardware(true, producer.isCollecting, elapsedUs(startedNs))
    }

    fun status(): DoctorRuntimeStatus = runtime

    fun numericSnapshot(): DoctorNumericSnapshot = metrics.snapshot(runtime, ring.depth)

    fun setPerformanceSamplingForTest(enabled: Boolean) {
        performanceSampling = enabled
    }

    fun resetInstrumentationForTest() = metrics.resetForTest()

    fun awaitWriterIdleForTest(timeoutMs: Long): Boolean {
        check(!isMainThread()) { "Doctor writer probe must not wait on the main looper" }
        val acknowledged = CountDownLatch(1)
        enqueue {
            try {
                if (performanceClearRequested.get()) doctor.discardQueued() else while (doctor.pumpOneBatch() > 0) Unit
                // A live producer cannot make this acknowledgment wait forever.
                drainPerformanceQueued()
                publish(force = true)
            } finally {
                acknowledged.countDown()
            }
        }
        return acknowledged.await(timeoutMs.coerceAtLeast(0L), TimeUnit.MILLISECONDS)
    }

    private fun recordHealth() {
        producer.recordHealth()
        mainHandler.postDelayed(::recordHealth, HEALTH_INTERVAL_MS)
    }

    private fun recordStage(eventCode: DoctorEventCode, phase: DoctorEventPhase, handled: Boolean, durationUs: Long) {
        val result = if (handled) DoctorResultCode.OK else DoctorResultCode.REJECTED
        producer.recordStage(producer.activeOperationId, eventCode, phase, handled, result, durationUs)
    }

    private fun ordinaryMetricsAllowed() = isOrdinaryInputField() && (producer.isCollecting || performanceSampling)

    private fun elapsedUs(startedNs: Long) = ((clock.monotonicNs() - startedNs) / 1_000L).coerceAtLeast(0L)

    private fun isMainThread() = Looper.myLooper() == Looper.getMainLooper()

    private fun onMain(action: () -> Unit) {
        if (isMainThread()) action() else mainHandler.post(action)
    }

    private fun benchmarkReady(mode: Mode): Boolean {
        val state = runtime
        if (!::reports.isInitialized || performanceClearRequested.get() || performanceCollectionFailed ||
            state.pendingClear || state.interrupted || state.failure != null
        ) {
            return false
        }
        return when (mode) {
            Mode.BENCHMARK_OFF -> !state.enabled && !producer.isCollecting
            Mode.BENCHMARK_ON -> state.collecting && producer.isCollecting
            Mode.DOCTOR_ON -> false
        }
    }

    private fun startPerformance(mode: Mode) {
        performance.start(mode)
        performance.onFieldChanged(performanceOrdinary, performanceFocused)
        performanceEpoch = runtime.epoch
    }

    private fun stopPerformance() {
        performancePermitted = false
        onMain {
            benchmarkLease = null
            performance.stop()
            performanceEpoch = -1L
        }
    }

    private fun synchronizePerformanceState() {
        // Read current state when delivered; an older status callback cannot reopen revoked consent.
        val lease = benchmarkLease
        val ready = if (lease != null) benchmarkReady(lease.mode) else producer.isCollecting && runtime.collecting
        if (performanceControlBlocked || !ready) {
            performancePermitted = false
            if (lease != null || performanceEpoch >= 0L) stopPerformance()
            return
        }
        if (lease == null && performanceEpoch != runtime.epoch) startPerformance(Mode.DOCTOR_ON)
        if (!performancePermitted) {
            performancePermitted = true
            signalWriter()
        }
    }

    private fun writerLoop() {
        // This read precedes DoctorWriterCore initialization, which can auto-activate v1.
        val recoveredPendingClear = doctorResult(action = combinedClearIntent::exists).valueOrNull != false
        if (recoveredPendingClear) {
            performanceClearRequested.set(true)
            performanceControlBlocked = true
            producer.close()
        }
        val files = appContext.filesDir
        val build = AndroidDoctorBuild.metadata
        val random = SecureRandom()
        doctor = DoctorWriterCore(
            DoctorStore.open(files.toPath().resolve("doctor"), build, clock), ring, producer, metrics,
            random.positiveId(), random.positiveId(),
            TimeZone.getDefault().getOffset(System.currentTimeMillis()) / 60_000, build,
        )
        // 從這裡起已經真的在收集；狀態不必等效能資料與回報復原。
        publish(force = true)
        performanceWriter = PerformanceRuntime(
            File(files, "performance"),
            InputPerformanceStore.Build(
                build.version, build.sourceCommit, BuildConfig.DOCTOR_SOURCE_COMMIT_ORIGIN,
            ),
            clock::monotonicNs,
        )
        performanceResources = InputPerformanceResources(clock::monotonicNs, ::readResources) {
            if (performanceOpen()) performance.resourceLease() else null
        }
        if (!performanceWriter.recover()) blockPerformanceCapture()
        if (recoveredPendingClear) {
            performanceWriter.markPendingClearFailure()
            blockPerformanceCapture()
        }
        cachePerformance()
        reports = DoctorLocalReportSession(
            doctor, files.toPath().resolve("doctor-reports"), build, Build.VERSION.RELEASE,
        )
        publish(force = true)
        while (true) {
            if (!runWriterRound()) park.await({ commands.size + doctor.queued }, ::nextDeadlineNs)
        }
    }

    /** 沒有收集也沒有未完成的通知時是 Long.MAX_VALUE：之後的工作都會自己喚醒寫入端。 */
    private fun nextDeadlineNs(): Long {
        val samplesNs = if (performanceOpen()) performance.nextDrainNs() else Long.MAX_VALUE
        val resourcesNs = performanceResources.nextPollNs()
        return minOf(statusThrottle.deadlineNs, performanceWriter.nextExpiryNs, minOf(samplesNs, resourcesNs))
    }

    private fun runWriterRound(): Boolean {
        var progressed = false
        while (true) {
            execute(commands.poll() ?: break)
            progressed = true
        }
        val processed = if (performanceClearRequested.get()) doctor.discardQueued() else doctor.pumpOneBatch()
        val state = doctor.state()
        if (!state.interrupted) {
            reportedCollectionFailure = null
        } else if (reportedCollectionFailure != state.epoch to state.failure) {
            reportedCollectionFailure = state.epoch to state.failure
            offerStoreError(DoctorLocalReportSource.COLLECTION, state.failure, state.epoch)
        }
        if (processed > 0 || clock.monotonicNs() >= statusThrottle.deadlineNs) publish()
        return drainPerformance() || processed > 0 || progressed
    }

    private fun execute(command: () -> Unit) {
        // Existing v1 SAF copy also occupies this writer and can make performance queue data stale.
        markPerformanceBusy()
        command()
        performanceWriter.finishWriterOperation()
        cachePerformance()
        publish(force = true)
    }

    private fun enqueue(command: () -> Unit) {
        commands.offer(command)
        signalWriter()
    }

    /** 寫入端讀得到的工作或狀態都要先寫好才能呼叫。 */
    private fun signalWriter() = park.wake()

    private fun enqueuePerformance(callback: (PerformanceResult) -> Unit, action: () -> PerformanceResult) = enqueue {
        val result = action()
        // A detached UI callback may fail; it must not reach the main looper.
        mainHandler.post { doctorResult { callback(result) } }
    }

    private fun <T> unlessClearing(action: () -> DoctorStoreResult<T>): DoctorStoreResult<T> =
        if (performanceClearRequested.get()) DoctorStoreResult.Error(CLEAR_INCOMPLETE) else action()

    private fun enableDoctor(subscription: DoctorRuntimeSubscription, serial: Long) {
        val result = unlessClearing(doctor::enable)
        if (result.failure == null && !performanceClearRequested.get()) {
            if (!performanceWriter.recover()) blockPerformanceCapture()
            else if (serial == performanceControlSerial.get()) performanceControlBlocked = false
        }
        deliver(subscription, ENABLE, result)
    }

    private fun clearStores(subscription: DoctorRuntimeSubscription, serial: Long) {
        cachedManualSave = null
        cachedLocalReportHandoff = null
        var result: DoctorStoreResult<Unit> = DoctorStoreResult.Error(CLEAR_INCOMPLETE)
        try {
            combinedClearIntent.begin()
            var discarded = reports.discard(reports.snapshot()?.draftId ?: 0L)
            if (discarded.failure == null) discarded = reports.discard(0L)
            notifyLocalReport()
            // Both stores are attempted even when the first reports a local failure.
            val cleared = doctor.clear()
            val performanceCleared = performanceWriter.clear()
            if (discarded.failure != null) {
                result = discarded
            } else if (cleared.failure != null) {
                result = cleared
            } else if (performanceCleared && serial == performanceClearSerial) {
                combinedClearIntent.complete()
                result = cleared
            }
        } catch (_: Exception) {
            // fixed pending/failure below; no loop escape
        }
        if (result.failure == null) {
            // MAIN release and the follow-up writer activation preserve control ordering.
            mainHandler.post {
                if (serial == performanceClearSerial) performanceClearRequested.set(false)
                val controlSerial = performanceControlSerial.get()
                enqueue { resumeCleared(subscription, serial, controlSerial) }
            }
            return
        }
        performanceWriter.markPendingClearFailure()
        blockPerformanceCapture()
        doctor.discardQueued()
        deliver(subscription, CLEAR, result)
    }

    private fun resumeCleared(subscription: DoctorRuntimeSubscription, clearSerial: Long, controlSerial: Long) {
        val state = doctor.state()
        val resumable = controlSerial == performanceControlSerial.get() && state.enabled && !state.interrupted
        val result = unlessClearing {
            when {
                clearSerial != performanceClearSerial -> DoctorStoreResult.Error(CLEAR_INCOMPLETE)
                resumable -> doctor.enable()
                else -> DoctorStoreResult.Ok(Unit)
            }
        }
        if (resumable && result.failure == null) performanceControlBlocked = false
        deliver(subscription, CLEAR, result)
    }

    private fun pinDraft(draftId: Long, subscription: DoctorRuntimeSubscription) {
        val before = reports.snapshot()
        val result = unlessClearing { reports.pin(draftId) }
        if (before?.reportOwned == false && reports.snapshot()?.reportOwned == true) {
            cachedLocalReportHandoff = DoctorLocalReportHandoff(draftId, before.sourcePrepared!!)
        }
        notifyLocalReport()
        deliver(subscription, DoctorReportOperation.PIN, result)
    }

    private fun prepareRuntimeReport(cause: DoctorLocalReportCause) {
        val result = doctorResult {
            val draft = unlessClearing { reports.beginRuntime(cause) }.orRefuse()
            notifyLocalReport()
            // Freeze the already published depth once; never chase newly arriving input.
            doctor.pumpOneBatch(ring.depth.toInt())
            val prepared = if (cause.epoch != doctor.state().epoch) DoctorStoreResult.Error(EPOCH_MISMATCH)
                else doctor.prepareReportExport(cause.errorAtMs, DoctorExportWindow(5L * 60 * 1000, 0L))
            val finished = reports.finishRuntimePreparation(draft.draftId, prepared)
            notifyLocalReport()
            finished.orRefuse()
        }
        if (result.failure == null) return
        val report = DoctorReportResult(DoctorReportOperation.PREPARE, failure = result.failure)
        mainHandler.post { subscriptions.forEach { it.deliverReportResult(report) } }
    }

    private fun offerStoreError(source: DoctorLocalReportSource, failure: DoctorStoreFailure?, epoch: Long) {
        if (!DoctorLocalReportSession.isRuntimeFailure(failure)) return
        offerRuntimeError(DoctorLocalReportCause(source, failure, clock.wallUtcMs(), epoch))
    }

    private fun forgetManualSave(handle: DoctorExportHandle) {
        if (cachedManualSave?.handle == handle) cachedManualSave = null
    }

    private fun deliver(
        subscription: DoctorRuntimeSubscription?,
        operation: DoctorUiOperation,
        result: DoctorStoreResult<*>,
    ) {
        val failure = result.failure
        // A new preview supersedes the earlier SAVE result; replay must never retire its H.
        if (failure == null && (operation == MARK || operation == PREPARE)) cachedManualSave = null
        if (operation in REPORTED_OPERATIONS) offerStoreError(DoctorLocalReportSource.STORE, failure, runtime.epoch)
        val export = result.valueOrNull as? DoctorPreparedExport
        mainHandler.post { subscription?.deliverResult(DoctorUiResult(operation, failure == null, failure, export)) }
    }

    private fun deliver(
        subscription: DoctorRuntimeSubscription,
        operation: DoctorReportOperation,
        result: DoctorStoreResult<*>,
    ) {
        val failure = result.failure ?: return
        mainHandler.post { subscription.deliverReportResult(DoctorReportResult(operation, failure = failure)) }
    }

    private fun notifyLocalReport() {
        val draft = localReportDraft()
        val handoff = cachedLocalReportHandoff?.replay(draft?.draftId)
        if (handoff == null) cachedLocalReportHandoff = null
        mainHandler.post {
            subscriptions.forEach { subscription ->
                handoff?.let(subscription::deliverReportResult)
                subscription.deliverLocalReport(draft)
            }
        }
    }

    private fun publish(force: Boolean = false) {
        val state = doctor.state()
        val clearing = performanceClearRequested.get()
        val benchmark = benchmarkLease?.mode
        val unavailable = if (benchmark == Mode.BENCHMARK_OFF) state.enabled else !state.collecting
        if (unavailable || state.interrupted || clearing || (benchmark != null && state.failure != null)) {
            performancePermitted = false
        }
        val status = state.copy(
            collecting = state.collecting && producer.isCollecting && !clearing,
            interrupted = state.interrupted || clearing,
            pendingClear = state.pendingClear || clearing,
            failure = state.failure ?: CLEAR_INCOMPLETE.takeIf { clearing },
            dropped = metrics.droppedCount,
        )
        runtime = status
        if (!statusThrottle.shouldSend(status, force, clock.monotonicNs())) return
        mainHandler.post {
            synchronizePerformanceState()
            subscriptions.forEach { it.deliverStatus(status) }
        }
    }

    private fun performanceOpen() =
        performancePermitted && !performanceControlBlocked && !performanceClearRequested.get()

    private fun drainPerformanceQueued() {
        for (ignored in 0 until PERFORMANCE_IDLE_BATCHES) {
            if (!drainPerformance(force = true)) break
        }
    }

    private fun drainPerformance(force: Boolean = false): Boolean {
        val drained = performanceOpen() && persistPerformance(force)
        cachePerformance()
        return drained
    }

    /** 回傳是否取出了資料；取出後才失效的資料直接丟棄。 */
    private fun persistPerformance(force: Boolean): Boolean {
        val resource = performanceResources.poll()?.takeIf(performanceResources::isCurrent)
        // A control barrier fixes all current queued data. A new resource reading also
        // joins the current partial batch instead of consuming another empty pair.
        val drained = performance.drainBatch(force || resource != null)
        // The same writer may retain a real process interval even when no key arrived in it.
        // This is an empty span batch, not a fabricated key/action or per-key resource cost.
        val batch = drained ?: resource?.let {
            val loss = performance.snapshot()
            Batch(
                it.lease.runGeneration, it.lease.mode, emptyList(), emptyList(),
                loss.dropped, loss.droppedEpisodes, loss.contendedDropped,
            )
        } ?: return false
        if (!performanceOpen() || !performance.isCurrent(batch)) return true
        val resources = listOfNotNull(
            resource?.takeIf {
                performanceResources.isCurrent(it) && it.lease.runGeneration == batch.generation &&
                    it.lease.mode == batch.mode
            },
        )
        if (drained == null && resources.isEmpty()) return true
        markPerformanceBusy()
        if (!performanceWriter.append(batch, resources)) blockPerformanceCapture()
        return true
    }

    private fun blockPerformanceCapture() {
        performanceCollectionFailed = true
        performanceControlBlocked = true
        stopPerformance()
    }

    private fun markPerformanceBusy() {
        performanceWriter.markBusy()
        cachePerformance()
    }

    private fun cachePerformance() {
        performanceCollectionFailed = performanceWriter.collectionFailed
        cachedPerformance = performanceWriter.status(
            performance.snapshot(), performancePermitted && !performanceControlBlocked, performanceClearRequested.get(),
        )
    }

    private fun readResources() = InputPerformanceResources.Readings(
        readOrNull(Process::getElapsedCpuTime),
        readOrNull {
            Debug.getMemoryInfo(memory)
            memory.totalPss.toLong()
        },
        readOrNull { Debug.getRuntimeStat("art.gc.gc-count").toLong() },
        readOrNull { Debug.getRuntimeStat("art.gc.gc-time").toLong() },
    )

    private fun readOrNull(read: () -> Long): Long? = doctorResult(action = read).valueOrNull

    private fun SecureRandom.positiveId() = (nextLong() and Long.MAX_VALUE).coerceAtLeast(1L)

    companion object {
        private const val PERFORMANCE_IDLE_BATCHES = 8
        private const val QUEUE_CAPACITY = 1024
        private const val HEALTH_INTERVAL_MS = 30_000L
        private const val PUBLISH_INTERVAL_NS = 250_000_000L
        private val REPORTED_OPERATIONS = setOf(ENABLE, DISABLE, MARK, PREPARE)

        @Volatile private var instance: AndroidDoctorController? = null

        fun get(context: Context): AndroidDoctorController = instance ?: synchronized(this) {
            instance ?: AndroidDoctorController(context).also { instance = it }
        }
    }
}
