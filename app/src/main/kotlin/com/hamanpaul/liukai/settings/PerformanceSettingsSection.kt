package com.hamanpaul.liukai.settings

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import android.os.SystemClock
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorSafExportTarget
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.performance.InputPerformanceStore
import com.hamanpaul.liukai.performance.InputPerformanceStore.Failure
import com.hamanpaul.liukai.performance.InputPerformanceStore.Summary
import com.hamanpaul.liukai.performance.PerformanceOperation
import com.hamanpaul.liukai.performance.PerformancePreparedExport
import com.hamanpaul.liukai.performance.PerformanceResult
import com.hamanpaul.liukai.performance.PerformanceStatus
import java.lang.ref.WeakReference
import java.util.UUID

/** An explicitly separate export format, using only the writer's cached status and frozen preview. */
internal class PerformanceSettingsSection(
    private val activity: Activity,
    root: LinearLayout,
    savedState: Bundle?,
) {
    private val controller = AndroidDoctorController.get(activity)
    private val summary: TextView
    private val message: TextView
    private val buttons: List<Button>
    private var prepared: PerformancePreparedExport? = null
    private var choosingDestination = false
    private var pendingOperation: PerformanceOperation? = null
    private var cancelMessage = ""
    private var detached = false
    private var dialog: AlertDialog? = null
    private val idle get() = !detached && pendingOperation == null && !choosingDestination

    init {
        val files = InputPerformanceStore.Limits()
        val timing = InputPerformanceRecorder.Limits()
        fun ms(ns: Long) = ns / 1_000_000
        root.label("輸入效能記錄", 18f)
        summary = root.label()
        root.label(
            "跟隨 Doctor 的開關，只在可安全辨識的一般欄位記錄匿名耗時，以及程序 CPU、PSS 記憶體、GC 次數與耗時；GC 為近似統計，無法取得的數值明列缺失。程序統計不是單鍵獨佔成本。不記文字、字碼、候選內容、原始鍵碼或座標，沒有自動上傳。\n" +
                "慢事件前後各最多 ${ms(timing.beforeNs)}／${ms(timing.afterNs)} ms；重疊事件可合併至首次觸發後最多 ${ms(timing.maxEpisodeNs)} ms，另含前文最多 ${ms(timing.beforeNs)} ms。記錄與待寫佇列有上限，超出會計入略過數。\n" +
                "本機效能檔案最多 ${files.maxTotalBytes / (1024 * 1024)} MiB、${files.maxOwnedFiles} 檔、${files.ttlMillis / 86_400_000} 天。關閉 Doctor 停止新記錄，既有記錄保留。效能 ZIP 與原 Doctor ZIP 格式不同，請分別匯出。",
        )
        fun button(label: String, action: () -> Unit) = root.button(label) { if (idle) action() }
        buttons = listOf(
            button("檢視效能摘要") {
                refresh()
                dialog = AlertDialog.Builder(activity).setTitle("本機效能摘要")
                    .setMessage(statusText(controller.performanceStatus()))
                    .setPositiveButton("關閉", null).show()
            },
            button("預覽效能匯出") {
                request(PerformanceOperation.PREPARE, controller::preparePerformanceExport)
            },
        )
        message = root.label()
        message.setTextIsSelectable(true)
        savedState?.getBundle(STATE)?.let { resume(it, root) }
        refresh()
    }

    /** 沿用重建前已確認的預覽；重建時未完成的操作不重送。 */
    private fun resume(state: Bundle, root: LinearLayout) {
        prepared = restore(state)
        choosingDestination = prepared != null && state.getBoolean("choosing")
        if (prepared == null) message.text = "效能預覽已失效，請重新建立。"
        else if (state.getString("operation") != null) {
            message.text = "上次效能操作的結果尚未確認；不會自動重送，請重新檢視。"
        } else if (!choosingDestination) root.post {
            if (!detached) preview()
        }
    }

    /** performanceStatus is a volatile/atomic cache read; no storage access runs on main. */
    fun refresh() {
        if (detached) return
        summary.text = statusText(controller.performanceStatus())
        val snapshot = prepared
        if (snapshot != null && idle && expired(snapshot)) dropPreview(EXPIRED)
        enableButtons()
    }

    fun diagnosticsCleared() {
        prepared = null
        choosingDestination = false
        releasePrepared()
        message.text = "本機效能記錄及待確認的預覽已清除；已另存的 ZIP 不受影響。"
        refresh()
    }

    private fun request(
        operation: PerformanceOperation,
        start: ((PerformanceResult) -> Unit) -> Unit,
    ) {
        if (detached || pendingOperation != null) return
        pendingOperation = operation
        message.text = "效能操作處理中…"
        enableButtons()
        val receiver = WeakReference(this)
        val appController = controller
        try {
            start { result ->
                val live = receiver.get()
                if (live == null || live.detached) {
                    // A late PREPARE must not pin the only snapshot for a dead Activity.
                    result.prepared?.let { appController.cancelPerformanceExport(it.token) {} }
                } else live.onResult(result)
            }
        } catch (_: Exception) {
            pendingOperation = null
            message.text = failure(Failure.IO)
            enableButtons()
        }
    }

    private fun onResult(result: PerformanceResult) {
        val expected = pendingOperation
        pendingOperation = null
        val operation = result.operation
        if (!result.success || operation != expected) {
            if (operation == PerformanceOperation.CANCEL) prepared = null
            dropPreview(failure(result.failure))
        } else when (operation) {
            PerformanceOperation.PREPARE -> {
                val snapshot = result.prepared
                if (snapshot == null) message.text = "未能建立效能預覽，請重試。"
                else {
                    prepared = snapshot
                    message.text = "效能預覽已建立；後續記錄不會改變這份預覽。"
                    preview()
                }
            }
            PerformanceOperation.SAVE -> {
                prepared = null
                choosingDestination = false
                message.text = "效能 ZIP 已儲存。"
            }
            PerformanceOperation.CANCEL -> {
                prepared = null
                message.text = cancelMessage
            }
        }
        refresh()
    }

    private fun preview() {
        val snapshot = prepared ?: return
        if (expired(snapshot)) return dropPreview(EXPIRED)
        dialog?.dismiss()
        dialog = activity.dialog(
            "效能 ZIP 預覽", "選擇儲存位置", previewText(snapshot),
            cancel = { cancelPrepared("已取消效能匯出，既有記錄仍保留。") },
        ) { chooseDestination(snapshot) }.show()
    }

    private fun chooseDestination(snapshot: PerformancePreparedExport) {
        if (prepared?.token != snapshot.token || expired(snapshot)) return dropPreview("效能預覽已失效或逾期，請重新建立。")
        choosingDestination = true
        enableButtons()
        try {
            activity.createDocument("liu-kai-android-performance.zip", EXPORT_REQUEST)
        } catch (_: Exception) {
            cancelPrepared("無法開啟儲存位置，請重試。")
        }
    }

    fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?): Boolean {
        if (requestCode != EXPORT_REQUEST) return false
        choosingDestination = false
        val snapshot = prepared
        val uri = data?.data
        when {
            resultCode != Activity.RESULT_OK -> cancelPrepared("已取消選擇效能 ZIP 的儲存位置。")
            uri == null -> cancelPrepared("未取得有效儲存位置，請重新建立效能預覽。")
            snapshot == null -> cancelPrepared("效能預覽已失效，請重新建立。")
            expired(snapshot) -> refresh()
            else -> request(PerformanceOperation.SAVE) {
                val target = DoctorSafExportTarget(activity.applicationContext, uri)
                controller.savePerformanceExport(snapshot.token, target, it)
            }
        }
        return true
    }

    private fun cancelPrepared(text: String) {
        val snapshot = prepared
        prepared = null
        choosingDestination = false
        if (snapshot == null) {
            message.text = text
            refresh()
        } else {
            cancelMessage = text
            request(PerformanceOperation.CANCEL) { controller.cancelPerformanceExport(snapshot.token, it) }
        }
    }

    private fun dropPreview(reason: String) {
        releasePrepared()
        message.text = reason
    }

    private fun releasePrepared() {
        val snapshot = prepared
        prepared = null
        dialog?.dismiss()
        dialog = null
        snapshot?.let { controller.cancelPerformanceExport(it.token) {} }
    }

    private fun enableButtons() = buttons.forEach { it.isEnabled = idle }

    fun saveState(out: Bundle) {
        val snapshot = prepared ?: return
        val state = Bundle()
        state.putInt("version", 1)
        state.putString("process", PROCESS_INSTANCE)
        state.putLong("token", snapshot.token)
        state.putLong("expires", snapshot.expiresAtElapsedMs)
        state.putBoolean("choosing", choosingDestination)
        state.putString("operation", pendingOperation?.name)
        TOTALS.forEach { (key, total) -> state.putLong(key, total(snapshot.summary)) }
        state.putInt("count", snapshot.summary.fileCount)
        state.putParcelableArrayList("files", snapshot.files.mapTo(ArrayList()) { file ->
            Bundle().apply {
                putString("name", file.name)
                putLong("size", file.sizeBytes)
                putString("sha256", file.sha256)
            }
        })
        out.putBundle(STATE, state)
    }

    fun detach(changingConfiguration: Boolean) {
        detached = true
        dialog?.dismiss()
        dialog = null
        // The system picker may destroy its caller while keeping this reviewed token in savedState.
        if (!changingConfiguration && !choosingDestination && pendingOperation != PerformanceOperation.SAVE) {
            releasePrepared()
        }
    }

    private fun restore(state: Bundle): PerformancePreparedExport? {
        if (state.getInt("version") != 1 || state.getString("process") != PROCESS_INSTANCE) return null
        val token = state.getLong("token")
        val expires = state.getLong("expires")
        val raw = state.getParcelableArrayList<Bundle>("files") ?: return null
        if (token <= 0L || expires <= 0L || raw.size > 128) return null
        val files = raw.map { file ->
            val name = file.getString("name") ?: return null
            val sha = file.getString("sha256") ?: return null
            val size = file.getLong("size", -1L)
            if (name.length !in 1..128 || '/' in name || '\\' in name || size < 0L) return null
            if (!sha.matches(Regex("[0-9a-f]{64}"))) return null
            InputPerformanceStore.FileInfo(name, size, sha)
        }
        val totals = TOTALS.map { (key) -> state.getLong(key) }
        val summary = Summary(totals[0], totals[1], totals[2], totals[3], totals[4], totals[5], state.getInt("count"))
        if (totals.any { it < 0L } || summary.fileCount != files.size) return null
        if (summary.rawBytes != files.sumOf { it.sizeBytes }) return null
        return PerformancePreparedExport(token, summary, files, expires)
    }

    private fun expired(snapshot: PerformancePreparedExport): Boolean =
        SystemClock.elapsedRealtime() >= snapshot.expiresAtElapsedMs

    private fun statusText(status: PerformanceStatus): String = buildString {
        val saved = status.summary
        append(
            when {
                status.pendingClear -> "效能記錄清除未完成"
                status.failure != null -> "效能記錄操作未完成"
                status.capturing -> "效能記錄收集中"
                else -> "未收集新效能記錄，既有記錄仍保留"
            },
        )
        append("\n已保存樣本 ${saved.sampleCount}；慢事件 ${saved.episodeCount}")
        append("\n原始檔案 ${saved.fileCount} 個／${saved.rawBytes} bytes；待寫佇列 ${status.queueDepth}")
        append("\n執行中略過樣本 ${status.dropped}；略過慢事件 ${status.droppedEpisodes}；競爭略過 ${status.contendedDropped}")
        append("\n保留檔案中的略過計數：${saved.dropped}／${saved.droppedEpisodes}／${saved.contendedDropped}")
        if (status.writerStale) append("\n背景寫入狀態尚未更新，以上資料可能尚未包含最新輸入。")
        status.failure?.let { append("\n${failure(it)}") }
    }

    private fun previewText(snapshot: PerformancePreparedExport): String = buildString {
        val saved = snapshot.summary
        append("這是已固定的本機匿名效能預覽；儲存時使用同一份資料，不自動上傳。\n")
        append("樣本 ${saved.sampleCount}；慢事件 ${saved.episodeCount}；原始檔案 ${saved.fileCount} 個／${saved.rawBytes} bytes\n")
        append("略過計數 ${saved.dropped}／${saved.droppedEpisodes}／${saved.contendedDropped}\n")
        if (snapshot.files.isEmpty()) append("目前沒有已保存的效能樣本。\n")
        snapshot.files.forEach { append("\n${it.name}\n${it.sizeBytes} bytes\nSHA-256 ${it.sha256}\n") }
        append("\nZIP 另含 manifest.json，列出同一份檔案清單、校驗值與摘要；此 ZIP 不使用原 Doctor ZIP 格式。")
    }

    private fun failure(value: Failure?): String = when (value) {
        Failure.INVALID_DATA -> "效能資料格式不正確，操作未完成。"
        Failure.CORRUPT_DATA -> "效能記錄已損毀，請清除診斷記錄後重試。"
        Failure.LIMIT_EXCEEDED -> "效能資料超過容量限制，操作未完成。"
        Failure.IO -> "無法存取效能記錄或儲存位置，操作未完成。"
        Failure.STALE_SNAPSHOT -> "效能預覽已失效或逾期，請重新建立。"
        null -> "效能操作未完成，請重新檢視後再試。"
    }

    private companion object {
        const val STATE = "performance-export"
        const val EXPORT_REQUEST = 3
        const val EXPIRED = "效能預覽已逾期，請重新建立。"
        // Backend tokens are process-local. A previous process's saved token must never be resent.
        val PROCESS_INSTANCE = UUID.randomUUID().toString()
        /** 保存狀態中的統計欄位，依 [Summary] 的欄位順序。 */
        val TOTALS = listOf(
            "samples" to Summary::sampleCount, "episodes" to Summary::episodeCount,
            "dropped" to Summary::dropped, "droppedEpisodes" to Summary::droppedEpisodes,
            "contended" to Summary::contendedDropped, "bytes" to Summary::rawBytes,
        )
    }
}
