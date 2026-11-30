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
    private val summary = TextView(activity)
    private val message = TextView(activity).apply { setTextIsSelectable(true) }
    private val buttons = mutableListOf<Button>()
    private val restored = savedState?.getBundle(STATE)
    private var prepared = restore(restored)
    private var choosingDestination = prepared != null && restored?.getBoolean("choosing") == true
    private var pendingOperation: PerformanceOperation? = null
    private var restoredOperation = restored?.getString("operation") != null
    private var cancelMessage: String? = null
    private var detached = false
    private var busy = false
    private var dialog: AlertDialog? = null

    init {
        val files = InputPerformanceStore.Limits()
        val timing = InputPerformanceRecorder.Limits()
        root.addView(TextView(activity).apply { text = "輸入效能記錄"; textSize = 18f })
        root.addView(summary)
        root.addView(TextView(activity).apply {
            text = "跟隨 Doctor 的開關，只在可安全辨識的一般欄位記錄匿名耗時，以及程序 CPU、PSS 記憶體、GC 次數與耗時；GC 為近似統計，無法取得的數值明列缺失。程序統計不是單鍵獨佔成本。不記文字、字碼、候選內容、原始鍵碼或座標，沒有自動上傳。\n" +
                "慢事件前後各最多 ${timing.beforeNs / 1_000_000}／${timing.afterNs / 1_000_000} ms；重疊事件可合併至首次觸發後最多 ${timing.maxEpisodeNs / 1_000_000} ms，另含前文最多 ${timing.beforeNs / 1_000_000} ms。記錄與待寫佇列有上限，超出會計入略過數。\n" +
                "本機效能檔案最多 ${files.maxTotalBytes / (1024 * 1024)} MiB、${files.maxOwnedFiles} 檔、${files.ttlMillis / 86_400_000} 天。關閉 Doctor 停止新記錄，既有記錄保留。效能 ZIP 與原 Doctor ZIP 格式不同，請分別匯出。"
        })
        button(root, "檢視效能摘要") {
            refresh()
            dialog = AlertDialog.Builder(activity).setTitle("本機效能摘要")
                .setMessage(statusText(controller.performanceStatus()))
                .setPositiveButton("關閉", null).show()
        }
        button(root, "預覽效能匯出") {
            request(PerformanceOperation.PREPARE) { controller.preparePerformanceExport(it) }
        }
        root.addView(message)
        if (restored != null && prepared == null) message.text = "效能預覽已失效，請重新建立。"
        else if (restoredOperation) message.text = "上次效能操作的結果尚未確認；不會自動重送，請重新檢視。"
        if (prepared != null && !choosingDestination && !restoredOperation) root.post {
            if (!detached) preview()
        }
        refresh()
    }

    private fun button(root: LinearLayout, label: String, action: () -> Unit) {
        Button(activity).apply {
            text = label
            setOnClickListener { if (!detached && !busy && !choosingDestination) action() }
            buttons += this
            root.addView(this)
        }
    }

    /** performanceStatus is a volatile/atomic cache read; no storage access runs on main. */
    fun refresh() {
        if (detached) return
        summary.text = statusText(controller.performanceStatus())
        val snapshot = prepared
        if (snapshot != null && !busy && !choosingDestination && expired(snapshot)) {
            releasePrepared()
            message.text = "效能預覽已逾期，請重新建立。"
        }
        enableButtons()
    }

    fun diagnosticsCleared() {
        prepared = null
        choosingDestination = false
        restoredOperation = false
        dialog?.dismiss()
        dialog = null
        message.text = "本機效能記錄及待確認的預覽已清除；已另存的 ZIP 不受影響。"
        refresh()
    }

    private fun request(
        operation: PerformanceOperation,
        start: ((PerformanceResult) -> Unit) -> Unit,
    ) {
        if (detached || busy) return
        busy = true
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
            busy = false
            pendingOperation = null
            message.text = failure(InputPerformanceStore.Failure.IO)
            enableButtons()
        }
    }

    private fun onResult(result: PerformanceResult) {
        val expected = pendingOperation
        busy = false
        pendingOperation = null
        restoredOperation = false
        if (!result.success || result.operation != expected) {
            if (result.operation != PerformanceOperation.CANCEL) releasePrepared()
            else prepared = null
            message.text = failure(result.failure)
            refresh()
            return
        }
        when (result.operation) {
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
                message.text = cancelMessage ?: "已取消效能匯出。"
                cancelMessage = null
            }
        }
        refresh()
    }

    private fun preview() {
        val snapshot = prepared ?: return
        if (expired(snapshot)) {
            releasePrepared()
            message.text = "效能預覽已逾期，請重新建立。"
            return
        }
        dialog?.dismiss()
        dialog = AlertDialog.Builder(activity).setTitle("效能 ZIP 預覽")
            .setMessage(previewText(snapshot))
            .setNegativeButton("取消") { _, _ -> cancelPrepared("已取消效能匯出，既有記錄仍保留。") }
            .setPositiveButton("選擇儲存位置") { _, _ -> chooseDestination(snapshot) }
            .setOnCancelListener { cancelPrepared("已取消效能匯出，既有記錄仍保留。") }
            .show()
    }

    private fun chooseDestination(snapshot: PerformancePreparedExport) {
        if (prepared?.token != snapshot.token || expired(snapshot)) {
            releasePrepared()
            message.text = "效能預覽已失效或逾期，請重新建立。"
            return
        }
        choosingDestination = true
        enableButtons()
        try {
            activity.startActivityForResult(Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "application/zip"
                putExtra(Intent.EXTRA_TITLE, "liu-kai-android-performance.zip")
            }, EXPORT_REQUEST)
        } catch (_: Exception) {
            choosingDestination = false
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
            snapshot == null -> { message.text = "效能預覽已失效，請重新建立。"; refresh() }
            expired(snapshot) -> {
                releasePrepared()
                message.text = "效能預覽已逾期，請重新建立。"
                refresh()
            }
            else -> request(PerformanceOperation.SAVE) {
                controller.savePerformanceExport(snapshot.token, DoctorSafExportTarget(activity.applicationContext, uri), it)
            }
        }
        return true
    }

    private fun cancelPrepared(text: String) {
        val snapshot = prepared
        prepared = null
        choosingDestination = false
        if (snapshot == null) { message.text = text; refresh(); return }
        cancelMessage = text
        request(PerformanceOperation.CANCEL) { controller.cancelPerformanceExport(snapshot.token, it) }
    }

    private fun releasePrepared() {
        val snapshot = prepared
        prepared = null
        dialog?.dismiss()
        dialog = null
        snapshot?.let { controller.cancelPerformanceExport(it.token) {} }
    }

    private fun enableButtons() {
        buttons.forEach { it.isEnabled = !detached && !busy && !choosingDestination }
    }

    fun saveState(out: Bundle) {
        val snapshot = prepared ?: return
        val p = snapshot.summary
        out.putBundle(STATE, Bundle().apply {
            putInt("version", 1); putString("process", PROCESS_INSTANCE)
            putLong("token", snapshot.token); putLong("expires", snapshot.expiresAtElapsedMs)
            putBoolean("choosing", choosingDestination); putString("operation", pendingOperation?.name)
            putLong("samples", p.sampleCount); putLong("episodes", p.episodeCount)
            putLong("dropped", p.dropped); putLong("droppedEpisodes", p.droppedEpisodes)
            putLong("contended", p.contendedDropped); putLong("bytes", p.rawBytes); putInt("count", p.fileCount)
            putParcelableArrayList("files", ArrayList(snapshot.files.map { file -> Bundle().apply {
                putString("name", file.name); putLong("size", file.sizeBytes); putString("sha256", file.sha256)
            } }))
        })
    }

    fun detach(changingConfiguration: Boolean) {
        detached = true
        dialog?.dismiss()
        dialog = null
        // The system picker may destroy its caller while keeping this reviewed token in savedState.
        if (!changingConfiguration && !choosingDestination && pendingOperation != PerformanceOperation.SAVE) releasePrepared()
    }

    private fun restore(state: Bundle?): PerformancePreparedExport? {
        if (state == null || state.getInt("version") != 1 || state.getString("process") != PROCESS_INSTANCE) return null
        val token = state.getLong("token")
        val expires = state.getLong("expires")
        val raw = state.getParcelableArrayList<Bundle>("files") ?: return null
        if (token <= 0L || expires <= 0L || raw.size > 128) return null
        val files = raw.map { file ->
            val name = file.getString("name") ?: return null
            val sha = file.getString("sha256") ?: return null
            val size = file.getLong("size", -1L)
            if (name.length !in 1..128 || '/' in name || '\\' in name || size < 0L || !sha.matches(Regex("[0-9a-f]{64}"))) return null
            InputPerformanceStore.FileInfo(name, size, sha)
        }
        val p = InputPerformanceStore.Summary(state.getLong("samples"), state.getLong("episodes"),
            state.getLong("dropped"), state.getLong("droppedEpisodes"), state.getLong("contended"),
            state.getLong("bytes"), state.getInt("count"))
        if (listOf(p.sampleCount, p.episodeCount, p.dropped, p.droppedEpisodes, p.contendedDropped, p.rawBytes).any { it < 0L } ||
            p.fileCount != files.size || p.rawBytes != files.sumOf { it.sizeBytes }
        ) return null
        return PerformancePreparedExport(token, p, files, expires)
    }

    private fun expired(snapshot: PerformancePreparedExport): Boolean =
        SystemClock.elapsedRealtime() >= snapshot.expiresAtElapsedMs

    private fun statusText(status: PerformanceStatus): String {
        val p = status.summary
        return buildString {
            append(when {
                status.pendingClear -> "效能記錄清除未完成"
                status.failure != null -> "效能記錄操作未完成"
                status.capturing -> "效能記錄收集中"
                else -> "未收集新效能記錄，既有記錄仍保留"
            })
            append("\n已保存樣本 ${p.sampleCount}；慢事件 ${p.episodeCount}")
            append("\n原始檔案 ${p.fileCount} 個／${p.rawBytes} bytes；待寫佇列 ${status.queueDepth}")
            append("\n執行中略過樣本 ${status.dropped}；略過慢事件 ${status.droppedEpisodes}；競爭略過 ${status.contendedDropped}")
            append("\n保留檔案中的略過計數：${p.dropped}／${p.droppedEpisodes}／${p.contendedDropped}")
            if (status.writerStale) append("\n背景寫入狀態尚未更新，以上資料可能尚未包含最新輸入。")
            status.failure?.let { append("\n${failure(it)}") }
        }
    }

    private fun previewText(snapshot: PerformancePreparedExport): String = buildString {
        val p = snapshot.summary
        append("這是已固定的本機匿名效能預覽；儲存時使用同一份資料，不自動上傳。\n")
        append("樣本 ${p.sampleCount}；慢事件 ${p.episodeCount}；原始檔案 ${p.fileCount} 個／${p.rawBytes} bytes\n")
        append("略過計數 ${p.dropped}／${p.droppedEpisodes}／${p.contendedDropped}\n")
        if (snapshot.files.isEmpty()) append("目前沒有已保存的效能樣本。\n")
        snapshot.files.forEach { append("\n${it.name}\n${it.sizeBytes} bytes\nSHA-256 ${it.sha256}\n") }
        append("\nZIP 另含 manifest.json，列出同一份檔案清單、校驗值與摘要；此 ZIP 不使用原 Doctor ZIP 格式。")
    }

    private fun failure(value: InputPerformanceStore.Failure?): String = when (value) {
        InputPerformanceStore.Failure.INVALID_DATA -> "效能資料格式不正確，操作未完成。"
        InputPerformanceStore.Failure.CORRUPT_DATA -> "效能記錄已損毀，請清除診斷記錄後重試。"
        InputPerformanceStore.Failure.LIMIT_EXCEEDED -> "效能資料超過容量限制，操作未完成。"
        InputPerformanceStore.Failure.IO -> "無法存取效能記錄或儲存位置，操作未完成。"
        InputPerformanceStore.Failure.STALE_SNAPSHOT -> "效能預覽已失效或逾期，請重新建立。"
        null -> "效能操作未完成，請重新檢視後再試。"
    }

    companion object {
        private const val STATE = "performance-export"
        private const val EXPORT_REQUEST = 3
        // Backend tokens are process-local. A previous process's saved token must never be resent.
        private val PROCESS_INSTANCE = UUID.randomUUID().toString()
    }
}
