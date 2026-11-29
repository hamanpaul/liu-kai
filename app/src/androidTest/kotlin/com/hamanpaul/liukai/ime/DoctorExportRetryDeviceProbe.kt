package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityServiceInfo
import android.app.Instrumentation
import android.content.Intent
import android.graphics.Rect
import android.net.Uri
import android.os.Bundle
import android.os.SystemClock
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.provider.Settings
import android.system.Os
import android.util.Log
import android.view.View
import android.view.ViewGroup
import android.view.accessibility.AccessibilityNodeInfo
import android.widget.Button
import android.widget.TextView
import com.hamanpaul.liukai.core.doctor.DoctorEventRecord
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.settings.SettingsActivity
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.io.OutputStream
import java.security.MessageDigest
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/** 真設定頁與真 SAF RESULT_OK；另以正常匯出 adapter 固定 pending MARK 的重建交錯。 */
internal object DoctorExportRetryDeviceProbe {
    fun run(inst: Instrumentation, acceptReport: Boolean = false): String {
        val monitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
        var activity = try {
            inst.targetContext.startActivity(
                Intent(inst.targetContext, SettingsActivity::class.java)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
            )
            monitor.waitForActivityWithTimeout(10000) as? SettingsActivity
                ?: throw AssertionError("retry settings launch failed")
        } finally {
            inst.removeMonitor(monitor)
        }
        val controller = AndroidDoctorController.get(inst.targetContext)
        val observer = CleanupObserver()
        val subscription = controller.subscribe(observer)
        val temp = File(inst.targetContext.filesDir, "doctor/temp")
        val nonce = UUID.randomUUID().toString()
        val firstName = "liu-kai-doctor-retry-$nonce-first.zip"
        val retryName = "liu-kai-doctor-retry-$nonce-retry.zip"
        val ownedUris = linkedMapOf<Uri, String>()
        val handles = linkedSetOf<DoctorExportHandle>()
        val automation = inst.uiAutomation
        val originalFlags = automation.serviceInfo.flags
        val originalIme = Settings.Secure.getString(
            inst.targetContext.contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD,
        )
        var originalEnabled: Boolean? = null
        var rawBefore: List<DoctorEventRecord>? = null
        var modeToRestore: Int? = null
        var ownsPicker = false
        var pendingMarkRelease: CountDownLatch? = null
        var primaryFailure: Throwable? = null

        fun idleAndMain() {
            // SAVE 的 main callback 可能再排入 silent CANCEL；兩輪都必須排空。
            repeat(2) {
                inst.runOnMainSync { }
                requireAssertion(controller.awaitWriterIdleForTest(10000)) {
                    "retry writer idle timeout"
                }
            }
            inst.runOnMainSync { }
        }
        fun textPresent(text: String): Boolean {
            var found = false
            inst.runOnMainSync {
                found = views(activity.window.decorView).filterIsInstance<TextView>()
                    .any { it.text.toString().contains(text) }
            }
            return found
        }
        fun button(label: String) {
            waitFor("settings button $label") {
                var ready = false
                inst.runOnMainSync {
                    ready = views(activity.window.decorView).filterIsInstance<Button>()
                        .any { it.text.toString() == label && it.isEnabled }
                }
                ready
            }
            inst.runOnMainSync {
                val button = views(activity.window.decorView).filterIsInstance<Button>()
                    .first { it.text.toString() == label && it.isEnabled }
                button.requestRectangleOnScreen(Rect(0, 0, button.width, button.height), true)
                requireAssertion(button.performClick()) { "retry button click failed: $label" }
            }
        }
        fun state(track: Boolean = true): Bundle? {
            val out = Bundle()
            inst.runOnMainSync { inst.callActivityOnSaveInstanceState(activity, out) }
            return out.getBundle("doctor-export")?.also {
                if (track) handles.add(DoctorExportHandle(it.getLong("token"), it.getLong("epoch"), it.getLong("expires")))
            }
        }
        fun exports(): List<File> = temp.listFiles()
            ?.filter { it.isFile && it.name.startsWith("doctor-export-") }.orEmpty()
        fun assertSource(source: File, bytes: ByteArray, expectedNames: Set<String>, stage: String) {
            requireAssertion(exports().map { it.name }.toSet() == expectedNames) {
                "retry $stage replaced or added a source archive"
            }
            requireAssertion(source.isFile && source.readBytes().contentEquals(bytes)) {
                "retry $stage changed the original source ZIP bytes"
            }
        }
        fun restoreMode() {
            modeToRestore?.let {
                Os.chmod(temp.absolutePath, it)
                modeToRestore = null
            }
        }
        fun saveViaPicker(name: String): Uri {
            ownsPicker = true
            dialogButton(inst, "選擇儲存位置")
            val uri = pickerSave(inst, name) { owned -> ownedUris[owned] = name }
            return uri
        }
        try {
            automation.serviceInfo = automation.serviceInfo.apply {
                flags = flags or AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS or
                    AccessibilityServiceInfo.FLAG_REPORT_VIEW_IDS
            }
            requireAssertion(controller.awaitWriterIdleForTest(60000)) {
                "retry writer initialization timeout"
            }
            idleAndMain()
            originalEnabled = controller.status().enabled
            rawBefore = DoctorActionsDeviceProbe.doctorRecordsSince(inst.targetContext, emptyMap())
            // 不得讓 prepare 取代不屬於本次測試的存活匯出。
            val beforeNames = exports().map { it.name }.toSet()
            requireAssertion(beforeNames.isEmpty() && state(track = false) == null) {
                "retry requires no pre-existing prepared export; preserving existing state"
            }
            if (originalEnabled == false) {
                button("開啟 Doctor 診斷")
                dialogButton(inst, "開啟")
            }
            waitFor("Doctor collecting") { controller.status().collecting }
            button("標記剛才的問題")
            dialogButton(inst, "標記")
            waitFor("mark completed") { textPresent("已標記問題時間") }
            button("預覽與匯出")
            waitFor("preview opened") { hasDialogText(inst, "診斷 ZIP 預覽") }
            val initial = state() ?: throw AssertionError("retry initial preview state missing")
            val expectedState = bundleValues(initial)
            val added = exports().filter { it.name !in beforeNames }
            requireAssertion(added.size == 1) { "retry must own exactly one new source archive" }
            val source = added.single()
            val bytes = source.readBytes()
            val expectedNames = beforeNames + source.name
            requireAssertion(bytes.isNotEmpty()) { "retry source ZIP was empty" }
            requireAssertion(initial.getLong("expires") > System.currentTimeMillis()) {
                "retry initial snapshot already expired"
            }
            val sourceSha = sha(bytes)
            Log.i(TAG, "prepared nonce=$nonce bytes=${bytes.size} sha256=$sourceSha")

            // picker 已開啟後才封住來源目錄；目標仍由真 DocumentsUI 建立與回傳。
            ownsPicker = true
            dialogButton(inst, "選擇儲存位置")
            waitFor("first real DocumentsUI") { pickerRoot(inst) != null }
            modeToRestore = Os.stat(temp.absolutePath).st_mode and 511
            var faultFailure: Throwable? = null
            try {
                Os.chmod(temp.absolutePath, 320) // 0500：可讀 ZIP，不能 unlink source。
                val firstUri = pickerSave(inst, firstName) { owned -> ownedUris[owned] = firstName }
                waitFor("source cleanup permission failure") {
                    textPresent("沒有檔案存取權限，請確認儲存位置。")
                }
                ownsPicker = false
                idleAndMain()
                assertDocument(inst, firstUri, firstName, bytes)
                Log.i(TAG, "first-real-SAF-RESULT_OK=true source-cleanup=PERMISSION_DENIED complete-bytes=${bytes.size} sha256=$sourceSha")
                val savedDoctor = state()
                if (savedDoctor == null) {
                    throw AssertionError("Doctor retry must retain the exact prepared snapshot after SAVE failure")
                }
                assertState(savedDoctor, expectedState, "after SAVE failure")
                assertSource(source, bytes, expectedNames, "after SAVE failure")
                requireAssertion(hasDialogText(inst, "建立本機回報？")) {
                    "A real SAVE permission failure with a valid snapshot must offer a local report"
                }
                if (!acceptReport) {
                    dialogButton(inst, "暫不回報")
                    assertState(state(), expectedState, "after declining local report")
                    assertSource(source, bytes, expectedNames, "after declining local report")
                }
            } catch (failure: Throwable) {
                faultFailure = failure
                throw failure
            } finally {
                try {
                    restoreMode()
                } catch (failure: Throwable) {
                    if (faultFailure == null) throw failure
                    faultFailure.addSuppressed(failure)
                }
            }

            if (acceptReport) {
                dialogButton(inst, "建立回報")
                val recreateMonitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
                try {
                    inst.runOnMainSync { activity.recreate() }
                    activity = recreateMonitor.waitForActivityWithTimeout(10000) as? SettingsActivity
                        ?: throw AssertionError("manual local report recreate failed")
                } finally { inst.removeMonitor(recreateMonitor) }
                waitFor("manual handoff pin") { controller.localReportDraft()?.artifactInfo != null }
                idleAndMain()
                val report = checkNotNull(controller.localReportDraft())
                try {
                    requireAssertion(state(track = false) == null) {
                        "manual local report HANDOFF must retire the exact old manual UI reference after recreation"
                    }
                    val artifact = checkNotNull(report.artifactInfo)
                    val pin = File(inst.targetContext.filesDir, "doctor-reports/${artifact.fileName}")
                    requireAssertion(pin.readBytes().contentEquals(bytes)) {
                        "manual local report changed the failed SAVE snapshot"
                    }
                    requireAssertion(report.summaryText.contains(artifact.sha256) && report.summaryText.contains("PERMISSION_DENIED")) {
                        "manual local report lost its fixed failure or artifact identity"
                    }
                    return "Doctor manual local report verified: real SAF failure, explicit consent, exact snapshot handoff, Activity recreation and complete pinned ZIP."
                } finally {
                    controller.discardLocalReport(report.draftId, subscription)
                    idleAndMain()
                }
            }

            // 既有入口必須重顯同份 preview；不能透過取消後重新 prepare 取得新 H。
            button("預覽與匯出")
            waitFor("retry preview reopened") { hasDialogText(inst, "診斷 ZIP 預覽") }
            assertState(state(), expectedState, "after existing preview button")
            assertSource(source, bytes, expectedNames, "after existing preview button")
            val recreateMonitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
            val oldActivity = activity
            try {
                inst.runOnMainSync { oldActivity.recreate() }
                activity = recreateMonitor.waitForActivityWithTimeout(10000) as? SettingsActivity
                    ?: throw AssertionError("retry framework recreation timeout")
            } finally {
                inst.removeMonitor(recreateMonitor)
            }
            requireAssertion(activity !== oldActivity) { "retry did not recreate SettingsActivity" }
            idleAndMain()
            waitFor("recreated preview opened") { hasDialogText(inst, "診斷 ZIP 預覽") }
            assertState(state(), expectedState, "after framework recreation")
            assertSource(source, bytes, expectedNames, "after framework recreation")

            val retryUri = saveViaPicker(retryName)
            waitFor("retry saved") { textPresent("診斷 ZIP 已儲存") }
            ownsPicker = false
            idleAndMain()
            assertDocument(inst, retryUri, retryName, bytes)
            requireAssertion(!source.exists() && exports().map { it.name }.toSet() == beforeNames) {
                "successful retry retained its source archive"
            }
            requireAssertion(state() == null) { "successful retry retained UI prepared state" }

            val beforeDeletedSource = exports().map { it.name }.toSet()
            button("預覽與匯出")
            waitFor("deleted-source preview opened") { hasDialogText(inst, "診斷 ZIP 預覽") }
            val deletedState = state() ?: throw AssertionError("deleted-source prepared state missing")
            val deletedSource = exports().single { it.name !in beforeDeletedSource }
            val deletedEpoch = controller.status().epoch
            val freshPreviewMonitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
            try {
                inst.runOnMainSync { activity.recreate() }
                activity = freshPreviewMonitor.waitForActivityWithTimeout(10000) as? SettingsActivity
                    ?: throw AssertionError("fresh preview recreation failed")
            } finally { inst.removeMonitor(freshPreviewMonitor) }
            idleAndMain()
            requireAssertion(state()?.let { bundleValues(it) } == bundleValues(deletedState)) {
                "A previous SAVE result must not clear a newer prepared preview after recreation"
            }
            waitFor("fresh preview after earlier save") { hasDialogText(inst, "診斷 ZIP 預覽") }
            requireAssertion(deletedState.getLong("expires") > System.currentTimeMillis()) {
                "deleted-source fixture expired before source deletion"
            }
            ownsPicker = true
            dialogButton(inst, "選擇儲存位置")
            waitFor("deleted-source real DocumentsUI") { pickerRoot(inst) != null }
            requireAssertion(deletedSource.delete()) { "could not delete this probe's source archive" }
            val deletedName = "liu-kai-doctor-retry-$nonce-deleted-source.zip"
            val deletedUri = pickerSave(inst, deletedName) { owned -> ownedUris[owned] = deletedName }
            waitFor("deleted-source invalidated UI") { textPresent("預覽已失效，請重新建立預覽。") }
            ownsPicker = false
            idleAndMain()
            requireAssertion(state() == null && !deletedSource.exists()) {
                "deleted-source SAVE retained UI prepared state"
            }
            requireAssertion(controller.status().epoch == deletedEpoch &&
                deletedState.getLong("expires") > System.currentTimeMillis()) {
                "deleted-source case crossed an epoch or TTL boundary"
            }
            assertDocument(inst, deletedUri, deletedName, byteArrayOf())
            Log.i(TAG, "source-deleted-invalidated=true target-bytes=0 real-SAF-RESULT_OK=true")

            val beforeCancel = exports().map { it.name }.toSet()
            button("預覽與匯出")
            waitFor("explicit-cancel preview opened") { hasDialogText(inst, "診斷 ZIP 預覽") }
            requireAssertion(state() != null) { "explicit-cancel prepared state missing" }
            val canceledSource = exports().single { it.name !in beforeCancel }
            dialogButton(inst, "取消")
            waitFor("explicit-cancel completed") { textPresent("已取消匯出") }
            idleAndMain()
            requireAssertion(state() == null && !canceledSource.exists() &&
                exports().map { it.name }.toSet() == beforeNames) {
                "explicit preview cancel retained its UI state or source archive"
            }

            // 再保留一份 failed SAVE 的 A；成功標記 B 後，下次入口必須使用新標記。
            val beforeNewMark = exports().map { it.name }.toSet()
            button("預覽與匯出")
            waitFor("new-MARK A preview opened") { hasDialogText(inst, "診斷 ZIP 預覽") }
            val markAState = state() ?: throw AssertionError("new-MARK A prepared state missing")
            val markAExpected = bundleValues(markAState)
            val markASource = exports().single { it.name !in beforeNewMark }
            val markABytes = markASource.readBytes()
            val markANames = beforeNewMark + markASource.name
            requireAssertion(markABytes.isNotEmpty()) { "new-MARK A source ZIP was empty" }
            ownsPicker = true
            dialogButton(inst, "選擇儲存位置")
            waitFor("new-MARK real DocumentsUI") { pickerRoot(inst) != null }
            modeToRestore = Os.stat(temp.absolutePath).st_mode and 511
            var newMarkFaultFailure: Throwable? = null
            try {
                Os.chmod(temp.absolutePath, 320)
                val markAName = "liu-kai-doctor-retry-$nonce-new-mark.zip"
                val markAUri = pickerSave(inst, markAName) { owned -> ownedUris[owned] = markAName }
                waitFor("new-MARK source cleanup permission failure") {
                    textPresent("沒有檔案存取權限，請確認儲存位置。")
                }
                ownsPicker = false
                idleAndMain()
                assertDocument(inst, markAUri, markAName, markABytes)
                assertState(state(), markAExpected, "new-MARK A after SAVE failure")
                assertSource(markASource, markABytes, markANames, "new-MARK A after SAVE failure")
            } catch (failure: Throwable) {
                newMarkFaultFailure = failure
                throw failure
            } finally {
                try {
                    restoreMode()
                } catch (failure: Throwable) {
                    if (newMarkFaultFailure == null) throw failure
                    newMarkFaultFailure.addSuppressed(failure)
                }
            }
            assertState(state(), markAExpected, "new-MARK A after permission restoration")
            assertSource(markASource, markABytes, markANames, "new-MARK A after permission restoration")
            waitFor("new-MARK A local report offer") { hasDialogText(inst, "建立本機回報？") }
            dialogButton(inst, "暫不回報")
            idleAndMain()

            // 這些真 UI 標記皆使用預設的前 5 分鐘、後 30 秒；不改全域時鐘或 TTL。
            val selectedA = markAState.getLong("start") + 300_000L
            var selectedBEarliest = 0L
            var selectedBLatest = 0L
            val gateEntered = CountDownLatch(1)
            val gateRelease = CountDownLatch(1)
            val gateExited = CountDownLatch(1)
            val gateTimedOut = AtomicBoolean(false)
            pendingMarkRelease = gateRelease
            val gateObserver = CleanupObserver()
            val gateSubscription = controller.subscribe(gateObserver)
            val gateTarget = object : DoctorExportTarget {
                override fun validate(): Boolean = true
                override fun open(): OutputStream? {
                    gateEntered.countDown()
                    try {
                        if (!gateRelease.await(60, TimeUnit.SECONDS)) {
                            gateTimedOut.set(true)
                            throw IOException("pending MARK adapter gate timed out")
                        }
                        throw IOException("intentional pending MARK adapter failure")
                    } finally {
                        gateExited.countDown()
                    }
                }
                override fun discard() = Unit
            }
            var pendingMarkFailure: Throwable? = null
            try {
                controller.saveExport(DoctorExportHandle(markAState.getLong("token"),
                    markAState.getLong("epoch"), markAState.getLong("expires")), gateTarget, gateSubscription)
                requireAssertion(gateEntered.await(10, TimeUnit.SECONDS)) {
                    "pending MARK adapter never entered open"
                }
                waitFor("new-MARK B selected time later than A") { System.currentTimeMillis() > selectedA }
                selectedBEarliest = System.currentTimeMillis()
                button("標記剛才的問題")
                dialogButton(inst, "標記")
                waitFor("pending MARK B enqueued") { textPresent("處理中…") }
                selectedBLatest = System.currentTimeMillis()
                val pendingMonitor = inst.addMonitor(SettingsActivity::class.java.name, null, false)
                val beforePendingRecreate = activity
                try {
                    inst.runOnMainSync { beforePendingRecreate.recreate() }
                    activity = pendingMonitor.waitForActivityWithTimeout(10000) as? SettingsActivity
                        ?: throw AssertionError("pending MARK framework recreation timeout")
                } finally {
                    inst.removeMonitor(pendingMonitor)
                }
                requireAssertion(activity !== beforePendingRecreate) { "pending MARK did not recreate SettingsActivity" }
                inst.runOnMainSync { }
                requireAssertion(!gateTimedOut.get() && gateExited.count == 1L && gateRelease.count == 1L) {
                    "pending MARK adapter stopped blocking before the recreation assertion"
                }
                assertSource(markASource, markABytes, markANames, "while MARK pending across recreation")
                Log.i(TAG, "pending-MARK-enqueued=true recreated=true gate-blocked=true selected-A=$selectedA " +
                    "selected-B-range=$selectedBEarliest..$selectedBLatest old-token=${markAState.getLong("token")}")
                if (state() != null) {
                    throw AssertionError("Doctor retry pending MARK must not restore the previous snapshot")
                }
            } catch (failure: Throwable) {
                pendingMarkFailure = failure
                throw failure
            } finally {
                // 即使上述真 RED，也先開 gate 才能 await writer；不讓清理等待自己。
                gateRelease.countDown()
                try {
                    idleAndMain()
                    requireAssertion(!gateTimedOut.get() && gateExited.count == 0L) {
                        "pending MARK adapter gate timed out or did not exit"
                    }
                    val gateResult = gateObserver.results.poll(10, TimeUnit.SECONDS)
                        ?: throw AssertionError("pending MARK adapter SAVE result missing")
                    requireAssertion(gateResult.operation == DoctorUiOperation.SAVE && !gateResult.success &&
                        gateResult.failure == DoctorStoreFailure.IO_ERROR) {
                        "pending MARK adapter did not preserve the source via its expected IO failure: $gateResult"
                    }
                    Log.i(TAG, "pending-MARK-gate-released=true timed-out=false adapter-result=IO_ERROR")
                } catch (failure: Throwable) {
                    if (pendingMarkFailure == null) throw failure
                    pendingMarkFailure.addSuppressed(failure)
                } finally {
                    gateSubscription.detach()
                }
            }
            // 舊 Activity 的 MARK result 已因 detach 丟棄；queue idle 與新 preview 是正向證據。
            if (state() != null || markASource.exists() || exports().map { it.name }.toSet() != beforeNewMark) {
                throw AssertionError("Doctor retry new MARK must release the previous manual snapshot")
            }
            button("預覽與匯出")
            waitFor("new-MARK B preview opened") { hasDialogText(inst, "診斷 ZIP 預覽") }
            val markBState = state() ?: throw AssertionError("new-MARK B prepared state missing")
            val markBSource = exports().single { it.name !in beforeNewMark }
            val selectedB = markBState.getLong("start") + 300_000L
            requireAssertion(markBState.getLong("token") != markAState.getLong("token") &&
                markBState.getLong("epoch") == markAState.getLong("epoch") &&
                markBState.getLong("start") > markAState.getLong("start") &&
                markBState.getLong("end") > markAState.getLong("end") &&
                selectedB in selectedBEarliest..selectedBLatest &&
                markBState.getLong("end") == selectedB + 30_000L) {
                "new-MARK B preview did not use a new handle and the newly selected time window"
            }
            Log.i(TAG, "new-MARK-new-preview=true selected-B=$selectedB selected-delta-ms=${selectedB - selectedA} " +
                "new-token=${markBState.getLong("token")} new-start=${markBState.getLong("start")} new-end=${markBState.getLong("end")}")
            dialogButton(inst, "取消")
            waitFor("new-MARK B explicit cancel completed") { textPresent("已取消匯出") }
            idleAndMain()
            requireAssertion(state() == null && !markBSource.exists() &&
                exports().map { it.name }.toSet() == beforeNames) {
                "new-MARK B explicit cancel retained UI state or source archive"
            }
            requireAssertion(
                DoctorActionsDeviceProbe.doctorRecordsSince(inst.targetContext, emptyMap()).containsAll(checkNotNull(rawBefore)),
            ) { "retry removed pre-existing raw Doctor history" }
            requireAssertion(
                Settings.Secure.getString(inst.targetContext.contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD) == originalIme,
            ) { "retry changed the selected IME" }
            return "Doctor export retry verified: real-SAF-RESULT_OK=true source-cleanup=PERMISSION_DENIED " +
                "same-handle-preview-expiry=true recreated=true bytes=${bytes.size} sha256=$sourceSha " +
                "source-deleted-invalidated=true explicit-cancel=true new-mark-releases-old=true " +
                "pending-mark-recreate=true new-mark-window=true raw-preserved=true"
        } catch (failure: Throwable) {
            primaryFailure = failure
            throw failure
        } finally {
            pendingMarkRelease?.countDown()
            var cleanupFailure: Throwable? = null
            fun cleanup(action: () -> Unit) {
                try {
                    action()
                } catch (failure: Throwable) {
                    if (cleanupFailure == null) cleanupFailure = failure
                    else cleanupFailure!!.addSuppressed(failure)
                }
            }
            cleanup { restoreMode() }
            cleanup {
                if (ownsPicker) {
                    repeat(3) {
                        if (pickerRoot(inst) != null) {
                            requireAssertion(automation.performGlobalAction(AccessibilityService.GLOBAL_ACTION_BACK)) {
                                "retry could not close its own DocumentsUI"
                            }
                            SystemClock.sleep(150)
                        }
                    }
                    requireAssertion(pickerRoot(inst) == null) { "retry owned picker remained open" }
                }
            }
            cleanup {
                handles.forEach { controller.cancelExport(it, null) }
                idleAndMain()
            }
            ownedUris.forEach { (uri, name) -> cleanup { deleteOwnedDocument(inst, uri, name) } }
            cleanup {
                if (originalEnabled == false && controller.status().enabled) {
                    controller.setEnabled(false, subscription)
                    val disabled = observer.results.poll(10, TimeUnit.SECONDS)
                        ?: throw AssertionError("retry restore disabled result timeout")
                    requireAssertion(disabled.operation == DoctorUiOperation.DISABLE && disabled.success) {
                        "retry could not restore disabled Doctor: $disabled"
                    }
                    idleAndMain()
                }
                originalEnabled?.let {
                    requireAssertion(controller.status().enabled == it) { "retry changed original Doctor enabled state" }
                }
            }
            subscription.detach()
            cleanup {
                inst.runOnMainSync { activity.finish() }
                idleAndMain()
            }
            cleanup {
                rawBefore?.let { before ->
                    requireAssertion(DoctorActionsDeviceProbe.doctorRecordsSince(inst.targetContext, emptyMap()).containsAll(before)) {
                        "retry cleanup removed pre-existing raw Doctor history"
                    }
                }
                requireAssertion(
                    Settings.Secure.getString(inst.targetContext.contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD) == originalIme,
                ) { "retry cleanup changed the selected IME" }
            }
            cleanup {
                automation.serviceInfo = automation.serviceInfo.apply { flags = originalFlags }
            }
            cleanupFailure?.let { failure ->
                primaryFailure?.addSuppressed(failure) ?: throw failure
            }
        }
    }

    internal fun pickerSave(inst: Instrumentation, name: String, track: (Uri) -> Unit): Uri {
        waitFor("DocumentsUI save button") {
            pickerRoot(inst)?.let { root -> nodes(root).any { it.viewIdResourceName == "android:id/button1" && it.isClickable } } == true
        }
        clickPickerNode(inst, "Show roots") { it.contentDescription?.toString() == "Show roots" }
        waitFor("external storage root") {
            pickerRoot(inst)?.let { root -> nodes(root).any { it.text?.toString() == android.os.Build.MODEL && it.viewIdResourceName == "android:id/title" } } == true
        }
        clickPickerNode(inst, "external storage root") { it.text?.toString() == android.os.Build.MODEL && it.viewIdResourceName == "android:id/title" }
        waitFor("external storage Download folder") {
            pickerRoot(inst)?.let { root -> nodes(root).any { it.text?.toString() == "Download" && it.viewIdResourceName == "android:id/title" } } == true
        }
        clickPickerNode(inst, "Download") { it.text?.toString() == "Download" && it.viewIdResourceName == "android:id/title" }
        waitFor("Download breadcrumb") {
            pickerRoot(inst)?.let { root -> nodes(root).any { it.text?.toString() == "Download" && it.viewIdResourceName?.endsWith(":id/breadcrumb_text") == true } } == true
        }
        val field = nodes(checkNotNull(pickerRoot(inst))).first {
            it.viewIdResourceName == "android:id/title" && it.className?.toString() == "android.widget.EditText"
        }
        requireAssertion(field.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, Bundle().apply {
            putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, name)
        })) { "retry could not set its nonce filename" }
        waitFor("nonce filename applied") {
            pickerRoot(inst)?.let { root -> nodes(root).any {
                it.viewIdResourceName == "android:id/title" && it.className?.toString() == "android.widget.EditText" && it.text?.toString() == name
            } } == true
        }
        // 已明確選外存 Download；只 query 這個 nonce 的單一 row，不列舉 Downloads。
        val uri = DocumentsContract.buildDocumentUri(
            "com.android.externalstorage.documents", "primary:Download/$name",
        )
        track(uri)
        clickPickerNode(inst, "save") { it.viewIdResourceName == "android:id/button1" && it.isClickable }
        return uri
    }

    private fun assertDocument(inst: Instrumentation, uri: Uri, name: String, bytes: ByteArray) {
        val resolver = inst.targetContext.contentResolver
        val row = resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)
            ?: throw AssertionError("retry owned SAF row missing: $name")
        row.use {
            requireAssertion(it.moveToFirst() && it.getString(0) == name && it.getLong(1) == bytes.size.toLong()) {
                "retry owned SAF row name/size mismatch: $name"
            }
            requireAssertion(!it.moveToNext()) { "retry nonce URI returned multiple rows" }
        }
        val stream = resolver.openInputStream(uri) ?: throw AssertionError("retry owned SAF stream missing: $name")
        requireAssertion(stream.use { it.readBytes() }.contentEquals(bytes)) {
            "retry owned SAF destination did not contain the complete original ZIP: $name"
        }
    }

    internal fun deleteOwnedDocument(inst: Instrumentation, uri: Uri, name: String) {
        val resolver = inst.targetContext.contentResolver
        val exists = try {
            val row = resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
                ?: throw AssertionError("retry owned cleanup cursor missing: $name")
            row.use {
                if (!it.moveToFirst()) false else {
                    requireAssertion(it.getString(0) == name) { "retry refusing cleanup of another document" }
                    true
                }
            }
        } catch (_: FileNotFoundException) {
            false
        }
        if (exists) requireAssertion(DocumentsContract.deleteDocument(resolver, uri)) {
            "retry could not delete its nonce-owned document: $name"
        }
    }

    @Suppress("DEPRECATION")
    private fun bundleValues(bundle: Bundle): Map<String, Any?> = bundle.keySet().associateWith { bundle.get(it) }

    private fun assertState(actual: Bundle?, expected: Map<String, Any?>, stage: String) {
        requireAssertion(actual != null && bundleValues(actual) == expected) {
            "retry $stage changed the exact handle, expiry, or full preview: expected=$expected actual=${actual?.let(::bundleValues)}"
        }
    }

    internal fun dialogButton(inst: Instrumentation, label: String) {
        waitFor("dialog button $label") {
            inst.uiAutomation.rootInActiveWindow?.let { root -> nodes(root).any { it.text?.toString() == label && it.isClickable } } == true
        }
        val root = inst.uiAutomation.rootInActiveWindow ?: throw AssertionError("retry dialog missing: $label")
        requireAssertion(nodes(root).first { it.text?.toString() == label && it.isClickable }
            .performAction(AccessibilityNodeInfo.ACTION_CLICK)) { "retry dialog click failed: $label" }
    }

    internal fun hasDialogText(inst: Instrumentation, text: String): Boolean =
        inst.uiAutomation.rootInActiveWindow?.let { root -> nodes(root).any { it.text?.toString() == text } } == true

    internal fun pickerRoot(inst: Instrumentation): AccessibilityNodeInfo? =
        inst.uiAutomation.rootInActiveWindow?.takeIf { it.packageName?.toString()?.endsWith(".documentsui") == true }

    private fun clickPickerNode(inst: Instrumentation, label: String, matches: (AccessibilityNodeInfo) -> Boolean) {
        waitFor("picker click $label") {
            // A drawer transition can invalidate the node between observation and click.
            // Re-query only after a rejected action; stop immediately when it is accepted.
            var target = pickerRoot(inst)?.let { nodes(it).firstOrNull(matches) }
            while (target != null && !target.isClickable) target = target.parent
            target?.let { it.isVisibleToUser && it.isEnabled && it.performAction(AccessibilityNodeInfo.ACTION_CLICK) } == true
        }
    }

    internal fun views(view: View): List<View> = listOf(view) +
        if (view is ViewGroup) (0 until view.childCount).flatMap { views(view.getChildAt(it)) } else emptyList()

    private fun nodes(node: AccessibilityNodeInfo): List<AccessibilityNodeInfo> = listOf(node) +
        (0 until node.childCount).mapNotNull { node.getChild(it) }.flatMap { nodes(it) }

    private fun waitFor(label: String, predicate: () -> Boolean) {
        val end = SystemClock.uptimeMillis() + 10000
        while (SystemClock.uptimeMillis() < end) {
            if (predicate()) return
            SystemClock.sleep(50)
        }
        throw AssertionError("retry environment/flow timeout: $label")
    }

    private inline fun requireAssertion(value: Boolean, message: () -> String) {
        if (!value) throw AssertionError(message())
    }

    private fun sha(bytes: ByteArray): String = MessageDigest.getInstance("SHA-256").digest(bytes)
        .joinToString("") { "%02x".format(it.toInt() and 255) }

    private class CleanupObserver : DoctorRuntimeListener {
        val results = LinkedBlockingQueue<DoctorUiResult>()
        override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
        override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
    }

    private const val TAG = "DoctorExportRetryDeviceProbe"
}
