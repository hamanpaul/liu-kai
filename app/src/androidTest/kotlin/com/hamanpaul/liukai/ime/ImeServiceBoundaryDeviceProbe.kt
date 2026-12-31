package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.os.SystemClock
import android.text.InputType
import android.util.Log
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inspector.WindowInspector
import com.hamanpaul.liukai.data.ImePrefs
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorRuntimeSubscription
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Phase
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Result
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Sample

/**
 * 重做 [attempt] 直到期間沒有效能樣本因搶不到鎖而捨棄：寫入執行緒正在取走樣本時，輸入路徑不等待、直接捨棄並計數，
 * 少了樣本就無法比對順序。其他原因造成的缺漏不會重做。
 */
internal fun <T> withoutContention(doctor: AndroidDoctorController, attempt: () -> T): T {
    repeat(5) {
        val dropped = doctor.performance.snapshot().contendedDropped
        val result = attempt()
        if (doctor.performance.snapshot().contendedDropped == dropped) return result
        Log.w("LiuKaiProbe", "performance samples lost to contention; attempt ${it + 1} is repeated")
    }
    error("every attempt lost performance samples to contention")
}

/**
 * 以公開的 InputMethod.startInput 把可控的輸入欄接到執行中的輸入法服務：遠端輸入欄無法重現的寫入例外、
 * 同一輸入階段內輸入欄屬性改變、點擊還在佇列時收起鍵盤，以及輸入欄解除綁定後才送達的按鍵與點擊。
 * 呼叫端需已顯示鍵盤、匯入合成字表並開啟 Doctor。
 */
internal object ImeServiceBoundaryDeviceProbe {
    private class Field(view: View) : BaseInputConnection(view, true) {
        var commits = 0
        var forwarded = 0
        var failing = false
        val text get() = editable.toString()

        override fun beginBatchEdit() = true
        override fun endBatchEdit() = true
        override fun sendKeyEvent(event: KeyEvent?) = true.also { forwarded++ }

        override fun commitText(text: CharSequence?, newCursorPosition: Int): Boolean {
            commits++
            if (failing) throw IllegalStateException("synthetic commit failure")
            return super.commitText(text, newCursorPosition)
        }
    }

    fun run(
        inst: Instrumentation,
        doctor: AndroidDoctorController,
        subscription: DoctorRuntimeSubscription,
        samples: () -> List<Sample>,
    ): String {
        lateinit var ime: ImeView
        lateinit var service: LiuKaiImeService
        val plain = EditorInfo().apply { inputType = InputType.TYPE_CLASS_TEXT }
        val password = EditorInfo().apply {
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
        }
        fun start(field: Field) = service.onCreateInputMethodInterface().startInput(field, plain)
        fun type(vararg codes: Int) = codes.forEach { code ->
            val now = SystemClock.uptimeMillis()
            check(service.onKeyDown(code, KeyEvent(now, now, KeyEvent.ACTION_DOWN, code, 0))) { "key $code was not consumed" }
            service.onKeyUp(code, KeyEvent(now, now, KeyEvent.ACTION_UP, code, 0))
        }
        fun drain() {
            inst.waitForIdleSync()
            check(doctor.awaitWriterIdleForTest(10_000L)) { "service boundary writer idle timed out" }
            inst.waitForIdleSync()
        }
        fun lastSequence() = samples().last().sequence
        fun samplesAfter(sequence: Long) = samples().filter { it.sequence > sequence }

        lateinit var field: Field
        onMain(inst) {
            ime = WindowInspector.getGlobalWindowViews().flatMap(DoctorExportRetryDeviceProbe::views)
                .filterIsInstance<ImeView>().single { it.context is LiuKaiImeService }
            service = ime.context as LiuKaiImeService
            field = Field(ime)
            start(field)
        }
        // 視窗已掛載時的版面錯誤是真正的失敗，不得當成掛載被拒而略過
        onMain(inst) {
            val window = checkNotNull(service.window.window)
            check(window.decorView.isAttachedToWindow) { "the keyboard window is not attached" }
            val error = IllegalArgumentException("synthetic layout failure")
            check(runCatching { ignoreUnattachedWindow(window) { throw error } }.exceptionOrNull() === error) {
                "a layout failure on an attached window was hidden"
            }
        }
        check(doctor.localReportDraft() == null) { "service boundary probe requires an empty report slot" }
        fun discardDraft() = doctor.localReportDraft()?.let {
            doctor.discardLocalReport(it.draftId, subscription)
            drain()
        }
        val failed = withoutContention(doctor) {
            discardDraft()
            val before = lastSequence()
            val commits = field.commits
            onMain(inst) {
                field.failing = true
                type(KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_SPACE)
            }
            drain()
            check(field.commits == commits + 1) { "expected one commit attempt, got ${field.commits - commits}" }
            samplesAfter(before)
        }
        fun results(phase: Phase) = failed.filter { it.phase == phase }.map { it.result }
        check(results(Phase.COMMIT_RETURN) == listOf(Result.FAILED)) { "a throwing commit was not recorded as failed" }
        check(results(Phase.IC_WRITE).count { it == Result.FAILED } == 1) { "only the failed commit may fail a write" }
        check(results(Phase.ACTION_RETURN).let { it.size == 4 && it.all { result -> result == Result.OK } }) {
            "a failed commit or an unconsumed key-up must not fail the key action: ${results(Phase.ACTION_RETURN)}"
        }
        val draft = checkNotNull(doctor.localReportDraft()) { "a throwing commit did not offer a local report" }
        check(draft.summaryText.startsWith("本機錯誤回報\n提交文字失敗\n") && "中" !in draft.summaryText)
        discardDraft()
        check(doctor.localReportDraft() == null)
        onMain(inst) {
            field.failing = false
            type(KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_SPACE)
            check(field.text == "中") { "typing did not recover after a failed commit" }

            val lease = checkNotNull(doctor.performance.resourceLease())
            service.onStartInputView(plain, true)
            check(doctor.performance.isCurrent(lease)) { "showing the keyboard for the same field started a new field" }
            service.onStartInputView(password, true)
            check(!doctor.performanceCapturing && !doctor.isOrdinaryInputField()) {
                "a field that became a password kept the ordinary scope"
            }
            service.onStartInputView(plain, true)
            check(doctor.performanceCapturing && !doctor.performance.isCurrent(lease))
        }

        // 組字失敗：不寫入文字，該次引擎處理記為失敗。不能靠先前案例留下的 Doctor 啟用狀態才走到
        val rejected = withoutContention(doctor) {
            val before = lastSequence()
            val text = field.text
            onMain(inst) {
                type(KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_9) // 候選不到十個
                check(field.text == text) { "a rejected composition wrote ${field.text}" }
            }
            drain()
            samplesAfter(before)
        }
        check(rejected.filter { it.phase == Phase.ENGINE_HANDLE }.map { it.result } == listOf(Result.OK, Result.FAILED)) {
            "a rejected composition was not timed as failed: ${rejected.map { it.phase to it.result }}"
        }

        val hidden = withoutContention(doctor) {
            val before = lastSequence()
            val text = field.text
            onMain(inst) {
                tap(ime, "key:q")
                service.onFinishInputView(false) // 框架收起輸入畫面；q 的點擊還在佇列中
                check(field.text == text) { "the click ran before the keyboard was hidden" }
            }
            drain()
            val samples = samplesAfter(before)
            onMain(inst) {
                check(field.text == text + "Q") { "the key tapped before hiding was lost: ${field.text}" }
                service.onStartInputView(plain, true)
                type(KeyEvent.KEYCODE_SPACE)
                check(field.text == text + "中")
            }
            samples
        }
        check(hidden.map { it.phase } == listOf(Phase.DISPATCH, Phase.DISPATCH)) {
            "a key tapped before hiding kept recording to the hidden keyboard: ${hidden.map { it.phase }}"
        }
        unbound(inst, doctor, service, ime, field, plain, ::drain) { action ->
            withoutContention(doctor) {
                val before = lastSequence()
                action()
                samplesAfter(before)
            }
        }
        return "Service failed commit, rejected composition, field attribute change, key tapped before hiding and unbound field verified."
    }

    /**
     * 輸入欄解除綁定後服務沒有輸入連線，已在途中的實體鍵與點擊仍會送達：不寫入任何欄位、不組字、不記成提交；
     * 先前攔下的鍵攔到放開，其他鍵交給系統；重新綁定後照常打字。
     */
    private fun unbound(
        inst: Instrumentation,
        doctor: AndroidDoctorController,
        service: LiuKaiImeService,
        ime: ImeView,
        field: Field,
        plain: EditorInfo,
        drain: () -> Unit,
        sampled: (() -> Unit) -> List<Sample>,
    ) {
        val input = service.onCreateInputMethodInterface()
        val binding = checkNotNull(service.currentInputBinding) { "the host is not bound" }
        fun down(code: Int, repeat: Int = 0): Boolean {
            val now = SystemClock.uptimeMillis()
            return service.onKeyDown(code, KeyEvent(now, now, KeyEvent.ACTION_DOWN, code, repeat))
        }
        fun up(code: Int): Boolean {
            val now = SystemClock.uptimeMillis()
            return service.onKeyUp(code, KeyEvent(now, now, KeyEvent.ACTION_UP, code, 0))
        }
        fun candidates() = DoctorExportRetryDeviceProbe.views(ime).count {
            it.contentDescription?.startsWith("cand:") == true
        }
        fun lateInput(source: String) {
            check(service.currentInputConnection == null) { "$source still has an input connection" }
            check(!down(KeyEvent.KEYCODE_A) && !up(KeyEvent.KEYCODE_A)) { "$source swallowed a key it cannot write" }
            check(candidates() == 0) { "$source composed without a connection" }
            service.onCandidateTap(0)
            service.onPunctuation("，")
            service.onLanguage(ImePrefs.language(service))
            service.onUpdateSelection(0, 0, 0, 0, -1, -1)
        }

        val commits = doctor.numericSnapshot().commitAttempts
        lateinit var text: String
        onMain(inst) {
            check(down(KeyEvent.KEYCODE_ENTER) && field.forwarded == 1) { "Enter was not forwarded to the field" }
            tap(ime, "key:q") // 點擊還在佇列中，輸入欄先解除綁定
            check(down(KeyEvent.KEYCODE_Q) && candidates() > 0) { "the field did not compose before it was unbound" }
            text = field.text
            input.unbindInput()
            service.onCreateInputMethodSessionInterface().finishInput()
            check(down(KeyEvent.KEYCODE_Q, repeat = 1) && up(KeyEvent.KEYCODE_Q)) {
                "a key swallowed before unbinding leaked an unpaired event"
            }
            check(!up(KeyEvent.KEYCODE_ENTER)) { "the release of a forwarded key was lost" }
            lateInput("a finished field")
        }
        drain()
        // 一般欄位有焦點、Doctor 照常記錄，但沒有輸入連線；按鍵重建後要等排版完才點得到
        onMain(inst) { input.startInput(null, plain) }
        val samples = sampled {
            onMain(inst) {
                lateInput("a field without a connection")
                tap(ime, "key:q")
            }
            drain()
        }
        val phases = samples.map { it.phase }
        check(phases.none { it == Phase.IC_READ || it == Phase.IC_WRITE || it == Phase.COMMIT_RETURN }) {
            "input without a connection was recorded as field access: $phases"
        }
        // 實體鍵的按下與放開、候選、標點、語言與軟鍵盤
        check(phases.count { it == Phase.ACTION_RETURN } == 6 && samples.none { it.result == Result.FAILED }) {
            "input without a connection must finish normally: ${samples.map { it.phase to it.result }}"
        }
        onMain(inst) {
            check(candidates() == 0) { "a key tapped before unbinding composed without a connection" }
            check(field.text == text && field.forwarded == 1) { "input after unbinding reached the old field" }
            check(doctor.numericSnapshot().commitAttempts == commits) { "unwritten text was counted as a commit" }

            input.bindInput(binding)
            input.startInput(field, plain)
            for (code in listOf(KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_SPACE)) {
                check(down(code) && up(code)) { "key $code was not consumed after rebinding" }
            }
            check(field.text == text + "中") { "typing did not recover after rebinding: ${field.text}" }
            check(doctor.numericSnapshot().commitAttempts == commits + 1) { "the recovered commit was not counted" }
        }
    }

    private fun tap(ime: ImeView, description: String) {
        val key = DoctorExportRetryDeviceProbe.views(ime).single { it.contentDescription?.toString() == description }
        check(key.isShown && key.width > 0) { "$description is not laid out" }
        val keyLocation = IntArray(2).also(key::getLocationInWindow)
        val rootLocation = IntArray(2).also(ime::getLocationInWindow)
        val x = keyLocation[0] - rootLocation[0] + key.width / 2f
        val y = keyLocation[1] - rootLocation[1] + key.height / 2f
        val down = SystemClock.uptimeMillis()
        for (action in listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP)) {
            val event = MotionEvent.obtain(down, SystemClock.uptimeMillis(), action, x, y, 0)
            try { check(ime.dispatchTouchEvent(event)) { "$description did not handle $action" } } finally { event.recycle() }
        }
    }

    private fun onMain(inst: Instrumentation, action: () -> Unit) {
        var failure: Throwable? = null
        inst.runOnMainSync { try { action() } catch (caught: Throwable) { failure = caught } }
        failure?.let { throw it }
    }
}
