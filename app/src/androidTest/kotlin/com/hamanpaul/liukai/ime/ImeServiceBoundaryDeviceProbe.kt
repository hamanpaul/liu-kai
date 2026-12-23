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
 * 同一輸入階段內輸入欄屬性改變，以及點擊還在佇列時收起鍵盤。呼叫端需已顯示鍵盤、匯入合成字表並開啟 Doctor。
 */
internal object ImeServiceBoundaryDeviceProbe {
    private class Field(view: View) : BaseInputConnection(view, true) {
        var commits = 0
        var failing = false
        val text get() = editable.toString()

        override fun beginBatchEdit() = true
        override fun endBatchEdit() = true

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
        return "Service failed commit, field attribute change and key tapped before hiding verified."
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
