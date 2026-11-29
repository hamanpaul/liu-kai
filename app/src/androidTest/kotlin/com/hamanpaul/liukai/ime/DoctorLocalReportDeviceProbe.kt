package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityServiceInfo
import android.app.Instrumentation
import android.content.Intent
import android.net.Uri
import android.os.SystemClock
import android.text.InputType
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.widget.Button
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorLocalReportDraft
import com.hamanpaul.liukai.doctor.DoctorLocalReportOperation
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.settings.SettingsActivity
import java.io.ByteArrayInputStream
import java.io.File
import java.util.UUID
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.zip.ZipInputStream

/** Real controller, failed InputConnection, Activity recreation and DocumentsUI export. */
internal object DoctorLocalReportDeviceProbe {
    fun run(inst: Instrumentation): String {
        val doctor = AndroidDoctorController.get(inst.targetContext)
        check(doctor.awaitWriterIdleForTest(10000))
        requireState(doctor.localReportDraft() == null, "local report requires an unowned draft slot")
        val before = doctor.status()
        val clearResults = LinkedBlockingQueue<DoctorUiResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) {
                if (result.operation == DoctorUiOperation.CLEAR) clearResults.offer(result)
            }
        }
        val subscription = doctor.subscribe(listener)
        val rawBefore = DoctorActionsDeviceProbe.doctorRecordsSince(inst.targetContext, emptyMap())
        var activity: SettingsActivity? = null
        val documents = linkedMapOf<Uri, String>()
        val automation = inst.uiAutomation
        val flags = automation.serviceInfo.flags
        fun drain() {
            inst.runOnMainSync { }
            check(doctor.awaitWriterIdleForTest(10000))
            inst.runOnMainSync { }
        }
        fun draft(): DoctorLocalReportDraft = checkNotNull(doctor.localReportDraft())
        fun button(label: String) {
            inst.runOnMainSync {
                val target = DoctorExportRetryDeviceProbe.views(checkNotNull(activity).window.decorView)
                    .filterIsInstance<Button>().first { it.text.toString() == label && it.isEnabled }
                requireState(target.performClick(), "local report button failed: $label")
            }
        }
        fun choose() = DoctorExportRetryDeviceProbe.dialogButton(inst, "另存本機回報包")
        var primaryFailure: Throwable? = null
        try {
            automation.serviceInfo = automation.serviceInfo.apply {
                this.flags = this.flags or AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS or
                    AccessibilityServiceInfo.FLAG_REPORT_VIEW_IDS
            }
            if (!before.enabled) { doctor.setEnabled(true, subscription); drain() }
            val editor = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
            inst.runOnMainSync {
                doctor.updateInputState(editor, DoctorEventMode.LIU, true)
                val op = doctor.beginOperation()
                requireState(op > 0L, "local report ordinary operation unavailable")
                doctor.withOperation(op, op, 1, true) {
                    val connection = object : BaseInputConnection(View(inst.targetContext), false) {
                        override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean = false
                    }
                    requireState(!commitTextWithDoctor(connection, doctor, "synthetic"), "failed commit changed result")
                }
            }
            drain()
            requireState(doctor.localReportDraft()?.sourcePrepared?.preview?.recordCount?.let { it > 0 } == true,
                "ordinary failed commit must offer matching local diagnostics")
            val first = draft()
            requireState(first.summaryText.contains("COMMIT") && !first.summaryText.contains("synthetic"),
                "local report must contain fixed safe cause and no input text")
            activity = inst.startActivitySync(Intent(inst.targetContext, SettingsActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)) as SettingsActivity
            waitFor { DoctorExportRetryDeviceProbe.hasDialogText(inst, "建立本機回報？") }
            val firstTempBytes = doctor.status().tempBytes
            requireState(automation.performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK),
                "unable to Back-cancel the owned report prompt")
            waitFor { !DoctorExportRetryDeviceProbe.hasDialogText(inst, "建立本機回報？") }
            drain()
            requireState(draft() == first && doctor.status().tempBytes == firstTempBytes && firstTempBytes > 0L,
                "Back-cancelling report consent changed the fixed draft")
            button("查看本機回報")
            waitFor { DoctorExportRetryDeviceProbe.hasDialogText(inst, "建立本機回報？") }
            DoctorExportRetryDeviceProbe.dialogButton(inst, "建立回報")
            waitFor { doctor.localReportDraft()?.artifactInfo != null }
            drain()
            val pinned = draft()
            val info = checkNotNull(pinned.artifactInfo)
            val originalZip = File(inst.targetContext.filesDir, "doctor-reports/${info.fileName}").readBytes()
            if (!DoctorExportRetryDeviceProbe.hasDialogText(inst, "本機回報預覽")) button("查看本機回報")
            waitFor { DoctorExportRetryDeviceProbe.hasDialogText(inst, "本機回報預覽") }
            DoctorExportRetryDeviceProbe.dialogButton(inst, "取消")
            drain()
            requireState(draft() == pinned, "preview cancellation must keep the same frozen draft")
            val monitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
            try {
                inst.runOnMainSync { checkNotNull(activity).recreate() }
                activity = monitor.waitForActivityWithTimeout(10000) as? SettingsActivity
                    ?: throw AssertionError("local report recreate timeout")
            } finally { inst.removeMonitor(monitor) }
            drain()
            requireState(draft() == pinned, "recreation changed the frozen draft")
            button("查看本機回報")
            choose()
            waitFor { DoctorExportRetryDeviceProbe.pickerRoot(inst) != null }
            // DocumentsUI may consume the first Back by closing its keyboard/drawer.
            // Leave our picker before exercising the underlying Activity again.
            fun hostFocused(): Boolean {
                var focused = false
                inst.runOnMainSync { focused = checkNotNull(activity).hasWindowFocus() }
                return focused
            }
            var settleTimedOut = false
            repeat(3) {
                if (!hostFocused() && DoctorExportRetryDeviceProbe.pickerRoot(inst) != null) {
                    requireState(automation.performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK),
                        "unable to cancel owned local report picker")
                    try { automation.waitForIdle(250L, 3_000L) }
                    catch (_: java.util.concurrent.TimeoutException) { settleTimedOut = true }
                }
            }
            try {
                waitFor { DoctorExportRetryDeviceProbe.pickerRoot(inst) == null && hostFocused() }
            } catch (error: AssertionError) {
                var host = ""
                inst.runOnMainSync {
                    val current = checkNotNull(activity)
                    host = "focus=${current.hasWindowFocus()} finishing=${current.isFinishing} destroyed=${current.isDestroyed}"
                }
                val root = automation.rootInActiveWindow
                val previewVisible = DoctorExportRetryDeviceProbe.hasDialogText(inst, "本機回報預覽")
                val consentVisible = DoctorExportRetryDeviceProbe.hasDialogText(inst, "建立本機回報？")
                throw AssertionError("picker return: $host package=${root?.packageName} class=${root?.className} " +
                    "picker=${DoctorExportRetryDeviceProbe.pickerRoot(inst) != null} " +
                    "preview=$previewVisible consent=$consentVisible settleTimedOut=$settleTimedOut", error)
            }
            drain()
            requireState(draft() == pinned, "picker cancellation changed the draft")
            button("查看本機回報")
            choose()
            val name = "liu-kai-local-report-${UUID.randomUUID()}.zip"
            val uri = DoctorExportRetryDeviceProbe.pickerSave(inst, name) { documents[it] = name }
            waitFor { doctor.localReportDraft()?.lastResult?.operation == DoctorLocalReportOperation.LOCAL_SAVE }
            drain()
            requireState(draft().lastResult?.failure == null, "local SAF report save failed")
            val contents = linkedMapOf<String, ByteArray>()
            val bytes = inst.targetContext.contentResolver.openInputStream(uri)!!.use { it.readBytes() }
            ZipInputStream(ByteArrayInputStream(bytes)).use { zip ->
                var entry = zip.nextEntry
                while (entry != null) {
                    requireState(entry.name !in contents, "duplicate local report entry")
                    contents[entry.name] = zip.readBytes()
                    entry = zip.nextEntry
                }
            }
            requireState(contents.keys == setOf("summary.txt", "doctor/${info.fileName}"), "unexpected report contents")
            requireState(contents["summary.txt"]!!.toString(Charsets.UTF_8) == pinned.summaryText,
                "export summary differs from frozen preview")
            requireState(contents["doctor/${info.fileName}"]!!.contentEquals(originalZip),
                "local report changed original Doctor ZIP bytes")
            val completed = draft()
            inst.runOnMainSync {
                doctor.updateInputState(DoctorEditorState(InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD, 0),
                    DoctorEventMode.LIU, true)
                val connection = object : BaseInputConnection(View(inst.targetContext), false) {
                    override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean = false
                }
                commitTextWithDoctor(connection, doctor, "private-synthetic")
            }
            drain()
            requireState(draft() == completed, "private failure must not create another report")
            requireState(DoctorActionsDeviceProbe.doctorRecordsSince(inst.targetContext, emptyMap()).containsAll(rawBefore),
                "local report deleted original raw diagnostics")

            // A new owned report exercises real RESULT_OK after normal Clear, not a forged callback.
            inst.runOnMainSync {
                doctor.updateInputState(editor, DoctorEventMode.LIU, true)
                val op = doctor.beginOperation()
                requireState(op > 0L, "stale picker operation unavailable")
                doctor.withOperation(op, op, 1, true) {
                    val connection = object : BaseInputConnection(View(inst.targetContext), false) {
                        override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean = false
                    }
                    requireState(!commitTextWithDoctor(connection, doctor, "stale-synthetic"), "stale picker commit changed result")
                }
            }
            drain()
            val staleDraft = draft()
            requireState(staleDraft.draftId != completed.draftId && staleDraft.sourcePrepared != null,
                "new failure did not create its own fixed draft")
            waitFor { DoctorExportRetryDeviceProbe.hasDialogText(inst, "建立本機回報？") }
            DoctorExportRetryDeviceProbe.dialogButton(inst, "建立回報")
            waitFor { doctor.localReportDraft()?.artifactInfo != null }
            drain()
            if (!DoctorExportRetryDeviceProbe.hasDialogText(inst, "本機回報預覽")) button("查看本機回報")
            choose()
            waitFor { DoctorExportRetryDeviceProbe.pickerRoot(inst) != null }
            val staleEpoch = doctor.status().epoch
            doctor.clear(subscription)
            check(android.os.Looper.myLooper() != android.os.Looper.getMainLooper())
            val cleared = clearResults.poll(10, TimeUnit.SECONDS)
                ?: throw AssertionError("owned report Clear acknowledgement timeout")
            requireState(cleared.success, "owned report Clear failed: operation=${cleared.operation} failure=${cleared.failure}")
            drain()
            waitFor {
                doctor.localReportDraft() == null && doctor.status().let {
                    it.epoch > staleEpoch && it.enabled && it.collecting && !it.pendingClear && !it.interrupted && it.failure == null
                }
            }
            val staleName = "liu-kai-local-report-stale-${UUID.randomUUID()}.zip"
            val staleUri = DoctorExportRetryDeviceProbe.pickerSave(inst, staleName) { documents[it] = staleName }
            waitFor {
                var visible = false
                inst.runOnMainSync {
                    visible = DoctorExportRetryDeviceProbe.views(checkNotNull(activity).window.decorView)
                        .filterIsInstance<android.widget.TextView>()
                        .any { it.text.toString() == "原回報預覽已失效，沒有寫入其他草稿。" }
                }
                visible && DoctorExportRetryDeviceProbe.pickerRoot(inst) == null
            }
            drain()
            val staleSize = checkNotNull(inst.targetContext.contentResolver.openFileDescriptor(staleUri, "r")).use { it.statSize }
            val staleFirstByte = checkNotNull(inst.targetContext.contentResolver.openInputStream(staleUri)).use { it.read() }
            requireState(staleSize == 0L && staleFirstByte == -1 && doctor.localReportDraft() == null,
                "stale report callback wrote bytes or recreated a cleared draft")
            requireState(checkNotNull(inst.targetContext.contentResolver.openInputStream(uri)).use { it.readBytes() }.contentEquals(bytes),
                "Clear or stale callback changed the already exported report")
            return "Doctor local report verified: safe failed commit, frozen preview, recreation, cancel, real SAF, exact complete ZIP and privacy; Back retains draft and real RESULT_OK after Clear writes zero bytes."
        } catch (error: Throwable) {
            primaryFailure = error
            throw error
        } finally {
            var cleanupFailure: Throwable? = null
            fun cleanup(action: () -> Unit) {
                try { action() } catch (error: Throwable) {
                    val first = primaryFailure ?: cleanupFailure
                    if (first == null) cleanupFailure = error else first.addSuppressed(error)
                }
            }
            cleanup {
                repeat(3) {
                    if (DoctorExportRetryDeviceProbe.pickerRoot(inst) != null) {
                        automation.performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK)
                        SystemClock.sleep(150)
                    }
                }
            }
            // SAF grants belong to the live Activity; remove only our nonce-owned
            // documents before finish revokes those temporary write grants.
            for ((uri, name) in documents) cleanup { DoctorExportRetryDeviceProbe.deleteOwnedDocument(inst, uri, name) }
            cleanup { inst.runOnMainSync { activity?.finish() } }
            cleanup { drain() }
            cleanup { doctor.localReportDraft()?.let { doctor.discardLocalReport(it.draftId, subscription); drain() } }
            cleanup { if (!before.enabled) { doctor.setEnabled(false, subscription); drain() } }
            cleanup { subscription.detach() }
            cleanup { automation.serviceInfo = automation.serviceInfo.apply { this.flags = flags } }
            listener.hashCode() // The subscription is weak; retain its actual CLEAR consumer through cleanup.
            if (primaryFailure == null) cleanupFailure?.let { throw it }
        }
    }

    private fun waitFor(predicate: () -> Boolean) {
        val until = SystemClock.uptimeMillis() + 10000
        while (SystemClock.uptimeMillis() < until) {
            if (predicate()) return
            SystemClock.sleep(25)
        }
        throw AssertionError("local report flow timeout")
    }

    private fun requireState(value: Boolean, message: String) { if (!value) throw AssertionError(message) }
}
