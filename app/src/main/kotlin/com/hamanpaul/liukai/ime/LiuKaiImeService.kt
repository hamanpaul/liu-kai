package com.hamanpaul.liukai.ime

import android.content.Intent
import android.graphics.Color
import android.inputmethodservice.InputMethodService
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.TextUtils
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
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.engine.*
import com.hamanpaul.liukai.core.ime.*
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.data.ImePrefs
import com.hamanpaul.liukai.data.KeyboardSettings
import com.hamanpaul.liukai.data.TableStore
import com.hamanpaul.liukai.doctor.*
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.*
import com.hamanpaul.liukai.settings.SettingsActivity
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
        val loaded = runCatching { measurePerformance(Phase.TABLE_LOAD) { TableStore.load(this) } }
            .onFailure { Log.e(TAG, "字表載入失敗", it) }
            .getOrNull()
        controller.tableLoaded = loaded != null
        if (loaded == null) {
            controller.engine.setTables(null, Readings.EMPTY)
        } else {
            loaded.image.run { controller.engine.setTables(traditional, readings, others) }
        }
    }

    /** 橫式全螢幕的編輯區：照官方為純白底（系統預設為淺灰漸層）。 */
    override fun onCreateExtractTextView(): View =
        super.onCreateExtractTextView().apply { setBackgroundColor(Color.WHITE) }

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
        editorFocused(attribute, newField = true)
        withInputPerformance(Source.HARDWARE) {
            measurePerformance(Phase.FOCUS_TRANSITION) {
                reloadTables()
                controller.startInput(attribute.inputType)
                doctor.recordInputStarted()
            }
        }
    }

    private fun editorFocused(info: EditorInfo, newField: Boolean) {
        val editor = info.doctorEditorState()
        if (newField || editor != doctorEditor) doctor.performanceFieldChanged(editor, focused = true)
        doctorEditor = editor
        analysis.editorChanged(editor, focused = true)
        updateDoctorInputState(focused = true)
    }

    override fun onStartInputView(info: EditorInfo, restarting: Boolean) {
        super.onStartInputView(info, restarting)
        editorFocused(info, newField = false)
        doctor.performance.setUiActive(true)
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
        val startedNs = now()
        try {
            return withInputPerformance(Source.HARDWARE) {
                recorded(doctor::recordComposition) {
                    val outcome = analysis.withEngineObservation(controller.engine) {
                        controller.keyDown(
                            keyCode, event.repeatCount, event.getUnicodeChar(event.metaState),
                            event.isCtrlPressed, event.isAltPressed, event.isMetaPressed,
                        )
                    }
                    execute(outcome.ops, event)
                    outcome.consumed
                } || super.onKeyDown(keyCode, event)
            }
        } finally {
            doctor.recordHardware(startedNs)
        }
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean = withInputPerformance(Source.HARDWARE) {
        val outcome = analysis.withEngineObservation(controller.engine) { controller.keyUp(keyCode) }
        execute(outcome.ops, event)
        outcome.consumed || super.onKeyUp(keyCode, event)
    }

    /** 執行 [action]（回傳是否有處理），再把引擎模式、處理結果與耗時交給 Doctor。 */
    private inline fun recorded(record: (Boolean, Long) -> Unit, action: () -> Boolean): Boolean {
        val startedNs = now()
        return reportHandled({ handled ->
            doctor.updateMode(doctorMode())
            record(handled, elapsedUs(startedNs))
        }, action)
    }

    // ---- 軟鍵盤與候選列 ----

    override fun onSoftKey(key: SoftKey) = screenInput(doctor::recordComposition) {
        val info = currentInputEditorInfo
        controller.softKey(key, info.imeOptions, info.inputType)
    }

    override fun onCandidateTap(index: Int) = screenInput(doctor::recordCandidate) { controller.tapCandidate(index) }

    private inline fun screenInput(
        crossinline record: (Boolean, Long) -> Unit,
        crossinline handle: () -> List<IcOp>,
    ) {
        withInputPerformance(Source.UI) {
            recorded({ handled, durationUs -> record(handled, durationUs) }) {
                val ops = analysis.withEngineObservation(controller.engine) { handle() }
                execute(ops)
                ops.isNotEmpty()
            }
        }
    }

    /**
     * 長按「,」的 ⚙：收起輸入法並開啟 liu-kai 設定主頁。設定頁的工作若還停在子頁（例如加字加詞），
     * CLEAR_TOP 會回到主頁，而不是只把停在子頁的工作帶到前景。
     */
    override fun onOpenSettings() {
        requestHideSelf(0)
        val settings = Intent(this, SettingsActivity::class.java)
        startActivity(settings.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP))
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
        withInputPerformance(Source.UI) { execute(controller.selectLanguage(language)) }
    }

    /** 退出鍵盤鍵：收起輸入法。 */
    override fun onHide() = requestHideSelf(0)

    /** 閒置時候選列的常用標點（選用設定）：直接上屏（只在沒有組字時顯示）。 */
    override fun onPunctuation(text: String) {
        withInputPerformance(Source.UI) { execute(listOf(IcOp.Commit(text))) }
    }

    // ---- 執行 InputConnection 操作 ----

    /** 依序執行操作；event 為目前的實體鍵事件（只有 ForwardKey 會用到，軟鍵盤與候選列不會產生 ForwardKey）。 */
    private fun execute(ops: List<IcOp>, event: KeyEvent? = null) {
        val ic = currentInputConnection
        write { ic.beginBatchEdit() }
        doctor.updateMode(doctorMode())
        try {
            for (op in ops) perform(op, ic, event)
        } finally {
            write { ic.endBatchEdit() }
        }
        // 實體鍵盤直接打字時輸入畫面可能尚未顯示；開始組字就主動顯示候選列。
        if (controller.needsCandidates && !isInputViewShown) requestShowSelf(0)
        render()
    }

    private fun perform(op: IcOp, ic: InputConnection, event: KeyEvent?) = when (op) {
        is IcOp.Commit -> write { measurePerformance(Phase.COMMIT_RETURN) { tryCommit(ic, op.text) } }
        is IcOp.SetComposing -> write { ic.setComposingText(op.text, 1) }
        IcOp.ClearComposing -> {
            write { ic.setComposingText("", 1) }
            write { ic.finishComposingText() }
        }
        IcOp.FinishComposing -> write { ic.finishComposingText() }
        is IcOp.SendKey -> write { sendDownUpKeyEvents(op.keyCode) }
        is IcOp.EditorAction -> write { ic.performEditorAction(op.actionId) }
        IcOp.ForwardKey -> write { ic.sendKeyEvent(event!!) }
    }

    private fun tryCommit(ic: InputConnection, text: String) = try {
        commitTextWithDoctor(ic, doctor, text)
    } catch (_: RuntimeException) {
        false
    }

    private fun write(action: () -> Any) {
        measurePerformance(Phase.IC_WRITE, action)
    }

    private inline fun <T> withDoctorOperation(block: () -> T): T {
        if (doctor.activeOperationId > 0L) return block()
        val operation = doctor.beginOperation()
        if (operation <= 0L) return block()
        return doctor.withOperation(operation, operation, 0, false, block)
    }

    private fun <T> withInputPerformance(source: Source, block: () -> T): T = withDoctorOperation {
        val action = if (!doctor.performanceCapturing) null
        else doctor.performanceAction ?: doctor.beginPerformanceAction(source)
        if (action == null || !doctor.performance.isCurrent(action)) return@withDoctorOperation block()
        val queued = doctor.performanceQueued
        if (!queued) doctor.recordPerformanceStatus(action, Phase.QUEUE_AFTER_DISPATCH, Result.NOT_APPLICABLE)
        val engine = controller.engine
        val previousTiming = engine.timing
        engine.timing = EngineTiming(::now) { enginePhase, start, duration, result ->
            val phase = when (enginePhase) {
                EngineTimingPhase.ENGINE_HANDLE -> Phase.ENGINE_HANDLE
                EngineTimingPhase.LOOKUP -> Phase.LOOKUP
                EngineTimingPhase.CANDIDATE_BUILD -> Phase.CANDIDATE_BUILD
            }
            doctor.recordPerformance(action, phase, start, duration, outcome(result == EngineTimingResult.OK))
        }
        try {
            doctor.withPerformanceAction(action, queued) { measurePerformance(Phase.ACTION_RETURN, block) }
        } finally {
            engine.timing = previousTiming
        }
    }

    private inline fun <T> measurePerformance(phase: Phase, block: () -> T): T =
        doctor.measured(doctor.performanceAction, phase, block)

    private fun updateDoctorInputState(focused: Boolean) = doctor.updateInputState(doctorEditor, doctorMode(), focused)

    private fun doctorMode(): DoctorEventMode =
        if (controller.engine.mode == InputMode.CHINESE) DoctorEventMode.LIU else DoctorEventMode.ENGLISH

    private fun uiState() = with(controller.engine) {
        UiState(
            // 欄位內顯示的組字（同音鍵前置查詢時帶「'」）
            mode, displayComposing, candidates, pageStart, homophoneOf, controller.tableLoaded, failed, language,
            languages, codeHint, nextKeys, fieldHasText, zhuyinStage, zhuyinText, controller.imeActive, isComposing,
        )
    }

    /** 輸入欄有文字（含組字）：每次 render 時由 InputConnection 讀取（中文模式空白鍵的底線）。 */
    private var fieldHasText = false

    private fun render() {
        val ic = currentInputConnection
        fieldHasText = controller.engine.isComposing ||
            hasText { ic.getTextBeforeCursor(1, 0) } || hasText { ic.getTextAfterCursor(1, 0) }
        measurePerformance(Phase.CANDIDATE_UPDATE) { view.render(uiState()) }
        // 英文自動大寫（設定「自動大寫」）：依欄位的大寫設定與游標位置（句首、欄位開頭等）決定
        val english = controller.engine.mode == InputMode.ENGLISH || !controller.tableLoaded
        val caps = english && settings.autoCap &&
            measurePerformance(Phase.IC_READ) { ic.getCursorCapsMode(currentInputEditorInfo.inputType) } != 0
        view.setAutoCaps(caps)
    }

    private fun hasText(read: () -> CharSequence?) = !TextUtils.isEmpty(measurePerformance(Phase.IC_READ, read))

    /**
     * 診斷輸出（`adb shell dumpsys activity service <本服務>`）：以 base64 JSON 輸出模式、組字、
     * 候選與按鍵的螢幕座標，供端對端測試與問題回報使用。
     */
    override fun dump(fd: FileDescriptor, fout: PrintWriter, args: Array<out String>) {
        super.dump(fd, fout, args)
        val state = uiState()
        val json = JSONObject(
            mapOf(
                "mode" to state.mode.name,
                "tableLoaded" to state.tableLoaded,
                "composing" to state.composing,
                "homophoneOf" to state.homophoneOf,
                "windowShown" to isInputViewShown,
                "language" to state.language.name,
                "languages" to state.languages.map { it.name },
                "codeHint" to state.codeHint?.let(view::hintText),
                "doctorInputScope" to doctorEditor.doctorInputScope().name,
            ),
        )
        view.describe(json)
        fout.println("LIUKAI_STATE " + Base64.encodeToString(json.toString().toByteArray(), Base64.NO_WRAP))
    }

    companion object {
        private const val TAG = "LiuKaiIme"
    }
}

internal fun now() = SystemClock.elapsedRealtimeNanos()

internal fun elapsedUs(startedNs: Long) = (now() - startedNs) / 1_000L

/** 執行 [action]（回傳是否有處理）；不論正常結束或丟出例外，都把處理結果交給 [finished]。 */
internal inline fun reportHandled(finished: (Boolean) -> Unit, action: () -> Boolean): Boolean {
    var handled = false
    try {
        handled = action()
        return handled
    } finally {
        finished(handled)
    }
}

/** 以 [action] 量測 [block]（null 時不量測）；寫入輸入欄的操作回傳 false 也算失敗。 */
internal inline fun <T> AndroidDoctorController.measured(action: Action?, phase: Phase, block: () -> T): T {
    if (action == null) return block()
    val startedNs = now()
    var ok = false
    try {
        val value = block()
        ok = value != false || phase != Phase.IC_WRITE && phase != Phase.COMMIT_RETURN
        return value
    } finally {
        recordPerformance(action, phase, startedNs, now() - startedNs, outcome(ok))
    }
}

internal fun outcome(ok: Boolean) = if (ok) Result.OK else Result.FAILED

internal fun commitTextWithDoctor(
    connection: InputConnection,
    doctor: AndroidDoctorController,
    text: CharSequence,
): Boolean {
    val startedNs = now()
    val reportEpoch = if (doctor.canReportInputError()) doctor.status().epoch else -1L
    val operationId = doctor.activeOperationId
    return reportHandled({ committed ->
        doctor.recordCommit(committed, elapsedUs(startedNs))
        if (!committed && reportEpoch >= 0L && operationId > 0L) {
            val cause = DoctorLocalReportCause(
                DoctorLocalReportSource.COMMIT, null, System.currentTimeMillis(), reportEpoch, operationId,
            )
            // Let the current touch/operation finally blocks publish before fixing the window.
            Handler(Looper.getMainLooper()).post { doctor.offerRuntimeError(cause) }
        }
    }) { connection.commitText(text, 1) }
}
