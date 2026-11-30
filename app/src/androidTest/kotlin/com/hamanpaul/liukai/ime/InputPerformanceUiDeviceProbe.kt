package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.Application
import android.app.Instrumentation
import android.content.Intent
import android.os.Bundle
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.system.Os
import android.text.InputType
import android.view.accessibility.AccessibilityNodeInfo
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.settings.SettingsActivity
import java.io.ByteArrayInputStream
import java.io.File
import java.security.MessageDigest
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import java.util.zip.ZipInputStream
import org.json.JSONObject

/** Actual SettingsActivity/accessibility entry; no production Section type or private field access. */
internal object InputPerformanceUiDeviceProbe {
    fun run(instrumentation: Instrumentation): String {
        val activity = instrumentation.startActivitySync(
            Intent(instrumentation.targetContext, SettingsActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
        )
        try {
            instrumentation.waitForIdleSync()
            // First semantic RED is the missing public feature entry, not a new class/compiler error.
            awaitButton(instrumentation, "預覽效能匯出")
            val summary = awaitButton(instrumentation, "檢視效能摘要")
            check(summary.performAction(AccessibilityNodeInfo.ACTION_CLICK)) {
                "performance summary button rejected its accessibility click"
            }
            awaitText(instrumentation, "本機效能摘要")
            val close = awaitButton(instrumentation, "關閉")
            check(close.performAction(AccessibilityNodeInfo.ACTION_CLICK)) {
                "performance summary dialog did not close"
            }
            awaitButton(instrumentation, "預覽效能匯出")
            return "Input performance settings entry and summary verified."
        } finally {
            var failure: Throwable? = null
            instrumentation.runOnMainSync {
                try { activity.finish() } catch (caught: Throwable) { failure = caught }
            }
            failure?.let { throw it }
            instrumentation.waitForIdleSync()
        }
    }

    /** Real Activity recreation boundary; a foreign saved process is simulated, not a process kill. */
    fun runSavedStatePolicy(instrumentation: Instrumentation): String {
        var activity = instrumentation.startActivitySync(
            Intent(instrumentation.targetContext, SettingsActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
        )
        val application = activity.application
        val controller = AndroidDoctorController.get(instrumentation.targetContext)
        var foreignStateDelivered = false
        var rejectForeignProcess = false
        val callbacks = object : Application.ActivityLifecycleCallbacks {
            override fun onActivityPreCreated(created: Activity, state: Bundle?) {
                if (rejectForeignProcess && created is SettingsActivity) {
                    state?.getBundle("performance-export")?.putString("process", "foreign-process-fixture")
                    foreignStateDelivered = state?.getBundle("performance-export") != null
                }
            }
            override fun onActivityCreated(activity: Activity, state: Bundle?) = Unit
            override fun onActivityStarted(activity: Activity) = Unit
            override fun onActivityResumed(activity: Activity) = Unit
            override fun onActivityPaused(activity: Activity) = Unit
            override fun onActivityStopped(activity: Activity) = Unit
            override fun onActivitySaveInstanceState(activity: Activity, state: Bundle) = Unit
            override fun onActivityDestroyed(activity: Activity) = Unit
        }
        var retainedToken: Long? = null
        fun savePreview(): Bundle = Bundle().also { state ->
            onMain(instrumentation) { instrumentation.callActivityOnSaveInstanceState(activity, state) }
        }.getBundle("performance-export") ?: throw AssertionError("actual Activity did not save its prepared preview")
        fun recreate(): Activity {
            val monitor = instrumentation.addMonitor(SettingsActivity::class.java.name, null, false)
            try {
                onMain(instrumentation) { activity.recreate() }
                return monitor.waitForActivityWithTimeout(10_000L)
                    ?: throw AssertionError("actual SettingsActivity recreation timed out")
            } finally { instrumentation.removeMonitor(monitor) }
        }
        try {
            onMain(instrumentation) { application.registerActivityLifecycleCallbacks(callbacks) }
            click(instrumentation, "預覽效能匯出")
            awaitText(instrumentation, "效能 ZIP 預覽")
            val first = savePreview()
            retainedToken = first.getLong("token")
            check(retainedToken!! > 0L) { "saved preview did not contain a valid token" }

            activity = recreate()
            awaitText(instrumentation, "效能 ZIP 預覽")
            val sameProcess = savePreview()
            check(sameProcess.getLong("token") == retainedToken) { "rotation replaced the reviewed snapshot token" }

            rejectForeignProcess = true
            activity = recreate()
            instrumentation.waitForIdleSync()
            check(foreignStateDelivered) { "foreign-state fixture did not reach the real Activity create boundary" }
            check(currentNodes(instrumentation).none { it.text?.toString() == "效能 ZIP 預覽" }) {
                "foreign-process snapshot automatically reopened"
            }
            awaitText(instrumentation, "效能預覽已失效，請重新建立。")
            awaitButton(instrumentation, "預覽效能匯出")
            val rejected = Bundle()
            onMain(instrumentation) { instrumentation.callActivityOnSaveInstanceState(activity, rejected) }
            check(rejected.getBundle("performance-export") == null) { "foreign-process handle was retained for resend" }
            return "Performance saved-state policy: same-process rotation retained; foreign-process state rejected. No real process-death claim."
        } finally {
            onMain(instrumentation) {
                application.unregisterActivityLifecycleCallbacks(callbacks)
                activity.finish()
            }
            retainedToken?.let { controller.cancelPerformanceExport(it) {} }
            instrumentation.waitForIdleSync()
        }
    }

    /** Real Settings/SAF export boundary. Numeric seeding is a Controller component fixture. */
    fun runExportLifecycle(inst: Instrumentation, destroyWhileChoosing: Boolean = false): String {
        val controller = AndroidDoctorController.get(inst.targetContext)
        check(controller.awaitWriterIdleForTest(10_000L)) { "UI initial writer state timed out" }
        inst.waitForIdleSync()
        val wasEnabled = controller.status().enabled
        val doctorResults = LinkedBlockingQueue<DoctorUiResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { doctorResults.offer(result) }
        }
        val subscription = controller.subscribe(listener)
        val directory = File(inst.targetContext.filesDir, "performance")
        val ordinary = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
        val exportName = "liu-kai-performance-ui-${SystemClock.uptimeMillis()}.zip"
        var activity = inst.startActivitySync(Intent(inst.targetContext, SettingsActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK))
        val application = activity.application
        val destroyedWhileChoosing = AtomicBoolean(false)
        val releaseTarget = AtomicReference<Activity?>(null)
        val targetStopped = AtomicBoolean(false)
        val targetSaved = AtomicBoolean(false)
        val savedToken = AtomicLong(0L)
        val savedChoosing = AtomicBoolean(false)
        val restoredToken = AtomicLong(0L)
        val restoredChoosing = AtomicBoolean(false)
        val nonConfigurationDestruction = AtomicBoolean(false)
        val nonFinishingDestruction = AtomicBoolean(false)
        val lifecycle = object : Application.ActivityLifecycleCallbacks {
            override fun onActivityCreated(created: Activity, state: Bundle?) {
                if (created is SettingsActivity) {
                    activity = created
                    val target = releaseTarget.get()
                    if (target != null && created !== target) {
                        val preview = state?.getBundle("performance-export")
                        restoredToken.set(preview?.getLong("token") ?: 0L)
                        restoredChoosing.set(preview?.getBoolean("choosing") == true)
                    }
                }
            }
            override fun onActivityDestroyed(destroyed: Activity) {
                if (destroyed === releaseTarget.get()) {
                    nonConfigurationDestruction.set(!destroyed.isChangingConfigurations)
                    nonFinishingDestruction.set(!destroyed.isFinishing)
                    destroyedWhileChoosing.set(true)
                }
            }
            override fun onActivityStarted(activity: Activity) = Unit
            override fun onActivityResumed(activity: Activity) = Unit
            override fun onActivityPaused(activity: Activity) = Unit
            override fun onActivityStopped(activity: Activity) {
                if (activity === releaseTarget.get()) targetStopped.set(true)
            }
            override fun onActivitySaveInstanceState(activity: Activity, state: Bundle) {
                if (activity === releaseTarget.get()) {
                    val preview = state.getBundle("performance-export")
                    savedToken.set(preview?.getLong("token") ?: 0L)
                    savedChoosing.set(preview?.getBoolean("choosing") == true)
                    targetSaved.set(true)
                }
            }
        }
        fun idle() {
            check(controller.awaitWriterIdleForTest(10_000L)) { "UI component writer idle timed out" }
            inst.waitForIdleSync()
        }
        fun enable(value: Boolean) {
            onMain(inst) { controller.setEnabled(value, subscription) }
            val result = doctorResults.poll(10L, TimeUnit.SECONDS) ?: error("UI fixture Doctor toggle timed out")
            check(result.operation == if (value) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE)
            check(result.success) { "UI fixture Doctor toggle failed: $result" }
            idle()
        }
        fun recordNumericSample() {
            repeat(20) {
                val accepted = onMain(inst) {
                    controller.updateInputState(ordinary, DoctorEventMode.LIU, true)
                    controller.performanceFieldChanged(ordinary, true)
                    val operation = controller.beginOperation()
                    val action = checkNotNull(controller.beginPerformanceAction(InputPerformanceRecorder.Source.HARDWARE, operation))
                    val before = controller.performance.snapshot().dropped
                    controller.recordPerformance(action, InputPerformanceRecorder.Phase.LOOKUP,
                        controller.performance.nowNs(), 0L, InputPerformanceRecorder.Result.OK)
                    val present = controller.performance.recentSamples().any { sample -> sample.actionSequence == action.actionSequence }
                    check(present || controller.performance.snapshot().dropped > before) { "numeric fixture silently lost a sample" }
                    present
                }
                if (accepted) { idle(); return }
                inst.waitForIdleSync()
            }
            error("UI fixture could not seed a sample within bounded contention retries")
        }
        fun preview() {
            click(inst, "預覽效能匯出")
            awaitText(inst, "效能 ZIP 預覽")
        }
        fun assertReleased() {
            idle()
            check(!controller.performanceStatus().prepared) { "UI cancellation retained the only snapshot" }
        }
        try {
            onMain(inst) { application.registerActivityLifecycleCallbacks(lifecycle) }
            enable(true)
            recordNumericSample()
            preview()
            click(inst, "取消")
            awaitText(inst, "已取消效能匯出，既有記錄仍保留。")
            assertReleased()

            preview()
            back(inst)
            awaitText(inst, "已取消效能匯出，既有記錄仍保留。")
            assertReleased()

            preview()
            click(inst, "選擇儲存位置")
            awaitPicker(inst)
            back(inst)
            if (isPicker(inst)) back(inst)
            awaitButton(inst, "預覽效能匯出")
            awaitText(inst, "已取消選擇效能 ZIP 的儲存位置。")
            assertReleased()

            preview()
            val saved = Bundle()
            onMain(inst) { inst.callActivityOnSaveInstanceState(activity, saved) }
            val pin = checkNotNull(saved.getBundle("performance-export"))
            val metadata = checkNotNull(pin.getParcelableArrayList<Bundle>("files"))
            check(metadata.isNotEmpty()) { "real UI preview contained no seeded persisted data" }
            val frozen = metadata.associate { info ->
                val name = checkNotNull(info.getString("name"))
                val bytes = File(directory, name).readBytes()
                check(info.getLong("size") == bytes.size.toLong() && info.getString("sha256") == sha256(bytes))
                name to bytes
            }
            val previewText = currentNodes(inst).mapNotNull { it.text?.toString() }.joinToString("\n")
            metadata.forEach { info ->
                check(previewText.contains(checkNotNull(info.getString("name"))) &&
                    previewText.contains(checkNotNull(info.getString("sha256")))) { "UI did not disclose the actual pinned file/hash" }
            }
            recordNumericSample()
            check(directory.listFiles().orEmpty().any { it.isFile && it.name !in frozen && it.name.endsWith(".json") }) {
                "later numeric sample did not change persisted data before export"
            }

            if (destroyWhileChoosing) {
                releaseTarget.set(onMain(inst) { activity })
            }
            click(inst, "選擇儲存位置")
            awaitPicker(inst)
            if (destroyWhileChoosing) {
                val original = checkNotNull(releaseTarget.get())
                awaitCondition("exact caller did not stop and save state behind DocumentsUI") {
                    targetStopped.get() && targetSaved.get()
                }
                check(savedToken.get() == pin.getLong("token") && savedChoosing.get()) {
                    "system stop did not save the reviewed token while choosing a destination"
                }
                // This public API asks the system to destroy a stopped instance without finishing
                // its activity record or recreating it through a configuration change.
                awaitCondition("releaseInstance did not accept the stopped caller behind DocumentsUI") {
                    check(isPicker(inst)) { "DocumentsUI left the foreground before releaseInstance" }
                    onMain(inst) { original.releaseInstance() }
                }
                awaitCondition("exact caller was not destroyed behind the real provider") {
                    destroyedWhileChoosing.get()
                }
                check(nonConfigurationDestruction.get() && nonFinishingDestruction.get()) {
                    "provider-background destruction was a configuration change or finish"
                }
                check(isPicker(inst)) { "real provider was not foreground after caller destruction" }
            }
            saveInDownloads(inst, exportName)
            awaitButton(inst, "預覽效能匯出")
            awaitText(inst, "效能 ZIP 已儲存。")
            if (destroyWhileChoosing) {
                check(onMain(inst) { activity !== releaseTarget.get() }) { "SAF returned to the destroyed instance" }
                check(restoredToken.get() == pin.getLong("token") && restoredChoosing.get()) {
                    "SAF return did not recreate the caller with the same reviewed token"
                }
            }
            assertReleased()
            val zipped = unzip(shellBytes(inst, "cat /sdcard/Download/$exportName"))
            check(zipped.keys == frozen.keys + "manifest.json") { "SAF ZIP file list differs from reviewed preview" }
            frozen.forEach { (name, bytes) -> check(zipped.getValue(name).contentEquals(bytes)) { "SAF exported live data instead of pinned bytes" } }
            val manifest = JSONObject(String(zipped.getValue("manifest.json"), Charsets.UTF_8))
            val files = manifest.getJSONArray("files")
            check(files.length() == metadata.size)
            repeat(files.length()) { index ->
                val entry = files.getJSONObject(index)
                val bytes = frozen.getValue(entry.getString("name"))
                check(entry.getLong("sizeBytes") == bytes.size.toLong() && entry.getString("sha256") == sha256(bytes))
            }

            val mode = Os.stat(directory.absolutePath).st_mode and 511
            try {
                // A snapshot only reads fresh files. Denying write alone is a positive control.
                Os.chmod(directory.absolutePath, 320)
                preview()
                click(inst, "取消")
                assertReleased()
                // Deny directory enumeration, the real read operation required by PREPARE.
                Os.chmod(directory.absolutePath, 0)
                check(directory.listFiles() == null) { "PREPARE fault fixture still allowed directory enumeration" }
                click(inst, "預覽效能匯出")
                awaitText(inst, "無法存取效能記錄或儲存位置，操作未完成。")
                check(!controller.performanceStatus().prepared)
            } finally { Os.chmod(directory.absolutePath, mode) }
            preview()
            click(inst, "取消")
            assertReleased()
            return "Performance actual UI Cancel/Back/picker Cancel/SAF pinned bytes/manifest/read-only preview/read-denied failure-retry verified; " +
                "releaseInstance-requested background destruction=$destroyWhileChoosing. Numeric seeding was a Controller component fixture, not a Service-chain test."
        } finally {
            if (isPicker(inst)) { back(inst); if (isPicker(inst)) back(inst) }
            onMain(inst) {
                application.unregisterActivityLifecycleCallbacks(lifecycle)
                activity.finish()
                controller.performanceFieldChanged(null, false)
                controller.updateInputState(null, DoctorEventMode.NONE, false)
            }
            shellText(inst, "rm -f /sdcard/Download/$exportName")
            try { enable(wasEnabled) } finally { subscription.detach() }
        }
    }

    internal fun saveInDownloads(inst: Instrumentation, name: String) {
        fun pickerNodes() = if (isPicker(inst)) currentNodes(inst).filter {
            it.isVisibleToUser && it.isEnabled && it.packageName?.toString()?.endsWith(".documentsui") == true
        } else emptyList()
        fun clickNode(description: String, match: (AccessibilityNodeInfo) -> Boolean) {
            awaitCondition("real picker navigation click failed: $description") {
                // Drawer transitions invalidate nodes. Re-query only after rejection, never repeat an accepted click.
                var target = pickerNodes().firstOrNull(match)
                while (target != null && !target.isClickable) target = target.parent
                target?.let { it.isVisibleToUser && it.isEnabled &&
                    it.performAction(AccessibilityNodeInfo.ACTION_CLICK) } == true
            }
        }
        fun awaitNode(description: String, match: (AccessibilityNodeInfo) -> Boolean) {
            awaitCondition("missing real picker node: $description") { pickerNodes().any(match) }
        }
        val storage: (AccessibilityNodeInfo) -> Boolean = {
            it.text?.toString() == android.os.Build.MODEL && it.viewIdResourceName == "android:id/title"
        }
        val download: (AccessibilityNodeInfo) -> Boolean = {
            it.text?.toString() == "Download" && it.viewIdResourceName == "android:id/title"
        }
        clickNode("storage roots") { it.contentDescription?.toString() == "Show roots" }
        awaitNode("open storage drawer", storage)
        clickNode("device storage", storage)
        awaitNode("device root Download directory", download)
        clickNode("Download directory", download)
        awaitNode("Download breadcrumb") { it.text?.toString() == "Download" && it.viewIdResourceName?.endsWith(":id/breadcrumb_text") == true }
        val filename: (AccessibilityNodeInfo) -> Boolean = {
            it.viewIdResourceName == "android:id/title" && it.className?.toString() == "android.widget.EditText"
        }
        awaitCondition("real picker ZIP filename could not be set") {
            pickerNodes().firstOrNull(filename)?.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, Bundle().apply {
                putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, name)
            }) == true
        }
        awaitNode("applied ZIP filename") { filename(it) && it.text?.toString() == name }
        clickNode("Save") { it.viewIdResourceName == "android:id/button1" && it.isClickable }
    }

    internal fun awaitPicker(inst: Instrumentation) = awaitCondition("real DocumentsUI did not open") { isPicker(inst) }
    private fun isPicker(inst: Instrumentation): Boolean =
        inst.uiAutomation.rootInActiveWindow?.packageName?.toString()?.endsWith(".documentsui") == true
    private fun back(inst: Instrumentation) {
        check(inst.uiAutomation.performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK))
        SystemClock.sleep(350L)
    }
    internal fun awaitCondition(message: String, predicate: () -> Boolean) {
        val deadline = SystemClock.elapsedRealtime() + 10_000L
        while (SystemClock.elapsedRealtime() < deadline) {
            if (predicate()) return
            SystemClock.sleep(100L)
        }
        throw AssertionError(message)
    }
    internal fun shellBytes(inst: Instrumentation, command: String): ByteArray =
        ParcelFileDescriptor.AutoCloseInputStream(inst.uiAutomation.executeShellCommand(command)).use { it.readBytes() }
    private fun shellText(inst: Instrumentation, command: String) = String(shellBytes(inst, command), Charsets.UTF_8).trim()
    private fun sha256(bytes: ByteArray) = MessageDigest.getInstance("SHA-256").digest(bytes)
        .joinToString("") { "%02x".format(it.toInt() and 255) }
    private fun unzip(bytes: ByteArray): Map<String, ByteArray> = buildMap {
        ZipInputStream(ByteArrayInputStream(bytes)).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                check(!entry.isDirectory && !containsKey(entry.name))
                put(entry.name, zip.readBytes())
                zip.closeEntry()
            }
        }
    }

    internal fun click(instrumentation: Instrumentation, label: String) {
        check(awaitButton(instrumentation, label).performAction(AccessibilityNodeInfo.ACTION_CLICK)) {
            "performance UI click failed: $label"
        }
    }

    internal fun <T> onMain(instrumentation: Instrumentation, action: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(action) }
        return checkNotNull(result).getOrThrow()
    }

    internal fun awaitButton(instrumentation: Instrumentation, text: String): AccessibilityNodeInfo {
        val deadline = SystemClock.elapsedRealtime() + 6_000L
        var scrolls = 0
        var nextScroll = 0L
        while (SystemClock.elapsedRealtime() < deadline) {
            val nodes = currentNodes(instrumentation)
            nodes.firstOrNull {
                it.packageName?.toString() == instrumentation.targetContext.packageName &&
                    it.text?.toString() == text && it.isClickable && it.isEnabled && it.isVisibleToUser
            }?.let { return it }
            if (scrolls < 8 && SystemClock.elapsedRealtime() >= nextScroll) {
                nodes.firstOrNull { it.isScrollable && it.isVisibleToUser }
                    ?.performAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD)
                scrolls++
                nextScroll = SystemClock.elapsedRealtime() + 300L
            }
            SystemClock.sleep(100L)
        }
        throw AssertionError("missing settings button: $text after bounded accessibility lookup/scroll")
    }

    internal fun awaitText(instrumentation: Instrumentation, text: String) {
        val deadline = SystemClock.elapsedRealtime() + 6_000L
        var scrolls = 0
        var nextScroll = 0L
        while (SystemClock.elapsedRealtime() < deadline) {
            val nodes = currentNodes(instrumentation)
            if (nodes.any { it.text?.toString() == text && it.isVisibleToUser }) return
            if (scrolls < 8 && SystemClock.elapsedRealtime() >= nextScroll) {
                nodes.firstOrNull { it.isScrollable && it.isVisibleToUser }
                    ?.performAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD)
                scrolls++
                nextScroll = SystemClock.elapsedRealtime() + 300L
            }
            SystemClock.sleep(100L)
        }
        // Report only fixed product strings and typed state, never arbitrary accessibility text.
        val fixed = listOf(
            "本機效能摘要", "效能 ZIP 預覽", "效能操作處理中…", "效能 ZIP 已儲存。",
            "效能資料格式不正確，操作未完成。", "效能記錄已損毀，請清除診斷記錄後重試。",
            "效能資料超過容量限制，操作未完成。", "無法存取效能記錄或儲存位置，操作未完成。",
            "效能預覽已失效或逾期，請重新建立。", "效能預覽已失效，請重新建立。",
            "效能預覽已逾期，請重新建立。", "效能操作未完成，請重新檢視後再試。",
        )
        val nodes = currentNodes(instrumentation)
        val visible = fixed.filter { marker -> nodes.any { it.isVisibleToUser && it.text?.toString()?.contains(marker) == true } }
        val state = AndroidDoctorController.get(instrumentation.targetContext).performanceStatus()
        throw AssertionError("missing performance UI text: $text; fixedMarkers=$visible; " +
            "failure=${state.failure},prepared=${state.prepared},pendingClear=${state.pendingClear},writerStale=${state.writerStale}")
    }

    internal fun currentNodes(instrumentation: Instrumentation): List<AccessibilityNodeInfo> {
        fun visit(node: AccessibilityNodeInfo): List<AccessibilityNodeInfo> =
            listOf(node) + (0 until node.childCount).mapNotNull { node.getChild(it) }.flatMap(::visit)
        return instrumentation.uiAutomation.rootInActiveWindow?.let(::visit) ?: emptyList()
    }
}
