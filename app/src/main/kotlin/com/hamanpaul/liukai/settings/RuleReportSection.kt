package com.hamanpaul.liukai.settings

import android.app.Activity
import android.content.Intent
import android.widget.LinearLayout
import android.widget.TextView
import java.util.concurrent.Executors

/** 拆字規則與字表差異：只查閱與匯出，與 Doctor 收集開關無關。 */
internal class RuleReportSection(
    private val activity: Activity,
    root: LinearLayout,
    private val asset: String = RuleReportHeader.ASSET,
    private val chooser: () -> Unit = { activity.createDocument(FILE_NAME, EXPORT_REQUEST, MIME_TYPE) },
) {
    private val io = Executors.newSingleThreadExecutor()
    private val summary: TextView
    private val message: TextView
    private var detached = false

    init {
        root.label("拆字規則與字表差異", 18f)
        summary = root.label("讀取中…")
        root.label("差異清單只供查閱，不含你的輸入內容")
        root.button("匯出差異清單") {
            try {
                chooser()
            } catch (_: RuntimeException) {
                message.text = "無法開啟儲存位置，請稍後重試。"
            }
        }
        message = root.label()
        message.setTextIsSelectable(true)
        background({
            activity.assets.open(asset).use(RuleReportHeader::read)
        }) { loaded ->
            summary.text = loaded.getOrNull()?.joinToString("\n") ?: "找不到內建的差異報告"
        }
    }

    fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?): Boolean {
        if (requestCode != EXPORT_REQUEST) return false
        val uri = data?.data
        if (resultCode != Activity.RESULT_OK || uri == null) {
            message.text = "已取消匯出，沒有寫入任何檔案。"
            return true
        }
        message.text = "匯出中…"
        // 以 application context 寫檔，Activity 因旋轉重建後仍能完成；畫面已銷毀則不更新文字。
        val context = activity.applicationContext
        background({
            // 輸出端開不起來時，也要關閉已開啟的來源。
            context.assets.open(asset).use {
                RuleReportHeader.export(it, context.contentResolver.openOutputStream(uri, "wt"))
            }
        }) { result ->
            message.text = result.fold(
                { "差異清單已匯出。" },
                { "匯出失敗：${it.message ?: it.javaClass.simpleName}" },
            )
        }
        return true
    }

    fun detach() {
        detached = true
        // 已送出的寫入會做完，不再接受新工作。
        io.shutdown()
    }

    private fun <T> background(work: () -> T, show: (Result<T>) -> Unit) = io.execute {
        val result = runCatching(work)
        activity.runOnUiThread { if (!detached) show(result) }
    }

    internal companion object {
        const val EXPORT_REQUEST = 4
        const val FILE_NAME = "liu-kai-rule-report.tsv"
        const val MIME_TYPE = "text/tab-separated-values"
    }
}
