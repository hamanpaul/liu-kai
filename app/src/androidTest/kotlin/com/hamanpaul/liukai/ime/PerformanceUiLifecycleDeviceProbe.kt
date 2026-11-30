package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import android.os.SystemClock
import android.util.Log
import android.view.accessibility.AccessibilityNodeInfo
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.PerformanceResult
import com.hamanpaul.liukai.performance.PerformanceOperation
import com.hamanpaul.liukai.performance.InputPerformanceStore
import com.hamanpaul.liukai.settings.SettingsActivity
import java.io.ByteArrayInputStream
import java.io.OutputStream
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import java.util.zip.ZipInputStream
import org.json.JSONObject

/** Actual DocumentsUI return and rotation; saved-state aging/process markers are explicit fixtures. */
internal object PerformanceUiLifecycleDeviceProbe {
    private val ui = InputPerformanceUiDeviceProbe

    fun run(inst: Instrumentation, selectedCase: String): String {
        require(selectedCase in setOf("foreign", "expired", "save-rotation"))
        fun stage(value: String) { Log.i("PerformanceUiLifecycle", "case=$selectedCase stage=$value") }
        stage("start")
        val owner = AndroidDoctorController.get(inst.targetContext)
        stage("initial-writer-idle-start")
        check(owner.awaitWriterIdleForTest(10_000L))
        stage("initial-main-idle-start")
        inst.waitForIdleSync()
        stage("initial-idle-complete")
        val originalEnabled = owner.status().enabled
        val results = ArrayBlockingQueue<DoctorUiResult>(8)
        val observer = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        }
        val subscription = owner.subscribe(observer)
        stage("activity-launch-start")
        var activity = launch(inst)
        stage("activity-launch-complete")
        val application = activity.application
        val current = AtomicReference(activity)
        val target = AtomicReference<Activity?>(null)
        val stopped = AtomicBoolean(false)
        val savedChoosing = AtomicBoolean(false)
        val destroyed = AtomicBoolean(false)
        val destroyedWithoutFinishOrConfiguration = AtomicBoolean(false)
        val mutateNext = AtomicReference<String?>(null)
        val delivered = AtomicBoolean(false)
        val fixtureFailure = AtomicReference<Throwable?>(null)
        var token: Long? = null
        var doctorHandle: DoctorExportHandle? = null
        var blocker: BlockingTarget? = null
        val createdDocuments = mutableListOf<String>()
        val callbacks = object : Application.ActivityLifecycleCallbacks {
            override fun onActivityPreCreated(created: Activity, state: Bundle?) {
                if (created !is SettingsActivity) return
                val fixture = mutateNext.getAndSet(null) ?: return
                try {
                    val preview = checkNotNull(state?.getBundle("performance-export"))
                    check(preview.getBoolean("choosing"))
                    when (fixture) {
                        "foreign" -> preview.putString("process", "foreign-process-return-fixture")
                        "expired" -> preview.putLong("expires", SystemClock.elapsedRealtime() - 1L)
                        else -> error("unknown saved-state fixture")
                    }
                    delivered.set(true)
                } catch (failure: Throwable) { fixtureFailure.set(failure) }
            }
            override fun onActivityCreated(created: Activity, state: Bundle?) {
                if (created is SettingsActivity) current.set(created)
            }
            override fun onActivityStopped(stoppedActivity: Activity) {
                if (stoppedActivity === target.get()) stopped.set(true)
            }
            override fun onActivitySaveInstanceState(savedActivity: Activity, state: Bundle) {
                if (savedActivity === target.get()) {
                    savedChoosing.set(state.getBundle("performance-export")?.getBoolean("choosing") == true)
                }
            }
            override fun onActivityDestroyed(destroyedActivity: Activity) {
                if (destroyedActivity === target.get()) {
                    destroyedWithoutFinishOrConfiguration.set(!destroyedActivity.isFinishing && !destroyedActivity.isChangingConfigurations)
                    destroyed.set(true)
                }
            }
            override fun onActivityStarted(activity: Activity) = Unit
            override fun onActivityResumed(activity: Activity) = Unit
            override fun onActivityPaused(activity: Activity) = Unit
        }
        fun idle() {
            stage("writer-idle-start")
            check(owner.awaitWriterIdleForTest(10_000L))
            stage("main-idle-start")
            inst.waitForIdleSync()
            stage("idle-complete")
        }
        fun doctor(operation: DoctorUiOperation, action: () -> Unit): DoctorUiResult {
            ui.onMain(inst, action)
            val result = results.poll(10L, TimeUnit.SECONDS) ?: error("UI lifecycle writer result timed out")
            check(result.operation == operation && result.success) { "UI lifecycle writer operation failed: $result" }
            idle()
            return result
        }
        fun preview() {
            stage("preview-start")
            top(inst)
            ui.click(inst, "預覽效能匯出")
            ui.awaitText(inst, "效能 ZIP 預覽")
            val state = Bundle()
            ui.onMain(inst) { inst.callActivityOnSaveInstanceState(current.get(), state) }
            token = checkNotNull(state.getBundle("performance-export")).getLong("token")
            check(checkNotNull(token) > 0L)
            stage("preview-complete")
        }
        fun cancelKnownToken() {
            val held = token ?: return
            val canceled = ArrayBlockingQueue<PerformanceResult>(1)
            owner.cancelPerformanceExport(held) { canceled.offer(it) }
            val result = checkNotNull(canceled.poll(10L, TimeUnit.SECONDS))
            check(result.operation == PerformanceOperation.CANCEL &&
                (result.success || result.failure == InputPerformanceStore.Failure.STALE_SNAPSHOT))
            token = null
            idle()
            check(!owner.performanceStatus().prepared)
        }
        fun documentName(label: String) = "performance-lifecycle-$label-${SystemClock.uptimeMillis()}.zip"
            .also(createdDocuments::add)
        fun documentBytes(name: String): ByteArray {
            // API35 UiAutomationConnection uses Runtime.exec(command), not a shell parser.
            // Keep this one binary with one fixed-format, nonempty stdout response.
            stage("document-stat-start")
            val stat = String(ui.shellBytes(inst, "stat -c %F:%s /sdcard/Download/$name"), Charsets.US_ASCII).trim()
            stage("document-stat-complete")
            val fields = stat.split(':')
            check(fields.size == 2 && fields[0] in setOf("regular file", "regular empty file")) {
                "real DocumentsUI did not create a regular synthetic output"
            }
            check(fields[1].matches(Regex("[0-9]{1,8}"))) { "synthetic document size was not a bounded integer" }
            val size = checkNotNull(fields[1].toLongOrNull())
            check(size in 0L..16_777_216L) { "synthetic document exceeded the performance ZIP bound" }
            if (size == 0L) {
                stage("document-empty-verified")
                return byteArrayOf()
            }
            stage("document-cat-start")
            val bytes = ui.shellBytes(inst, "cat /sdcard/Download/$name")
            stage("document-cat-complete")
            check(bytes.size.toLong() == size) { "synthetic document read did not match its exact stat size" }
            return bytes
        }
        try {
            stage("setup-start")
            ui.onMain(inst) { application.registerActivityLifecycleCallbacks(callbacks) }
            doctor(DoctorUiOperation.DISABLE) { owner.setEnabled(false, subscription) }
            doctor(DoctorUiOperation.CLEAR) { owner.clear(subscription) }
            stage("setup-complete")

            if (selectedCase != "save-rotation") {
                val fixture = selectedCase
                preview()
                val caller = current.get()
                target.set(caller)
                stopped.set(false); savedChoosing.set(false); destroyed.set(false)
                destroyedWithoutFinishOrConfiguration.set(false); delivered.set(false)
                ui.click(inst, "選擇儲存位置")
                stage("picker-opening")
                ui.awaitPicker(inst)
                stage("picker-open")
                ui.awaitCondition("picker caller did not stop with its reviewed choosing state") {
                    stopped.get() && savedChoosing.get()
                }
                stage("caller-stopped-and-saved")
                mutateNext.set(fixture)
                stage("release-instance-start")
                ui.awaitCondition("system did not accept releaseInstance behind DocumentsUI") {
                    check(isPicker(inst))
                    ui.onMain(inst) { caller.releaseInstance() }
                }
                ui.awaitCondition("exact picker caller was not destroyed") { destroyed.get() }
                check(destroyedWithoutFinishOrConfiguration.get() && isPicker(inst))
                stage("caller-destroyed")
                val name = documentName(fixture)
                stage("provider-save-start")
                ui.saveInDownloads(inst, name)
                stage("provider-save-clicked")
                ui.awaitButton(inst, "預覽效能匯出")
                inst.waitForIdleSync()
                stage("provider-returned")
                fixtureFailure.getAndSet(null)?.let { throw it }
                check(delivered.get() && current.get() !== caller) { "saved-state return fixture was not delivered to a new caller" }
                val expected = if (fixture == "foreign") "效能預覽已失效，請重新建立。" else "效能預覽已逾期，請重新建立。"
                ui.awaitText(inst, expected)
                stage("return-rejection-visible")
                check(documentBytes(name).isEmpty()) { "invalid or expired saved preview wrote its old pinned ZIP" }
                stage("empty-created-document-verified")
                val after = Bundle()
                ui.onMain(inst) { inst.callActivityOnSaveInstanceState(current.get(), after) }
                check(after.getBundle("performance-export") == null) { "invalid picker return retained a handle for resend" }
                cancelKnownToken()
                stage("invalid-return-token-cleaned")
            }

            if (selectedCase == "save-rotation") {
                // A genuine v1 copy blocks the same permanent writer without replacing the reviewed
                // performance token. The real SAF result queues SAVE, then rotation crosses that state.
                target.set(null)
                preview()
                val reviewedToken = checkNotNull(token)
                stage("v1-mark-start")
                doctor(DoctorUiOperation.MARK) { owner.markIssue(System.currentTimeMillis(), subscription) }
                stage("v1-mark-complete")
                val v1 = doctor(DoctorUiOperation.PREPARE) { owner.prepareExport(subscription) }
                stage("v1-prepare-complete")
                doctorHandle = checkNotNull(v1.export).handle
                val blocked = BlockingTarget().also { blocker = it }
                owner.saveExport(checkNotNull(doctorHandle), blocked, subscription)
                check(blocked.entered.await(10L, TimeUnit.SECONDS))
                stage("v1-copy-blocked")
                ui.click(inst, "選擇儲存位置")
                ui.awaitPicker(inst)
                stage("picker-open")
                val name = documentName("save-rotation")
                stage("provider-save-start")
                ui.saveInDownloads(inst, name)
                stage("provider-save-clicked")
                ui.awaitText(inst, "效能操作處理中…")
                stage("queued-save-visible")
                val before = Bundle()
                val caller = current.get()
                ui.onMain(inst) { inst.callActivityOnSaveInstanceState(caller, before) }
                val pendingSave = checkNotNull(before.getBundle("performance-export"))
                check(pendingSave.getLong("token") == reviewedToken && pendingSave.getString("operation") == "SAVE" &&
                    !pendingSave.getBoolean("choosing")) { "real SAF return did not queue the reviewed SAVE" }
                stage("save-state-confirmed")
                val monitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
                try {
                    stage("rotation-start")
                    ui.onMain(inst) { caller.recreate() }
                    activity = monitor.waitForActivityWithTimeout(10_000L) ?: error("pending SAVE rotation timed out")
                } finally { inst.removeMonitor(monitor) }
                stage("rotation-created")
                ui.awaitText(inst, "上次效能操作的結果尚未確認；不會自動重送，請重新檢視。")
                stage("restored-uncertainty-visible")
                check(current.get() !== caller && ui.currentNodes(inst).none { it.text?.toString() == "效能 ZIP 預覽" })
                val after = Bundle()
                ui.onMain(inst) { inst.callActivityOnSaveInstanceState(current.get(), after) }
                check(after.getBundle("performance-export")?.getLong("token") == reviewedToken)
                blocked.release.countDown()
                stage("v1-copy-released")
                val completedV1 = results.poll(10L, TimeUnit.SECONDS) ?: error("v1 blocking copy did not complete")
                check(completedV1.operation == DoctorUiOperation.SAVE && completedV1.success && blocked.closed)
                stage("v1-copy-complete")
                doctorHandle = null
                idle(); idle()
                check(!owner.performanceStatus().prepared) { "restored pending SAVE automatically prepared or retained a new snapshot" }
                ui.awaitText(inst, "上次效能操作的結果尚未確認；不會自動重送，請重新檢視。")
                val data = documentBytes(name)
                check(data.isNotEmpty()) { "queued real SAF SAVE did not write its reviewed ZIP" }
                var manifest: JSONObject? = null
                ZipInputStream(ByteArrayInputStream(data)).use { zip ->
                    while (true) {
                        val entry = zip.nextEntry ?: break
                        if (entry.name == "manifest.json") manifest = JSONObject(String(zip.readBytes(), Charsets.UTF_8))
                        zip.closeEntry()
                    }
                }
                check(manifest?.getString("format") == "liukai-android-performance-export")
                stage("queued-performance-zip-verified")
                token = null
                preview()
                ui.click(inst, "取消")
                idle()
                check(!owner.performanceStatus().prepared)
                token = null
                stage("new-preview-recovery-complete")
            }
            stage("case-complete")
            return "Performance UI lifecycle edge verified: $selectedCase; real picker/rotation with explicit saved-state compatibility fixtures, not real TTL wait/process death."
        } finally {
            stage("cleanup-start")
            blocker?.release?.countDown()
            stage("cleanup-blocker-released")
            try {
                doctor(if (originalEnabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                    owner.setEnabled(originalEnabled, subscription)
                }
                stage("cleanup-consent-restored")
            } finally {
                try {
                    cancelKnownToken()
                    stage("cleanup-performance-token-cleared")
                    doctorHandle?.let { owner.cancelExport(it, null) }
                    ui.onMain(inst) {
                        application.unregisterActivityLifecycleCallbacks(callbacks)
                        current.get().finish()
                    }
                    stage("cleanup-activity-finished")
                    createdDocuments.forEach { ui.shellBytes(inst, "rm -f /sdcard/Download/$it") }
                    stage("cleanup-documents-removed")
                    idle()
                } finally {
                    subscription.detach()
                    observer.hashCode()
                    stage("cleanup-complete")
                }
            }
        }
    }

    private fun launch(inst: Instrumentation): Activity = inst.startActivitySync(
        Intent(inst.targetContext, SettingsActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
    ).also { inst.waitForIdleSync() }

    private fun top(inst: Instrumentation) {
        repeat(12) {
            val scroll = ui.currentNodes(inst).firstOrNull { it.isVisibleToUser && it.isScrollable }
            if (scroll?.performAction(AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD) != true) return
            SystemClock.sleep(100L)
        }
    }

    private fun isPicker(inst: Instrumentation) =
        inst.uiAutomation.rootInActiveWindow?.packageName?.toString()?.endsWith(".documentsui") == true

    private class BlockingTarget : DoctorExportTarget {
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        @Volatile var closed = false
        private val first = AtomicBoolean(true)
        override fun validate() = true
        override fun open(): OutputStream = object : OutputStream() {
            override fun write(value: Int) = beforeWrite()
            override fun write(bytes: ByteArray, offset: Int, count: Int) = beforeWrite()
            override fun close() { closed = true }
        }
        private fun beforeWrite() {
            if (first.compareAndSet(true, false)) {
                entered.countDown()
                check(release.await(30L, TimeUnit.SECONDS)) { "pending SAVE rotation did not release the writer" }
            }
        }
        override fun discard() = Unit
    }
}
