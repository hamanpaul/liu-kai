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
import android.view.WindowInsets
import android.view.inputmethod.EditorInfo
import android.widget.ArrayAdapter
import android.widget.BaseAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AndroidAnalysisController
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Failure
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.ClearResult
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.CodeUnavailableReason
import com.hamanpaul.liukai.core.analysis.ConfirmedPair
import com.hamanpaul.liukai.core.analysis.EngineObservation
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.engine.Language
import java.io.IOException
import java.lang.ref.WeakReference
import java.text.DateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.ExecutorService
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
    private lateinit var rows: AnalysisRows
    private var dialog: AlertDialog? = null
    private var feedback = ""
    private var exportWorker: ExecutorService? = null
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
        val pad = (16 * resources.displayMetrics.density).toInt()
        val page = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad, pad, pad, pad)
            addView(TextView(context).apply {
                text = "輸入分析"
                textSize = 22f
                isAccessibilityHeading = true
            })
        }
        savedStatus = TextView(this).also(page::addView)
        captureStatus = TextView(this).also(page::addView)
        hint = TextView(this).apply { accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE }
            .also(page::addView)
        feedbackView = TextView(this).apply { accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE }
            .also(page::addView)
        enableButton = page.button("啟用輸入分析", ::askForConsent)
        page.button("停止並儲存") { save(controller::disable, "已儲存停止收集的設定。") }
        retryLoadButton = page.button("重試讀取", ::retryLoad)
        refreshButton = page.button("重新整理") { inspect("已更新輸入分析資料。") }
        previewButton = page.button("預覽匯出", ::prepareExport)
        page.button("清除並停用", ::askToClear)
        page.addView(TextView(this).apply {
            text = "錯字配對兩欄各限 64 個 Unicode 字元，保留大小寫與空格。紀錄以 \\u0020 標示一般空格。"
        })
        wrong = privateEditor("錯誤文字").also(page::addView)
        correct = privateEditor("正確文字").also(page::addView)
        confirmButton = page.button("確認錯字配對", ::confirmPair)
        recordStatus = TextView(this).also(page::addView)
        rows = AnalysisRows()
        val list = ListView(this).apply {
            setItemsCanFocus(true)
            addHeaderView(page, null, false)
            adapter = rows
        }
        val frame = FrameLayout(this).apply {
            isFocusableInTouchMode = true
            addView(list)
        }
        frame.setOnApplyWindowInsetsListener { view, insets ->
            val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.ime())
            view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            insets
        }
        setContentView(frame)
        frame.requestFocus()
    }

    override fun onStart() {
        super.onStart()
        if (choosingLocation) {
            renderControls()
            return
        }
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
        exportWorker?.shutdown()
        super.onDestroy()
    }

    private fun askForConsent() {
        dialog = AlertDialog.Builder(this)
            .setTitle("輸入分析同意書")
            .setMessage(
                "輸入分析預設關閉。啟用後會儲存你在本頁確認的錯誤文字、正確文字、分類、次數與時間。" +
                    "一般輸入欄位中，引擎拒絕輸入或明確查詢無匹配時，會儲存輸入碼（可取得時）、碼別、語言、原因、次數與時間。\n\n" +
                    "敏感欄位與無法判定的欄位不會收集。資料保留在本機，你可以先預覽，再自行匯出。",
            )
            .setNegativeButton("取消", null)
            .setPositiveButton("同意並啟用") { _, _ ->
                save({ controller.enable(1, it) }, "已儲存啟用輸入分析的設定。")
            }
            .show()
    }

    private fun askToClear() {
        dialog = AlertDialog.Builder(this)
            .setTitle("清除輸入分析資料？")
            .setMessage("這會清除錯字配對、引擎觀察、統計與同意設定，並停止收集。")
            .setNegativeButton("取消", null)
            .setPositiveButton("清除") { _, _ -> save(controller::clearAndDisable, "已清除資料並停用輸入分析。") }
            .show()
    }

    private fun confirmPair() {
        val key = PairKey(wrong.text.toString(), correct.text.toString())
        save({ controller.confirmPair(key, it) }, "已儲存錯字配對。")
    }

    private fun editCategory(pair: ConfirmedPair) {
        val categories = PairCategory.entries
        dialog = AlertDialog.Builder(this)
            .setTitle("編輯分類")
            .setItems(categories.map(categoryNames::getValue).toTypedArray()) { _, choice ->
                save({ controller.editCategory(pair.key, categories[choice], it) }, "已儲存分類。")
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun inspect(message: String? = null) {
        request(controller::inspect) { reply ->
            when (reply) {
                is Reply.Viewed -> {
                    showRecords(reply.snapshot)
                    if (message != null) feedback = message
                }
                is Reply.NotSaved -> feedback = failureText(reply.reason)
                is Reply.Saved -> Unit
            }
        }
    }

    private fun retryLoad() {
        request(controller::start) { reply ->
            when (reply) {
                is Reply.Viewed -> {
                    feedback = "已讀取輸入分析資料。"
                    inspect()
                }
                is Reply.NotSaved -> feedback = failureText(reply.reason)
                is Reply.Saved -> Unit
            }
        }
    }

    private fun prepareExport() {
        feedback = ""
        request(controller::inspect) { reply ->
            when (reply) {
                is Reply.Viewed -> {
                    val snapshot = reply.snapshot
                    showRecords(snapshot)
                    feedback = "正在準備匯出預覽…"
                    runExportWork({ encodePreview(snapshot) }) { preview ->
                        if (preview == null) {
                            feedback = "無法建立匯出預覽。請重試。"
                        } else {
                            feedback = ""
                            showPreview(preview)
                        }
                    }
                }
                is Reply.NotSaved -> feedback = failureText(reply.reason)
                is Reply.Saved -> Unit
            }
        }
    }

    private fun showPreview(preview: ExportPreview) {
        preparedExport = preview
        val height = minOf(resources.displayMetrics.heightPixels / 2,
            (56 * resources.displayMetrics.density).toInt() * preview.lines.size)
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val padding = (16 * resources.displayMetrics.density).toInt()
            setPadding(padding, 0, padding, 0)
            addView(TextView(context).apply {
                text = "雙引號標出欄位邊界，⇥ 代表定位字元，↵ 代表換行。空格等不可見字元以 \\u 標示。匯出保留原字元。"
            })
            addView(ListView(context).apply {
                adapter = ArrayAdapter(context, android.R.layout.simple_list_item_1, preview.lines)
            }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, height))
        }
        val review = AlertDialog.Builder(this)
            .setTitle("輸入分析匯出預覽")
            .setView(content)
            .setNegativeButton("取消", null)
            .setPositiveButton("選擇儲存位置") { _, _ -> chooseExportLocation() }
            .create()
        review.setOnDismissListener {
            if (!choosingLocation) preparedExport = null
            if (dialog === review) dialog = null
            renderControls()
        }
        dialog = review
        review.show()
    }

    @Suppress("DEPRECATION")
    private fun chooseExportLocation() {
        if (choosingLocation || preparedExport == null) return
        choosingLocation = true
        try {
            startActivityForResult(Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "text/tab-separated-values"
                putExtra(Intent.EXTRA_TITLE, "liu-kai-input-analysis.tsv")
            }, EXPORT_REQUEST)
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
        val preview = preparedExport.takeIf { choosingLocation }
        val uri = data?.data
        preparedExport = null
        choosingLocation = false
        when {
            resultCode != RESULT_OK -> feedback = "已取消選擇匯出位置。"
            preview == null -> feedback = "匯出預覽已失效。請重新預覽。"
            uri == null || uri.scheme != ContentResolver.SCHEME_CONTENT -> feedback = "未取得有效儲存位置。請重新預覽。"
            else -> {
                val resolver = applicationContext.contentResolver
                val bytes = preview.bytes
                feedback = "正在寫入輸入分析 TSV…"
                runExportWork({
                    val stream = resolver.openOutputStream(uri, "wt") ?: throw IOException()
                    stream.use { it.write(bytes) }
                }) { saved ->
                    feedback = if (saved != null) "已儲存輸入分析 TSV。" else "無法寫入輸入分析 TSV。請重新預覽。"
                }
            }
        }
        renderControls()
    }

    private fun <T : Any> runExportWork(work: () -> T, finish: AnalysisActivity.(T?) -> Unit) {
        val worker = exportWorker ?: Executors.newSingleThreadExecutor { runnable ->
            Thread(runnable, "liu-kai-analysis-export")
        }.also { exportWorker = it }
        val main = mainHandler
        val owner = WeakReference(this)
        exportWorking = true
        worker.execute {
            val result = try {
                work()
            } catch (_: Exception) {
                null
            }
            main.post {
                val activity = owner.get()?.takeUnless { it.isDestroyed || it.isFinishing } ?: return@post
                activity.exportWorking = false
                activity.finish(result)
                activity.renderControls()
            }
        }
        renderControls()
    }

    private fun save(command: ((Reply) -> Unit) -> Unit, message: String) {
        feedback = ""
        request(command) { reply ->
            when (reply) {
                is Reply.Saved -> {
                    if (reply.clearResult != null) {
                        wrong.text.clear()
                        correct.text.clear()
                    }
                    showRecords(reply.snapshot)
                    feedback = if (reply.clearResult == ClearResult.CLEARED_AT_GENERATION_LIMIT) {
                        "$message 已達設定更新上限。"
                    } else message
                }
                is Reply.NotSaved -> feedback = failureText(reply.reason)
                is Reply.Viewed -> Unit
            }
        }
    }

    private fun request(command: ((Reply) -> Unit) -> Unit, finish: AnalysisActivity.(Reply) -> Unit) {
        val owner = WeakReference(this)
        command { reply ->
            val activity = owner.get()?.takeUnless { it.isDestroyed || it.isFinishing } ?: return@command
            activity.finish(reply)
            activity.renderControls()
        }
        renderControls()
    }

    private fun showRecords(snapshot: AnalysisSnapshot) {
        rows.setSnapshot(snapshot)
        with(snapshot.control) {
            recordStatus.text = "捨棄：$dropped　修剪：$pruned　時鐘回撥：$clockRollback"
        }
    }

    private fun renderControls() {
        val state = controller.state
        savedStatus.text = when (state.savedSnapshot?.control?.enabled) {
            true -> "已儲存設定：開啟"
            false -> "已儲存設定：關閉"
            null -> if (state.ready) "尚未儲存設定（預設關閉）" else "尚未讀取已儲存的設定"
        }
        captureStatus.text = if (state.captureEnabled) "目前收集：開啟" else "目前收集：已停止"
        val warning = state.lastNotSaved?.let(::failureText) ?: if (state.pending) "正在處理…" else ""
        hint.text = warning
        feedbackView.text = if (feedback == warning) "" else feedback
        enableButton.isEnabled = state.ready && !state.pending && !state.captureEnabled
        retryLoadButton.visibility = if (state.ready) View.GONE else View.VISIBLE
        retryLoadButton.isEnabled = !state.pending
        val canManage = state.ready && !state.pending
        refreshButton.isEnabled = canManage
        previewButton.isEnabled = canManage && !exportWorking && preparedExport == null && !choosingLocation
        val canEnterPair = state.ready && state.captureEnabled && state.savedSnapshot?.control?.consentVersion == 1
        wrong.isEnabled = canEnterPair
        correct.isEnabled = canEnterPair
        confirmButton.isEnabled = canEnterPair && !state.pending
        rows.setCanManage(canManage)
        // Stop and clear remain available while the controller can revoke capture before replying BUSY.
    }

    private fun failureText(failure: Failure): String = when (failure) {
        Failure.BUSY -> "操作未儲存。處理完成後請重試。"
        Failure.INVALID_CONSENT -> "同意設定未儲存。請重新檢閱同意書。"
        Failure.NOT_READY -> "操作未儲存。請先重試讀取。"
        Failure.GENERATION_LIMIT -> "已達設定更新上限，無法儲存此操作。"
        Failure.NOT_ENABLED -> "操作未儲存。輸入分析目前已停止。"
        Failure.INVALID_COMMAND -> "操作未儲存。請確認兩欄均有文字、沒有控制字元，且各不超過 64 個 Unicode 字元。"
        Failure.UNSAFE_PATH, Failure.INCOMPLETE, Failure.INVALID_CONTENT, Failure.IO, Failure.ANALYSIS ->
            "讀寫失敗，操作未儲存。請重試操作。"
    }

    private fun privateEditor(label: String) = EditText(this).apply {
        hint = label
        contentDescription = label
        inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        imeOptions = EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING
        isSaveEnabled = false
        importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
    }

    private fun LinearLayout.button(label: String, action: () -> Unit) = Button(context).apply {
        text = label
        setOnClickListener { action() }
    }.also(::addView)

    private inner class AnalysisRows : BaseAdapter() {
        private var snapshot = AnalysisSnapshot()
        private var canManage = false
        private val dates = DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.MEDIUM)

        fun setSnapshot(snapshot: AnalysisSnapshot) {
            if (this.snapshot == snapshot) return
            this.snapshot = snapshot
            notifyDataSetChanged()
        }

        fun setCanManage(canManage: Boolean) {
            if (this.canManage == canManage) return
            this.canManage = canManage
            notifyDataSetChanged()
        }

        override fun getCount(): Int = snapshot.pairs.size + snapshot.observations.size + 2

        override fun getItem(position: Int): Any = when {
            position == 0 -> "已確認錯字配對（${snapshot.pairs.size}）"
            position <= snapshot.pairs.size -> snapshot.pairs[position - 1]
            position == snapshot.pairs.size + 1 -> "引擎觀察（${snapshot.observations.size}）"
            else -> snapshot.observations[position - snapshot.pairs.size - 2]
        }

        override fun getItemId(position: Int): Long = position.toLong()

        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
            val row = convertView as? RecordView ?: RecordView(parent.context)
            when (val item = getItem(position)) {
                is String -> row.show(item)
                is ConfirmedPair -> row.show(
                    "錯誤：${displayField(item.key.wrong)}\n正確：${displayField(item.key.correct)}\n" +
                        "分類：${categoryNames.getValue(item.category)}　${recent(item.count, item.lastSeenUtcMs)}",
                    Action("編輯分類") { editCategory(item) },
                    Action("刪除此配對") { save({ controller.deletePair(item.key, it) }, "已刪除錯字配對。") },
                    canManage,
                )
                is EngineObservation -> {
                    val key = item.key
                    val code = key.codeSnapshot?.let(::displayField)
                        ?: unavailableNames.getValue(checkNotNull(key.unavailableReason))
                    row.show(
                        "${kindNames.getValue(key.kind)}：${reasonNames.getValue(key.reason)}\n" +
                            "${codeNames.getValue(key.codeKind)}／${languageNames.getValue(key.language)}　輸入碼：$code\n" +
                            recent(item.count, item.lastSeenUtcMs),
                        null,
                        Action("刪除此觀察") { save({ controller.deleteObservation(key, it) }, "已刪除引擎觀察。") },
                        canManage,
                    )
                }
            }
            return row
        }

        private fun recent(count: Long, utcMs: Long) = "次數：$count　最近：${dates.format(Date(utcMs))}"
    }

    private class Action(val label: String, val click: () -> Unit)

    private class ExportPreview(val bytes: ByteArray, val lines: List<String>)

    private class RecordView(context: Context) : LinearLayout(context) {
        private val label = TextView(context)
        private val edit = Button(context)
        private val delete = Button(context)

        init {
            orientation = VERTICAL
            val padding = (16 * resources.displayMetrics.density).toInt()
            setPadding(padding, padding / 2, padding, padding / 2)
            addView(label)
            addView(LinearLayout(context).apply {
                addView(edit)
                addView(delete)
            })
        }

        fun show(text: String, editAction: Action? = null, deleteAction: Action? = null, canManage: Boolean = false) {
            val heading = deleteAction == null
            label.text = text
            label.textSize = if (heading) 19f else 16f
            label.isAccessibilityHeading = heading
            edit.bind(editAction, canManage)
            delete.bind(deleteAction, canManage)
        }

        private fun Button.bind(action: Action?, canManage: Boolean) {
            visibility = if (action == null) View.GONE else View.VISIBLE
            isEnabled = canManage
            text = action?.label.orEmpty()
            setOnClickListener(action?.let { requested -> View.OnClickListener { requested.click() } })
        }
    }

    private companion object {
        const val EXPORT_REQUEST = 1
        val categoryNames = mapOf(PairCategory.UNKNOWN to "未分類", PairCategory.TYPO to "錯字",
            PairCategory.CANDIDATE_SELECTION to "選錯候選", PairCategory.MISSED_INPUT to "漏打")
        val kindNames = mapOf(ObservationKind.REJECTED to "引擎拒絕", ObservationKind.NO_MATCH to "查無匹配")
        val reasonNames = mapOf(ObservationReason.UNKNOWN to "未辨識原因", ObservationReason.SHIFT_UPPERCASE to "Shift 大寫字元",
            ObservationReason.UNEXPECTED_CANDIDATE_KEY to "不適用的候選鍵", ObservationReason.INVALID_CODE_KEY to "無效字根鍵",
            ObservationReason.MAX_CODE_LENGTH to "超出最長碼", ObservationReason.INVALID_CANDIDATE_DIGIT to "無效候選數字",
            ObservationReason.INVALID_ZHUYIN_KEY to "無效注音鍵", ObservationReason.NO_MATCH_AT_CONFIRMATION to "確認時無匹配",
            ObservationReason.ZHUYIN_NO_MATCH to "注音查無匹配")
        val codeNames = mapOf(CodeKind.LIU to "嘸蝦米", CodeKind.WILDCARD to "萬用字元", CodeKind.HOMOPHONE to "同音",
            CodeKind.ZHUYIN to "注音")
        val languageNames = mapOf(Language.TRADITIONAL to "繁體", Language.SIMPLIFIED to "簡體",
            Language.TW_SIMPLIFIED to "台灣簡體", Language.JAPANESE to "日文")
        val unavailableNames = mapOf(CodeUnavailableReason.EMPTY to "空碼", CodeUnavailableReason.TOO_LONG to "過長",
            CodeUnavailableReason.INVALID_TEXT to "字元不可用")

        fun encodePreview(snapshot: AnalysisSnapshot): ExportPreview {
            val bytes = AnalysisCodec.encode(snapshot)
            val lines = bytes.toString(Charsets.UTF_8).dropLast(1).lineSequence().map { row ->
                row.split('\t').joinToString(" ⇥ ", postfix = " ↵", transform = ::displayField)
            }.toList()
            return ExportPreview(bytes, lines)
        }

        fun displayField(value: String): String = buildString {
            append('"')
            value.forEach { char ->
                when {
                    char == '"' || char == '\\' -> append('\\').append(char)
                    Character.isWhitespace(char) || Character.isSpaceChar(char) ||
                        Character.isISOControl(char) || Character.getType(char) == Character.FORMAT.toInt() ->
                        append("\\u").append(char.code.toString(16).uppercase(Locale.ROOT).padStart(4, '0'))
                    else -> append(char)
                }
            }
            append('"')
        }
    }
}
