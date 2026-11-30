package com.hamanpaul.liukai.ime

import android.content.Intent
import android.graphics.Color
import android.text.TextUtils
import android.inputmethodservice.InputMethodService
import android.os.SystemClock
import android.util.Base64
import android.util.Log
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import android.widget.Toast
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AndroidAnalysisController
import com.hamanpaul.liukai.core.engine.InputMode
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.LiuEngine
import com.hamanpaul.liukai.core.engine.EngineTiming
import com.hamanpaul.liukai.core.engine.EngineTimingPhase
import com.hamanpaul.liukai.core.engine.EngineTimingResult
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.ime.EditorPolicy
import com.hamanpaul.liukai.core.ime.IcOp
import com.hamanpaul.liukai.core.ime.ImeController
import com.hamanpaul.liukai.core.ime.ImeOutcome
import com.hamanpaul.liukai.core.ime.SoftKey
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.data.ImePrefs
import com.hamanpaul.liukai.data.KeyboardSettings
import com.hamanpaul.liukai.data.TableStore
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.doctorEditorState
import com.hamanpaul.liukai.doctor.doctorInputScope
import com.hamanpaul.liukai.doctor.DoctorLocalReportCause
import com.hamanpaul.liukai.doctor.DoctorLocalReportSource
import com.hamanpaul.liukai.settings.SettingsActivity
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Phase as PerformancePhase
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Result as PerformanceResult
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Source as PerformanceSource
import org.json.JSONObject
import java.io.FileDescriptor
import java.io.PrintWriter

/**
 * liu-kai 輸入法服務：只負責把 Android 事件轉給 [ImeController]，
 * 並依序執行它回傳的 InputConnection 操作。輸入邏輯都在 core（純 Kotlin，JVM 單元測試）。
 */
class LiuKaiImeService : InputMethodService(), ImeActions {
    private val controller = ImeController(LiuEngine(null))

    /** 輸入畫面在服務建立時就建好，服務存活期間都存在（不需處理「尚未建立」的狀態）。 */
    private lateinit var view: ImeView
    /** 目前的鍵盤設定（每次顯示鍵盤時讀取）。 */
    private var settings = KeyboardSettings()
    private lateinit var doctor: AndroidDoctorController
    private var doctorEditor: DoctorEditorState? = null
    private lateinit var analysis: AndroidAnalysisController

    override fun onCreate() {
        super.onCreate()
        doctor = AndroidDoctorController.get(this)
        analysis = AnalysisRuntime.get(this)
        view = ImeView(this, this, doctor)
        reloadTables()
        // 還原上次選的語言模式（字表沒有該模式時維持繁中）
        controller.engine.selectLanguage(ImePrefs.language(this))
    }

    override fun onDestroy() {
        analysis.finishInput()
        super.onDestroy()
    }

    private fun reloadTables() {
        val loaded = runCatching { measurePerformance(PerformancePhase.TABLE_LOAD) { TableStore.load(this) } }
            .onFailure { Log.e(TAG, "字表載入失敗", it) }
            .getOrNull()
        controller.tableLoaded = loaded != null
        if (loaded == null) {
            controller.engine.setTables(null, Readings.EMPTY)
        } else {
            controller.engine.setTables(loaded.traditional, loaded.readings, loaded.others)
        }
    }

    /** 橫式全螢幕的編輯區：照官方為純白底（系統預設為淺灰漸層）。 */
    override fun onCreateExtractTextView(): View = super.onCreateExtractTextView().apply { setBackgroundColor(Color.WHITE) }

    /** 框架重建輸入畫面（例如螢幕旋轉）時會再次呼叫：先把 View 從舊的父容器移除再交回。 */
    override fun onCreateInputView(): View {
        (view.parent as ViewGroup?)?.removeView(view)
        return view
    }

    /**
     * 輸入畫面一律顯示（實體鍵盤模式只有候選列，讓候選可以被點選）；鍵盤區是否顯示沿用框架的判斷
     * （沒有實體鍵盤，或使用者開啟「實體鍵盤時也顯示螢幕鍵盤」）。框架在設定變更、螢幕旋轉、
     * 視窗顯示時都會重新呼叫本方法，因此在這裡同步鍵盤區。
     */
    override fun onEvaluateInputViewShown(): Boolean {
        view.setKeyboardVisible(super.onEvaluateInputViewShown())
        return true
    }

    /**
     * 預設實作在有實體鍵盤時會拒絕 App 的隱含顯示請求（點輸入欄），導致候選列不出現；
     * liu-kai 需要候選列，一律接受。
     */
    override fun onShowInputRequested(flags: Int, configChange: Boolean): Boolean = true

    override fun onStartInput(attribute: EditorInfo, restarting: Boolean) {
        super.onStartInput(attribute, restarting)
        doctorEditor = attribute.doctorEditorState()
        analysis.editorChanged(doctorEditor, focused = true)
        doctor.performanceFieldChanged(doctorEditor, focused = true)
        updateDoctorInputState(focused = true)
        withInputPerformance(PerformanceSource.HARDWARE) {
            measurePerformance(PerformancePhase.FOCUS_TRANSITION) {
                reloadTables()
                controller.startInput(attribute.inputType)
                doctor.recordInputStarted()
            }
        }
    }

    override fun onStartInputView(info: EditorInfo, restarting: Boolean) {
        super.onStartInputView(info, restarting)
        val editor = info.doctorEditorState()
        if (editor != doctorEditor) doctor.performanceFieldChanged(editor, focused = true)
        doctorEditor = editor
        analysis.editorChanged(editor, focused = true)
        doctor.performance.setUiActive(true)
        updateDoctorInputState(focused = true)
        // 換到新的輸入欄：軟鍵盤回到字母層並放開 Shift；Enter 標籤依欄位動作
        view.setEnterAction(EditorPolicy.enterAction(info.imeOptions, info.inputType))
        // 設定頁的變更在下一次顯示鍵盤時生效
        settings = ImePrefs.settings(this)
        view.applySettings(settings)
        view.resetLayout()
        view.setKeyboardVisible(super.onEvaluateInputViewShown())
        render()
    }

    /**
     * 預設實作在輸入畫面收起時呼叫 finishComposingText，把組字定案成字母。liu-kai 在畫面收起後仍可用實體鍵盤
     * 繼續組字（打字會重新顯示畫面）；若收起通知晚於接著打的字碼抵達，預設行為會把新的組字定案、與引擎狀態脫節
     * （點候選後欄位變成「ba月」）。因此收起畫面時保留組字，由引擎決定何時上屏或清除。
     */
    override fun onFinishInputView(finishingInput: Boolean) {
        view.cancelPerformanceUi()
    }

    override fun onFinishInput() {
        analysis.finishInput()
        doctor.performanceFieldChanged(null, focused = false)
        super.onFinishInput()
        updateDoctorInputState(focused = false)
        doctor.recordInputFinished()
        controller.finishInput()
        doctorEditor = null
        updateDoctorInputState(focused = false)
    }

    override fun onUpdateSelection(
        oldSelStart: Int, oldSelEnd: Int, newSelStart: Int, newSelEnd: Int,
        candidatesStart: Int, candidatesEnd: Int,
    ) {
        super.onUpdateSelection(oldSelStart, oldSelEnd, newSelStart, newSelEnd, candidatesStart, candidatesEnd)
        execute(controller.selectionMoved(newSelStart, newSelEnd, candidatesStart, candidatesEnd))
    }

    // ---- 實體鍵盤 ----

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        val sampleStartedNs = SystemClock.elapsedRealtimeNanos()
        return try {
            withInputPerformance(PerformanceSource.HARDWARE) {
                val compositionStartedNs = SystemClock.elapsedRealtimeNanos()
                var consumed = false
                try {
                    val repeatCount = event.repeatCount
                    val unicodeChar = event.getUnicodeChar(event.metaState)
                    val ctrl = event.isCtrlPressed
                    val alt = event.isAltPressed
                    val meta = event.isMetaPressed
                    val outcome = analysis.withEngineObservation(controller.engine) {
                        controller.keyDown(keyCode, repeatCount, unicodeChar, ctrl, alt, meta)
                    }
                    consumed = outcome.consumed
                    handled(outcome, event) || super.onKeyDown(keyCode, event)
                } finally {
                    doctor.updateMode(doctorMode())
                    doctor.recordComposition(consumed, elapsedUs(compositionStartedNs))
                }
            }
        } finally {
            doctor.recordHardware(sampleStartedNs)
        }
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean = withInputPerformance(PerformanceSource.HARDWARE) {
        val outcome = analysis.withEngineObservation(controller.engine) { controller.keyUp(keyCode) }
        handled(outcome, event) || super.onKeyUp(keyCode, event)
    }

    private fun handled(outcome: ImeOutcome, event: KeyEvent): Boolean {
        execute(outcome.ops, event)
        return outcome.consumed
    }

    // ---- 軟鍵盤與候選列 ----

    override fun onSoftKey(key: SoftKey) {
        withInputPerformance(PerformanceSource.UI) {
            val startedNs = SystemClock.elapsedRealtimeNanos()
            var handled = false
            try {
                val info = currentInputEditorInfo
                val imeOptions = info.imeOptions
                val inputType = info.inputType
                val ops = analysis.withEngineObservation(controller.engine) { controller.softKey(key, imeOptions, inputType) }
                execute(ops)
                handled = ops.isNotEmpty()
            } finally {
                doctor.updateMode(doctorMode())
                doctor.recordComposition(handled, elapsedUs(startedNs))
            }
        }
    }

    override fun onCandidateTap(index: Int) {
        withInputPerformance(PerformanceSource.UI) {
            val startedNs = SystemClock.elapsedRealtimeNanos()
            var handled = false
            try {
                val ops = analysis.withEngineObservation(controller.engine) { controller.tapCandidate(index) }
                execute(ops)
                handled = ops.isNotEmpty()
            } finally {
                doctor.updateMode(doctorMode())
                doctor.recordCandidate(handled, elapsedUs(startedNs))
            }
        }
    }

    /**
     * 長按「,」的 ⚙：收起輸入法並開啟 liu-kai 設定主頁。設定頁的工作若還停在子頁（例如加字加詞），
     * CLEAR_TOP 會回到主頁，而不是只把停在子頁的工作帶到前景。
     */
    override fun onOpenSettings() {
        requestHideSelf(0)
        startActivity(
            Intent(this, SettingsActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP),
        )
    }

    /**
     * 語音鍵：與官方相同切換到系統已啟用的語音輸入法（例如 Google 語音輸入），語音輸入結束後由它切回。
     * 沒有啟用任何語音輸入時提示使用者到系統設定啟用。
     */
    override fun onVoice() {
        val imm = getSystemService(InputMethodManager::class.java)
        for (imi in imm.enabledInputMethodList) {
            val voice = imm.getEnabledInputMethodSubtypeList(imi, true).firstOrNull { it.mode == "voice" } ?: continue
            switchInputMethod(imi.id, voice)
            return
        }
        Toast.makeText(this, "請先在系統的螢幕鍵盤設定啟用語音輸入", Toast.LENGTH_SHORT).show()
    }

    /** 中文模式左右滑動空白鍵：切換語言模式並記住。 */
    override fun onLanguage(language: Language) {
        ImePrefs.setLanguage(this, language)
        withInputPerformance(PerformanceSource.UI) { execute(controller.selectLanguage(language)) }
    }

    /** 退出鍵盤鍵：收起輸入法。 */
    override fun onHide() = requestHideSelf(0)

    /** 閒置時候選列的常用標點（選用設定）：直接上屏（只在沒有組字時顯示）。 */
    override fun onPunctuation(text: String) {
        withInputPerformance(PerformanceSource.UI) {
            execute(listOf(IcOp.Commit(text)))
        }
    }


    // ---- 執行 InputConnection 操作 ----

    /** 依序執行操作；event 為目前的實體鍵事件（只有 ForwardKey 會用到，軟鍵盤與候選列不會產生 ForwardKey）。 */
    private fun execute(ops: List<IcOp>, event: KeyEvent? = null) {
        val ic = currentInputConnection
        measurePerformance(PerformancePhase.IC_WRITE) { ic.beginBatchEdit() }
        doctor.updateMode(doctorMode())
        try { for (op in ops) {
            when (op) {
                is IcOp.Commit -> measurePerformance(PerformancePhase.IC_WRITE) {
                    measurePerformance(PerformancePhase.COMMIT_RETURN) {
                        try { commitTextWithDoctor(ic, doctor, op.text) }
                        catch (_: RuntimeException) { false }
                    }
                }
                is IcOp.SetComposing -> measurePerformance(PerformancePhase.IC_WRITE) { ic.setComposingText(op.text, 1) }
                IcOp.ClearComposing -> {
                    measurePerformance(PerformancePhase.IC_WRITE) { ic.setComposingText("", 1) }
                    measurePerformance(PerformancePhase.IC_WRITE) { ic.finishComposingText() }
                }
                IcOp.FinishComposing -> measurePerformance(PerformancePhase.IC_WRITE) { ic.finishComposingText() }
                is IcOp.SendKey -> measurePerformance(PerformancePhase.IC_WRITE) { sendDownUpKeyEvents(op.keyCode) }
                is IcOp.EditorAction -> measurePerformance(PerformancePhase.IC_WRITE) { ic.performEditorAction(op.actionId) }
                IcOp.ForwardKey -> measurePerformance(PerformancePhase.IC_WRITE) { ic.sendKeyEvent(event!!) }
            }
        } } finally {
            measurePerformance(PerformancePhase.IC_WRITE) { ic.endBatchEdit() }
        }
        // 實體鍵盤直接打字時輸入畫面可能尚未顯示；開始組字就主動顯示候選列。
        if (controller.needsCandidates && !isInputViewShown) requestShowSelf(0)
        render()
    }

    private inline fun <T> withDoctorOperation(block: () -> T): T {
        val activeOperation = doctor.activeOperationId
        if (activeOperation > 0L) return block()
        val operation = doctor.beginOperation()
        if (operation <= 0L) return block()
        return doctor.withOperation(operation, operation, 0, false, block)
    }

    private fun <T> withInputPerformance(source: PerformanceSource, block: () -> T): T = withDoctorOperation {
        if (!doctor.performanceCapturing) return@withDoctorOperation block()
        val action = doctor.performanceAction ?: doctor.beginPerformanceAction(source)
        if (action == null) return@withDoctorOperation block()
        if (!doctor.performance.isCurrent(action)) return@withDoctorOperation block()
        val queued = doctor.performanceQueued
        if (!queued) doctor.recordPerformanceStatus(action, PerformancePhase.QUEUE_AFTER_DISPATCH, PerformanceResult.NOT_APPLICABLE)
        val previousTiming = controller.engine.timing
        controller.engine.timing = EngineTiming(SystemClock::elapsedRealtimeNanos) { phase, start, duration, result ->
            val mapped = when (phase) {
                EngineTimingPhase.ENGINE_HANDLE -> PerformancePhase.ENGINE_HANDLE
                EngineTimingPhase.LOOKUP -> PerformancePhase.LOOKUP
                EngineTimingPhase.CANDIDATE_BUILD -> PerformancePhase.CANDIDATE_BUILD
            }
            doctor.recordPerformance(action, mapped, start, duration,
                if (result == EngineTimingResult.OK) PerformanceResult.OK else PerformanceResult.FAILED)
        }
        return@withDoctorOperation try {
            doctor.withPerformanceAction(action, queued) { measurePerformance(PerformancePhase.ACTION_RETURN, block) }
        } finally { controller.engine.timing = previousTiming }
    }

    private fun <T> measurePerformance(phase: PerformancePhase, block: () -> T): T {
        val action = doctor.performanceAction ?: return block()
        val start = SystemClock.elapsedRealtimeNanos()
        var result = PerformanceResult.FAILED
        return try {
            block().also { value ->
                result = if ((phase == PerformancePhase.IC_WRITE || phase == PerformancePhase.COMMIT_RETURN) &&
                    value is Boolean && !value) PerformanceResult.FAILED else PerformanceResult.OK
            }
        } finally {
            doctor.recordPerformance(action, phase, start, SystemClock.elapsedRealtimeNanos() - start, result)
        }
    }

    private fun updateDoctorInputState(focused: Boolean) {
        doctor.updateInputState(doctorEditor, doctorMode(), focused)
    }

    private fun doctorMode(): DoctorEventMode =
        when (controller.engine.mode) {
            InputMode.CHINESE -> DoctorEventMode.LIU
            InputMode.ENGLISH -> DoctorEventMode.ENGLISH
        }

    private fun elapsedUs(startedNs: Long): Long =
        ((SystemClock.elapsedRealtimeNanos() - startedNs) / 1_000L).coerceAtLeast(0L)

    private fun uiState() = UiState(
        mode = controller.engine.mode,
        // 欄位內顯示的組字（同音鍵前置查詢時帶「'」）
        composing = controller.engine.displayComposing,
        candidates = controller.engine.candidates,
        pageStart = controller.engine.pageStart,
        homophoneOf = controller.engine.homophoneOf,
        tableLoaded = controller.tableLoaded,
        failed = controller.engine.failed,
        language = controller.engine.language,
        languages = controller.engine.languages,
        codeHint = controller.engine.codeHint,
        nextKeys = controller.engine.nextKeys,
        fieldHasText = fieldHasText,
        zhuyinStage = controller.engine.zhuyinStage,
        zhuyinText = controller.engine.zhuyinText,
        imeActive = controller.imeActive,
        engineIsComposing = controller.engine.isComposing,
    )

    /** 輸入欄有文字（含組字）：每次 render 時由 InputConnection 讀取（中文模式空白鍵的底線）。 */
    private var fieldHasText = false

    private fun render() {
        val ic = currentInputConnection
        fieldHasText = controller.engine.isComposing ||
            !TextUtils.isEmpty(measurePerformance(PerformancePhase.IC_READ) { ic.getTextBeforeCursor(1, 0) }) ||
            !TextUtils.isEmpty(measurePerformance(PerformancePhase.IC_READ) { ic.getTextAfterCursor(1, 0) })
        measurePerformance(PerformancePhase.CANDIDATE_UPDATE) { view.render(uiState()) }
        // 英文自動大寫（設定「自動大寫」）：依欄位的大寫設定與游標位置（句首、欄位開頭等）決定
        val english = controller.engine.mode == InputMode.ENGLISH || !controller.tableLoaded
        val caps = english && settings.autoCap &&
            measurePerformance(PerformancePhase.IC_READ) {
                currentInputConnection.getCursorCapsMode(currentInputEditorInfo.inputType)
            } != 0
        view.setAutoCaps(caps)
    }

    /**
     * 診斷輸出（`adb shell dumpsys activity service <本服務>`）：以 base64 JSON 輸出模式、組字、
     * 候選與按鍵的螢幕座標，供端對端測試與問題回報使用。
     */
    override fun dump(fd: FileDescriptor, fout: PrintWriter, args: Array<out String>) {
        super.dump(fd, fout, args)
        val state = uiState()
        val json = JSONObject()
            .put("mode", state.mode.name)
            .put("tableLoaded", state.tableLoaded)
            .put("composing", state.composing)
            .put("homophoneOf", state.homophoneOf ?: JSONObject.NULL)
            .put("windowShown", isInputViewShown)
            .put("language", controller.engine.language.name)
            .put("languages", org.json.JSONArray(controller.engine.languages.map { it.name }))
            .put("codeHint", codeHintText())
            .put("doctorInputScope", doctorEditor.doctorInputScope().name)
        view.describe(json)
        fout.println("LIUKAI_STATE " + Base64.encodeToString(json.toString().toByteArray(), Base64.NO_WRAP))
    }

    private fun codeHintText(): Any {
        val hint = controller.engine.codeHint
        return if (hint == null) JSONObject.NULL else view.hintText(hint)
    }

    companion object {
        private const val TAG = "LiuKaiIme"
    }
}

internal fun commitTextWithDoctor(
    connection: InputConnection,
    doctor: AndroidDoctorController,
    text: CharSequence,
): Boolean {
    val startedNs = SystemClock.elapsedRealtimeNanos()
    val reportEpoch = if (doctor.canReportInputError()) doctor.status().epoch else -1L
    val operationId = doctor.activeOperationId
    var committed = false
    return try {
        connection.commitText(text, 1).also { committed = it }
    } finally {
        doctor.recordCommit(
            committed = committed,
            durationUs = ((SystemClock.elapsedRealtimeNanos() - startedNs) / 1_000L).coerceAtLeast(0L),
        )
        if (!committed && reportEpoch >= 0L && operationId > 0L) {
            val cause = DoctorLocalReportCause(DoctorLocalReportSource.COMMIT, null,
                System.currentTimeMillis(), reportEpoch, operationId)
            // Let the current touch/operation finally blocks publish before fixing the window.
            android.os.Handler(android.os.Looper.getMainLooper()).post { doctor.offerRuntimeError(cause) }
        }
    }
}
