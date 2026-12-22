package com.hamanpaul.liukai.settings

import android.app.Activity
import android.app.AlertDialog
import android.app.DatePickerDialog
import android.app.TimePickerDialog
import android.content.Intent
import android.os.Bundle
import android.text.InputType
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView
import com.hamanpaul.liukai.core.doctor.DoctorExportPreview
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.*
import java.util.Calendar

/** Existing settings UI, backed by the same process writer as the IME. */
internal class DoctorSettingsSection(
    private val activity: Activity,
    root: LinearLayout,
    savedState: Bundle?,
) : DoctorRuntimeListener {
    private val controller = AndroidDoctorController.get(activity)
    private val saved = savedState?.getBundle(STATE)
    private var enabled = false
    private var prepared = saved?.let(::restore)
    private var choosingDestination = saved?.getBoolean("choosing") == true
    private var dialog: AlertDialog? = null
    private val subscription = controller.subscribe(this)
    private val summary: TextView
    private val message: TextView
    private val actions: List<Button>
    private val localReports: DoctorLocalReportSection
    private val performanceSettings: PerformanceSettingsSection

    init {
        root.label("Doctor 診斷", 18f)
        summary = root.label()
        root.label("只在本機保留狀態、匿名耗時與程序 CPU／PSS 記憶體／GC 統計，不記錄輸入文字、按鍵內容或座標。密碼、私密與未知欄位不保留逐鍵事件或程序資源樣本。Doctor 原始記錄最多 32 MiB，效能記錄另限 8 MiB，皆最長 7 天；沒有自動上傳。")
        actions = listOf(
            root.button("開啟 Doctor 診斷") {
                if (enabled) request { controller.setEnabled(false, subscription) }
                else activity.dialog("開啟本機診斷？", "開啟", ENABLE_NOTICE) {
                    request { controller.setEnabled(true, subscription) }
                }.show()
            },
            root.button("標記剛才的問題", ::mark),
            root.button("預覽與匯出") {
                if (prepared != null) preview() else request { controller.prepareExport(subscription) }
            },
            root.button("清除診斷記錄") {
                activity.dialog("清除診斷記錄？", "清除", "刪除本機原始記錄及待確認的匯出；你已另存的 ZIP 由你自行管理。") {
                    request { controller.clear(subscription) }
                }.show()
            },
        )
        message = root.label()
        message.setTextIsSelectable(true)
        localReports = DoctorLocalReportSection(activity, root, savedState, controller, subscription)
        performanceSettings = PerformanceSettingsSection(activity, root, savedState)
        if (prepared != null && !choosingDestination) root.post { preview() }
    }

    /** 等待 [onDoctorResult] 期間停用所有按鈕。 */
    private fun request(action: () -> Unit) {
        if (!actions[0].isEnabled) return
        actions.forEach { it.isEnabled = false }
        message.text = "處理中…"
        action()
    }

    override fun onDoctorStatus(status: DoctorRuntimeStatus) {
        enabled = status.enabled
        actions[0].text = if (enabled) "關閉 Doctor 診斷" else "開啟 Doctor 診斷"
        val condition = when {
            status.pendingClear -> "清除未完成"
            status.interrupted -> "收集已中斷"
            status.collecting -> "收集中"
            status.enabled -> "已開啟，等待收集"
            else -> "已關閉，保留既有記錄"
        }
        summary.text = "$condition\n保留：${DoctorSettingsPresentation.time(status.oldestRetainedMs)} ～ " +
            "${DoctorSettingsPresentation.time(status.newestRetainedMs)}\n" +
            "原始記錄 ${status.rawBytes / 1024} KiB；暫存 ${status.tempBytes / 1024} KiB\n" +
            "缺段提示 ${status.sequenceGap}；背景丟筆 ${status.dropped}；略過損毀記錄 ${status.ignoredLines}" +
            (status.failure?.let { "\n${DoctorSettingsPresentation.failure(it)}" } ?: "")
        performanceSettings.refresh()
        localReports.refresh()
    }

    override fun onDoctorResult(result: DoctorUiResult) {
        actions.forEach { it.isEnabled = true }
        localReports.refresh()
        val operation = result.operation
        if (!result.success) {
            message.text = DoctorSettingsPresentation.failure(result.failure)
            // Destination failures keep the same preview available for an explicit retry.
            if (operation == DoctorUiOperation.SAVE && result.failure in STALE_PREVIEW) prepared = null
            return
        }
        message.text = when (operation) {
            DoctorUiOperation.ENABLE -> "已開啟本機診斷。"
            DoctorUiOperation.DISABLE -> "已停止新記錄，既有記錄仍保留。"
            DoctorUiOperation.MARK -> "已標記問題時間與區間，可以預覽匯出。"
            DoctorUiOperation.CLEAR -> "診斷記錄已清除。"
            DoctorUiOperation.SAVE -> "診斷 ZIP 已儲存。"
            DoctorUiOperation.CANCEL_EXPORT -> "已取消匯出。"
            DoctorUiOperation.PREPARE -> "預覽已建立。"
        }
        when (operation) {
            DoctorUiOperation.CLEAR -> {
                prepared = null
                performanceSettings.diagnosticsCleared()
            }
            DoctorUiOperation.SAVE -> prepared = null
            DoctorUiOperation.PREPARE -> {
                prepared = result.export
                preview()
            }
            else -> Unit
        }
    }

    override fun onLocalReportChanged(draft: DoctorLocalReportDraft?) {
        if (draft?.reportOwned == true) release(draft.sourcePrepared)
        localReports.changed(draft)
    }

    override fun onDoctorReportResult(result: DoctorReportResult) {
        if (result.operation == DoctorReportOperation.HANDOFF) release(result.prepared)
        localReports.result(result)
    }

    /** 快照已移交給本機回報：不再由這一頁匯出或取消。 */
    private fun release(handedOff: DoctorPreparedExport?) {
        if (handedOff?.handle == prepared?.handle) prepared = null
    }

    private fun mark() {
        val issueTime = Calendar.getInstance()
        val form = activity.column()
        val issue = form.label()
        fun showIssueTime() {
            issue.text = "問題時間：${DoctorSettingsPresentation.time(issueTime.timeInMillis)}"
        }
        showIssueTime()
        form.button("改選問題時間") {
            DatePickerDialog(activity, { _, year, month, day ->
                TimePickerDialog(activity, { _, hour, minute ->
                    issueTime.set(year, month, day, hour, minute, 0)
                    issueTime.set(Calendar.MILLISECOND, 0)
                    showIssueTime()
                }, issueTime[Calendar.HOUR_OF_DAY], issueTime[Calendar.MINUTE], true).show()
            }, issueTime[Calendar.YEAR], issueTime[Calendar.MONTH], issueTime[Calendar.DAY_OF_MONTH]).show()
        }
        fun duration(label: String, initial: String): EditText {
            form.label(label)
            return EditText(activity).apply {
                inputType = InputType.TYPE_CLASS_NUMBER
                setText(initial)
                contentDescription = label
                form.addView(this)
            }
        }
        val before = duration("問題前幾分鐘", "5")
        val after = duration("問題後幾秒", "30")
        val error = form.label()
        val markDialog = activity.dialog("標記問題", "標記", view = form).show()
        // 取代預設的按鈕處理：輸入無效時不關閉對話框
        markDialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val window = DoctorSettingsPresentation.window(before.text.toString(), after.text.toString())
            val selected = issueTime.timeInMillis
            if (window == null || selected < 0) error.text = "請輸入有效的非負時間。"
            else {
                request {
                    cancelPrepared()
                    controller.markIssue(selected, subscription, window)
                }
                markDialog.dismiss()
            }
        }
        dialog = markDialog
    }

    private fun preview() {
        val snapshot = prepared ?: return
        dialog = activity.dialog(
            "診斷 ZIP 預覽", "選擇儲存位置", DoctorSettingsPresentation.preview(snapshot.preview),
            cancel = { cancelPrepared(reportResult = true) },
        ) {
            choosingDestination = true
            activity.createDocument("liu-kai-doctor.zip", EXPORT_REQUEST)
        }.show()
    }

    fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?): Boolean {
        if (localReports.onActivityResult(requestCode, resultCode, data)) return true
        if (performanceSettings.onActivityResult(requestCode, resultCode, data)) return true
        if (requestCode != EXPORT_REQUEST) return false
        choosingDestination = false
        val snapshot = prepared
        val uri = data?.data
        if (resultCode != Activity.RESULT_OK || uri == null) {
            if (snapshot == null) message.text = "已取消選擇儲存位置。" else cancelPrepared(reportResult = true)
        } else if (snapshot == null) {
            message.text = "預覽已失效，請重新建立預覽。"
        } else {
            request { controller.saveExport(snapshot.handle, DoctorSafExportTarget(activity, uri), subscription) }
        }
        return true
    }

    private fun cancelPrepared(reportResult: Boolean = false) {
        val handle = prepared?.handle ?: return
        prepared = null
        if (reportResult) request { controller.cancelExport(handle, subscription) }
        else controller.cancelExport(handle, null)
    }

    fun saveState(out: Bundle) {
        localReports.saveState(out)
        performanceSettings.saveState(out)
        val snapshot = prepared ?: return
        val state = Bundle()
        with(snapshot.handle) {
            state.putLong("token", token)
            state.putLong("epoch", epoch)
            state.putLong("expires", expiresAtMs)
        }
        with(snapshot.preview) {
            state.putInt("count", recordCount)
            state.putLong("start", windowStartMs)
            state.putLong("end", windowEndMs)
            state.putLong("oldest", oldestRetainedMs ?: -1)
            state.putLong("newest", newestRetainedMs ?: -1)
            state.putLong("ignored", ignoredLines)
            state.putLong("gap", sequenceGap)
        }
        state.putBoolean("choosing", choosingDestination)
        out.putBundle(STATE, state)
    }

    private fun restore(state: Bundle): DoctorPreparedExport = with(state) {
        val epoch = getLong("epoch")
        fun time(key: String) = getLong(key).takeIf { it >= 0 }
        DoctorPreparedExport(
            DoctorExportHandle(getLong("token"), epoch, getLong("expires")),
            DoctorExportPreview(
                epoch, getInt("count"), getLong("start"), getLong("end"), time("oldest"), time("newest"),
                getLong("ignored"), getLong("gap"),
            ),
        )
    }

    fun refreshPerformance() = performanceSettings.refresh()

    fun detach(changingConfiguration: Boolean) {
        localReports.detach()
        performanceSettings.detach(changingConfiguration)
        subscription.detach()
        dialog?.dismiss()
        if (!changingConfiguration && !choosingDestination) cancelPrepared()
    }

    private companion object {
        const val EXPORT_REQUEST = 2
        const val STATE = "doctor-export"
        const val ENABLE_NOTICE =
            "在可安全辨識的一般欄位收集狀態、匿名耗時，以及程序 CPU、PSS 記憶體、GC 次數與耗時；不含輸入文字、字碼或座標，沒有自動上傳。啟用後會記住選擇，輸入法重新開啟後續記。你可以隨時停用、分別預覽匯出 Doctor／效能資料或清除記錄。"
        val STALE_PREVIEW = setOf(
            DoctorStoreFailure.EPOCH_MISMATCH, DoctorStoreFailure.INVALID_SNAPSHOT, DoctorStoreFailure.EXPORT_EXPIRED,
        )
    }
}
