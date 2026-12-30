package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.ActivityManager
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.util.Log
import android.view.MotionEvent
import android.view.ViewGroup
import android.widget.FrameLayout
import com.hamanpaul.liukai.settings.SettingsActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class TouchDiagnosticsFrameworkTest : Instrumentation() {
    private var doctorProbe = false
    private var doctorActions = false
    private var doctorSafLifetime = false
    private var doctorStatus = false
    private var doctorUnit = false
    private var touchLifecycle = false
    private var frameworkReset = false
    private var performanceChain = false
    private var performanceChainDelay = false
    private var performanceMatrix = false
    private var performanceExportInput = false
    private var performanceStore = false
    private var performanceStoreCase: String? = null
    private var performanceRuntime = false
    private var performanceWriter = false
    private var performanceUi = false
    private var performanceUiState = false
    private var performanceUiErrors = false
    private var performanceUiStateErrors = false
    private var performanceUiLifecycleCase: String? = null
    private var performanceUiExport = false
    private var performanceUiDestroy = false
    private var performanceUnit = false
    private var performanceView = false
    private var performanceViewDelay = false
    private var performanceViewLifecycle = false
    private var performanceResourceWriter = false
    private var performanceViewAccessibility = false
    private var performanceViewAccessibilitySame = false
    private var performanceBenchmark = false
    private var performanceWriterPending = false
    private var performanceWriterRecovery = false
    private var analysisMode: String? = null
    private var analysisFixtureId: String? = null
    private var doctorExportRetry = false
    private var doctorLocalReport = false
    private var doctorControllerBoundaries = false
    private var doctorManualLocalReport = false
    private var settingsBoundaries = false
    private var decoderProbe = false

    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        doctorProbe = arguments?.getString("mode") == "doctor-p0"
        doctorActions = arguments?.getString("mode") == "doctor-actions"
        doctorSafLifetime = arguments?.getString("mode") == "doctor-saf-lifetime"
        doctorStatus = arguments?.getString("mode") == "doctor-status"
        doctorUnit = arguments?.getString("mode") == "doctor-unit"
        touchLifecycle = arguments?.getString("mode") == "touch-lifecycle"
        frameworkReset = arguments?.getString("mode") == "framework-reset"
        performanceChain = arguments?.getString("mode") == "performance-chain"
        performanceChainDelay = arguments?.getString("mode") == "performance-chain-delay"
        performanceMatrix = arguments?.getString("mode") == "performance-matrix"
        performanceExportInput = arguments?.getString("mode") == "performance-export-input"
        performanceStore = arguments?.getString("mode") == "performance-store"
        performanceStoreCase = arguments?.getString("case")
        performanceRuntime = arguments?.getString("mode") == "performance-runtime"
        performanceWriter = arguments?.getString("mode") == "performance-writer"
        performanceUi = arguments?.getString("mode") == "performance-ui"
        performanceUiState = arguments?.getString("mode") == "performance-ui-state"
        performanceUiErrors = arguments?.getString("mode") == "performance-ui-errors"
        performanceUiStateErrors = arguments?.getString("mode") == "performance-ui-state-errors"
        performanceUiLifecycleCase = when (arguments?.getString("mode")) {
            "performance-ui-return-foreign" -> "foreign"
            "performance-ui-return-expired" -> "expired"
            "performance-ui-save-rotation" -> "save-rotation"
            else -> null
        }
        performanceUiExport = arguments?.getString("mode") == "performance-ui-export"
        performanceUiDestroy = arguments?.getString("mode") == "performance-ui-destroy"
        performanceUnit = arguments?.getString("mode") == "performance-unit"
        performanceView = arguments?.getString("mode") == "performance-view"
        performanceViewDelay = arguments?.getString("mode") == "performance-view-delay"
        performanceViewLifecycle = arguments?.getString("mode") == "performance-view-lifecycle"
        performanceResourceWriter = arguments?.getString("mode") == "performance-resource-writer"
        performanceViewAccessibility = arguments?.getString("mode") == "performance-view-accessibility"
        performanceViewAccessibilitySame = arguments?.getString("mode") == "performance-view-accessibility-same"
        performanceBenchmark = arguments?.getString("mode") == "performance-benchmark"
        performanceWriterPending = arguments?.getString("mode") == "performance-writer-pending"
        performanceWriterRecovery = arguments?.getString("mode") == "performance-writer-recovery"
        analysisMode = arguments?.getString("mode")?.takeIf { it.startsWith("analysis-") }
        analysisFixtureId = arguments?.getString("analysisFixtureId")
        doctorExportRetry = arguments?.getString("mode") == "doctor-export-retry"
        doctorLocalReport = arguments?.getString("mode") == "doctor-local-report"
        doctorControllerBoundaries = arguments?.getString("mode") == "doctor-controller-boundaries"
        doctorManualLocalReport = arguments?.getString("mode") == "doctor-local-report-manual"
        settingsBoundaries = arguments?.getString("mode") == "settings-boundaries"
        decoderProbe = arguments?.getString("mode") == "decoder-a2"
        start()
    }

    override fun onStart() {
        super.onStart()
        try {
            removeOwnTasks()
            val message = if (decoderProbe) {
                DecoderDeviceProbe.run(targetContext)
            } else if (analysisMode != null) {
                AnalysisDeviceProbe.run(this, checkNotNull(analysisMode), analysisFixtureId)
            } else if (performanceUiLifecycleCase != null) {
                PerformanceUiLifecycleDeviceProbe.run(this, checkNotNull(performanceUiLifecycleCase))
            } else if (performanceRuntime) {
                PerformanceRuntimeDeviceProbe.run(this)
            } else if (performanceUiErrors) {
                PerformanceUiErrorDeviceProbe.run(this)
            } else if (performanceUiStateErrors) {
                PerformanceUiErrorDeviceProbe.runSavedStateErrors(this)
            } else if (performanceMatrix) {
                InputPerformanceMatrixDeviceProbe.run(this)
            } else if (performanceExportInput) {
                InputPerformanceMatrixDeviceProbe.run(this, blockedExport = true)
            } else if (performanceBenchmark) {
                InputPerformanceBenchmarkDeviceProbe.run(this)
            } else if (performanceViewAccessibilitySame) {
                InputPerformanceViewDeviceProbe.runAccessibility(this, sameKey = true)
            } else if (performanceViewAccessibility) {
                InputPerformanceViewDeviceProbe.runAccessibility(this)
            } else if (performanceResourceWriter) {
                InputPerformanceResourceWriterDeviceProbe.run(this)
            } else if (performanceViewDelay) {
                InputPerformanceViewDeviceProbe.run(this, slowControl = true)
            } else if (performanceViewLifecycle) {
                InputPerformanceViewDeviceProbe.runDrawLifecycle(this)
            } else if (performanceView) {
                InputPerformanceViewDeviceProbe.run(this)
            } else if (performanceUnit) {
                InputPerformanceUnitDeviceProbe.run()
            } else if (performanceUiDestroy) {
                InputPerformanceUiDeviceProbe.runExportLifecycle(this, destroyWhileChoosing = true)
            } else if (performanceUiExport) {
                InputPerformanceUiDeviceProbe.runExportLifecycle(this)
            } else if (performanceWriterRecovery) {
                InputPerformanceWriterDeviceProbe.recoverPendingClear(this)
            } else if (performanceWriterPending) {
                InputPerformanceWriterDeviceProbe.run(this, leavePendingClear = true)
            } else if (performanceUiState) {
                InputPerformanceUiDeviceProbe.runSavedStatePolicy(this)
            } else if (performanceUi) {
                InputPerformanceUiDeviceProbe.run(this)
            } else if (performanceWriter) {
                InputPerformanceWriterDeviceProbe.run(this)
            } else if (performanceStore) {
                InputPerformanceStoreDeviceProbe.run(this, performanceStoreCase)
            } else if (performanceChainDelay) {
                InputPerformanceDeviceProbe.run(this, delayedRead = true)
            } else if (performanceChain) {
                InputPerformanceDeviceProbe.run(this)
            } else if (touchLifecycle) {
                KeyTouchLifecycleDeviceProbe.run(this)
            } else if (frameworkReset) {
                exerciseFrameworkUnsetPressedCallback()
                "Framework callback trace verified."
            } else if (doctorManualLocalReport) {
                DoctorExportRetryDeviceProbe.run(this, acceptReport = true)
            } else if (doctorLocalReport) {
                DoctorLocalReportDeviceProbe.run(this)
            } else if (settingsBoundaries) {
                SettingsBoundaryDeviceProbe.run(this)
            } else if (doctorControllerBoundaries) {
                DoctorControllerBoundaryDeviceProbe.run(this) + " " + DoctorControllerRaceDeviceProbe.run(this)
            } else if (doctorExportRetry) {
                DoctorExportRetryDeviceProbe.run(this)
            } else if (doctorUnit) {
                DoctorUnitDeviceProbe.run()
            } else if (doctorStatus) {
                DoctorStatusDeviceProbe.run(this)
            } else if (doctorSafLifetime) {
                DoctorActionsDeviceProbe.runSafLifetime(this)
            } else if (doctorActions) {
                DoctorActionsDeviceProbe.run(this)
            } else if (doctorProbe) {
                DoctorProjectionDeviceProbe.run(targetContext) { action -> runOnMainSync(action) }
            } else {
                exerciseFrameworkUnsetPressedCallback()
                "Framework callback trace verified. " + KeyTouchLifecycleDeviceProbe.run(this) + " " + DoctorUnitDeviceProbe.run() + " " + DoctorActionsDeviceProbe.run(this) + " " + DoctorStatusDeviceProbe.run(this)
            }
            if (com.hamanpaul.liukai.BuildConfig.DEBUG) dumpCoverage()
            finish(Activity.RESULT_OK, Bundle().apply { putString("stream", message) })
        } catch (failure: Throwable) {
            // 失敗時選檔畫面可能還蓋在上面；不收掉會接著害下一個模式。
            runCatching { removeOwnTasks() }.exceptionOrNull()?.let(failure::addSuppressed)
            finish(
                Activity.RESULT_CANCELED,
                Bundle().apply {
                    putString("shortMsg", failure.message ?: failure.javaClass.name)
                    putString("stream", Log.getStackTraceString(failure))
                },
            )
        }
    }

    /**
     * 前一次執行失敗或逾時會留下工作，上面還可能蓋著系統的選檔畫面。這時只帶 NEW_TASK 的啟動
     * 只會把舊工作拉到前景、不建立設定頁，startActivitySync 會一直等下去。
     */
    private fun removeOwnTasks() {
        val manager = targetContext.getSystemService(ActivityManager::class.java)
        manager.appTasks.forEach { it.finishAndRemoveTask() }
        val deadline = SystemClock.uptimeMillis() + 10_000L
        while (manager.appTasks.isNotEmpty()) {
            requireCondition(SystemClock.uptimeMillis() < deadline, "stage=remove_own_tasks timed out")
            SystemClock.sleep(20)
        }
    }

    private fun exerciseFrameworkUnsetPressedCallback() {
        requireCondition(Looper.myLooper() != Looper.getMainLooper(), "stage=thread instrumentation body must not block main")
        val keyId = "framework-probe-" + SystemClock.uptimeMillis()
        stage(keyId, "verify_caller_format")
        val normalCaller = TouchDiagnostics.describeCaller(Throwable().stackTrace)
        val emptyStack = Throwable().apply { stackTrace = emptyArray() }.stackTrace
        requireCondition(normalCaller != "unknown" && normalCaller.contains("."), "run=$keyId normal stack was not formatted: $normalCaller")
        requireCondition(
            TouchDiagnostics.describeCaller(emptyStack) == "unknown",
            "run=$keyId empty stack fallback must be unknown",
        )

        stage(keyId, "launch_activity")
        // A failed earlier probe may leave a task behind; start an owned fresh fixture.
        val targetActivity = startActivitySync(
            Intent(targetContext, SettingsActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        )

        lateinit var keyFrame: FrameLayout
        val attached = CountDownLatch(1)
        val dispatched = CountDownLatch(1)
        val callbackPassed = CountDownLatch(1)
        stage(keyId, "attach_frame")
        runOnMainSync {
            requireCondition(Looper.myLooper() == Looper.getMainLooper(), "run=$keyId stage=attach must run on main")
            keyFrame = TouchDiagnostics.keyFrame(targetActivity, keyId)
            keyFrame.isClickable = true
            keyFrame.addOnAttachStateChangeListener(object : android.view.View.OnAttachStateChangeListener {
                override fun onViewAttachedToWindow(view: android.view.View) {
                    attached.countDown()
                }

                override fun onViewDetachedFromWindow(view: android.view.View) = Unit
            })
            targetActivity.addContentView(keyFrame, ViewGroup.LayoutParams(120, 120))
        }

        stage(keyId, "await_attach")
        requireCondition(attached.await(3000, TimeUnit.MILLISECONDS), "run=$keyId stage=await_attach timed out after 3000ms")
        stage(keyId, "dispatch_down_up_down")
        keyFrame.post {
            requireCondition(Looper.myLooper() == Looper.getMainLooper(), "run=$keyId stage=dispatch must run on main")
            requireCondition(keyFrame.isAttachedToWindow, "run=$keyId stage=dispatch frame is detached")

            // View posts UnsetPressedState on UP. Keeping DOWN / UP / DOWN in one main-loop turn
            // makes Android run its own callback while the second touch is active.
            val firstDown = SystemClock.uptimeMillis()
            dispatch(keyId, keyFrame, MotionEvent.ACTION_DOWN, firstDown, firstDown)
            dispatch(keyId, keyFrame, MotionEvent.ACTION_UP, firstDown, firstDown + 1)
            val secondDown = firstDown + 2
            dispatch(keyId, keyFrame, MotionEvent.ACTION_DOWN, secondDown, secondDown)
            dispatched.countDown()
            keyFrame.post { callbackPassed.countDown() }
        }

        requireCondition(dispatched.await(3000, TimeUnit.MILLISECONDS), "run=$keyId stage=dispatch timed out after 3000ms")
        stage(keyId, "await_framework_callback")
        requireCondition(callbackPassed.await(3000, TimeUnit.MILLISECONDS), "run=$keyId stage=await_callback timed out after 3000ms")
        stage(keyId, "exercise_in_dispatch_reset")
        runOnMainSync {
            val thirdDown = SystemClock.uptimeMillis()
            dispatch(keyId, keyFrame, MotionEvent.ACTION_DOWN, thirdDown, thirdDown)
            requireCondition(keyFrame.isPressed, "run=$keyId stage=move expected pressed state")
            dispatch(keyId, keyFrame, MotionEvent.ACTION_MOVE, thirdDown, thirdDown + 1, 160f)
            requireCondition(!keyFrame.isPressed, "run=$keyId stage=move should clear pressed state")
            dispatch(keyId, keyFrame, MotionEvent.ACTION_CANCEL, thirdDown, thirdDown + 2)
        }

        stage(keyId, "verify_trace")
        val traceFd = uiAutomation.executeShellCommand("logcat -d -s LiuKaiTouch:D")
        val allTrace = ParcelFileDescriptor.AutoCloseInputStream(traceFd).bufferedReader().use { it.readText() }
        val trace = allTrace.lineSequence().filter { it.contains("key=$keyId ") }.joinToString("\n")
        val callbackLine = trace.lineSequence().firstOrNull {
            it.contains("phase=key_pressed") &&
                it.contains("action=ACTION_DOWN") &&
                it.contains("from=true requested=false to=true") &&
                it.contains("source=android.view.View\$UnsetPressedState.run")
        }
        val inDispatchLine = trace.lineSequence().firstOrNull {
            it.contains("phase=key_pressed") &&
                it.contains("action=ACTION_MOVE") &&
                it.contains("source=direct")
        }
        requireCondition(
            callbackLine != null,
            "run=$keyId stage=verify_trace expected this key's ACTION_DOWN UnsetPressedState callback; trace was:\n$trace",
        )
        requireCondition(
            inDispatchLine != null,
            "run=$keyId stage=verify_trace expected this key's in-dispatch ACTION_MOVE reset; trace was:\n$trace",
        )

        stage(keyId, "finish_activity")
        runOnMainSync { targetActivity.finish() }
    }

    private fun dumpCoverage() {
        repeat(2) { attempt ->
            val dump = uiAutomation.executeShellCommand(
                "am broadcast -a com.hamanpaul.liukai.DUMP_COVERAGE " +
                    "-n com.hamanpaul.liukai/.debug.CoverageDumpReceiver"
            )
            val output = ParcelFileDescriptor.AutoCloseInputStream(dump).bufferedReader().use { it.readText() }
            requireCondition(
                output.contains("result=1") && output.contains("OK "),
                "stage=dump_coverage attempt=$attempt failed: $output",
            )
        }
    }

    private fun dispatch(
        keyId: String,
        keyFrame: FrameLayout,
        action: Int,
        downTime: Long,
        eventTime: Long,
        x: Float = 60f,
        y: Float = 60f,
    ) {
        val event = MotionEvent.obtain(downTime, eventTime, action, x, y, 0)
        try {
            requireCondition(keyFrame.dispatchTouchEvent(event), "run=$keyId stage=dispatch action=$action not handled")
        } finally {
            event.recycle()
        }
    }

    private fun stage(keyId: String, name: String) = Log.i(TAG, "run=$keyId stage=$name")

    private fun requireCondition(condition: Boolean, message: String) {
        if (!condition) throw AssertionError(message)
    }

    private companion object {
        const val TAG = "TouchDiagTest"
    }
}
