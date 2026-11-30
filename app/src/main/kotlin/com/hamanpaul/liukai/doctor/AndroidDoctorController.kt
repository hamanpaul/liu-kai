package com.hamanpaul.liukai.doctor

import android.content.Context
import android.os.Debug
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.os.SystemClock
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.performance.InputPerformanceResources
import com.hamanpaul.liukai.performance.InputPerformanceStore
import com.hamanpaul.liukai.performance.PerformanceResult
import com.hamanpaul.liukai.performance.PerformanceRuntime
import com.hamanpaul.liukai.performance.PerformanceClearIntent
import com.hamanpaul.liukai.performance.PerformanceStatus
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventCode
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorEventPhase
import com.hamanpaul.liukai.core.doctor.DoctorEventProjector
import com.hamanpaul.liukai.core.doctor.DoctorExportPreview
import com.hamanpaul.liukai.core.doctor.DoctorExportWindow
import com.hamanpaul.liukai.core.doctor.DoctorInputScope
import com.hamanpaul.liukai.core.doctor.DoctorResultCode
import com.hamanpaul.liukai.core.doctor.DoctorStore
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.lang.ref.WeakReference
import java.io.File
import java.security.SecureRandom
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.locks.LockSupport
import java.util.TimeZone

internal data class DoctorRuntimeStatus(
    val enabled: Boolean,
    val collecting: Boolean,
    val interrupted: Boolean,
    val pendingClear: Boolean,
    val epoch: Long,
    val failure: DoctorStoreFailure?,
    val rawBytes: Long,
    val tempBytes: Long,
    val sequenceGap: Long,
    val ignoredLines: Long,
    val dropped: Long,
    val oldestRetainedMs: Long?,
    val newestRetainedMs: Long?,
)

internal data class DoctorNumericSnapshot(
    val enabled: Int,
    val collecting: Int,
    val interrupted: Int,
    val epoch: Long,
    val queueDepth: Long,
    val rawBytes: Long,
    val tempBytes: Long,
    val sequenceGap: Long,
    val ignoredLines: Long,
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
    val durationBucketWidthUs: Long = DoctorInstrumentation.DURATION_BUCKET_WIDTH_US,
    val durationOverflowUs: Long = DoctorInstrumentation.DURATION_OVERFLOW_US,
)

internal enum class DoctorUiOperation {
    ENABLE,
    DISABLE,
    MARK,
    PREPARE,
    SAVE,
    CANCEL_EXPORT,
    CLEAR,
}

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
    val artifact: DoctorReportArtifactInfo? = null,
    val failure: DoctorStoreFailure? = null,
)

internal interface DoctorRuntimeListener {
    fun onDoctorStatus(status: DoctorRuntimeStatus)
    fun onDoctorResult(result: DoctorUiResult)
    fun onDoctorReportResult(result: DoctorReportResult) = Unit
    fun onLocalReportChanged(draft: DoctorLocalReportDraft?) = Unit
}

internal class DoctorRuntimeSubscription internal constructor(
    private val controller: AndroidDoctorController,
    listener: DoctorRuntimeListener,
) {
    private val active = AtomicBoolean(true)
    private val target = WeakReference(listener)

    internal fun deliverStatus(status: DoctorRuntimeStatus) {
        if (!active.get()) return
        try {
            target.get()?.onDoctorStatus(status)
        } catch (_: Exception) {
            detach()
        }
    }

    internal fun deliverResult(result: DoctorUiResult) {
        if (!active.get()) return
        try {
            target.get()?.onDoctorResult(result)
        } catch (_: Exception) {
            detach()
        }
    }

    internal fun deliverReportResult(result: DoctorReportResult) {
        if (!active.get()) return
        try {
            target.get()?.onDoctorReportResult(result)
        } catch (_: Exception) {
            detach()
        }
    }

    internal fun deliverLocalReport(draft: DoctorLocalReportDraft?) {
        if (!active.get()) return
        try {
            target.get()?.onLocalReportChanged(draft)
        } catch (_: Exception) {
            detach()
        }
    }

    fun detach() {
        if (active.compareAndSet(true, false)) controller.remove(this)
    }
}

internal class AndroidDoctorController private constructor(context: Context) {
    // Collection follows current Doctor consent and a classified ordinary, focused editor.
    internal val performance = InputPerformanceRecorder(SystemClock::elapsedRealtimeNanos)
    private val performancePermitted = AtomicBoolean(false)
    private val performanceControlBlocked = AtomicBoolean(false)
    private val performanceCollectionFailed = AtomicBoolean(false)
    private val performanceClearRequested = AtomicBoolean(false)
    private val performanceControlSerial = AtomicLong(0L)
    private val performanceClearSerial = AtomicLong(0L)
    @Volatile private var cachedPerformance = PerformanceStatus()
    private var performanceEpoch = -1L // main producer/control thread only
    private var performanceEditor: DoctorEditorState? = null
    private var performanceFocused = false
    data class BenchmarkLease(val token: Long, val mode: InputPerformanceRecorder.Mode)
    private var benchmarkLease: BenchmarkLease? = null // MAIN only; never persisted
    private var nextBenchmarkToken = 0L
    @Volatile private var benchmarkMode: InputPerformanceRecorder.Mode? = null // writer publish guard
    internal var performanceAction: InputPerformanceRecorder.Action? = null
        private set
    internal var performanceQueued = false
        private set
    private val appContext = context.applicationContext
    private val combinedClearIntent = PerformanceClearIntent(appContext.filesDir)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val commands = ConcurrentLinkedQueue<WriterCommand>()
    private val subscriptions = CopyOnWriteArrayList<DoctorRuntimeSubscription>()
    private val performanceSampling = AtomicBoolean(false)
    private val metrics = DoctorInstrumentation()
    private val ring = DoctorSpscRing(QUEUE_CAPACITY)
    private val writerExecutor = Executors.newSingleThreadExecutor { task ->
        Thread(task, "liu-kai-doctor-writer").apply { isDaemon = true }
    }
    private val clock = object : DoctorClock {
        override fun wallUtcMs(): Long = System.currentTimeMillis()
        override fun monotonicNs(): Long = SystemClock.elapsedRealtimeNanos()
    }
    private val producer = DoctorInputProducer(
        ring = ring,
        metrics = metrics,
        clock = clock,
        producerThreadId = Looper.getMainLooper().thread.id,
        wakeWriter = ::signalWriter,
        combinedClearPending = performanceClearRequested,
    )
    private val writerRunnable = Runnable(::writerLoop)
    private val healthRunnable = object : Runnable {
        override fun run() {
            if (producer.isCollecting) {
                producer.recordHealth()
            }
            mainHandler.postDelayed(this, HEALTH_INTERVAL_MS)
        }
    }
    @Volatile private var writerThread: Thread? = null
    private lateinit var performanceResources: InputPerformanceResources // writer thread only
    @Volatile private var core: DoctorWriterCore? = null
    @Volatile private var runtime = initialStatus()
    @Volatile private var lastPublishedNs = 0L
    @Volatile private var ordinaryInputField = false
    @Volatile private var localReportSession: DoctorLocalReportSession? = null
    @Volatile private var cachedManualSave: DoctorManualSaveSnapshot? = null
    @Volatile private var cachedLocalReportHandoff: DoctorLocalReportHandoff? = null
    private var manualSaveErrorAtMs = 0L // writer queue only
    private var reportedCollectionFailure: Pair<Long, DoctorStoreFailure>? = null // writer queue only

    init {
        writerExecutor.execute(writerRunnable)
        mainHandler.post(healthRunnable)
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

    fun localReportDraft(): DoctorLocalReportDraft? = localReportSession?.snapshot()

    fun lastManualSave(): DoctorManualSaveSnapshot? = cachedManualSave

    fun dismissManualSave(handle: DoctorExportHandle) {
        enqueue(WriterCommand.DismissManualSave(handle))
    }

    fun createLocalReport(handle: DoctorExportHandle, subscription: DoctorRuntimeSubscription) {
        enqueue(WriterCommand.CreateLocalReport(handle, subscription))
    }

    fun pinLocalReport(draftId: Long, subscription: DoctorRuntimeSubscription) {
        enqueue(WriterCommand.PinLocalReport(draftId, subscription))
    }

    fun saveLocalReport(draftId: Long, target: DoctorExportTarget, subscription: DoctorRuntimeSubscription) {
        enqueue(WriterCommand.SaveLocalReport(draftId, target, subscription))
    }

    fun discardLocalReport(draftId: Long, subscription: DoctorRuntimeSubscription) {
        enqueue(WriterCommand.DiscardLocalReport(draftId, subscription))
    }

    fun offerRuntimeError(cause: DoctorLocalReportCause) {
        enqueue(WriterCommand.RuntimeError(cause))
    }

    internal fun canReportInputError(): Boolean = ordinaryInputField && producer.isCollecting

    internal fun isOrdinaryInputField(): Boolean = ordinaryInputField

    fun setEnabled(enabled: Boolean, subscription: DoctorRuntimeSubscription) {
        val serial = performanceControlSerial.incrementAndGet()
        if (!enabled) {
            performanceControlBlocked.set(true)
            performancePermitted.set(false)
        }
        onMain {
            if (!enabled) producer.close()
            if (!enabled || benchmarkLease != null) stopPerformance()
            enqueue(if (enabled) WriterCommand.Enable(subscription, serial) else WriterCommand.Disable(subscription))
        }
    }

    fun markIssue(
        selectedIssueTimeMs: Long,
        subscription: DoctorRuntimeSubscription,
        window: DoctorExportWindow = DoctorExportWindow.DEFAULT,
    ) {
        enqueue(WriterCommand.Mark(selectedIssueTimeMs, window, subscription))
    }

    fun prepareExport(subscription: DoctorRuntimeSubscription) {
        enqueue(WriterCommand.Prepare(subscription))
    }

    fun saveExport(
        handle: DoctorExportHandle,
        target: DoctorExportTarget,
        subscription: DoctorRuntimeSubscription,
    ) {
        enqueue(WriterCommand.Save(handle, target, subscription))
    }

    fun cancelExport(handle: DoctorExportHandle, subscription: DoctorRuntimeSubscription?) {
        enqueue(WriterCommand.Cancel(handle, subscription))
    }

    fun clear(subscription: DoctorRuntimeSubscription) {
        val serial = performanceControlSerial.incrementAndGet()
        performanceClearSerial.set(serial)
        performanceClearRequested.set(true)
        performanceControlBlocked.set(true)
        performancePermitted.set(false)
        onMain {
            producer.close()
            stopPerformance()
            enqueue(WriterCommand.Clear(subscription, serial))
        }
    }

    fun performanceStatus(): PerformanceStatus {
        val cached = cachedPerformance
        val pending = cached.pendingClear || performanceClearRequested.get()
        return cached.copy(pendingClear = pending, writerStale = cached.writerStale || pending,
            capturing = performanceCapturing && !performanceControlBlocked.get())
    }

    fun preparePerformanceExport(callback: (PerformanceResult) -> Unit) {
        enqueue(WriterCommand.PreparePerformance(callback))
    }

    fun savePerformanceExport(token: Long, target: DoctorExportTarget, callback: (PerformanceResult) -> Unit) {
        enqueue(WriterCommand.SavePerformance(token, target, callback))
    }

    fun cancelPerformanceExport(token: Long, callback: (PerformanceResult) -> Unit) {
        enqueue(WriterCommand.CancelPerformance(token, callback))
    }

    private fun deliverPerformance(callback: (PerformanceResult) -> Unit, result: PerformanceResult) {
        mainHandler.post { try { callback(result) } catch (_: Exception) { /* detached UI callback */ } }
    }

    private fun onMain(action: () -> Unit) {
        if (Looper.myLooper() == Looper.getMainLooper()) action() else mainHandler.post { action() }
    }

    /** Dedicated in-process runner capability. Primary Doctor consent is changed separately. */
    internal fun beginPerformanceBenchmark(mode: InputPerformanceRecorder.Mode): BenchmarkLease? {
        if (Looper.myLooper() != Looper.getMainLooper() || benchmarkLease != null ||
            nextBenchmarkToken == Long.MAX_VALUE || !benchmarkReady(mode)) return null
        nextBenchmarkToken++
        val lease = BenchmarkLease(nextBenchmarkToken, mode)
        benchmarkLease = lease
        benchmarkMode = mode
        performancePermitted.set(false)
        performanceControlBlocked.set(false)
        performance.start(mode)
        performance.onFieldChanged(performanceEditor.doctorInputScope() == DoctorInputScope.ORDINARY,
            performanceFocused)
        performanceEpoch = runtime.epoch
        performancePermitted.set(true)
        signalWriter()
        return lease
    }

    /** This is not a flush: the runner prepares its fixed export before ending the lease. */
    internal fun endPerformanceBenchmark(lease: BenchmarkLease): Boolean {
        if (Looper.myLooper() != Looper.getMainLooper() || benchmarkLease != lease) return false
        val valid = benchmarkReady(lease.mode) && !performanceControlBlocked.get()
        stopPerformance()
        if (valid) synchronizePerformanceState()
        return valid
    }

    private fun benchmarkReady(mode: InputPerformanceRecorder.Mode): Boolean {
        val state = runtime
        if (core == null || performanceClearRequested.get() || performanceCollectionFailed.get() ||
            state.pendingClear || state.interrupted || state.failure != null) return false
        return when (mode) {
            InputPerformanceRecorder.Mode.BENCHMARK_OFF -> !state.enabled && !producer.isCollecting
            InputPerformanceRecorder.Mode.BENCHMARK_ON -> state.collecting && producer.isCollecting
            InputPerformanceRecorder.Mode.DOCTOR_ON -> false
        }
    }

    /** Call before any work for each new EditorInfo, including ordinary-to-ordinary. */
    internal fun performanceFieldChanged(editor: DoctorEditorState?, focused: Boolean) {
        performanceEditor = editor
        performanceFocused = focused
        performance.onFieldChanged(editor.doctorInputScope() == DoctorInputScope.ORDINARY, focused)
    }

    internal fun beginPerformanceAction(
        source: InputPerformanceRecorder.Source,
        operationId: Long = activeOperationId,
    ): InputPerformanceRecorder.Action? {
        if (!performancePermitted.get()) return null
        val link = if (benchmarkMode == InputPerformanceRecorder.Mode.BENCHMARK_OFF) null
            else producer.performanceLink(operationId)
        return performance.beginAction(source, link)
    }

    internal fun <T> withPerformanceAction(
        action: InputPerformanceRecorder.Action?, queued: Boolean = false, block: () -> T,
    ): T {
        val previous = performanceAction
        val previousQueued = performanceQueued
        performanceAction = action
        performanceQueued = queued
        return try { block() } finally { performanceAction = previous; performanceQueued = previousQueued }
    }

    internal fun recordPerformance(
        action: InputPerformanceRecorder.Action,
        phase: InputPerformanceRecorder.Phase,
        startNs: Long,
        durationNs: Long,
        result: InputPerformanceRecorder.Result,
    ) {
        if (performancePermitted.get()) performance.recordMeasured(action, phase, startNs, durationNs, result)
    }

    internal fun recordPerformanceStatus(
        action: InputPerformanceRecorder.Action,
        phase: InputPerformanceRecorder.Phase,
        result: InputPerformanceRecorder.Result,
    ) {
        if (performancePermitted.get()) performance.recordStatus(action, phase, result)
    }

    internal val performanceCapturing: Boolean
        get() = performancePermitted.get() && performanceFocused &&
            performanceEditor.doctorInputScope() == DoctorInputScope.ORDINARY

    private fun stopPerformance() {
        performancePermitted.set(false)
        val stop = Runnable {
            benchmarkLease = null
            benchmarkMode = null
            performance.stop()
            performanceEpoch = -1L
        }
        if (Looper.myLooper() == Looper.getMainLooper()) stop.run() else mainHandler.post(stop)
    }

    private fun synchronizePerformanceState() {
        // Read current state when delivered; an older status callback cannot reopen revoked consent.
        val current = runtime
        val benchmark = benchmarkLease
        if (benchmark != null) {
            if (performanceControlBlocked.get() || !benchmarkReady(benchmark.mode)) stopPerformance()
            else performancePermitted.set(true)
            return
        }
        if (performanceControlBlocked.get() || performanceClearRequested.get() ||
            !producer.isCollecting || !current.collecting) {
            performancePermitted.set(false)
            if (performanceEpoch >= 0L) stopPerformance()
            return
        }
        if (performanceEpoch != current.epoch) {
            performance.start(InputPerformanceRecorder.Mode.DOCTOR_ON)
            performance.onFieldChanged(
                performanceEditor.doctorInputScope() == DoctorInputScope.ORDINARY, performanceFocused,
            )
            performanceEpoch = current.epoch
        }
        performancePermitted.set(true)
    }

    fun updateInputState(
        editor: DoctorEditorState?,
        mode: DoctorEventMode,
        focus: Boolean,
    ) {
        val scope = DoctorEventProjector.classify(editor)
        val ordinary = scope == DoctorInputScope.ORDINARY
        if (!ordinary) ordinaryInputField = false
        producer.setInputState(scope, mode, focus)
        if (ordinary) ordinaryInputField = true
    }

    fun updateMode(mode: DoctorEventMode) {
        producer.setInputState(producer.inputScope, mode, producer.inputFocus)
    }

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
        producer.recordTouch(
            operationId,
            gestureToken,
            pointerCount,
            pressed,
            source,
            handled,
            durationUs,
        )
    }

    fun beginTouchChain(
        operationId: Long,
        gestureToken: Long,
        pointerCount: Int,
        pressed: Boolean,
    ): Boolean = producer.beginTouchChain(operationId, gestureToken, pointerCount, pressed)

    fun finishTouchChain(handled: Boolean, durationUs: Long) {
        producer.finishTouchChain(handled, durationUs)
    }

    fun recordComposition(handled: Boolean, durationUs: Long) {
        recordActiveStage(
            eventCode = DoctorEventCode.EDIT_REQUEST,
            phase = DoctorEventPhase.COMPOSITION,
            handled = handled,
            resultCode = handled.resultCode(),
            durationUs = durationUs,
        )
    }

    fun recordCandidate(handled: Boolean, durationUs: Long) {
        recordActiveStage(
            eventCode = DoctorEventCode.EDIT_REQUEST,
            phase = DoctorEventPhase.CANDIDATE,
            handled = handled,
            resultCode = handled.resultCode(),
            durationUs = durationUs,
        )
    }

    fun recordCommit(committed: Boolean, durationUs: Long) {
        if (!ordinaryMetricsAllowed()) return
        metrics.recordCommit(ordinary = ordinaryInputField, committed = committed)
        recordActiveStage(
            eventCode = DoctorEventCode.EDIT_APPLIED,
            phase = DoctorEventPhase.COMMIT,
            handled = committed,
            resultCode = committed.resultCode(),
            durationUs = durationUs,
        )
    }

    fun recordDispatch(startedNs: Long) {
        if (!ordinaryMetricsAllowed()) return
        metrics.recordDispatch(
            ordinary = ordinaryInputField,
            enabled = producer.isCollecting,
            durationUs = elapsedUs(startedNs),
        )
    }

    fun recordHardware(startedNs: Long) {
        if (!ordinaryMetricsAllowed()) return
        metrics.recordHardware(
            ordinary = ordinaryInputField,
            enabled = producer.isCollecting,
            durationUs = elapsedUs(startedNs),
        )
    }

    fun status(): DoctorRuntimeStatus = runtime

    fun numericSnapshot(): DoctorNumericSnapshot {
        val state = runtime
        val probe = metrics.snapshot()
        return DoctorNumericSnapshot(
            enabled = state.enabled.toInt(),
            collecting = state.collecting.toInt(),
            interrupted = state.interrupted.toInt(),
            epoch = state.epoch,
            queueDepth = ring.depth,
            rawBytes = state.rawBytes,
            tempBytes = state.tempBytes,
            sequenceGap = state.sequenceGap,
            ignoredLines = state.ignoredLines,
            operationsStarted = probe.operationsStarted,
            producerViolations = probe.producerViolations,
            enqueued = probe.enqueued,
            written = probe.written,
            writtenBytes = probe.writtenBytes,
            dropped = probe.dropped,
            dispatchOff = probe.dispatchOff,
            dispatchOn = probe.dispatchOn,
            hardwareOff = probe.hardwareOff,
            hardwareOn = probe.hardwareOn,
            commitAttempts = probe.commitAttempts,
            commitSuccesses = probe.commitSuccesses,
            lastCommitAttempted = probe.lastCommitAttempted,
            lastCommitCommitted = probe.lastCommitCommitted,
        )
    }

    fun setPerformanceSamplingForTest(enabled: Boolean) {
        performanceSampling.set(enabled)
    }

    fun resetInstrumentationForTest() {
        metrics.resetForTest()
    }

    fun awaitWriterIdleForTest(timeoutMs: Long): Boolean {
        check(Looper.myLooper() != Looper.getMainLooper()) {
            "Doctor writer probe must not wait on the main looper"
        }
        val acknowledged = CountDownLatch(1)
        enqueue(WriterCommand.Idle(acknowledged))
        return acknowledged.await(timeoutMs.coerceAtLeast(0L), TimeUnit.MILLISECONDS)
    }

    internal fun remove(subscription: DoctorRuntimeSubscription) {
        subscriptions.remove(subscription)
    }

    private fun writerLoop() {
        writerThread = Thread.currentThread()
        // This read precedes DoctorWriterCore initialization, which can auto-activate v1.
        val recoveredPendingClear = try { combinedClearIntent.exists() } catch (_: Exception) { true }
        if (recoveredPendingClear) {
            performanceClearRequested.set(true)
            performanceControlBlocked.set(true)
            producer.close()
        }
        val random = SecureRandom()
        val writerCore = DoctorWriterCore(
            store = DoctorStore.open(
                root = appContext.filesDir.toPath().resolve(DOCTOR_DIRECTORY),
                build = AndroidDoctorBuild.metadata,
                clock = clock,
            ),
            ring = ring,
            producer = producer,
            metrics = metrics,
            producerId = random.positiveId(),
            sessionId = random.positiveId(),
            timezoneOffsetMinutes = currentTimezoneOffsetMinutes(),
            build = AndroidDoctorBuild.metadata,
        )
        val performanceWriter = PerformanceRuntime(
            File(appContext.filesDir, PERFORMANCE_DIRECTORY),
            InputPerformanceStore.Build(BuildConfig.VERSION_NAME, BuildConfig.DOCTOR_SOURCE_COMMIT,
                BuildConfig.DOCTOR_SOURCE_COMMIT_ORIGIN),
            clock::monotonicNs,
        )
        val memory = Debug.MemoryInfo()
        performanceResources = InputPerformanceResources(clock::monotonicNs, {
            val cpu = try { Process.getElapsedCpuTime() } catch (_: Exception) { null }
            val pss = try { Debug.getMemoryInfo(memory); memory.totalPss.toLong() } catch (_: Exception) { null }
            fun gc(key: String): Long? = try {
                Debug.getRuntimeStat(key)?.takeIf { value -> value.all { it in '0'..'9' } }?.toLongOrNull()
            } catch (_: Exception) { null }
            InputPerformanceResources.Readings(cpu, pss, gc("art.gc.gc-count"), gc("art.gc.gc-time"))
        }, {
            if (performancePermitted.get() && !performanceControlBlocked.get() && !performanceClearRequested.get()) {
                performance.resourceLease()
            } else null
        })
        if (!performanceWriter.recover()) blockPerformanceCapture()
        if (recoveredPendingClear) {
            performanceWriter.markPendingClearFailure()
            blockPerformanceCapture()
        }
        cachePerformance(performanceWriter)
        core = writerCore
        val reports = DoctorLocalReportSession(writerCore,
            appContext.filesDir.toPath().resolve(REPORT_DIRECTORY), AndroidDoctorBuild.metadata,
            android.os.Build.VERSION.RELEASE)
        localReportSession = reports
        publish(writerCore.state(), force = true)

        while (true) {
            var progressed = false
            var command = commands.poll()
            while (command != null) {
                execute(writerCore, performanceWriter, reports, command)
                progressed = true
                command = commands.poll()
            }
            val doctorProgress = if (performanceClearRequested.get()) discardPendingDoctor() else writerCore.pumpOneBatch()
            val state = writerCore.state()
            val collectionFailure = state.failure
            if (!state.interrupted) reportedCollectionFailure = null
            if (state.interrupted && DoctorLocalReportSession.isRuntimeFailure(collectionFailure)) {
                val key = state.epoch to collectionFailure!!
                if (reportedCollectionFailure != key) {
                    reportedCollectionFailure = key
                    enqueue(WriterCommand.RuntimeError(DoctorLocalReportCause(DoctorLocalReportSource.COLLECTION,
                        collectionFailure, clock.wallUtcMs(), state.epoch)))
                }
            }
            if (doctorProgress > 0) {
                publish(writerCore.state())
                progressed = true
            }
            if (drainPerformance(performanceWriter)) progressed = true
            if (!progressed) {
                LockSupport.parkNanos(IDLE_WAIT_NS)
            }
        }
    }

    private fun execute(writer: DoctorWriterCore, performanceWriter: PerformanceRuntime,
        reports: DoctorLocalReportSession, command: WriterCommand) {
        // Existing v1 SAF copy also occupies this writer and can make performance queue data stale.
        performanceWriter.markBusy()
        cachePerformance(performanceWriter)
        when (command) {
            is WriterCommand.Enable -> {
                val result = if (performanceClearRequested.get()) {
                    DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                } else writer.enable()
                if (result is DoctorStoreResult.Ok && !performanceClearRequested.get()) {
                    performanceWriter.markBusy()
                    cachePerformance(performanceWriter)
                    if (!performanceWriter.recover()) blockPerformanceCapture()
                    else if (command.serial == performanceControlSerial.get()) performanceControlBlocked.set(false)
                }
                deliver(command.subscription, DoctorUiOperation.ENABLE, result)
            }
            is WriterCommand.Disable -> deliver(
                command.subscription,
                DoctorUiOperation.DISABLE,
                writer.disable(),
            )
            is WriterCommand.Mark -> {
                val result = if (performanceClearRequested.get()) DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                    else writer.markIssue(command.selectedIssueTimeMs, command.window)
                if (result is DoctorStoreResult.Ok) cachedManualSave = null
                deliver(command.subscription, DoctorUiOperation.MARK, result)
            }
            is WriterCommand.Prepare -> {
                val result = if (localReportActive(reports)) DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS)
                    else if (performanceClearRequested.get()) DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                    else writer.prepareExport()
                // A new preview supersedes the earlier SAVE result; replay must never retire its H.
                if (result is DoctorStoreResult.Ok) cachedManualSave = null
                deliver(
                    command.subscription,
                    when (result) {
                        is DoctorStoreResult.Ok -> DoctorUiResult(DoctorUiOperation.PREPARE, true, null, result.value)
                        is DoctorStoreResult.Error -> result.errorUi(DoctorUiOperation.PREPARE)
                    },
                )
            }
            is WriterCommand.Save -> {
                cachedManualSave = DoctorManualSaveSnapshot(command.handle, null)
                val result = if (performanceClearRequested.get()) DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                    else writer.saveExport(command.handle, command.target)
                val failure = (result as? DoctorStoreResult.Error)?.reason
                val prepared = if (failure == DoctorStoreFailure.IO_ERROR || failure == DoctorStoreFailure.PERMISSION_DENIED) {
                    (writer.validateManualExport(command.handle) as? DoctorStoreResult.Ok<DoctorPreparedExport>)?.value
                } else null
                val ui = DoctorUiResult(DoctorUiOperation.SAVE, result is DoctorStoreResult.Ok, failure, prepared)
                manualSaveErrorAtMs = clock.wallUtcMs()
                cachedManualSave = DoctorManualSaveSnapshot(command.handle, ui)
                deliver(command.subscription, ui)
            }
            is WriterCommand.Cancel -> {
                if (cachedManualSave?.handle == command.handle) cachedManualSave = null
                deliver(command.subscription, DoctorUiOperation.CANCEL_EXPORT, writer.cancelExport(command.handle))
            }
            is WriterCommand.DismissManualSave -> {
                if (cachedManualSave?.handle == command.handle) cachedManualSave = null
            }
            is WriterCommand.CreateLocalReport -> {
                val saved = cachedManualSave
                val failure = saved?.result?.failure
                val offered = if (performanceClearRequested.get()) {
                    DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                } else if (saved?.handle != command.handle || saved?.result?.export?.handle != command.handle || failure == null) {
                    DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
                } else reports.offerManualFailure(command.handle, failure, manualSaveErrorAtMs)
                when (offered) {
                    is DoctorStoreResult.Error -> deliver(command.subscription,
                        DoctorReportResult(DoctorReportOperation.HANDOFF, failure = offered.reason))
                    is DoctorStoreResult.Ok -> {
                        cachedManualSave = null
                        notifyLocalReport()
                        val result = reports.pin(offered.value.draftId)
                        if (reports.snapshot()?.reportOwned == true) {
                            offered.value.sourcePrepared?.let { prepared ->
                                val handoff = DoctorLocalReportHandoff(offered.value.draftId, prepared)
                                cachedLocalReportHandoff = handoff
                            }
                        }
                        notifyLocalReport()
                        if (result is DoctorStoreResult.Error) deliver(command.subscription,
                            DoctorReportResult(DoctorReportOperation.PIN, failure = result.reason))
                    }
                }
            }
            is WriterCommand.PinLocalReport -> {
                val before = reports.snapshot()
                val result = if (performanceClearRequested.get()) DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                    else reports.pin(command.draftId)
                if (before != null && before.draftId == command.draftId && !before.reportOwned && reports.snapshot()?.reportOwned == true) {
                    before.sourcePrepared?.let { prepared ->
                        val handoff = DoctorLocalReportHandoff(before.draftId, prepared)
                        cachedLocalReportHandoff = handoff
                    }
                }
                notifyLocalReport()
                if (result is DoctorStoreResult.Error) deliver(command.subscription,
                    DoctorReportResult(DoctorReportOperation.PIN, failure = result.reason))
            }
            is WriterCommand.SaveLocalReport -> {
                val result = if (performanceClearRequested.get()) DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                    else reports.save(command.draftId, command.target)
                notifyLocalReport()
                if (result is DoctorStoreResult.Error) deliver(command.subscription,
                    DoctorReportResult(DoctorReportOperation.PIN, failure = result.reason))
            }
            is WriterCommand.DiscardLocalReport -> {
                val result = reports.discard(command.draftId)
                notifyLocalReport()
                if (result is DoctorStoreResult.Error) deliver(command.subscription,
                    DoctorReportResult(DoctorReportOperation.CANCEL, failure = result.reason))
            }
            is WriterCommand.RuntimeError -> prepareRuntimeReport(writer, reports, command.cause)
            is WriterCommand.Clear -> {
                cachedManualSave = null
                cachedLocalReportHandoff = null
                var doctorResult: DoctorStoreResult<Unit> = DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                var reportResult: DoctorStoreResult<Unit> = DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                var completed = false
                try {
                    combinedClearIntent.begin()
                    reportResult = reports.discard(reports.snapshot()?.draftId ?: 0L)
                    if (reportResult is DoctorStoreResult.Ok) reportResult = reports.discard(0L)
                    notifyLocalReport()
                    // Both stores are attempted even when the first reports a local failure.
                    doctorResult = try { writer.clear() } catch (_: Exception) {
                        DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR)
                    }
                    val performanceCleared = performanceWriter.clear()
                    if (doctorResult is DoctorStoreResult.Ok && reportResult is DoctorStoreResult.Ok && performanceCleared &&
                        command.serial == performanceClearSerial.get()) {
                        combinedClearIntent.complete()
                        completed = true
                    }
                } catch (_: Exception) { /* fixed pending/failure below; no loop escape */ }
                if (completed) {
                    // MAIN release and the follow-up writer activation preserve control ordering.
                    mainHandler.post {
                        if (command.serial == performanceClearSerial.get()) performanceClearRequested.set(false)
                        enqueue(WriterCommand.ResumeCleared(command.subscription, command.serial,
                            performanceControlSerial.get()))
                    }
                } else {
                    performanceWriter.markPendingClearFailure()
                    blockPerformanceCapture()
                    discardPendingDoctor()
                    val failure = if (reportResult is DoctorStoreResult.Error) reportResult
                        else if (doctorResult is DoctorStoreResult.Error) doctorResult
                        else DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                    deliver(command.subscription, DoctorUiOperation.CLEAR, failure)
                }
            }
            is WriterCommand.ResumeCleared -> {
                var result: DoctorStoreResult<Unit> = DoctorStoreResult.Ok(Unit)
                if (performanceClearRequested.get() || command.clearSerial != performanceClearSerial.get()) {
                    result = DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
                } else if (command.controlSerial == performanceControlSerial.get()) {
                    val state = writer.state()
                    if (state.enabled && !state.pendingClear && !state.interrupted) {
                        result = writer.enable()
                        if (result is DoctorStoreResult.Ok) performanceControlBlocked.set(false)
                    }
                }
                deliver(command.subscription, DoctorUiOperation.CLEAR, result)
            }
            is WriterCommand.PreparePerformance -> {
                drainPerformanceQueued(performanceWriter)
                performanceWriter.markBusy()
                cachePerformance(performanceWriter)
                val result = performanceWriter.prepare(performanceClearSerial.get(), performanceClearRequested.get())
                if (performanceWriter.collectionFailed) blockPerformanceCapture()
                deliverPerformance(command.callback, result)
            }
            is WriterCommand.SavePerformance -> {
                performanceWriter.markBusy()
                cachePerformance(performanceWriter)
                deliverPerformance(command.callback, performanceWriter.save(command.token, command.target,
                    performanceClearSerial.get(), performanceClearRequested.get()))
            }
            is WriterCommand.CancelPerformance -> deliverPerformance(command.callback,
                performanceWriter.cancel(command.token, performanceClearSerial.get(), performanceClearRequested.get()))
            is WriterCommand.Idle -> {
                try {
                    if (performanceClearRequested.get()) discardPendingDoctor()
                    else while (writer.pumpOneBatch() > 0) Unit
                    // A live producer cannot make this acknowledgment wait forever.
                    drainPerformanceQueued(performanceWriter)
                    cachePerformance(performanceWriter)
                    publish(writer.state(), force = true)
                } finally {
                    command.acknowledged.countDown()
                }
            }
        }
        performanceWriter.finishWriterOperation()
        cachePerformance(performanceWriter)
        publish(writer.state(), force = true)
    }

    private fun drainPerformanceQueued(writer: PerformanceRuntime) {
        for (ignored in 0 until PERFORMANCE_IDLE_BATCHES) {
            if (!drainPerformance(writer, force = true)) break
        }
    }

    private fun discardPendingDoctor(): Int {
        var count = 0
        var ordinary = 0L
        ring.discard {
            count++
            if (it.scope == DoctorInputScope.ORDINARY) ordinary++
        }
        if (count > 0) producer.recordDiscarded(ordinary, hasSequenceGap = true, resetEpoch = false)
        return count
    }

    private fun drainPerformance(writer: PerformanceRuntime, force: Boolean = false): Boolean {
        if (!performancePermitted.get() || performanceControlBlocked.get() || performanceClearRequested.get()) {
            cachePerformance(writer)
            return false
        }
        val resource = performanceResources.poll()?.takeIf(performanceResources::isCurrent)
        // A control barrier fixes all current queued data. A new resource reading also
        // joins the current partial batch instead of consuming another empty pair.
        val drained = performance.drainBatch(force = force || resource != null)
        // The same writer may retain a real process interval even when no key arrived in it.
        // This is an empty span batch, not a fabricated key/action or per-key resource cost.
        val batch = drained ?: resource?.let {
            val loss = performance.snapshot()
            InputPerformanceRecorder.Batch(it.lease.runGeneration, it.lease.mode, emptyList(), emptyList(),
                loss.dropped, loss.droppedEpisodes, loss.contendedDropped)
        }
        if (batch == null) { cachePerformance(writer); return false }
        if (!performancePermitted.get() || performanceControlBlocked.get() ||
            performanceClearRequested.get() || !performance.isCurrent(batch)) {
            cachePerformance(writer)
            return true
        }
        val resources = resource?.takeIf {
            performanceResources.isCurrent(it) && it.lease.runGeneration == batch.generation && it.lease.mode == batch.mode
        }?.let(::listOf) ?: emptyList()
        if (drained == null && resources.isEmpty()) {
            cachePerformance(writer)
            return true
        }
        writer.markBusy()
        cachePerformance(writer)
        if (!writer.append(batch, resources)) blockPerformanceCapture()
        cachePerformance(writer)
        return true
    }

    private fun blockPerformanceCapture() {
        performanceCollectionFailed.set(true)
        performanceControlBlocked.set(true)
        stopPerformance()
    }

    private fun cachePerformance(writer: PerformanceRuntime) {
        performanceCollectionFailed.set(writer.collectionFailed)
        cachedPerformance = writer.status(performance.snapshot(),
            performancePermitted.get() && !performanceControlBlocked.get(), performanceClearRequested.get())
    }

    private fun enqueue(command: WriterCommand) {
        commands.offer(command)
        signalWriter()
    }

    private fun signalWriter() {
        writerThread?.let(LockSupport::unpark)
    }

    private fun deliver(
        subscription: DoctorRuntimeSubscription?,
        operation: DoctorUiOperation,
        result: DoctorStoreResult<*>,
    ) {
        val uiResult = when (result) {
            is DoctorStoreResult.Ok -> DoctorUiResult(operation, true, null)
            is DoctorStoreResult.Error -> DoctorUiResult(operation, false, result.reason)
        }
        deliver(subscription, uiResult)
    }

    private fun deliver(
        subscription: DoctorRuntimeSubscription?,
        result: DoctorUiResult,
    ) {
        if (!result.success && result.operation in setOf(DoctorUiOperation.ENABLE, DoctorUiOperation.DISABLE,
                DoctorUiOperation.MARK, DoctorUiOperation.PREPARE) && DoctorLocalReportSession.isRuntimeFailure(result.failure)) {
            enqueue(WriterCommand.RuntimeError(DoctorLocalReportCause(DoctorLocalReportSource.STORE,
                result.failure, clock.wallUtcMs(), runtime.epoch)))
        }
        if (subscription != null) {
            mainHandler.post { subscription.deliverResult(result) }
        }
    }

    private fun notifyLocalReport() {
        val draft = localReportDraft()
        if (cachedLocalReportHandoff?.draftId != draft?.draftId) cachedLocalReportHandoff = null
        val handoff = cachedLocalReportHandoff?.replay(draft?.draftId)
        mainHandler.post {
            subscriptions.forEach { subscription ->
                handoff?.let(subscription::deliverReportResult)
                subscription.deliverLocalReport(draft)
            }
        }
    }

    private fun localReportActive(reports: DoctorLocalReportSession): Boolean = reports.snapshot()?.let {
        it.lastResult != DoctorLocalReportResult(DoctorLocalReportOperation.LOCAL_SAVE)
    } ?: false

    private fun prepareRuntimeReport(writer: DoctorWriterCore, reports: DoctorLocalReportSession,
        cause: DoctorLocalReportCause) {
        val offered = if (performanceClearRequested.get()) DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE)
            else reports.beginRuntime(cause)
        if (offered is DoctorStoreResult.Error) {
            val result = DoctorReportResult(DoctorReportOperation.PREPARE, failure = offered.reason)
            mainHandler.post { subscriptions.forEach { it.deliverReportResult(result) } }
            return
        }
        val draft = (offered as DoctorStoreResult.Ok<DoctorLocalReportDraft>).value
        notifyLocalReport()
        // Freeze the already published depth once; never chase newly arriving input.
        val depth = ring.depth.coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
        writer.pumpOneBatch(depth)
        val result = if (cause.epoch != writer.state().epoch) {
            DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH)
        } else writer.prepareReportExport(cause.errorAtMs, DoctorExportWindow(5L * 60 * 1000, 0L))
        val finished = reports.finishRuntimePreparation(draft.draftId, result)
        notifyLocalReport()
        if (finished is DoctorStoreResult.Error) {
            val failure = DoctorReportResult(DoctorReportOperation.PREPARE, failure = finished.reason)
            mainHandler.post { subscriptions.forEach { it.deliverReportResult(failure) } }
        }
    }

    private fun deliver(
        subscription: DoctorRuntimeSubscription?,
        result: DoctorReportResult,
    ) {
        if (subscription != null) {
            mainHandler.post { subscription.deliverReportResult(result) }
        }
    }

    private fun publish(state: DoctorWriterState, force: Boolean = false) {
        val combinedPending = performanceClearRequested.get()
        val explicitMode = benchmarkMode
        val unavailable = if (explicitMode == InputPerformanceRecorder.Mode.BENCHMARK_OFF) state.enabled
            else !state.collecting
        if (unavailable || state.pendingClear || state.interrupted || combinedPending ||
            (explicitMode != null && state.failure != null)) performancePermitted.set(false)
        val status = DoctorRuntimeStatus(
            enabled = state.enabled,
            collecting = state.collecting && producer.isCollecting && !combinedPending,
            interrupted = state.interrupted || combinedPending,
            pendingClear = state.pendingClear || combinedPending,
            epoch = state.epoch,
            failure = state.failure ?: if (combinedPending) DoctorStoreFailure.CLEAR_INCOMPLETE else null,
            rawBytes = state.rawBytes,
            tempBytes = state.tempBytes,
            sequenceGap = state.sequenceGap,
            ignoredLines = state.ignoredLines,
            dropped = metrics.droppedCount,
            oldestRetainedMs = state.oldestRetainedMs,
            newestRetainedMs = state.newestRetainedMs,
        )
        val now = clock.monotonicNs()
        if (!force && status == runtime && now - lastPublishedNs < PUBLISH_INTERVAL_NS) return
        runtime = status
        lastPublishedNs = now
        mainHandler.post {
            synchronizePerformanceState()
            subscriptions.forEach { it.deliverStatus(status) }
        }
    }

    private fun recordActiveStage(
        eventCode: DoctorEventCode,
        phase: DoctorEventPhase,
        handled: Boolean,
        resultCode: DoctorResultCode,
        durationUs: Long,
    ) {
        producer.recordStage(
            operationId = producer.activeOperationId,
            eventCode = eventCode,
            phase = phase,
            handled = handled,
            resultCode = resultCode,
            durationUs = durationUs,
        )
    }

    private fun ordinaryMetricsAllowed(): Boolean =
        ordinaryInputField &&
            (producer.isCollecting || performanceSampling.get())

    private fun Boolean.resultCode(): DoctorResultCode =
        if (this) DoctorResultCode.OK else DoctorResultCode.REJECTED

    private fun Boolean.toInt(): Int = if (this) 1 else 0

    private fun elapsedUs(startedNs: Long): Long =
        ((clock.monotonicNs() - startedNs) / 1_000L).coerceAtLeast(0L)

    private fun currentTimezoneOffsetMinutes(): Int =
        TimeZone.getDefault().getOffset(System.currentTimeMillis()) / 60_000

    private fun SecureRandom.positiveId(): Long {
        var value: Long
        do {
            value = nextLong() and Long.MAX_VALUE
        } while (value == 0L)
        return value
    }

    private fun DoctorStoreResult.Error.errorUi(operation: DoctorUiOperation): DoctorUiResult =
        DoctorUiResult(operation, false, reason)

    private fun initialStatus() =
        DoctorRuntimeStatus(
            enabled = false,
            collecting = false,
            interrupted = false,
            pendingClear = false,
            epoch = 0L,
            failure = null,
            rawBytes = 0L,
            tempBytes = 0L,
            sequenceGap = 0L,
            ignoredLines = 0L,
            dropped = 0L,
            oldestRetainedMs = null,
            newestRetainedMs = null,
        )

    private sealed interface WriterCommand {
        data class DismissManualSave(val handle: DoctorExportHandle) : WriterCommand
        data class CreateLocalReport(val handle: DoctorExportHandle, val subscription: DoctorRuntimeSubscription) : WriterCommand
        data class PinLocalReport(val draftId: Long, val subscription: DoctorRuntimeSubscription) : WriterCommand
        data class SaveLocalReport(val draftId: Long, val target: DoctorExportTarget,
            val subscription: DoctorRuntimeSubscription) : WriterCommand
        data class DiscardLocalReport(val draftId: Long, val subscription: DoctorRuntimeSubscription) : WriterCommand
        data class RuntimeError(val cause: DoctorLocalReportCause) : WriterCommand
        data class Enable(val subscription: DoctorRuntimeSubscription, val serial: Long) : WriterCommand
        data class Disable(val subscription: DoctorRuntimeSubscription) : WriterCommand
        data class Mark(
            val selectedIssueTimeMs: Long,
            val window: DoctorExportWindow,
            val subscription: DoctorRuntimeSubscription,
        ) : WriterCommand
        data class Prepare(val subscription: DoctorRuntimeSubscription) : WriterCommand
        data class Save(
            val handle: DoctorExportHandle,
            val target: DoctorExportTarget,
            val subscription: DoctorRuntimeSubscription,
        ) : WriterCommand
        data class Cancel(
            val handle: DoctorExportHandle,
            val subscription: DoctorRuntimeSubscription?,
        ) : WriterCommand
        data class Clear(val subscription: DoctorRuntimeSubscription, val serial: Long) : WriterCommand
        data class ResumeCleared(val subscription: DoctorRuntimeSubscription, val clearSerial: Long,
            val controlSerial: Long) : WriterCommand
        data class PreparePerformance(val callback: (PerformanceResult) -> Unit) : WriterCommand
        data class SavePerformance(val token: Long, val target: DoctorExportTarget,
            val callback: (PerformanceResult) -> Unit) : WriterCommand
        data class CancelPerformance(val token: Long, val callback: (PerformanceResult) -> Unit) : WriterCommand
        data class Idle(val acknowledged: CountDownLatch) : WriterCommand
    }

    companion object {
        private const val DOCTOR_DIRECTORY = "doctor"
        private const val PERFORMANCE_DIRECTORY = "performance"
        private const val PERFORMANCE_IDLE_BATCHES = 8
        private const val REPORT_DIRECTORY = "doctor-reports"
        private const val QUEUE_CAPACITY = 1024
        private const val HEALTH_INTERVAL_MS = 30_000L
        private const val IDLE_WAIT_NS = 50_000_000L
        private const val PUBLISH_INTERVAL_NS = 250_000_000L

        @Volatile private var instance: AndroidDoctorController? = null

        fun get(context: Context): AndroidDoctorController =
            instance ?: synchronized(this) {
                instance ?: AndroidDoctorController(context).also { instance = it }
            }
    }
}
