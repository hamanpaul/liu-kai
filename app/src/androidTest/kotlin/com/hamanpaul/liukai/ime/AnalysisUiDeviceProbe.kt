package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityService
import android.app.Activity
import android.app.AlertDialog
import android.app.Application
import android.app.Instrumentation
import android.app.UiAutomation
import android.content.ActivityNotFoundException
import android.content.ContentProvider
import android.content.ContentResolver
import android.content.ContentValues
import android.content.Context
import android.content.ContextWrapper
import android.content.DialogInterface
import android.content.Intent
import android.content.res.AssetFileDescriptor
import android.content.res.Configuration
import android.database.Cursor
import android.graphics.Rect
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.Process
import android.os.SystemClock
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import android.util.Base64
import android.util.Log
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.accessibility.AccessibilityNodeInfo
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.view.inspector.WindowInspector
import android.widget.Button
import android.widget.EditText
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AnalysisStore
import com.hamanpaul.liukai.analysis.AnalysisWorker
import com.hamanpaul.liukai.analysis.AndroidAnalysisController
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.CodeUnavailableReason
import com.hamanpaul.liukai.core.analysis.ConfirmedPair
import com.hamanpaul.liukai.core.analysis.EngineObservation
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.core.table.TableImporter
import com.hamanpaul.liukai.settings.AnalysisActivity
import com.hamanpaul.liukai.settings.SettingsActivity
import java.io.ByteArrayOutputStream
import java.io.File
import java.lang.ref.WeakReference
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardOpenOption.CREATE_NEW
import java.nio.file.StandardOpenOption.WRITE
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import org.json.JSONObject

/** Exercises the settings entry and real controls on the owned synthetic emulator. */
internal object AnalysisUiDeviceProbe {
    fun run(inst: Instrumentation): String = Probe(inst).run()
    fun runData(inst: Instrumentation): String = Probe(inst).runData()
    fun runExport(inst: Instrumentation): String = Probe(inst).runExport()
    fun runExportErrors(inst: Instrumentation): String = Probe(inst).runExportErrors()
    fun runExportRotation(inst: Instrumentation): String = Probe(inst).runExportRotation()
    fun runFaultRecovery(inst: Instrumentation): String = Probe(inst).runFaultRecovery()
    fun runLoadRecovery(inst: Instrumentation): String = Probe(inst).runLoadRecovery()

    private class Probe(private val inst: Instrumentation) {
        private val context = inst.targetContext
        private val ui = inst.uiAutomation
        private val store = AnalysisStore(File(context.filesDir, "analysis"))

        fun run(): String {
            verifyFixture()
            val baseline = prepareOffFixture()
            val settings = inst.startActivitySync(Intent(context, SettingsActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_MULTIPLE_TASK)
            })
            try {
                click("settings_entry", "輸入分析")
                await("runtime_guard_ready") {
                    find("啟用輸入分析")?.isEnabled == true && onMain {
                        AnalysisRuntime.get(context).state.let {
                            it.ready && !it.pending && !it.captureEnabled && it.savedSnapshot == baseline
                        }
                    }
                }
                val (controller, beforeGuard) = onMain {
                    val current = AnalysisRuntime.get(context)
                    current to current.state
                }
                val beforeGuardBytes = ownedSnapshotBytes()
                check(Looper.myLooper() !== Looper.getMainLooper()) {
                    "stage=analysis_ui_runtime_guard expected instrumentation background thread"
                }
                val rejected = runCatching { AnalysisRuntime.get(context) }.exceptionOrNull()
                check(rejected is IllegalStateException && rejected.message == "analysis runtime requires the main thread") {
                    "stage=analysis_ui_runtime_guard expected main-thread rejection, got $rejected"
                }
                check(onMain {
                    val current = AnalysisRuntime.get(context)
                    current === controller && current.state == beforeGuard
                }) { "stage=analysis_ui_runtime_guard changed shared controller or state" }
                check(store.load() == baseline && ownedSnapshotBytes().contentEquals(beforeGuardBytes)) {
                    "stage=analysis_ui_runtime_guard changed saved fixture"
                }
                Log.i(TAG, "stage=analysis_ui_runtime_guard background_rejected=true controller_state_preserved=true saved_bytes_preserved=true")
                click("enable_control", "啟用輸入分析")
                Log.i(TAG, "stage=analysis_ui_enable_control_clicked baseline_off=true")
                assertConsentDialog()
                check(store.load() == baseline) { "stage=analysis_ui_consent_requested wrote before consent" }
                click("cancel_consent", "取消")
                await("consent_cancelled") { find("啟用輸入分析") != null && find(CONSENT_TITLE) == null }
                check(store.load() == baseline) { "stage=analysis_ui_consent_cancelled changed saved control" }

                click("reopen_consent", "啟用輸入分析")
                assertConsentDialog()
                click("accept_consent", "同意並啟用")
                await("saved_on_ui") { find("已儲存設定：開啟") != null }
                val saved = store.load()
                check(saved != null && saved.control.enabled && saved.control.consentVersion == 1 &&
                    saved.pairs.isEmpty() && saved.observations.isEmpty()) {
                    "stage=analysis_ui_saved_on_store expected durable enabled control and empty data"
                }
                click("stop_capture", "停止並儲存")
                await("saved_off_ui") { find("已儲存設定：關閉") != null }
                check(store.load()?.control?.let { !it.enabled && it.consentVersion == 1 } == true) {
                    "stage=analysis_ui_saved_off_store expected durable disabled control"
                }
                return "Analysis UI controls verified: settings_entry=true consent_cancelled=true saved_on=true saved_off=true. " +
                    "Analysis runtime guard verified: background_rejected=true controller_state_preserved=true saved_bytes_preserved=true."
            } finally {
                onMain { settings.finishAndRemoveTask() }
            }
        }

        fun runData(): String {
            verifyFixture()
            prepareOffFixture()
            shell("ime enable $IME")
            shell("ime set $IME")
            check(shell("settings get secure default_input_method").trim() == IME) { "stage=analysis_ui_data_selected_ime" }
            val settings = inst.startActivitySync(Intent(context, SettingsActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_MULTIPLE_TASK)
            })
            var failure: Throwable? = null
            try {
                click("data_settings_entry", "輸入分析")
                click("data_enable", "啟用輸入分析")
                assertConsentDialog()
                click("data_consent", "同意並啟用")
                await("data_enabled") { find("已儲存設定：開啟") != null }
                val emptyOn = awaitSnapshot("data_empty_on") {
                    it.control.enabled && it.pairs.isEmpty() && it.observations.isEmpty()
                }
                val beforeEmptyConfirmation = ownedSnapshotBytes()
                for (label in listOf(WRONG_FIELD, CORRECT_FIELD)) {
                    val field = seek("data_empty_pair_field", fromTop = true) {
                        findEditor(it, label, context.packageName)
                    }
                    val text = field.text?.toString().orEmpty()
                    check(text.isEmpty() || (field.isShowingHintText &&
                        field.hintText?.toString() == label && text == label)) {
                        "stage=analysis_ui_data_pair_not_empty"
                    }
                }
                pageClick("data_empty_pair_confirm", CONFIRM_PAIR)
                val invalidPairMessage = "操作未儲存。請確認兩欄均有文字、沒有控制字元，且各不超過 64 個 Unicode 字元。"
                seek("data_empty_pair_rejected", fromTop = true) { nodes ->
                    nodes.firstOrNull { it.text?.toString() == invalidPairMessage }
                }
                check(store.load() == emptyOn && ownedSnapshotBytes().contentEquals(beforeEmptyConfirmation)) {
                    "stage=analysis_ui_data_empty_pair_changed_saved_data"
                }
                check(onMain { AnalysisRuntime.get(context).state.let { state ->
                    state.ready && !state.pending && state.captureEnabled && state.savedSnapshot == emptyOn &&
                        state.generation == emptyOn.control.generation && state.lastNotSaved ==
                        com.hamanpaul.liukai.analysis.AndroidAnalysisController.Failure.INVALID_COMMAND
                } }) { "stage=analysis_ui_data_empty_pair_not_saved_state" }
                Log.i(TAG, "stage=analysis_ui_data_empty_pair_rejected saved_bytes_preserved=true")
                val invisiblePair = PairKey("a\u00A0b", "c\u200Bd")
                fillPair(invisiblePair)
                pageClick("data_invisible_pair_confirm", CONFIRM_PAIR)
                awaitSnapshot("data_invisible_pair_persisted") { it.pairs.singleOrNull()?.key == invisiblePair }
                seek("data_invisible_pair_visible") { nodes ->
                    nodes.firstOrNull { it.text?.toString()?.startsWith("錯誤：\"a\\u00A0b\"\n正確：\"c\\u200Bd\"\n") == true }
                }
                pageClick("data_invisible_pair_remove", "刪除此配對")
                awaitSnapshot("data_invisible_pair_removed") { it.pairs.isEmpty() && it.observations.isEmpty() }
                val escapedPair = PairKey("a\"b", "c\\d")
                var escapedFailure: Throwable? = null
                try {
                    fillPair(escapedPair)
                    pageClick("data_escaped_pair_confirm", CONFIRM_PAIR)
                    val escaped = awaitSnapshot("data_escaped_pair_persisted") {
                        it.pairs.singleOrNull()?.let { pair -> pair.key == escapedPair && pair.count == 1L } == true &&
                            it.observations.isEmpty()
                    }
                    val boundary = "錯誤：\"a\\\"b\"\n正確：\"c\\\\d\"\n"
                    seek("data_escaped_pair_visible") { nodes ->
                        nodes.firstOrNull { it.text?.toString()?.startsWith(boundary) == true }
                    }
                    val decoded = AnalysisCodec.decode(ownedSnapshotBytes())
                    check(decoded == escaped && decoded.pairs.single().key == PairKey("a\"b", "c\\d")) {
                        "stage=analysis_ui_data_escaped_pair_TSV_changed_original_text"
                    }
                    Log.i(TAG, "stage=analysis_ui_data_escaped_pair verified_visible=true persisted_original=true")
                } catch (caught: Throwable) {
                    escapedFailure = caught
                    throw caught
                } finally {
                    try {
                        if (store.load()?.pairs?.singleOrNull()?.key == escapedPair) {
                            pageClick("data_escaped_pair_remove", "刪除此配對")
                            awaitSnapshot("data_escaped_pair_removed") { it.pairs.isEmpty() && it.observations.isEmpty() }
                        }
                    } catch (cleanup: Throwable) {
                        if (escapedFailure == null) throw cleanup
                        escapedFailure.addSuppressed(cleanup)
                    }
                }
                check(store.load() == emptyOn && ownedSnapshotBytes().contentEquals(beforeEmptyConfirmation)) {
                    "stage=analysis_ui_data_escaped_pair_cleanup_changed_original_snapshot"
                }
                fillPair(EXACT_PAIR)
                pageClick("data_confirm", CONFIRM_PAIR)
                Log.i(TAG, "stage=analysis_ui_data_confirm_clicked fields_exact=true")
                val first = awaitSnapshot("data_exact_pair_persisted") {
                    it.pairs.singleOrNull()?.let { pair -> pair.key == EXACT_PAIR && pair.count == 1L &&
                        pair.category == PairCategory.UNKNOWN } == true && it.observations.isEmpty()
                }.pairs.single()

                pageClick("data_reconfirm", CONFIRM_PAIR)
                val second = awaitSnapshot("data_reconfirmed") {
                    it.pairs.singleOrNull()?.let { pair -> pair.key == EXACT_PAIR && pair.count == 2L } == true
                }.pairs.single()
                check(second.firstSeenUtcMs == first.firstSeenUtcMs && second.lastSeenUtcMs >= first.lastSeenUtcMs) {
                    "stage=analysis_ui_data_reconfirmed_time"
                }
                assertPrivateForm()
                assertOrdinaryObservation()

                fillPair(OTHER_PAIR)
                pageClick("data_other_pair", CONFIRM_PAIR)
                awaitSnapshot("data_second_key") { it.pairs.any { pair -> pair.key == OTHER_PAIR && pair.count == 1L } }
                seek("data_pair_boundaries") { nodes -> nodes.firstOrNull { it.text?.toString()?.contains(EXACT_BOUNDARY) == true } }
                seek("data_observation_section") { nodes -> nodes.firstOrNull { it.text?.toString() == "引擎觀察（1）" } }

                pageClick("data_stop", "停止並儲存")
                val off = awaitSnapshot("data_off_saved") { !it.control.enabled && it.control.consentVersion == 1 }
                val inactive = seek("data_confirm_off") { nodes -> nodes.firstOrNull { it.text?.toString() == CONFIRM_PAIR } }
                check(!inactive.isEnabled) { "stage=analysis_ui_data_off_manual remains available" }
                pageClick("data_category_edit", "編輯分類")
                click("data_category_value", "錯字")
                val classified = awaitSnapshot("data_category_persisted") {
                    it.pairs.any { pair -> pair == second.copy(category = PairCategory.TYPO) }
                }
                check(classified.observations == off.observations && classified.control == off.control) {
                    "stage=analysis_ui_data_off_category changed control or observation"
                }
                // The count-2 pair ranks first. Its category edit leaves the count and times untouched.
                pageClick("data_delete_top_pair", "刪除此配對")
                awaitSnapshot("data_ranked_pair_deleted") { it.pairs.singleOrNull()?.key == OTHER_PAIR }
                pageClick("data_delete_observation", "刪除此觀察")
                val beforeClear = awaitSnapshot("data_observation_deleted") { it.observations.isEmpty() }

                pageClick("data_clear_request", "清除並停用")
                await("data_clear_confirmation") { find("清除輸入分析資料？") != null }
                check(store.load() == beforeClear) { "stage=analysis_ui_data_clear_before_confirmation" }
                click("data_cancel_clear", "取消")
                await("data_clear_cancelled") { find("清除輸入分析資料？") == null }
                check(store.load() == beforeClear) { "stage=analysis_ui_data_clear_cancel_changed_store" }
                pageClick("data_clear_again", "清除並停用")
                click("data_confirm_clear", "清除")
                awaitSnapshot("data_cleared") { it.pairs.isEmpty() && it.observations.isEmpty() &&
                    !it.control.enabled && it.control.consentVersion == 0 }
                return "Analysis UI data verified: exact_pair=true count=2 private_fields=2 positive_observation=1 " +
                    "ranked_delete=true off_edit_preserved_times=true off_delete=true clear_reset_consent=true. " +
                    "Analysis UI invalid pair verified: blank_pair_rejected=true prior_bytes_unchanged=true valid_pair_retry=true. " +
                    "Analysis UI escaping verified: visible_quote_backslash=true persisted_original=true invisible_characters=2."
            } catch (caught: Throwable) {
                failure = caught
                throw caught
            } finally {
                try {
                    if (store.load()?.control?.enabled == true) {
                        pageClick("data_cleanup_stop", "停止並儲存")
                        awaitSnapshot("data_cleanup_off") { !it.control.enabled }
                    }
                } catch (cleanup: Throwable) {
                    if (failure == null) throw cleanup
                    failure.addSuppressed(cleanup)
                } finally {
                    onMain { settings.finishAndRemoveTask() }
                }
            }
        }

        private fun assertPrivateForm() {
            val before = checkNotNull(store.load()) { "stage=analysis_ui_data_private_baseline" }
            val fields = listOf(WRONG_FIELD to EXACT_PAIR.wrong, CORRECT_FIELD to EXACT_PAIR.correct)
            for ((field, exact) in fields) {
                focusEditor(field, context.packageName, "SENSITIVE")
                rejectSyntheticCode("private", field, context.packageName, "SENSITIVE", exact)
            }
            if (imeState()?.optBoolean("windowShown") == true) key(KeyEvent.KEYCODE_BACK)
            pageClick("data_flush_private", "重新整理")
            await("data_refreshed_private") { find("已更新輸入分析資料。") != null }
            check(store.load() == before) { "stage=analysis_ui_data_private persisted ambient data or loss" }
        }

        fun runExport(): String {
            verifyFixture()
            prepareOffFixture()
            val settings = inst.startActivitySync(Intent(context, SettingsActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_MULTIPLE_TASK)
            })
            var createdDocument: String? = null
            var failure: Throwable? = null
            try {
                click("export_settings_entry", "輸入分析")
                pageClick("export_enable", "啟用輸入分析")
                assertConsentDialog()
                click("export_consent", "同意並啟用")
                await("export_saved_on") { find("已儲存設定：開啟") != null }
                fillPair(EXACT_PAIR)
                pageClick("export_confirm_seed", CONFIRM_PAIR)
                val seed = awaitSnapshot("export_seed_persisted") { it.control.enabled &&
                    it.pairs.singleOrNull()?.let { pair -> pair.key == EXACT_PAIR && pair.count == 1L } == true }

                pageClick("export_preview_control", PREVIEW_EXPORT)
                Log.i(TAG, "stage=analysis_ui_export_preview_clicked known_pair_count=1")
                await("export_reviewed_preview") { find(PREVIEW_TITLE) != null && find(PICK_LOCATION) != null }
                val frozen = ownedSnapshotBytes()
                check(frozen.contentEquals(AnalysisCodec.encode(seed))) { "stage=analysis_ui_export_reviewed_store_bytes" }
                assertCompletePreview(frozen)
                click("export_cancel_review", "取消")
                await("export_cancel_review_returned") { find(PREVIEW_TITLE) == null && find(PREVIEW_EXPORT) != null }
                check(ownedSnapshotBytes().contentEquals(frozen)) { "stage=analysis_ui_export_dialog_cancel changed storage" }

                openPreview("export_freeze")
                assertCompletePreview(frozen)
                val later = addAnotherPairAndStop()
                val latest = ownedSnapshotBytes()
                check(!latest.contentEquals(frozen) && latest.contentEquals(AnalysisCodec.encode(later))) {
                    "stage=analysis_ui_export_later_store_did_not_change"
                }
                await("export_original_preview_returned") { find(PREVIEW_TITLE) != null }
                assertCompletePreview(frozen)
                click("export_choose_location", PICK_LOCATION)
                InputPerformanceUiDeviceProbe.awaitPicker(inst)
                val filename = "liu-kai-analysis-ui-${SystemClock.uptimeMillis()}.tsv"
                check(documentStat(filename).isEmpty()) { "stage=analysis_ui_export_document_name_already_exists" }
                InputPerformanceUiDeviceProbe.saveInDownloads(inst, filename)
                createdDocument = filename
                await("export_provider_saved") { find("已儲存輸入分析 TSV。") != null }
                val exported = readDocument(filename)
                check(exported.contentEquals(frozen) && !exported.contentEquals(latest) && AnalysisCodec.decode(exported) == seed) {
                    "stage=analysis_ui_export_provider_written_bytes_differ_from_review"
                }
                check(store.load() == later && ownedSnapshotBytes().contentEquals(latest)) {
                    "stage=analysis_ui_export_provider_changed_current_store"
                }
                Log.i(TAG, "stage=analysis_ui_export_provider_verified frozen=true later_saved=true capture_off=true")

                openPreview("export_off_preview")
                val offPreview = ownedSnapshotBytes()
                assertCompletePreview(offPreview)
                click("export_off_choose_location", PICK_LOCATION)
                InputPerformanceUiDeviceProbe.awaitPicker(inst)
                closePicker()
                await("export_picker_cancelled") { find("已取消選擇匯出位置。") != null }
                check(store.load() == later && ownedSnapshotBytes().contentEquals(offPreview)) {
                    "stage=analysis_ui_export_picker_cancel changed storage"
                }
                return "Analysis UI export verified: complete_preview=true dialog_cancel=true frozen_provider_bytes=true " +
                    "later_data_preserved=true off_preview_and_picker=true picker_cancel=true."
            } catch (caught: Throwable) {
                failure = caught
                throw caught
            } finally {
                try {
                    closePicker()
                    if (store.load()?.control?.enabled == true) {
                        if (find(PREVIEW_TITLE) != null) click("export_cleanup_cancel_review", "取消")
                        pageClick("export_cleanup_stop", "停止並儲存")
                        awaitSnapshot("export_cleanup_off") { !it.control.enabled }
                    }
                } catch (cleanup: Throwable) {
                    if (failure == null) throw cleanup
                    failure.addSuppressed(cleanup)
                } finally {
                    onMain { settings.finishAndRemoveTask() }
                    createdDocument?.let { shell("rm -f /sdcard/Download/$it") }
                }
            }
        }

        private fun addAnotherPairAndStop(): AnalysisSnapshot {
            val secondPage = inst.startActivitySync(Intent(context, AnalysisActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_MULTIPLE_TASK)
            })
            try {
                fillPair(OTHER_PAIR)
                pageClick("export_later_confirm", CONFIRM_PAIR)
                awaitSnapshot("export_later_pair_saved") { it.control.enabled && it.pairs.size == 2 &&
                    it.pairs.any { pair -> pair.key == OTHER_PAIR && pair.count == 1L } }
                pageClick("export_later_stop", "停止並儲存")
                return awaitSnapshot("export_later_stopped") { !it.control.enabled && it.pairs.size == 2 }
            } finally {
                onMain { secondPage.finishAndRemoveTask() }
            }
        }

        private fun openPreview(stage: String) {
            pageClick(stage, PREVIEW_EXPORT)
            await("${stage}_review") { find(PREVIEW_TITLE) != null && find(PICK_LOCATION) != null }
        }

        private fun assertCompletePreview(expected: ByteArray) {
            val canonical = expected.toString(Charsets.UTF_8)
            check(canonical.endsWith('\n')) { "stage=analysis_ui_export_expected_canonical_terminator" }
            for (row in canonical.dropLast(1).lineSequence()) {
                val displayed = row.split('\t').joinToString(" ⇥ ", postfix = " ↵") { field ->
                    when (field) {
                        EXACT_PAIR.wrong -> "\"\\u0020\\u0020Aa𠮷\\u0020\""
                        EXACT_PAIR.correct -> "\"\\u0020aa💡\\u3000\""
                        else -> "\"$field\""
                    }
                }
                await("export_complete_preview_row") { find(displayed) != null }
            }
        }

        private fun ownedSnapshotBytes(): ByteArray {
            val file = File(context.filesDir, "analysis/snapshot.tsv")
            check(Files.isRegularFile(file.toPath(), NOFOLLOW_LINKS) && Os.stat(file.path).st_uid == Process.myUid() &&
                file.length() in 1L..1_048_576L) { "stage=analysis_ui_export_owned_snapshot" }
            return file.readBytes()
        }

        private fun closePicker() {
            fun visible() = ui.rootInActiveWindow?.packageName?.toString()?.endsWith(".documentsui") == true
            for (step in 0 until 10) {
                if (!visible()) return
                check(ui.performGlobalAction(AccessibilityService.GLOBAL_ACTION_BACK)) { "stage=analysis_ui_export_picker_back" }
                // 機器忙時選檔畫面會晚點才消失；太早再按一次返回會連底下的頁面一起關掉。
                val deadline = SystemClock.uptimeMillis() + 3_000L
                do SystemClock.sleep(400L) while (visible() && SystemClock.uptimeMillis() < deadline)
            }
            check(!visible()) {
                "stage=analysis_ui_export_picker_still_visible"
            }
        }

        private fun documentStat(filename: String): String = shell("stat -c %F:%s /sdcard/Download/$filename").trim()

        private fun readDocument(filename: String): ByteArray {
            val stat = documentStat(filename).split(':')
            check(stat.size == 2 && stat[0] in setOf("regular file", "regular empty file")) {
                "stage=analysis_ui_export_provider_document_type"
            }
            val size = stat[1].toLongOrNull()
            check(size != null && size in 1L..1_048_576L) { "stage=analysis_ui_export_provider_document_size" }
            return InputPerformanceUiDeviceProbe.shellBytes(inst, "cat /sdcard/Download/$filename").also {
                check(it.size.toLong() == size) { "stage=analysis_ui_export_provider_read_size" }
            }
        }

        fun runExportErrors(): String {
            verifyFixture()
            prepareOffFixture()
            return withInstances { instances -> withPage("export_errors") {
                exportError("ok_null_intent", BAD_LOCATION) { Instrumentation.ActivityResult(Activity.RESULT_OK, null) }
                exportError("ok_missing_uri", BAD_LOCATION) { Instrumentation.ActivityResult(Activity.RESULT_OK, Intent()) }
                exportError("ok_file_uri", BAD_LOCATION) {
                    Instrumentation.ActivityResult(Activity.RESULT_OK, Intent().setData(Uri.parse("file:///analysis-ui-fixture")))
                }
                exportError("launch_unavailable", "無法開啟儲存位置。請重新預覽。") { throw ActivityNotFoundException() }
                exportError("resolver_unavailable", "無法寫入輸入分析 TSV。請重新預覽。") {
                    val uri = Uri.parse("content://${context.packageName}.analysis-probe-no-provider/document/missing")
                    Instrumentation.ActivityResult(Activity.RESULT_OK, Intent().setData(uri))
                }
                val page = currentInstance(instances)
                openingOnly(page, null) { opened ->
                    exportError("provider_without_stream", "無法寫入輸入分析 TSV。請重新預覽。") {
                        Instrumentation.ActivityResult(Activity.RESULT_OK, Intent().setData(DOCUMENT_URI))
                    }
                    check(opened.get() == 1) { "stage=analysis_ui_export_error_provider_not_asked" }
                }
                pickTwice(page, "cancelled", "已取消選擇匯出位置。") {
                    Instrumentation.ActivityResult(Activity.RESULT_CANCELED, null)
                }
                pickTwice(page, "unavailable", "無法開啟儲存位置。請重新預覽。") { throw ActivityNotFoundException() }
                assertForeignResultIgnored(page)
                assertReplacedDialogStillOwned(instances)
                openPreview("export_errors_retry")
                click("export_errors_retry_cancel", "取消")
                await("export_errors_retry_returned") { find(PREVIEW_TITLE) == null && find(PREVIEW_EXPORT) != null }
                "Analysis UI export errors verified: result_fixtures=3 launch_fixture=1 resolver_failure=1 unchanged=true retry=true. " +
                    "Analysis UI export boundaries verified: missing_stream=true repeated_pick_once=true " +
                    "foreign_result_ignored=true replaced_dialog_dismissed=true."
            } }
        }

        /** 在同一輪訊息內連按兩次「選擇儲存位置」：兩次點擊都會送達，但只能開啟一次選檔畫面。 */
        private fun pickTwice(page: AnalysisActivity, stage: String, expected: String, result: () -> Instrumentation.ActivityResult) {
            openPreview("export_twice_$stage")
            val baseline = ownedSnapshotBytes()
            val launches = AtomicInteger()
            picking({ launches.incrementAndGet(); result() }) {
                onMain {
                    val pick = reviewDialog(page).getButton(DialogInterface.BUTTON_POSITIVE)
                    repeat(2) { check(pick.performClick()) { "stage=analysis_ui_export_twice_${stage}_click" } }
                }
                await("export_twice_${stage}_reported") { find(expected) != null }
                inst.waitForIdleSync()
                check(launches.get() == 1 && find(expected) != null && ownedSnapshotBytes().contentEquals(baseline)) {
                    "stage=analysis_ui_export_twice_$stage launches=${launches.get()}"
                }
            }
        }

        /** 等待選檔結果時收到其他要求代碼的結果，不影響接著寫出的內容。 */
        private fun assertForeignResultIgnored(page: AnalysisActivity) {
            openPreview("export_foreign")
            val reviewed = ownedSnapshotBytes()
            val document = File.createTempFile("analysis-ui-export-", ".tsv", context.cacheDir)
            try {
                openingOnly(page, document) {
                    picking({
                        AnalysisActivity::class.java.getDeclaredMethod("onActivityResult",
                            Integer.TYPE, Integer.TYPE, Intent::class.java).apply { isAccessible = true }
                            .invoke(page, FOREIGN_REQUEST, Activity.RESULT_CANCELED, null)
                        Instrumentation.ActivityResult(Activity.RESULT_OK, Intent().setData(DOCUMENT_URI))
                    }) {
                        click("export_foreign_choose", PICK_LOCATION)
                        await("export_foreign_saved") { find("已儲存輸入分析 TSV。") != null }
                    }
                }
                check(document.readBytes().contentEquals(reviewed)) { "stage=analysis_ui_export_foreign_bytes" }
            } finally {
                check(document.delete()) { "stage=analysis_ui_export_foreign_cleanup" }
            }
        }

        /** 預覽關閉的通知晚於下一個對話框開啟時，頁面仍記得新的對話框，重建時會一併關閉。 */
        private fun assertReplacedDialogStillOwned(instances: AnalysisInstances) {
            openPreview("export_replaced")
            val page = currentInstance(instances)
            val before = checkNotNull(store.load())
            val replacement = onMain {
                check(reviewDialog(page).getButton(DialogInterface.BUTTON_NEGATIVE).performClick())
                check(views(page.window.decorView).filterIsInstance<Button>()
                    .single { it.text?.toString() == "清除並停用" }.performClick())
                reviewDialog(page)
            }
            await("export_replaced_shown") { find("清除輸入分析資料？") != null && find(PREVIEW_TITLE) == null }
            onMain {
                check(reviewDialog(page) === replacement && replacement.isShowing) { "stage=analysis_ui_export_replaced_forgotten" }
                page.recreate()
            }
            awaitReplacement("export_replaced_recreated", instances, page)
            check(onMain { !replacement.isShowing } && store.load() == before) { "stage=analysis_ui_export_replaced_leaked" }
            await("export_replaced_closed") { find("清除輸入分析資料？") == null && find(PREVIEW_EXPORT)?.isEnabled == true }
        }

        private fun reviewDialog(page: AnalysisActivity): AlertDialog = field(page, "dialog")

        /** 執行 [action] 期間，開啟選檔畫面的要求改由 [result] 回答。 */
        private fun picking(result: () -> Instrumentation.ActivityResult, action: () -> Unit) {
            val monitor = object : Instrumentation.ActivityMonitor() {
                override fun onStartActivity(intent: Intent) =
                    if (intent.action == Intent.ACTION_CREATE_DOCUMENT) result() else null
            }
            inst.addMonitor(monitor)
            try {
                action()
            } finally {
                inst.removeMonitor(monitor)
            }
        }

        /** 執行 [action] 期間，[page] 匯出時只會開啟 [document]；null 重現提供者沒有給出串流。 */
        private fun openingOnly(page: AnalysisActivity, document: File?, action: (AtomicInteger) -> Unit) {
            val opened = AtomicInteger()
            val resolver = ContentResolver.wrap(object : ContentProvider() {
                override fun openAssetFile(uri: Uri, mode: String): AssetFileDescriptor? {
                    check(uri == DOCUMENT_URI) { "stage=analysis_ui_export_unexpected_document" }
                    opened.incrementAndGet()
                    return document?.let {
                        AssetFileDescriptor(ParcelFileDescriptor.open(it, ParcelFileDescriptor.parseMode(mode)),
                            0L, AssetFileDescriptor.UNKNOWN_LENGTH)
                    }
                }
                override fun onCreate() = true
                override fun query(uri: Uri, projection: Array<String>?, selection: String?,
                                   selectionArgs: Array<String>?, sortOrder: String?): Cursor? = null
                override fun getType(uri: Uri): String? = null
                override fun insert(uri: Uri, values: ContentValues?): Uri? = null
                override fun delete(uri: Uri, selection: String?, selectionArgs: Array<String>?) = 0
                override fun update(uri: Uri, values: ContentValues?, selection: String?, selectionArgs: Array<String>?) = 0
            })
            val application = object : ContextWrapper(page.applicationContext) {
                override fun getContentResolver() = resolver
            }
            val original = page.baseContext
            val base = ContextWrapper::class.java.getDeclaredField("mBase").apply { isAccessible = true }
            onMain {
                base.set(page, object : ContextWrapper(original) {
                    override fun getApplicationContext(): Context = application
                })
            }
            try {
                action(opened)
            } finally {
                onMain { base.set(page, original) }
            }
        }

        private fun <T> withInstances(action: (AnalysisInstances) -> T): T {
            val application = context.applicationContext as Application
            val instances = AnalysisInstances()
            onMain { application.registerActivityLifecycleCallbacks(instances) }
            try {
                return action(instances)
            } finally {
                onMain { application.unregisterActivityLifecycleCallbacks(instances) }
            }
        }

        @Suppress("UNCHECKED_CAST")
        private fun <T> field(owner: Any, name: String): T =
            owner.javaClass.getDeclaredField(name).apply { isAccessible = true }.get(owner) as T

        private fun exportError(stage: String, expected: String, result: () -> Instrumentation.ActivityResult) {
            openPreview("export_error_$stage")
            val control = checkNotNull(store.load())
            val baseline = ownedSnapshotBytes()
            val intercepted = AtomicBoolean()
            val monitor = object : Instrumentation.ActivityMonitor() {
                override fun onStartActivity(intent: Intent): Instrumentation.ActivityResult? {
                    if (intent.action != Intent.ACTION_CREATE_DOCUMENT) return null
                    intercepted.set(true)
                    return result()
                }
            }
            inst.addMonitor(monitor)
            try {
                click("export_error_${stage}_choose", PICK_LOCATION)
                await("export_error_${stage}_reported") { find(expected) != null }
                check(intercepted.get() && find("已儲存輸入分析 TSV。") == null && find(PICK_LOCATION) == null &&
                    store.load() == control && ownedSnapshotBytes().contentEquals(baseline)) {
                    "stage=analysis_ui_export_error_${stage}_changed_state_or_claimed_success"
                }
                Log.i(TAG, "stage=analysis_ui_export_error_$stage intercepted=true unchanged=true")
            } finally {
                inst.removeMonitor(monitor)
            }
        }

        fun runExportRotation(): String {
            verifyFixture()
            prepareOffFixture()
            val application = context.applicationContext as Application
            val instances = AnalysisInstances()
            val autoRotate = shell("settings get system accelerometer_rotation").trim() == "1"
            val baseRotation = shell("settings get system user_rotation").trim().toIntOrNull() ?: UiAutomation.ROTATION_FREEZE_0
            check(baseRotation in UiAutomation.ROTATION_FREEZE_0..UiAutomation.ROTATION_FREEZE_270) {
                "stage=analysis_ui_rotation_fixture_orientation"
            }
            onMain { application.registerActivityLifecycleCallbacks(instances) }
            var createdDocument: String? = null
            var rotated = false
            var failure: Throwable? = null
            try {
                return withPage("rotation", stopOnExit = true) {
                    enableOnPage("rotation")
                    fillPair(EXACT_PAIR)
                    val old = currentInstance(instances)
                    await("rotation_manual_ready") {
                        onMain { !AnalysisRuntime.get(context).state.pending }
                    }
                    onMain {
                        val confirm = views(old.window.decorView).filterIsInstance<Button>()
                            .firstOrNull { it.text?.toString() == CONFIRM_PAIR && it.isEnabled && it.isShown }
                        check(confirm?.performClick() == true && AnalysisRuntime.get(context).state.pending) {
                            "stage=analysis_ui_rotation_manual_pending"
                        }
                        old.recreate()
                    }
                    val requester = awaitReplacement("rotation_manual_recreated", instances, old)
                    val reviewed = awaitSnapshot("rotation_manual_saved_once") {
                        it.pairs.singleOrNull()?.let { pair -> pair.key == EXACT_PAIR && pair.count == 1L } == true
                    }
                    await("rotation_form_recreated_empty") {
                        onMain {
                            val inputs = views(requester.window.decorView).filterIsInstance<EditText>().toList()
                            inputs.size == 2 && inputs.all { it.text.isEmpty() && !it.isSaveEnabled }
                        }
                    }
                    pageClick("rotation_refresh_after_manual", "重新整理")
                    await("rotation_manual_refreshed") { find("已更新輸入分析資料。") != null }
                    check(store.load() == reviewed) { "stage=analysis_ui_rotation_manual_replayed" }
                    Log.i(TAG, "stage=analysis_ui_rotation_manual_recreated pending_on_request=true persisted_count=1")

                    openPreview("rotation_before_config")
                    val baseline = ownedSnapshotBytes()
                    val originalOrientation = onMain { requester.resources.configuration.orientation }
                    val targetRotation = if (originalOrientation == Configuration.ORIENTATION_LANDSCAPE) {
                        UiAutomation.ROTATION_FREEZE_0
                    } else UiAutomation.ROTATION_FREEZE_90
                    check(ui.setRotation(targetRotation)) { "stage=analysis_ui_rotation_config_request" }
                    rotated = true
                    val rotatedActivity = awaitReplacement("rotation_config_recreated", instances, requester)
                    await("rotation_config_invalidate_review") { find(PREVIEW_TITLE) == null && find(PICK_LOCATION) == null &&
                        onMain { rotatedActivity.resources.configuration.orientation != originalOrientation } }
                    seek("rotation_new_review_required", fromTop = true) { nodes ->
                        nodes.firstOrNull { it.text?.toString() == PREVIEW_EXPORT && it.isEnabled }
                    }
                    awaitSnapshot("rotation_config_store_unchanged") { it == reviewed }
                    Log.i(TAG, "stage=analysis_ui_rotation_config_recreated changed=true old_review_absent=true")

                    check(ui.setRotation(baseRotation)) { "stage=analysis_ui_rotation_config_restore_request" }
                    await("rotation_config_restored") {
                        val owner = instances.current.get()
                        onMain { owner != null && owner !== rotatedActivity && !owner.isDestroyed &&
                            owner.resources.configuration.orientation == originalOrientation }
                    }
                    openPreview("rotation_before_picker")
                    val caller = currentInstance(instances)
                    click("rotation_launch_picker", PICK_LOCATION)
                    InputPerformanceUiDeviceProbe.awaitPicker(inst)
                    await("rotation_picker_stopped_saved") { instances.stopped.get() === caller && instances.saved.get() === caller }
                    await("rotation_picker_release") { onMain { caller.isDestroyed || caller.releaseInstance() } }
                    await("rotation_picker_destroyed") { onMain { caller.isDestroyed && !caller.isFinishing } }
                    Log.i(TAG, "stage=analysis_ui_rotation_picker_caller_destroyed saved=true finishing=false")
                    val filename = "liu-kai-analysis-ui-${SystemClock.uptimeMillis()}.tsv"
                    check(documentStat(filename).isEmpty()) { "stage=analysis_ui_rotation_document_name_already_exists" }
                    InputPerformanceUiDeviceProbe.saveInDownloads(inst, filename)
                    createdDocument = filename
                    awaitReplacement("rotation_picker_replaced", instances, caller)
                    await("rotation_late_picker_result_rejected") { find("匯出預覽已失效。請重新預覽。") != null }
                    check(documentStat(filename) in setOf("regular empty file:0", "regular file:0") &&
                        find("已儲存輸入分析 TSV。") == null) { "stage=analysis_ui_rotation_late_result_wrote" }
                    awaitSnapshot("rotation_late_store_unchanged") { it == reviewed }
                    check(ownedSnapshotBytes().contentEquals(baseline)) { "stage=analysis_ui_rotation_late_store_bytes" }
                    pageClick("rotation_stop", "停止並儲存")
                    awaitSnapshot("rotation_stopped") { !it.control.enabled && it.pairs == reviewed.pairs }
                    "Analysis UI rotation verified: configuration_changed=true manual_once=true drafts_empty=true review_invalidated=true " +
                        "destroyed_picker_caller=true late_result_rejected=true provider_bytes=0."
                }
            } catch (caught: Throwable) {
                failure = caught
                throw caught
            } finally {
                try {
                    closePicker()
                    if (rotated) {
                        check(ui.setRotation(if (autoRotate) UiAutomation.ROTATION_UNFREEZE else baseRotation)) {
                            "stage=analysis_ui_rotation_fixture_restore"
                        }
                    }
                    createdDocument?.let { shell("rm -f /sdcard/Download/$it") }
                } catch (cleanup: Throwable) {
                    if (failure == null) throw cleanup
                    failure.addSuppressed(cleanup)
                } finally {
                    onMain {
                        instances.current.get()?.finishAndRemoveTask()
                        application.unregisterActivityLifecycleCallbacks(instances)
                    }
                }
            }
        }

        private fun currentInstance(instances: AnalysisInstances): AnalysisActivity {
            await("rotation_activity_observed") { instances.current.get() != null }
            return checkNotNull(instances.current.get())
        }

        private fun awaitReplacement(stage: String, instances: AnalysisInstances, old: AnalysisActivity): AnalysisActivity {
            await(stage) {
                val current = instances.current.get()
                onMain { current != null && current !== old && !current.isDestroyed && old.isDestroyed }
            }
            return checkNotNull(instances.current.get())
        }

        private fun views(view: View): Sequence<View> = sequence {
            yield(view)
            if (view is ViewGroup) for (index in 0 until view.childCount) yieldAll(views(view.getChildAt(index)))
        }

        fun runFaultRecovery(): String {
            verifyFixture()
            prepareOffFixture()
            return withPage("fault") {
                enableOnPage("fault")
                fillPair(EXACT_PAIR)
                pageClick("fault_seed_pair", CONFIRM_PAIR)
                val ready = awaitSnapshot("fault_baseline_saved") { it.control.enabled && it.control.consentVersion == 1 &&
                    it.pairs.singleOrNull()?.let { pair -> pair.key == EXACT_PAIR && pair.count == 1L } == true }
                await("fault_seed_ack") { onMain { !AnalysisRuntime.get(context).state.pending } }
                val baseline = ownedSnapshotBytes()
                val temp = File(context.filesDir, "analysis/snapshot.tsv.tmp")
                val pending = File(context.filesDir, "analysis/snapshot.pending")
                val knownBytes = "analysis UI owned fault fixture\n".toByteArray()
                check(!Files.exists(pending.toPath(), NOFOLLOW_LINKS)) { "stage=analysis_ui_fault_unexpected_pending" }
                Files.write(temp.toPath(), knownBytes, CREATE_NEW, WRITE, NOFOLLOW_LINKS)
                try {
                    requireOwnedRegular(temp)
                    Os.chmod(temp.path, OsConstants.S_IRUSR)
                    val errno = try {
                        Os.close(Os.open(temp.path, OsConstants.O_WRONLY or OsConstants.O_NOFOLLOW, 0))
                        null
                    } catch (failure: ErrnoException) {
                        failure.errno
                    }
                    check(errno == OsConstants.EACCES) { "stage=analysis_ui_fault_expected_eacces" }
                    Log.i(TAG, "stage=analysis_ui_fault_fixture seeded=true eacces=true")
                    pageClick("fault_stop_denied", "停止並儲存")
                    awaitFaultedStop("fault_stop_not_saved")
                    requireOwnedRegular(pending)
                    check(ownedSnapshotBytes().contentEquals(baseline) && temp.readBytes().contentEquals(knownBytes) &&
                        pending.readText() == "PENDING\n") { "stage=analysis_ui_fault_expected_owned_residue" }
                    val reason = try { store.load(); null } catch (failure: AnalysisStore.StoreException) { failure.failure }
                    check(reason == AnalysisStore.Failure.INCOMPLETE) { "stage=analysis_ui_fault_incomplete_expected" }

                    Os.chmod(temp.path, REPAIR_MODE)
                    pageClick("fault_refresh", "重新整理")
                    await("fault_readonly_viewed") { find("已更新輸入分析資料。") != null }
                    awaitFaultedStop("fault_read_did_not_recover")
                    check(ownedSnapshotBytes().contentEquals(baseline) && Files.exists(pending.toPath(), NOFOLLOW_LINKS)) {
                        "stage=analysis_ui_fault_read_changed_residue"
                    }
                    pageClick("fault_stop_retry", "停止並儲存")
                    await("fault_stop_retry_ack") { find("已儲存設定：關閉") != null && find(READ_WRITE_FAILURE) == null }
                    val saved = awaitSnapshot("fault_retry_store") { !it.control.enabled && it.control.consentVersion == 1 }
                    check(saved.pairs == ready.pairs && saved.observations == ready.observations &&
                        !Files.exists(temp.toPath(), NOFOLLOW_LINKS) && !Files.exists(pending.toPath(), NOFOLLOW_LINKS)) {
                        "stage=analysis_ui_fault_retry_durable"
                    }
                    "Analysis UI fault recovery verified: real_eacces=true saved_on_ram_off=true readonly_not_recovered=true retry_saved_off=true."
                } finally {
                    if (Files.exists(temp.toPath(), NOFOLLOW_LINKS)) {
                        requireOwnedRegular(temp)
                        Os.chmod(temp.path, REPAIR_MODE)
                    }
                }
            }
        }

        fun runLoadRecovery(): String {
            verifyFixture()
            val previous = store.load() ?: AnalysisSnapshot()
            check(previous.isPriorProbeSnapshot()) { "stage=analysis_ui_cold_existing_data" }
            // Cold-process fixture only. No access to AnalysisRuntime before the public settings entry.
            // This legal stored-format fixture tests rendering, not an Engine-produced event.
            val observedAt = System.currentTimeMillis().also { check(it > 0L) { "stage=analysis_ui_cold_fixture_time" } }
            val unavailable = EngineObservation(UNAVAILABLE_OBSERVATION, 1L, observedAt, observedAt)
            val seeded = previous.copy(observations = previous.observations + unavailable,
                control = previous.control.copy(enabled = true, consentVersion = 1,
                    generation = previous.control.generation + 1L))
            store.save(seeded)
            val baseline = ownedSnapshotBytes()
            val temp = File(context.filesDir, "analysis/snapshot.tsv.tmp")
            Files.createDirectory(temp.toPath())
            val recovered = try {
                withPage("cold") {
                    await("cold_initial_load_fault") { find(READ_WRITE_FAILURE) != null && find("重試讀取")?.isEnabled == true &&
                        find("目前收集：已停止") != null && find("尚未讀取已儲存的設定") != null }
                    Log.i(TAG, "stage=analysis_ui_cold_initial_fault store_seeded=true load_failed=true")
                    removeOwnedEmptyDirectory(temp)
                    pageClick("cold_retry_read", "重試讀取")
                    await("cold_read_success") { find("已讀取輸入分析資料。") != null }
                    awaitFaultedStop("cold_read_not_recovered")
                    check(store.load() == seeded && ownedSnapshotBytes().contentEquals(baseline)) {
                        "stage=analysis_ui_cold_retry_read_did_not_change_control"
                    }
                    val unavailablePrefix = "引擎拒絕：超出最長碼\n嘸蝦米／繁體　輸入碼：過長\n次數：1　最近："
                    val row = seek("cold_typed_unavailable_row") { nodes ->
                        nodes.firstOrNull { it.text?.toString()?.startsWith(unavailablePrefix) == true }
                    }
                    check(row.text?.toString()?.substringAfter(unavailablePrefix)?.isNotBlank() == true) {
                        "stage=analysis_ui_cold_typed_unavailable_recent"
                    }
                    pageClick("cold_stop_save", "停止並儲存")
                    await("cold_stop_durable") { find("已儲存設定：關閉") != null && find(READ_WRITE_FAILURE) == null }
                    val stopped = awaitSnapshot("cold_stop_store") { !it.control.enabled && it.control.consentVersion == 1 &&
                        it.pairs == seeded.pairs && it.observations == seeded.observations }
                    pageClick("cold_clear_owned_fixture", "清除並停用")
                    await("cold_clear_confirmation") { find("清除輸入分析資料？") != null }
                    check(store.load() == stopped) { "stage=analysis_ui_cold_clear_before_confirmation" }
                    click("cold_clear_owned_confirm", "清除")
                    val cleared = awaitSnapshot("cold_owned_fixture_cleared") {
                        !it.control.enabled && it.control.consentVersion == 0 && it.pairs.isEmpty() &&
                            it.observations.isEmpty() && it.control.generation == stopped.control.generation + 1L &&
                            it.control.dropped == 0L && it.control.pruned == 0L && it.control.clockRollback == 0L
                    }
                    await("cold_owned_fixture_clear_ack") { onMain {
                        AnalysisRuntime.get(context).state.let { !it.pending && !it.captureEnabled && it.savedSnapshot == cleared }
                    } }
                    check(ownedSnapshotBytes().contentEquals(AnalysisCodec.encode(cleared))) {
                        "stage=analysis_ui_cold_cleared_canonical_bytes"
                    }
                    "Analysis UI cold recovery verified: stored_on_fixture=true initial_load_fault=true read_did_not_recover=true stop_saved_off=true. " +
                        "Stored-format typed-unavailable row verified: reason=TOO_LONG count=1 clear_reset_consent=true."
                }
            } finally {
                if (Files.exists(temp.toPath(), NOFOLLOW_LINKS)) removeOwnedEmptyDirectory(temp)
            }
            return recovered + " " + runWaitingPages() + " " + runGenerationLimit()
        }

        /** 從未儲存過設定時，頁面等待讀取與等待回覆的情況；只在上面的合成資料已清空後執行。 */
        private fun runWaitingPages(): String {
            val cleared = checkNotNull(store.load())
            check(cleared == AnalysisSnapshot(control = AnalysisControl(generation = cleared.control.generation))) {
                "stage=analysis_ui_waiting_existing_data"
            }
            val controller = restartRuntime(null)

            // 讀取遲遲沒有完成：每 50 毫秒更新畫面，五秒後不再輪詢，回到頁面時才重新檢查
            var release = holdWorker(controller)
            onMain { controller.inspect { } }
            val opened = SystemClock.uptimeMillis()
            val page = startAnalysisPage()
            try {
                await("waiting_unsaved_shown") { find("尚未儲存設定（預設關閉）") != null && find("正在處理…") != null }
                val handler = field<Handler>(page, "mainHandler")
                val refresh = field<Runnable>(page, "refreshDuringLoad")
                fun polling() = onMain { handler.hasCallbacks(refresh) }
                check(polling()) { "stage=analysis_ui_waiting_not_polling" }
                await("waiting_poll_ended") { !polling() }
                check(SystemClock.uptimeMillis() - opened >= 5_000L && onMain { controller.state.pending }) {
                    "stage=analysis_ui_waiting_poll_ended_early"
                }
                release.countDown()
                await("waiting_saved") { onMain { !controller.state.pending && controller.state.savedSnapshot != null } }
                onMain {
                    inst.callActivityOnStop(page)
                    inst.callActivityOnStart(page)
                }
                await("waiting_returned") { find("已儲存設定：關閉") != null && find("正在處理…") == null }

                // 回覆在頁面關閉途中送達：不再更新這一頁
                release = holdWorker(controller)
                onMain {
                    refresh(page)
                    page.finish()
                    release.countDown()
                    awaitWorker(controller)
                    check(page.isFinishing && !page.isDestroyed) { "stage=analysis_ui_waiting_finishing" }
                }
                await("waiting_finishing_replied") { onMain { !controller.state.pending } }
                check(onMain { field<String>(page, "feedback") } == "") { "stage=analysis_ui_waiting_finishing_updated" }
                await("waiting_finished") { onMain { page.isDestroyed } }
            } finally {
                release.countDown()
                onMain { page.finishAndRemoveTask() }
            }

            // 回覆在頁面關閉後才送達，不論頁面是否已被回收
            for (collected in listOf(false, true)) {
                val late = holdWorker(controller)
                try {
                    val closed = closeWhileWaiting()
                    if (collected) {
                        await("waiting_page_collected") {
                            Runtime.getRuntime().gc()
                            System.runFinalization()
                            closed.get() == null
                        }
                    }
                    val held = if (collected) null else closed.get()
                    check(onMain { controller.state.pending }) { "stage=analysis_ui_waiting_closed_pending" }
                    late.countDown()
                    await("waiting_closed_replied") { onMain { !controller.state.pending } }
                    check(held == null || onMain { field<String>(held, "feedback") } == "") {
                        "stage=analysis_ui_waiting_closed_updated"
                    }
                } finally {
                    late.countDown()
                }
            }
            check(store.load() == AnalysisSnapshot()) { "stage=analysis_ui_waiting_store" }
            return "Analysis UI waiting pages verified: unsaved_shown=true polling_ended=true " +
                "finishing_skipped=true destroyed_skipped=true collected=true."
        }

        /** 世代已到上限時仍可清除，並告知之後無法再更新設定。 */
        private fun runGenerationLimit(): String {
            val limit = AnalysisSnapshot(control = AnalysisControl(generation = Long.MAX_VALUE))
            restartRuntime(limit.copy(pairs = listOf(ConfirmedPair(OTHER_PAIR, PairCategory.UNKNOWN, 1L, 1L, System.currentTimeMillis()))))
            val page = startAnalysisPage()
            try {
                pageClick("limit_clear", "清除並停用")
                click("limit_confirm_clear", "清除")
                await("limit_reported") { find("已清除資料並停用輸入分析。 已達設定更新上限。") != null }
                check(store.load() == limit) { "stage=analysis_ui_limit_store" }
            } finally {
                onMain { page.finishAndRemoveTask() }
            }
            restartRuntime(null)
            return "Analysis UI generation limit verified: cleared=true limit_reported=true."
        }

        /** 換掉共用的 controller，重現行程剛啟動時讀到 [stored]；null 為從未儲存過。只用於這裡產生的合成資料。 */
        private fun restartRuntime(stored: AnalysisSnapshot?): AndroidAnalysisController {
            check(File(context.filesDir, "analysis/snapshot.tsv").delete()) { "stage=analysis_ui_restart_store" }
            if (stored != null) store.save(stored)
            onMain { AnalysisRuntime::class.java.getDeclaredField("controller").apply { isAccessible = true }.set(null, null) }
            val controller = onMain { AnalysisRuntime.get(context) }
            await("restart_ready") { onMain { controller.state.let { it.ready && !it.pending } } }
            check(onMain { controller.state.savedSnapshot == stored }) { "stage=analysis_ui_restart_runtime" }
            return controller
        }

        /** 送出更新後關閉頁面；呼叫端只留下弱參考，頁面才能被回收。 */
        private fun closeWhileWaiting(): WeakReference<AnalysisActivity> {
            val page = startAnalysisPage()
            onMain { page.finishAndRemoveTask() }
            await("waiting_closed") { onMain { page.isDestroyed } }
            return WeakReference(page)
        }

        private fun startAnalysisPage() = inst.startActivitySync(Intent(context, AnalysisActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_MULTIPLE_TASK)) as AnalysisActivity

        private fun refresh(page: AnalysisActivity) {
            check(views(page.window.decorView).filterIsInstance<Button>()
                .single { it.text?.toString() == "重新整理" }.performClick()) { "stage=analysis_ui_waiting_refresh" }
        }

        /** 擋住輸入分析的背景工作，讓命令停在等待回覆的狀態，直到回傳的門閂放開。 */
        private fun holdWorker(controller: AndroidAnalysisController): CountDownLatch {
            val held = CountDownLatch(1)
            val release = CountDownLatch(1)
            field<AnalysisWorker>(controller, "worker").schedule(0L) {
                held.countDown()
                release.await(4 * TIMEOUT_MS, TimeUnit.MILLISECONDS)
            }
            check(held.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "stage=analysis_ui_waiting_worker_not_held" }
            return release
        }

        /** 等到背景工作做完目前排定的事，此時回覆已送往主執行緒。 */
        private fun awaitWorker(controller: AndroidAnalysisController) {
            val done = CountDownLatch(1)
            field<AnalysisWorker>(controller, "worker").schedule(0L) { done.countDown() }
            check(done.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "stage=analysis_ui_waiting_worker" }
        }

        private fun awaitFaultedStop(stage: String) {
            await(stage) { find("已儲存設定：開啟") != null && find("目前收集：已停止") != null &&
                find(READ_WRITE_FAILURE) != null && find("停止並儲存")?.isEnabled == true }
        }

        private fun requireOwnedRegular(file: File) {
            check(Files.isRegularFile(file.toPath(), NOFOLLOW_LINKS) && Os.stat(file.path).st_uid == Process.myUid()) {
                "stage=analysis_ui_fault_expected_owned_regular_file"
            }
        }

        private fun removeOwnedEmptyDirectory(directory: File) {
            check(Files.isDirectory(directory.toPath(), NOFOLLOW_LINKS) && Os.stat(directory.path).st_uid == Process.myUid()) {
                "stage=analysis_ui_cold_expected_owned_fixture_directory"
            }
            Files.delete(directory.toPath())
        }

        private fun withPage(stage: String, stopOnExit: Boolean = false, action: () -> String): String {
            val settings = inst.startActivitySync(Intent(context, SettingsActivity::class.java).apply {
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_MULTIPLE_TASK)
            })
            var failure: Throwable? = null
            try {
                click("${stage}_settings_entry", "輸入分析")
                return action()
            } catch (caught: Throwable) {
                failure = caught
                throw caught
            } finally {
                try {
                    if (stopOnExit && store.load()?.control?.enabled == true) {
                        closePicker()
                        if (find(PREVIEW_TITLE) != null) click("${stage}_cleanup_cancel_review", "取消")
                        pageClick("${stage}_cleanup_stop", "停止並儲存")
                        awaitSnapshot("${stage}_cleanup_saved_off") { !it.control.enabled }
                    }
                } catch (cleanup: Throwable) {
                    if (failure == null) throw cleanup
                    failure.addSuppressed(cleanup)
                } finally {
                    onMain { settings.finishAndRemoveTask() }
                }
            }
        }

        private fun enableOnPage(stage: String) {
            pageClick("${stage}_enable", "啟用輸入分析")
            assertConsentDialog()
            click("${stage}_consent", "同意並啟用")
            await("${stage}_saved_on") { find("已儲存設定：開啟") != null }
        }

        private fun assertOrdinaryObservation() {
            val launch = shell("am start -W -f 0x10008000 -n $HOST/.HostActivity")
            check(launch.contains("Status: ok")) { "stage=analysis_ui_data_launch_host" }
            try {
                focusEditor("plain", HOST, "ORDINARY")
                rejectSyntheticCode("ordinary", "plain", HOST, "ORDINARY", "")
                awaitSnapshot("data_positive_observation") {
                    it.observations.singleOrNull()?.let { row -> row.key == SERVICE_REJECTION && row.count == 1L } == true
                }
            } finally {
                shell("am force-stop $HOST")
            }
            await("data_return_to_page") { ui.rootInActiveWindow?.packageName == context.packageName }
        }

        private fun focusEditor(label: String, app: String, scope: String) {
            var clickTarget = findEditor(nodes(), label, app)
            if (clickTarget == null && app == context.packageName) {
                clickTarget = seek("data_focus_private", fromTop = true) { findEditor(it, label, app) }
            }
            val failureDetail = { editorFocusDetail(label, app, scope, clickTarget) }
            var previousBounds: Rect? = null
            // The list can still move after the edit field first becomes visible.
            await("data_editor_touch_target", failureDetail) {
                val current = findEditor(nodes(), label, app)?.takeIf { it.refresh() && it.isVisibleToUser && it.isEnabled }
                val bounds = current?.let { Rect().also(it::getBoundsInScreen) }?.takeUnless { it.isEmpty }
                val stable = bounds != null && bounds == previousBounds && current?.windowId == clickTarget?.windowId
                previousBounds = bounds
                if (current != null) clickTarget = current
                stable
            }
            val bounds = checkNotNull(previousBounds)
            val down = SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP)) {
                val event = MotionEvent.obtain(down, SystemClock.uptimeMillis(), action,
                    bounds.exactCenterX(), bounds.exactCenterY(), 0).apply { source = InputDevice.SOURCE_TOUCHSCREEN }
                try {
                    check(ui.injectInputEvent(event, true)) {
                        "stage=analysis_ui_data_editor_tap action=$action " +
                            runCatching(failureDetail).getOrDefault("diagnostics=unavailable")
                    }
                } finally {
                    event.recycle()
                }
            }
            await("data_${scope.lowercase()}_scope", failureDetail) {
                findEditor(nodes(), label, app)?.isFocused == true && imeState()?.optString("doctorInputScope") == scope
            }
            if (imeState()?.optString("mode") == "ENGLISH") key(KeyEvent.KEYCODE_SHIFT_LEFT)
            await("data_chinese_scope", failureDetail) { imeState()?.optString("mode") == "CHINESE" }
        }

        private fun editorFocusDetail(label: String, app: String, scope: String, clicked: AccessibilityNodeInfo?): String {
            val current = nodes()
            val activeRoot = current.firstOrNull()
            val activePackage = when (activeRoot?.packageName?.toString()) {
                context.packageName -> context.packageName
                HOST -> HOST
                null -> "unavailable"
                else -> "other"
            }
            val activeWindowFocused = runCatching { activeRoot?.window?.isFocused }.getOrNull()
            val field = current.firstOrNull { it.packageName == app && it.contentDescription?.toString() == label }
            val focused = activeRoot?.findFocus(AccessibilityNodeInfo.FOCUS_INPUT)
            val state = runCatching(::imeState).getOrNull()
            val actualScope = state?.optString("doctorInputScope")?.takeIf { it in setOf("UNKNOWN", "ORDINARY", "SENSITIVE") }
            val mode = state?.optString("mode")?.takeIf { it in setOf("CHINESE", "ENGLISH") }
            val composing = state?.takeIf { it.has("composing") }?.optString("composing")
            val tableLoaded = state?.takeIf { it.has("tableLoaded") }?.optBoolean("tableLoaded")
            val windowShown = state?.takeIf { it.has("windowShown") }?.optBoolean("windowShown")
            val keyboardVisible = state?.takeIf { it.has("keyboardVisible") }?.optBoolean("keyboardVisible")
            val localField = if (app == context.packageName) {
                runCatching { onMain { localEditorDetail(label) } }.getOrDefault("unavailable")
            } else "external"
            return "field=${fixtureEditorName(label)} expectedScope=$scope activePackage=$activePackage " +
                "activeWindowId=${activeRoot?.windowId} activeWindowFocused=$activeWindowFocused " +
                "focusedField=${fixtureEditorName(focused?.contentDescription?.toString())} " +
                "clickTarget=${editorNodeDetail(clicked)} currentField=${editorNodeDetail(field)} localField=$localField " +
                "imeScope=$actualScope imeMode=$mode tableLoaded=$tableLoaded composingEmpty=${composing?.isEmpty()} " +
                "composingLength=${composing?.length} composingIsSyntheticQ=${composing?.let { it == "q" }} " +
                "windowShown=$windowShown keyboardVisible=$keyboardVisible"
        }

        private fun fixtureEditorName(label: String?): String = when (label) {
            WRONG_FIELD -> "wrong"
            CORRECT_FIELD -> "correct"
            "plain" -> "plain"
            else -> "unidentified"
        }

        private fun editorNodeDetail(node: AccessibilityNodeInfo?): String {
            if (node == null) return "absent"
            val bounds = Rect().also(node::getBoundsInScreen)
            return "[focused=${node.isFocused},visible=${node.isVisibleToUser},editable=${node.isEditable}," +
                "enabled=${node.isEnabled},password=${node.isPassword},inputType=${node.inputType},bounds=${bounds.toShortString()}]"
        }

        private fun localEditorDetail(label: String): String {
            val editor = WindowInspector.getGlobalWindowViews().asSequence().flatMap(::views)
                .filterIsInstance<EditText>().firstOrNull { it.contentDescription?.toString() == label } ?: return "absent"
            val privateFlag = editor.imeOptions and EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING != 0
            val imeInsetVisible = editor.rootWindowInsets?.isVisible(WindowInsets.Type.ime())
            val inputMethod = editor.context.getSystemService(InputMethodManager::class.java)
            return "[focused=${editor.isFocused},shown=${editor.isShown},enabled=${editor.isEnabled}," +
                "windowFocused=${editor.hasWindowFocus()},touchMode=${editor.isInTouchMode}," +
                "privateFlag=$privateFlag,imeInsetVisible=$imeInsetVisible," +
                "inputMethodActive=${inputMethod?.isActive(editor)},inputMethodAcceptingText=${inputMethod?.isAcceptingText}]"
        }

        private fun rejectSyntheticCode(stage: String, label: String, app: String, scope: String, exact: String) {
            val failureDetail = { editorFocusDetail(label, app, scope, clicked = null) }
            key(KeyEvent.KEYCODE_Q)
            await("data_${stage}_accepted_code", failureDetail) { imeState()?.optString("composing") == "q" }
            key(KeyEvent.KEYCODE_9)
            await("data_${stage}_rejection", failureDetail) { imeState()?.optString("composing") == "" &&
                findEditor(nodes(), label, app)?.text?.toString().orEmpty() == exact }
        }

        private fun fillPair(pair: PairKey) {
            for ((label, exact) in listOf(WRONG_FIELD to pair.wrong, CORRECT_FIELD to pair.correct)) {
                val editor = seek("data_form_field", fromTop = true) { findEditor(it, label, context.packageName) }
                val args = Bundle().apply {
                    putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, exact)
                }
                check(editor.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args)) { "stage=analysis_ui_data_set_text" }
                await("data_editor_preserved_input") { findEditor(nodes(), label, context.packageName)?.text?.toString() == exact }
            }
        }

        private fun findEditor(nodes: List<AccessibilityNodeInfo>, label: String, app: String) = nodes.firstOrNull {
            it.isVisibleToUser && it.packageName == app && it.isEditable && it.contentDescription?.toString() == label
        }

        private fun pageClick(stage: String, label: String) {
            val button = seek(stage, fromTop = true) { nodes ->
                nodes.firstOrNull { it.text?.toString() == label && it.isEnabled && it.isClickable }
            }
            check(button.performAction(AccessibilityNodeInfo.ACTION_CLICK)) { "stage=analysis_ui_$stage click rejected" }
        }

        private fun seek(stage: String, fromTop: Boolean = false,
                         match: (List<AccessibilityNodeInfo>) -> AccessibilityNodeInfo?): AccessibilityNodeInfo {
            if (fromTop) returnToTop(stage)
            var result: AccessibilityNodeInfo? = null
            var nextScroll = 0L
            await(stage) {
                val current = pageNodes()
                result = match(current)
                if (result == null && SystemClock.elapsedRealtime() >= nextScroll) {
                    current.firstOrNull(::isPageScroller)?.performAction(AccessibilityNodeInfo.ACTION_SCROLL_FORWARD)
                    nextScroll = SystemClock.elapsedRealtime() + 400L
                }
                result != null
            }
            return checkNotNull(result)
        }

        private fun returnToTop(stage: String) {
            var attemptedPosition = false
            var nextScroll = 0L
            var requests = 0
            val scrollToPosition = AccessibilityNodeInfo.AccessibilityAction.ACTION_SCROLL_TO_POSITION
            await("${stage}_top") {
                val current = pageNodes()
                if (current.any { it.isHeading && it.text?.toString() == "輸入分析" }) return@await true
                if (SystemClock.elapsedRealtime() >= nextScroll) {
                    val list = current.firstOrNull(::isPageScroller)
                    if (list != null) {
                        val positioned = !attemptedPosition && scrollToPosition in list.actionList &&
                            list.performAction(scrollToPosition.id, Bundle().apply {
                                putInt(AccessibilityNodeInfo.ACTION_ARGUMENT_ROW_INT, 0)
                            })
                        attemptedPosition = true
                        if (!positioned) list.performAction(AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD)
                        requests++
                    }
                    nextScroll = SystemClock.elapsedRealtime() + 400L
                }
                false
            }
            if (requests != 0) Log.i(TAG, "stage=analysis_ui_${stage}_top_reached scroll_requests=$requests")
        }

        private fun pageNodes() = nodes().filter { it.isVisibleToUser && it.packageName == context.packageName }

        private fun isPageScroller(node: AccessibilityNodeInfo) = node.isScrollable &&
            (node.className == "android.widget.ListView" || node.className == "android.widget.ScrollView")

        private fun nodes() = InputPerformanceUiDeviceProbe.currentNodes(inst)

        private fun imeState(): JSONObject? {
            val state = shell("dumpsys activity service $IME").lineSequence().map(String::trim)
                .firstOrNull { it.startsWith("LIUKAI_STATE ") } ?: return null
            return JSONObject(String(Base64.decode(state.substringAfter(' '), Base64.DEFAULT), Charsets.UTF_8))
        }

        private fun key(code: Int) {
            inst.sendKeyDownUpSync(code)
            inst.waitForIdleSync()
        }

        private fun awaitSnapshot(stage: String, match: (AnalysisSnapshot) -> Boolean): AnalysisSnapshot {
            var result: AnalysisSnapshot? = null
            await(stage) {
                val snapshot = try {
                    store.load()
                } catch (failure: AnalysisStore.StoreException) {
                    if (failure.failure != AnalysisStore.Failure.INCOMPLETE) throw failure
                    null // A normal atomic save can be between the marker and replacement.
                }
                result = snapshot?.takeIf(match)
                result != null
            }
            return checkNotNull(result)
        }

        private fun verifyFixture() {
            check(Looper.myLooper() != Looper.getMainLooper() && BuildConfig.DEBUG &&
                Process.myUid() >= Process.FIRST_APPLICATION_UID && Process.myUid() == context.applicationInfo.uid) {
                "stage=analysis_ui_uid expected debug target app UID and instrumentation thread"
            }
            check(shell("getprop ro.kernel.qemu").trim() == "1" &&
                shell("cat /data/local/tmp/liu-kai-analysis-service-fixture").trim() == "liu-kai-analysis-service-v1") {
                "stage=analysis_ui_owned_emulator"
            }
            val files = context.filesDir
            check(Os.stat(files.path).st_uid == Process.myUid()) { "stage=analysis_ui_private_files" }
            val sources = listOf("synthetic-ibus.txt", "synthetic-lime.txt").map { name ->
                NamedBytes(name, context.assets.open(name).use { it.readBytes() })
            }
            val expected = ByteArrayOutputStream().also { TableImporter.import(sources).bundle.write(it) }.toByteArray()
            val table = File(files, "table.liutb")
            check(Files.isRegularFile(table.toPath(), NOFOLLOW_LINKS) && table.length() == expected.size.toLong() &&
                table.readBytes().contentEquals(expected) &&
                !Files.exists(File(files, "user_phrases.tsv").toPath(), NOFOLLOW_LINKS)) {
                "stage=analysis_ui_synthetic_table expected existing unmodified fixture"
            }
        }

        private fun prepareOffFixture(): AnalysisSnapshot {
            val previous = store.load()
            check(previous == null || previous.isPriorProbeSnapshot()) { "stage=analysis_ui_existing_data" }
            val controller = onMain { AnalysisRuntime.get(context) }
            await("runtime_ready") { onMain { controller.state.let { it.ready && !it.pending } } }
            check(onMain { controller.state.let { !it.captureEnabled && it.savedSnapshot == previous } }) {
                "stage=analysis_ui_fixture_runtime expected shared off controller"
            }
            val reply = ArrayBlockingQueue<Reply>(1)
            onMain { controller.clearAndDisable { reply.add(it) } }
            val snapshot = (reply.poll(TIMEOUT_MS, TimeUnit.MILLISECONDS) as? Reply.Saved)?.snapshot
            check(snapshot != null && snapshot.isPriorProbeSnapshot() && snapshot.control.consentVersion == 0 &&
                snapshot.observations.isEmpty() && store.load() == snapshot) {
                "stage=analysis_ui_fixture_clear expected empty saved off fixture"
            }
            return snapshot
        }

        private fun AnalysisSnapshot.isPriorProbeSnapshot(): Boolean {
            if (control.enabled || control.generation >= Long.MAX_VALUE - 8 || pairs.size > 2 ||
                control.dropped != 0L || control.pruned != 0L || control.clockRollback != 0L) return false
            if (pairs.any { pair ->
                    (pair.key != EXACT_PAIR && pair.key != OTHER_PAIR) || pair.count !in 1L..2L ||
                        pair.category !in setOf(PairCategory.UNKNOWN, PairCategory.TYPO) || pair.firstSeenUtcMs <= 0L
                }) return false
            if (observations.isEmpty()) return control.consentVersion == 0 || control.consentVersion == 1
            val row = observations.singleOrNull() ?: return false
            return control.consentVersion == 1 && row.key == SERVICE_REJECTION && row.count in 1L..2L &&
                row.firstSeenUtcMs > 0L && row.lastSeenUtcMs >= row.firstSeenUtcMs
        }

        private fun assertConsentDialog() {
            await("explicit_consent_dialog") { find(CONSENT_TITLE) != null && find("同意並啟用") != null }
        }

        private fun click(stage: String, label: String) {
            await(stage) { find(label)?.performAction(AccessibilityNodeInfo.ACTION_CLICK) == true }
        }

        private fun find(label: String): AccessibilityNodeInfo? = ui.rootInActiveWindow
            ?.findAccessibilityNodeInfosByText(label)
            ?.firstOrNull { it.isVisibleToUser && it.packageName == context.packageName && it.text?.toString() == label }

        private fun await(stage: String, failureDetail: (() -> String)? = null, condition: () -> Boolean) {
            val deadline = SystemClock.elapsedRealtime() + TIMEOUT_MS
            do {
                if (condition()) return
                SystemClock.sleep(40L)
            } while (SystemClock.elapsedRealtime() < deadline)
            val detail = failureDetail?.let { " " + runCatching(it).getOrDefault("diagnostics=unavailable") }.orEmpty()
            throw AssertionError("stage=analysis_ui_$stage timed out$detail")
        }

        private fun <T> onMain(action: () -> T): T {
            var result: Result<T>? = null
            inst.runOnMainSync { result = runCatching(action) }
            return checkNotNull(result).getOrThrow()
        }

        private fun shell(command: String): String = ParcelFileDescriptor.AutoCloseInputStream(ui.executeShellCommand(command))
            .bufferedReader().use { it.readText() }
    }

    private class AnalysisInstances : Application.ActivityLifecycleCallbacks {
        val current = AtomicReference<AnalysisActivity>()
        val saved = AtomicReference<AnalysisActivity>()
        val stopped = AtomicReference<AnalysisActivity>()

        override fun onActivityCreated(activity: Activity, savedInstanceState: Bundle?) {
            if (activity is AnalysisActivity) current.set(activity)
        }
        override fun onActivitySaveInstanceState(activity: Activity, outState: Bundle) {
            if (activity is AnalysisActivity) saved.set(activity)
        }
        override fun onActivityStopped(activity: Activity) {
            if (activity is AnalysisActivity) stopped.set(activity)
        }
        override fun onActivityStarted(activity: Activity) = Unit
        override fun onActivityResumed(activity: Activity) = Unit
        override fun onActivityPaused(activity: Activity) = Unit
        override fun onActivityDestroyed(activity: Activity) = Unit
    }

    private const val TAG = "AnalysisUiTest"
    private const val CONSENT_TITLE = "輸入分析同意書"
    private const val TIMEOUT_MS = 8_000L
    private const val CONFIRM_PAIR = "確認錯字配對"
    private const val PREVIEW_EXPORT = "預覽匯出"
    private const val PREVIEW_TITLE = "輸入分析匯出預覽"
    private const val PICK_LOCATION = "選擇儲存位置"
    private const val BAD_LOCATION = "未取得有效儲存位置。請重新預覽。"
    private const val FOREIGN_REQUEST = 999
    private val DOCUMENT_URI = Uri.parse("content://com.hamanpaul.liukai.analysis-probe/document/export")
    private const val READ_WRITE_FAILURE = "讀寫失敗，操作未儲存。請重試操作。"
    private val REPAIR_MODE = OsConstants.S_IRUSR or OsConstants.S_IWUSR
    private const val WRONG_FIELD = "錯誤文字"
    private const val CORRECT_FIELD = "正確文字"
    private const val EXACT_BOUNDARY = "錯誤：\"\\u0020\\u0020Aa𠮷\\u0020\""
    private const val IME = "com.hamanpaul.liukai/.ime.LiuKaiImeService"
    private const val HOST = "com.hamanpaul.liukai.testhost"
    private val EXACT_PAIR = PairKey("  Aa𠮷 ", " aa💡　")
    private val OTHER_PAIR = PairKey("rank-one-wrong", "rank-one-correct")
    private val SERVICE_REJECTION = ObservationKey(ObservationKind.REJECTED, ObservationReason.INVALID_CANDIDATE_DIGIT,
        CodeKind.LIU, Language.TRADITIONAL, "q", null)
    private val UNAVAILABLE_OBSERVATION = ObservationKey(ObservationKind.REJECTED, ObservationReason.MAX_CODE_LENGTH,
        CodeKind.LIU, Language.TRADITIONAL, null, CodeUnavailableReason.TOO_LONG)
}
