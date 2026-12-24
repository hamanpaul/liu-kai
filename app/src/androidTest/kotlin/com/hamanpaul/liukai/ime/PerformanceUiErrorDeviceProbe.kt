package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.Application
import android.app.Instrumentation
import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.SystemClock
import android.view.accessibility.AccessibilityNodeInfo
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.PerformanceOperation
import com.hamanpaul.liukai.performance.PerformanceResult
import com.hamanpaul.liukai.settings.SettingsActivity
import java.io.File
import java.io.OutputStream
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/** Public Settings/Activity launch boundaries and real writer errors; no invented runtime status. */
internal object PerformanceUiErrorDeviceProbe {
    private val ui = InputPerformanceUiDeviceProbe

    fun run(inst: Instrumentation): String {
        val owner = AndroidDoctorController.get(inst.targetContext)
        check(owner.awaitWriterIdleForTest(10_000L))
        inst.waitForIdleSync()
        val originalEnabled = owner.status().enabled
        val controls = ArrayBlockingQueue<DoctorUiResult>(4)
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { controls.offer(result) }
        }
        val subscription = owner.subscribe(listener)
        var activity: Activity? = null
        var blocked: BlockingTarget? = null
        var token: Long? = null
        fun idle() {
            check(owner.awaitWriterIdleForTest(10_000L))
            inst.waitForIdleSync()
        }
        fun control(operation: DoctorUiOperation, action: () -> Unit) {
            ui.onMain(inst, action)
            val result = controls.poll(10L, TimeUnit.SECONDS) ?: error("UI error control timed out")
            check(result.operation == operation && result.success)
            idle()
        }
        fun performance(action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
            val results = ArrayBlockingQueue<PerformanceResult>(1)
            action { results.offer(it) }
            return results.poll(10L, TimeUnit.SECONDS) ?: error("UI error writer callback timed out")
        }
        fun preview() {
            top(inst)
            ui.click(inst, "預覽效能匯出")
            ui.awaitText(inst, "效能 ZIP 預覽")
        }
        fun emptyPreview() {
            // The preview body is one formatted, multiline TextView. Only this known phrase
            // is a substring oracle; standalone error/result labels remain exact matches.
            ui.awaitCondition("empty preview did not disclose its zero retained samples") {
                ui.currentNodes(inst).any {
                    it.isVisibleToUser && it.text?.toString()?.contains("目前沒有已保存的效能樣本。") == true
                }
            }
            val state = owner.performanceStatus()
            check(state.prepared && state.summary.fileCount == 0 && state.summary.rawBytes == 0L &&
                state.summary.sampleCount == 0L && !owner.status().enabled) {
                "empty preview UI disagreed with the real cleared/OFF writer summary"
            }
        }
        fun released() {
            idle()
            check(!owner.performanceStatus().prepared) { "failed UI operation retained a snapshot" }
        }
        try {
            control(DoctorUiOperation.DISABLE) { owner.setEnabled(false, subscription) }
            control(DoctorUiOperation.CLEAR) { owner.clear(subscription) }
            activity = launch(inst)
            preview()
            emptyPreview()
            ui.click(inst, "取消")
            ui.awaitText(inst, "已取消效能匯出，既有記錄仍保留。")
            released()

            // These are public Instrumentation launch-boundary fixtures, not real provider tests.
            for (emptyIntent in listOf(false, true)) {
                preview()
                val monitor = createDocumentMonitor {
                    Instrumentation.ActivityResult(Activity.RESULT_OK, if (emptyIntent) Intent() else null)
                }
                inst.addMonitor(monitor)
                try {
                    ui.click(inst, "選擇儲存位置")
                    ui.awaitText(inst, "未取得有效儲存位置，請重新建立效能預覽。")
                    check(monitor.hits == 1) { "null-URI result did not cross the real Activity launch boundary" }
                    released()
                } finally { inst.removeMonitor(monitor) }
            }

            preview()
            val invalid = createDocumentMonitor {
                Instrumentation.ActivityResult(Activity.RESULT_OK, Intent().setData(Uri.parse("file:///invalid-performance.zip")))
            }
            inst.addMonitor(invalid)
            try {
                ui.click(inst, "選擇儲存位置")
                ui.awaitText(inst, "效能資料格式不正確，操作未完成。")
                check(invalid.hits == 1)
                released()
            } finally { inst.removeMonitor(invalid) }

            preview()
            val missingLaunchObserved = AtomicBoolean(false)
            val missing = createDocumentMonitor {
                missingLaunchObserved.set(true)
                throw ActivityNotFoundException("synthetic absent document activity")
            }
            inst.addMonitor(missing)
            try {
                ui.click(inst, "選擇儲存位置")
                ui.awaitText(inst, "無法開啟儲存位置，請重試。")
                // A thrown launch failure exits Instrumentation before its hit counter increments.
                check(missingLaunchObserved.get())
                released()
            } finally { inst.removeMonitor(missing) }

            // Real app-private read failure: exact owned filenames, deliberately corrupt bytes.
            val directory = File(inst.targetContext.filesDir, "performance")
            val base = "input-performance-00000000000000000000000000000000"
            check(directory.isDirectory)
            File(directory, "$base-spans.json").writeText("not-json")
            File(directory, "$base-context.json").writeText("not-json")
            top(inst)
            ui.click(inst, "預覽效能匯出")
            ui.awaitText(inst, "效能記錄已損毀，請清除診斷記錄後重試。")
            released()
            top(inst)
            ui.click(inst, "清除診斷記錄")
            ui.click(inst, "清除")
            ui.awaitText(inst, "診斷記錄已清除。")
            idle()
            check(owner.performanceStatus().failure == null && owner.performanceStatus().summary.fileCount == 0)
            preview()
            emptyPreview()
            ui.click(inst, "取消")
            released()

            // Queue a real UI PREPARE behind a real blocked writer, then finish its caller.
            val a = performance(owner::preparePerformanceExport)
            check(a.success)
            token = checkNotNull(a.prepared).token
            val target = BlockingTarget().also { blocked = it }
            val saved = ArrayBlockingQueue<PerformanceResult>(1)
            owner.savePerformanceExport(checkNotNull(token), target) { saved.offer(it) }
            check(target.entered.await(10L, TimeUnit.SECONDS))
            top(inst)
            ui.click(inst, "預覽效能匯出")
            ui.awaitText(inst, "效能操作處理中…")
            val caller = checkNotNull(activity)
            ui.onMain(inst) { caller.finish() }
            ui.awaitCondition("pending PREPARE caller was not destroyed") { caller.isDestroyed }
            target.release.countDown()
            check(saved.poll(10L, TimeUnit.SECONDS)?.let { it.operation == PerformanceOperation.SAVE && it.success } == true)
            token = null
            // The first barrier completes PREPARE; main delivery queues cancellation, the next
            // barrier acknowledges it. Neither stale cached false nor old SAVE can pass this.
            idle()
            idle()
            check(!owner.performanceStatus().prepared) { "late PREPARE pinned a dead caller's snapshot" }
            activity = launch(inst)
            preview()
            ui.click(inst, "取消")
            released()
            return "Performance UI public launch errors/empty preview/corrupt-read clear recovery/dead-caller PREPARE verified: 7 cases; no real provider claim."
        } finally {
            blocked?.release?.countDown()
            try {
                control(if (originalEnabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                    owner.setEnabled(originalEnabled, subscription)
                }
            } finally {
                try {
                    token?.let { held -> performance { owner.cancelPerformanceExport(held, it) } }
                    ui.onMain(inst) { activity?.finish() }
                    inst.waitForIdleSync()
                } finally {
                    subscription.detach()
                    // Keep the weak subscription's observer strongly reachable through cleanup.
                    listener.hashCode()
                }
            }
        }
    }

    /** Malformed public saved-state bundles are explicit compatibility fixtures, not process death. */
    fun runSavedStateErrors(inst: Instrumentation): String {
        val owner = AndroidDoctorController.get(inst.targetContext)
        check(owner.awaitWriterIdleForTest(10_000L))
        inst.waitForIdleSync()
        var activity = launch(inst)
        val application = activity.application
        data class Corruption(
            val label: String,
            val expected: String = "效能預覽已失效，請重新建立。",
            val expired: Boolean = false,
            val change: (Bundle) -> Unit,
        )
        fun file(change: (Bundle) -> Unit) = { state: Bundle ->
            val item = Bundle().apply {
                putString("name", "input-performance-00000000000000000000000000000000-spans.json")
                putString("sha256", "0".repeat(64)); putLong("size", 0L)
                change(this)
            }
            state.putParcelableArrayList("files", arrayListOf(item))
        }
        val cases = listOf(
            Corruption("unsupported-version") { it.putInt("version", 2) },
            Corruption("invalid-token") { it.putLong("token", 0L) },
            Corruption("invalid-expiry") { it.putLong("expires", 0L) },
            Corruption("missing-file-list") { it.remove("files") },
            Corruption("too-many-files") { state -> state.putParcelableArrayList("files", ArrayList((0..128).map { Bundle() })) },
            Corruption("missing-file-name", change = file { it.remove("name") }),
            Corruption("missing-file-hash", change = file { it.remove("sha256") }),
            Corruption("empty-file-name", change = file { it.putString("name", "") }),
            Corruption("long-file-name", change = file { it.putString("name", "a".repeat(129)) }),
            Corruption("path-file-name", change = file { it.putString("name", "../outside.json") }),
            Corruption("backslash-file-name", change = file { it.putString("name", "..\\outside.json") }),
            Corruption("negative-file-size", change = file { it.putLong("size", -1L) }),
            Corruption("invalid-file-hash", change = file { it.putString("sha256", "invalid") }),
            Corruption("negative-summary") { it.putLong("samples", -1L) },
            Corruption("file-count-mismatch") { it.putInt("count", it.getInt("count") + 1) },
            Corruption("byte-count-mismatch") { it.putLong("bytes", it.getLong("bytes") + 1L) },
            Corruption("restored-expired-handle", "效能預覽已逾期，請重新建立。", expired = true) {
                it.putLong("expires", (SystemClock.elapsedRealtime() - 1L).coerceAtLeast(1L))
            },
        )
        val pending = AtomicReference<Corruption?>(null)
        val delivered = AtomicBoolean(false)
        val callbackFailure = AtomicReference<Throwable?>(null)
        val callbacks = object : Application.ActivityLifecycleCallbacks {
            override fun onActivityPreCreated(created: Activity, state: Bundle?) {
                if (created !is SettingsActivity) return
                val fixture = pending.getAndSet(null) ?: return
                val saved = state?.getBundle("performance-export") ?: return
                try { fixture.change(saved); delivered.set(true) }
                catch (failure: Throwable) { callbackFailure.set(failure) }
            }
            override fun onActivityCreated(activity: Activity, state: Bundle?) = Unit
            override fun onActivityStarted(activity: Activity) = Unit
            override fun onActivityResumed(activity: Activity) = Unit
            override fun onActivityPaused(activity: Activity) = Unit
            override fun onActivityStopped(activity: Activity) = Unit
            override fun onActivitySaveInstanceState(activity: Activity, state: Bundle) = Unit
            override fun onActivityDestroyed(activity: Activity) = Unit
        }
        var token: Long? = null
        try {
            ui.onMain(inst) { application.registerActivityLifecycleCallbacks(callbacks) }
            for (fixture in cases) {
                top(inst)
                ui.click(inst, "預覽效能匯出")
                ui.awaitText(inst, "效能 ZIP 預覽")
                val saved = Bundle()
                ui.onMain(inst) { inst.callActivityOnSaveInstanceState(activity, saved) }
                token = checkNotNull(saved.getBundle("performance-export")).getLong("token")
                delivered.set(false)
                pending.set(fixture)
                val monitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
                try {
                    ui.onMain(inst) { activity.recreate() }
                    activity = monitor.waitForActivityWithTimeout(10_000L)
                        ?: error("saved-state recreation timed out: ${fixture.label}")
                } finally { inst.removeMonitor(monitor) }
                inst.waitForIdleSync()
                callbackFailure.getAndSet(null)?.let { throw it }
                check(delivered.get()) { "saved-state fixture did not cross Activity create: ${fixture.label}" }
                check(ui.currentNodes(inst).none { it.text?.toString() == "效能 ZIP 預覽" }) {
                    "malformed saved preview reopened: ${fixture.label}"
                }
                ui.awaitText(inst, fixture.expected)
                val after = Bundle()
                ui.onMain(inst) { inst.callActivityOnSaveInstanceState(activity, after) }
                check(after.getBundle("performance-export") == null) { "malformed handle retained for resend: ${fixture.label}" }
                if (!fixture.expired) {
                    val canceled = ArrayBlockingQueue<PerformanceResult>(1)
                    owner.cancelPerformanceExport(checkNotNull(token)) { canceled.offer(it) }
                    check(canceled.poll(10L, TimeUnit.SECONDS)?.success == true)
                }
                token = null
                check(owner.awaitWriterIdleForTest(10_000L))
                inst.waitForIdleSync()
                check(!owner.performanceStatus().prepared) { "saved-state rejection retained snapshot: ${fixture.label}" }
            }
            return "Performance UI malformed/expired public saved-state rejection verified: 17 compatibility cases; no real TTL-wait or process-death claim."
        } finally {
            ui.onMain(inst) {
                application.unregisterActivityLifecycleCallbacks(callbacks)
                activity.finish()
            }
            token?.let { owner.cancelPerformanceExport(it) {} }
            check(owner.awaitWriterIdleForTest(10_000L))
            inst.waitForIdleSync()
        }
    }

    private fun launch(inst: Instrumentation): Activity = inst.startActivitySync(
        Intent(inst.targetContext, SettingsActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
    ).also { inst.waitForIdleSync() }

    private fun top(inst: Instrumentation) {
        repeat(12) {
            val scroll = ui.currentNodes(inst).firstOrNull { it.isScrollable && it.isVisibleToUser }
            if (scroll?.performAction(AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD) != true) return
        }
    }

    internal fun createDocumentMonitor(result: () -> Instrumentation.ActivityResult): Instrumentation.ActivityMonitor =
        object : Instrumentation.ActivityMonitor() {
            override fun onStartActivity(intent: Intent): Instrumentation.ActivityResult? =
                if (intent.action == Intent.ACTION_CREATE_DOCUMENT) result() else null
        }

    private class BlockingTarget : DoctorExportTarget {
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        private val first = AtomicBoolean(true)
        override fun validate() = true
        override fun open(): OutputStream = object : OutputStream() {
            override fun write(value: Int) = beforeWrite()
            override fun write(bytes: ByteArray, offset: Int, length: Int) = beforeWrite()
        }
        private fun beforeWrite() {
            if (first.compareAndSet(true, false)) {
                entered.countDown()
                check(release.await(15L, TimeUnit.SECONDS)) { "late-caller blocked writer was not released" }
            }
        }
        override fun discard() = Unit
    }
}
