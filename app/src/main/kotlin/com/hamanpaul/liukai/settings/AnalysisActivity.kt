package com.hamanpaul.liukai.settings

import android.app.Activity
import android.app.AlertDialog
import android.content.ContentResolver
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.InputType
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.widget.*
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AndroidAnalysisController
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.*
import com.hamanpaul.liukai.data.LoadedTables
import com.hamanpaul.liukai.data.TableStore
import java.io.IOException
import java.lang.ref.WeakReference
import java.text.DateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

class AnalysisActivity : Activity() {
    private lateinit var controller: AndroidAnalysisController
    private lateinit var savedStatus: TextView
    private lateinit var captureStatus: TextView
    private lateinit var hint: TextView
    private lateinit var feedbackView: TextView
    private lateinit var recordStatus: TextView
    private lateinit var enableButton: Button
    private lateinit var retryLoadButton: Button
    private lateinit var refreshButton: Button
    private lateinit var previewButton: Button
    private lateinit var wrong: EditText
    private lateinit var correct: EditText
    private lateinit var confirmButton: Button
    private val rows by lazy { AnalysisRows(listRecords(AnalysisSnapshot()).toMutableList()) }
    private var dialog: AlertDialog? = null
    private var feedback = ""
    private val exportWorker = lazy {
        Executors.newSingleThreadExecutor { runnable -> Thread(runnable, "liu-kai-analysis-export") }
    }
    private val hintWorker = lazy {
        Executors.newSingleThreadExecutor { runnable -> Thread(runnable, "liu-kai-analysis-hints") }
    }
    private val recordHints by lazy { RecordHints(applicationContext) }
    private var exportWorking = false
    private var preparedExport: ExportPreview? = null
    private var choosingLocation = false
    private val mainHandler = Handler(Looper.getMainLooper())
    private var refreshUntil = 0L
    private val refreshDuringLoad = object : Runnable {
        override fun run() {
            renderControls()
            val state = controller.state
            if (state.pending) {
                if (SystemClock.uptimeMillis() < refreshUntil) mainHandler.postDelayed(this, 50L)
            } else if (state.ready) {
                inspect()
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        controller = AnalysisRuntime.get(this)
        val page = page()
        fun announced() = page.label().apply { accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE }
        page.label("輸入分析", 22f).isAccessibilityHeading = true
        savedStatus = page.label()
        captureStatus = page.label()
        hint = announced()
        feedbackView = announced()
        enableButton = page.button("啟用輸入分析", ::askForConsent)
        page.button("停止並儲存") { save(controller::disable, "已儲存停止收集的設定。") }
        retryLoadButton = page.button("重試讀取", ::retryLoad)
        refreshButton = page.button("重新整理") { inspect("已更新輸入分析資料。") }
        previewButton = page.button("預覽匯出", ::prepareExport)
        page.button("清除並停用", ::askToClear)
        page.label("錯字配對兩欄各限 64 個 Unicode 字元，保留大小寫與空格。紀錄以 \\u0020 標示一般空格。")
        wrong = page.privateEditor("錯誤文字")
        correct = page.privateEditor("正確文字")
        confirmButton = page.button("確認錯字配對") {
            val key = PairKey(wrong.text.toString(), correct.text.toString())
            save({ controller.confirmPair(key, it) }, "已儲存錯字配對。")
        }
        recordStatus = page.label()
        val list = ListView(this)
        list.itemsCanFocus = true
        list.addHeaderView(page, null, false)
        list.adapter = rows
        with(showInFrame(list)) {
            isFocusableInTouchMode = true
            requestFocus()
        }
    }

    override fun onStart() {
        super.onStart()
        if (choosingLocation) return renderControls()
        refreshUntil = SystemClock.uptimeMillis() + 5_000L
        refreshDuringLoad.run()
    }

    override fun onStop() {
        mainHandler.removeCallbacks(refreshDuringLoad)
        super.onStop()
    }

    override fun onDestroy() {
        mainHandler.removeCallbacks(refreshDuringLoad)
        dialog?.setOnDismissListener(null)
        dialog?.dismiss()
        preparedExport = null
        for (worker in listOf(exportWorker, hintWorker)) if (worker.isInitialized()) worker.value.shutdown()
        super.onDestroy()
    }

    private fun askForConsent() {
        dialog = dialog(
            "輸入分析同意書", "同意並啟用",
            "輸入分析預設關閉。啟用後會儲存你在本頁確認的錯誤文字、正確文字、分類、次數與時間。" +
                "一般輸入欄位中，引擎拒絕輸入或明確查詢無匹配時，會儲存輸入碼（可取得時）、碼別、語言、原因、次數與時間。\n\n" +
                "敏感欄位與無法判定的欄位不會收集。資料保留在本機，你可以先預覽，再自行匯出。",
        ) { save({ controller.enable(1, it) }, "已儲存啟用輸入分析的設定。") }.show()
    }

    private fun askToClear() {
        dialog = dialog("清除輸入分析資料？", "清除", "這會清除錯字配對、引擎觀察、統計與同意設定，並停止收集。") {
            save(controller::clearAndDisable, "已清除資料並停用輸入分析。")
        }.show()
    }

    private fun editCategory(pair: ConfirmedPair) {
        val categories = PairCategory.entries
        dialog = AlertDialog.Builder(this)
            .setTitle("編輯分類")
            .setItems(categories.map { it.label }.toTypedArray()) { _, choice ->
                save({ controller.editCategory(pair.key, categories[choice], it) }, "已儲存分類。")
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun inspect(message: String? = null) = request(controller::inspect) { snapshot, _ ->
        showRecords(snapshot)
        if (message != null) feedback = message
    }

    private fun retryLoad() = request(controller::start) { _, _ ->
        feedback = "已讀取輸入分析資料。"
        inspect()
    }

    private fun save(command: ((Reply) -> Unit) -> Unit, message: String) {
        feedback = ""
        request(command) { snapshot, clearResult ->
            if (clearResult != null) {
                wrong.text.clear()
                correct.text.clear()
            }
            showRecords(snapshot)
            val limited = clearResult == ClearResult.CLEARED_AT_GENERATION_LIMIT
            feedback = if (limited) "$message 已達設定更新上限。" else message
        }
    }

    private fun prepareExport() {
        feedback = ""
        request(controller::inspect) { snapshot, _ ->
            showRecords(snapshot)
            feedback = "正在準備匯出預覽…"
            runExportWork("無法建立匯出預覽。請重試。", { encodePreview(snapshot) }) { preview ->
                feedback = ""
                showPreview(preview)
            }
        }
    }

    private fun showPreview(preview: ExportPreview) {
        preparedExport = preview
        val content = column()
        content.setPadding(dp(16), 0, dp(16), 0)
        content.label("雙引號標出欄位邊界，⇥ 代表定位字元，↵ 代表換行。空格等不可見字元以 \\u 標示。匯出保留原字元。")
        val list = ListView(this)
        list.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, preview.lines)
        val height = minOf(resources.displayMetrics.heightPixels / 2, dp(56) * preview.lines.size)
        content.addView(list, ViewGroup.LayoutParams.MATCH_PARENT, height)
        val review = dialog("輸入分析匯出預覽", "選擇儲存位置", view = content, action = ::chooseExportLocation).show()
        review.setOnDismissListener {
            if (!choosingLocation) preparedExport = null
            if (dialog === review) dialog = null
            renderControls()
        }
        dialog = review
    }

    private fun chooseExportLocation() {
        if (choosingLocation || preparedExport == null) return
        choosingLocation = true
        try {
            createDocument("liu-kai-input-analysis.tsv", EXPORT_REQUEST, "text/tab-separated-values")
        } catch (_: Exception) {
            choosingLocation = false
            preparedExport = null
            feedback = "無法開啟儲存位置。請重新預覽。"
        }
        renderControls()
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != EXPORT_REQUEST) return
        val bytes = preparedExport.takeIf { choosingLocation }?.bytes
        val uri = data?.data
        preparedExport = null
        choosingLocation = false
        when {
            resultCode != RESULT_OK -> feedback = "已取消選擇匯出位置。"
            bytes == null -> feedback = "匯出預覽已失效。請重新預覽。"
            uri == null || uri.scheme != ContentResolver.SCHEME_CONTENT -> feedback = "未取得有效儲存位置。請重新預覽。"
            else -> {
                val resolver = applicationContext.contentResolver
                feedback = "正在寫入輸入分析 TSV…"
                runExportWork("無法寫入輸入分析 TSV。請重新預覽。", {
                    val stream = resolver.openOutputStream(uri, "wt") ?: throw IOException()
                    stream.use { it.write(bytes) }
                }) { feedback = "已儲存輸入分析 TSV。" }
            }
        }
        renderControls()
    }

    /** 在背景執行 [work]（不可參考本頁）；成功時以結果呼叫 [finish]，失敗時顯示 [failed]。 */
    private fun <T : Any> runExportWork(failed: String, work: () -> T, finish: AnalysisActivity.(T) -> Unit) {
        val main = mainHandler
        val finished = whenOpen<T?> {
            exportWorking = false
            if (it == null) feedback = failed else finish(it)
        }
        exportWorking = true
        exportWorker.value.execute {
            val result = try {
                work()
            } catch (_: Exception) {
                null
            }
            main.post { finished(result) }
        }
        renderControls()
    }

    /** 送出命令；失敗時顯示原因，成功時以回覆的快照與清除結果呼叫 [finish]。 */
    private fun request(
        command: ((Reply) -> Unit) -> Unit,
        finish: AnalysisActivity.(AnalysisSnapshot, ClearResult?) -> Unit,
    ) {
        command(whenOpen { reply ->
            when (reply) {
                is Reply.NotSaved -> feedback = reply.reason.message
                is Reply.Viewed -> finish(reply.snapshot, null)
                is Reply.Saved -> finish(reply.snapshot, reply.clearResult)
            }
        })
        renderControls()
    }

    /** 回呼只以弱參考保留本頁；頁面已關閉時略過。 */
    private fun <T> ifOpen(finish: AnalysisActivity.(T) -> Unit): (T) -> Unit {
        val owner = WeakReference(this)
        return { value ->
            val activity = owner.get()
            if (activity != null && !activity.isDestroyed && !activity.isFinishing) activity.finish(value)
        }
    }

    /** 同 [ifOpen]，執行後更新畫面。 */
    private fun <T> whenOpen(finish: AnalysisActivity.(T) -> Unit) = ifOpen<T> {
        finish(it)
        renderControls()
    }

    private fun showRecords(snapshot: AnalysisSnapshot) {
        rows.update(listRecords(snapshot))
        loadHints((snapshot.pairs + snapshot.observations).filter { it.hintable })
        with(snapshot.control) {
            recordStatus.text = "捨棄：$dropped　修剪：$pruned　時鐘回撥：$clockRollback"
        }
    }

    /** 載入字表可能要幾秒，所以有紀錄需要推測時才在背景進行，算好後補到各列；推測不影響其他狀態，不必重畫整頁。 */
    private fun loadHints(records: List<AnalysisRecord<*>>) {
        if (records.isEmpty()) return
        val main = mainHandler
        val source = recordHints
        val show = ifOpen<Map<Any?, String>> { rows.update(hints = it) }
        hintWorker.value.execute {
            val hints = source.of(records)
            main.post { show(hints) }
        }
    }

    private fun renderControls() {
        val state = controller.state
        val saved = state.savedSnapshot
        savedStatus.text = when {
            saved != null -> if (saved.control.enabled) "已儲存設定：開啟" else "已儲存設定：關閉"
            state.ready -> "尚未儲存設定（預設關閉）"
            else -> "尚未讀取已儲存的設定"
        }
        captureStatus.text = if (state.captureEnabled) "目前收集：開啟" else "目前收集：已停止"
        val notSaved = state.lastNotSaved
        val warning = if (notSaved != null) notSaved.message else if (state.pending) "正在處理…" else ""
        hint.text = warning
        feedbackView.text = if (feedback == warning) "" else feedback
        val canManage = state.ready && !state.pending
        enableButton.isEnabled = canManage && !state.captureEnabled
        retryLoadButton.visibility = if (state.ready) View.GONE else View.VISIBLE
        retryLoadButton.isEnabled = !state.pending
        refreshButton.isEnabled = canManage
        // 選擇儲存位置時仍保留預覽，所以只需檢查預覽
        previewButton.isEnabled = canManage && !exportWorking && preparedExport == null
        // 收集開啟時必有已儲存的同意
        wrong.isEnabled = state.captureEnabled
        correct.isEnabled = state.captureEnabled
        confirmButton.isEnabled = state.captureEnabled && !state.pending
        rows.update(canManage = canManage)
        // Stop and clear remain available while the controller can revoke capture before replying BUSY.
    }

    private fun LinearLayout.privateEditor(label: String) = editor(label).also {
        it.hint = label
        it.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        it.imeOptions = EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING
        it.isSaveEnabled = false
        it.importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
    }

    /** 紀錄清單：文字為分區標題，其餘為可管理的紀錄。 */
    private inner class AnalysisRows(private val items: MutableList<Any>) :
        ArrayAdapter<Any>(this@AnalysisActivity, 0, items) {
        private var canManage = false
        private var hints = emptyMap<Any?, String>()
        private val dates = DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.MEDIUM)

        fun update(
            records: List<Any> = items.toList(),
            canManage: Boolean = this.canManage,
            hints: Map<Any?, String> = this.hints,
        ) {
            if (items == records && this.canManage == canManage && this.hints == hints) return
            items.clear()
            items.addAll(records)
            this.canManage = canManage
            this.hints = hints
            notifyDataSetChanged()
        }

        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
            val row = convertView as? RecordView ?: RecordView(parent.context)
            when (val item = items[position]) {
                is ConfirmedPair -> row.show(
                    "錯誤：${displayField(item.key.wrong)}\n正確：${displayField(item.key.correct)}\n" +
                        "分類：${item.category.label}　${recent(item)}",
                    canManage,
                    "編輯分類" to { editCategory(item) },
                    "刪除此配對" to { save({ controller.deletePair(item.key, it) }, "已刪除錯字配對。") },
                )
                is EngineObservation -> with(item.key) {
                    val snapshot = codeSnapshot
                    val code = if (snapshot != null) displayField(snapshot) else unavailableReason!!.label
                    row.show(
                        "${kind.label}：${reason.label}\n" +
                            "${codeKind.label}／${language.label}　輸入碼：$code\n" +
                            recent(item),
                        canManage,
                        delete = "刪除此觀察" to {
                            save({ controller.deleteObservation(this, it) }, "已刪除引擎觀察。")
                        },
                    )
                }
                else -> row.show(item.toString())
            }
            return row
        }

        /** 次數與最近時間；有推測時接在最後一行。 */
        private fun recent(record: AnalysisRecord<*>) =
            "次數：${record.count}　最近：${dates.format(Date(record.lastSeenUtcMs))}" +
                (if (record.hintable) hints[record.key].orEmpty() else "")
    }

    /** 各紀錄的推測，換行開頭以便接在列尾；依紀錄的 key 保存，字表更換後重算。只在背景執行緒使用，不可參考頁面。 */
    private class RecordHints(private val context: Context) {
        private var tables: LoadedTables? = null
        private val texts = HashMap<Any?, String>()

        /** 沒有字表或字表損毀時沒有推測。 */
        fun of(records: List<AnalysisRecord<*>>): Map<Any?, String> {
            val current = runCatching { TableStore.load(context) }.getOrNull()
            if (current !== tables) texts.clear()
            tables = current
            if (current == null) return emptyMap()
            val hints = AnalysisHints(current.image.traditional, current.image.readings)
            for (record in records) texts.getOrPut(record.key) {
                hints.describe(record, ::readable)?.let { "\n$it" }.orEmpty()
            }
            return texts.filterValues { it.isNotEmpty() }
        }

        /** 推測是給人看的說明，字碼之間的一般空格照原樣顯示。 */
        private fun readable(text: String) = text.split(' ').joinToString(" ", transform = ::escaped)
    }

    private class ExportPreview(val bytes: ByteArray, val lines: List<String>)

    private class RecordView(context: Context) : LinearLayout(context) {
        private val label: TextView
        private val buttons = LinearLayout(context)
        private val edit = buttons.button("") {}
        private val delete = buttons.button("") {}

        init {
            orientation = VERTICAL
            val padding = context.dp(16)
            setPadding(padding, padding / 2, padding, padding / 2)
            label = label()
            addView(buttons)
        }

        /** 沒有 [delete] 動作的列是分區標題。 */
        fun show(
            text: String,
            canManage: Boolean = false,
            edit: Pair<String, () -> Unit>? = null,
            delete: Pair<String, () -> Unit>? = null,
        ) {
            val heading = delete == null
            label.text = text
            label.textSize = if (heading) 19f else 16f
            label.isAccessibilityHeading = heading
            this.edit.bind(edit, canManage)
            this.delete.bind(delete, canManage)
        }

        private fun Button.bind(action: Pair<String, () -> Unit>?, canManage: Boolean) {
            visibility = if (action == null) View.GONE else View.VISIBLE
            isEnabled = canManage
            text = action?.first.orEmpty()
            setOnClickListener(action?.let { (_, click) -> View.OnClickListener { click() } })
        }
    }

    private companion object {
        const val EXPORT_REQUEST = 1

        fun listRecords(snapshot: AnalysisSnapshot): List<Any> = with(snapshot) {
            listOf("已確認錯字配對（${pairs.size}）") + pairs + "引擎觀察（${observations.size}）" + observations
        }

        fun encodePreview(snapshot: AnalysisSnapshot): ExportPreview {
            val bytes = AnalysisCodec.encode(snapshot)
            val lines = bytes.decodeToString().dropLast(1).split('\n').map { row ->
                row.split('\t').joinToString(" ⇥ ", postfix = " ↵", transform = ::displayField)
            }
            return ExportPreview(bytes, lines)
        }

        fun displayField(value: String): String = "\"${escaped(value)}\""

        /** 標出空白、控制與格式字元等不可見字元；它們的類別編號相連。 */
        fun escaped(value: String): String = buildString {
            value.forEach { char ->
                when {
                    char == '"' || char == '\\' -> append('\\').append(char)
                    Character.getType(char) in Character.SPACE_SEPARATOR..Character.FORMAT ->
                        append("\\u").append(char.code.toString(16).uppercase(Locale.ROOT).padStart(4, '0'))
                    else -> append(char)
                }
            }
        }
    }
}
