package com.hamanpaul.liukai.settings

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorLocalReportDraft
import com.hamanpaul.liukai.doctor.DoctorLocalReportOperation
import com.hamanpaul.liukai.doctor.DoctorReportResult
import com.hamanpaul.liukai.doctor.DoctorRuntimeSubscription
import com.hamanpaul.liukai.doctor.DoctorSafExportTarget
import com.hamanpaul.liukai.doctor.DoctorSettingsPresentation

/** Local-only report UI. The controller owns the frozen data and all file operations. */
internal class DoctorLocalReportSection(
    private val activity: Activity,
    root: LinearLayout,
    state: Bundle?,
    private val controller: AndroidDoctorController,
    private val subscription: DoctorRuntimeSubscription,
) {
    private val message = TextView(activity).apply { setTextIsSelectable(true) }
    private var dialog: AlertDialog? = null
    private var detached = false
    private var pickerDraftId = state?.getLong(PICKER) ?: 0L
    private var shownDraftId = state?.getLong(SHOWN) ?: 0L
    private val view: Button
    private val discard: Button

    init {
        root.addView(TextView(activity).apply { text = "本機問題回報"; textSize = 18f })
        root.addView(TextView(activity).apply {
            text = "回報包包含固定錯誤摘要與完整 Doctor ZIP。先預覽，再自行另存；不會登入、上傳或建立 GitHub issue。取消不會刪除原始診斷。"
        })
        root.addView(message)
        view = Button(activity).apply {
            text = "查看本機回報"
            setOnClickListener { controller.localReportDraft()?.let(::preview) }
            root.addView(this)
        }
        discard = Button(activity).apply {
            text = "捨棄回報草稿"
            setOnClickListener {
                val id = controller.localReportDraft()?.draftId ?: 0L
                dialog = AlertDialog.Builder(activity).setTitle("捨棄回報草稿？")
                    .setMessage("只移除本機回報暫存，保留原始 Doctor 診斷及你已另存的檔案。")
                    .setNegativeButton("取消", null)
                    .setPositiveButton("捨棄") { _, _ -> controller.discardLocalReport(id, subscription) }
                    .show()
            }
            root.addView(this)
        }
        root.post { refresh() }
    }

    fun refresh() {
        if (!active()) return
        changed(controller.localReportDraft())
        val save = controller.lastManualSave() ?: return
        val result = save.result ?: return
        if (dialog?.isShowing == true || result.success || result.export == null ||
            result.failure !in setOf(DoctorStoreFailure.IO_ERROR, DoctorStoreFailure.PERMISSION_DENIED)) return
        dialog = AlertDialog.Builder(activity).setTitle("建立本機回報？")
            .setMessage("儲存診斷失敗，原快照仍可使用。是否用同一份診斷建立本機回報？沒有自動上傳；稍後可先預覽再另存。")
            .setNegativeButton("暫不回報") { _, _ -> controller.dismissManualSave(save.handle) }
            .setPositiveButton("建立回報") { _, _ -> controller.createLocalReport(save.handle, subscription) }
            .setOnCancelListener { controller.dismissManualSave(save.handle) }
            .show()
    }

    fun changed(draft: DoctorLocalReportDraft?) {
        if (!active()) return
        val pending = draft?.pendingOperation != null
        view.isEnabled = draft != null && !pending && !saved(draft) && !invalidPreparation(draft)
        discard.isEnabled = !pending
        message.text = when {
            draft == null -> "尚無回報草稿。程序重啟後，舊預覽會失效；可明確捨棄遺留暫存再建立新回報。"
            pending -> "正在準備本次回報…"
            saved(draft) -> "本機回報包已儲存。"
            draft.lastResult?.failure != null -> "本次回報未完成：${DoctorSettingsPresentation.failure(draft.lastResult.failure)}\n可重試或捨棄草稿；不會背景重試。"
            draft.artifactInfo != null -> "本次回報已固定，可以查看與另存。"
            draft.sourcePrepared != null -> "本次錯誤的診斷已固定，請查看並確認是否建立本機回報。"
            else -> "沒有可匯出的對應診斷，請捨棄草稿後重新操作。"
        }
        if (draft != null && !pending && !saved(draft) && (draft.sourcePrepared != null || draft.artifactInfo != null) &&
            draft.lastResult?.failure == null && shownDraftId != draft.draftId && pickerDraftId == 0L &&
            dialog?.isShowing != true && !activity.isFinishing) {
            shownDraftId = draft.draftId
            preview(draft)
        }
    }

    private fun preview(draft: DoctorLocalReportDraft) {
        if (!active()) return
        if (invalidPreparation(draft)) {
            message.text = "本次診斷無法固定；請先捨棄草稿，保留的來源僅供清理。"
            return
        }
        if (draft.pendingOperation != null || saved(draft)) return
        val ready = draft.artifactInfo != null
        if (!ready && draft.sourcePrepared == null) {
            message.text = "原回報預覽已失效，沒有可用的對應診斷。"
            return
        }
        dialog = AlertDialog.Builder(activity)
            .setTitle(if (ready) "本機回報預覽" else "建立本機回報？")
            .setMessage(draft.summaryText + if (ready)
                "\n\n將匯出 summary.txt 與 doctor/ 下的完整原 Doctor ZIP；不含輸入分析資料。" else
                "\n\n只包含當時已收集到的診斷。是否固定為本機回報？")
            .setNegativeButton("取消", null)
            .setPositiveButton(if (ready) "另存本機回報包" else "建立回報") { _, _ ->
                if (!ready) controller.pinLocalReport(draft.draftId, subscription)
                else {
                    pickerDraftId = draft.draftId
                    try {
                        activity.startActivityForResult(Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                            addCategory(Intent.CATEGORY_OPENABLE)
                            type = "application/zip"
                            putExtra(Intent.EXTRA_TITLE, "liu-kai-local-report.zip")
                        }, EXPORT_REQUEST)
                    } catch (_: RuntimeException) {
                        pickerDraftId = 0L
                        message.text = "無法開啟儲存位置，請稍後重試；回報草稿仍保留。"
                    }
                }
            }.show()
    }

    fun result(result: DoctorReportResult) {
        if (!active()) return
        result.failure?.let { message.text = "本機回報未完成：${DoctorSettingsPresentation.failure(it)}" }
    }

    fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?): Boolean {
        if (requestCode != EXPORT_REQUEST) return false
        if (!active()) return true
        val id = pickerDraftId
        pickerDraftId = 0L
        val draft = controller.localReportDraft()
        val uri = data?.data
        if (resultCode != Activity.RESULT_OK || uri == null) {
            message.text = "已取消另存；回報草稿與原始診斷仍保留。"
        } else if (id <= 0L || draft?.draftId != id || draft.artifactInfo == null || saved(draft)) {
            message.text = "原回報預覽已失效，沒有寫入其他草稿。"
        } else controller.saveLocalReport(id, DoctorSafExportTarget(activity, uri), subscription)
        return true
    }

    fun saveState(state: Bundle) {
        state.putLong(PICKER, pickerDraftId)
        state.putLong(SHOWN, shownDraftId)
    }

    fun detach() { detached = true; dialog?.dismiss() }

    private fun active(): Boolean = !detached && !activity.isFinishing && !activity.isDestroyed

    private fun saved(draft: DoctorLocalReportDraft): Boolean =
        draft.lastResult?.operation == DoctorLocalReportOperation.LOCAL_SAVE && draft.lastResult.failure == null

    private fun invalidPreparation(draft: DoctorLocalReportDraft): Boolean = draft.cleanupOnly ||
        (draft.artifactInfo == null && draft.lastResult?.operation == DoctorLocalReportOperation.PREPARE &&
            draft.lastResult.failure != null)

    companion object {
        private const val EXPORT_REQUEST = 5
        private const val PICKER = "local-report-picker-draft"
        private const val SHOWN = "local-report-shown-draft"
    }
}
