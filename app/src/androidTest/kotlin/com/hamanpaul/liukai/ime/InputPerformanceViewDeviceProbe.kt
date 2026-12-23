package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.graphics.Rect
import android.graphics.Canvas
import android.graphics.ColorFilter
import android.graphics.PixelFormat
import android.graphics.drawable.Drawable
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.InputType
import android.view.Gravity
import android.view.MotionEvent
import android.view.TouchDelegate
import android.view.View
import android.view.ViewGroup
import android.view.ViewTreeObserver
import android.view.accessibility.AccessibilityNodeInfo
import android.view.inputmethod.BaseInputConnection
import android.widget.FrameLayout
import android.widget.TextView
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventCode
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.engine.InputMode
import com.hamanpaul.liukai.core.engine.Candidate
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.ZhuyinStage
import com.hamanpaul.liukai.core.ime.SoftKey
import com.hamanpaul.liukai.data.KeyboardSettings
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorLocalReportOperation
import com.hamanpaul.liukai.doctor.DoctorPreparedExport
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.settings.SettingsActivity
import com.hamanpaul.liukai.settings.UserPhrasesActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.OutputStream
import java.util.zip.ZipInputStream
import org.json.JSONObject
import com.hamanpaul.liukai.performance.PerformanceResult

/** Actual product View callbacks and Controller context; this is not a Service-chain test. */
internal object InputPerformanceViewDeviceProbe {
    private enum class Intervening {
        LONG_PRESS, ACCESSIBILITY_OTHER_KEY, ACCESSIBILITY_SAME_KEY,
    }

    fun run(inst: Instrumentation, slowControl: Boolean = false): String =
        withOwnedActivity(inst) { activity -> exercise(inst, activity, Intervening.LONG_PRESS, slowControl) }

    fun runAccessibility(inst: Instrumentation, sameKey: Boolean = false): String =
        withOwnedActivity(inst) { activity ->
            val intervening = if (sameKey) Intervening.ACCESSIBILITY_SAME_KEY else Intervening.ACCESSIBILITY_OTHER_KEY
            exercise(inst, activity, intervening, slowControl = false)
        }

    fun runDrawLifecycle(inst: Instrumentation): String =
        withOwnedActivity(inst) { activity -> exerciseDrawLifecycle(inst, activity) } + " " +
            // 這個畫面沒有 Doctor 區塊，建立本機回報草稿時不會彈出對話框。
            withOwnedActivity(inst, UserPhrasesActivity::class.java) { activity ->
                exerciseTouchLinks(inst, activity) + " " + exerciseDoctorLabel(inst, activity)
            }

    private fun withOwnedActivity(
        inst: Instrumentation,
        type: Class<out Activity> = SettingsActivity::class.java,
        exercise: (Activity) -> String,
    ): String {
        val activity = inst.startActivitySync(
            Intent(inst.targetContext, type)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        try {
            return exercise(activity)
        } finally {
            onMain(inst) { activity.finish() }
            inst.waitForIdleSync()
        }
    }

    private fun awaitWriterIdle(inst: Instrumentation, controller: AndroidDoctorController) {
        check(controller.awaitWriterIdleForTest(10_000L)) { "View probe writer idle timed out" }
        inst.waitForIdleSync()
    }

    private fun withCapture(inst: Instrumentation, exercise: (AndroidDoctorController) -> String): String {
        val controller = AndroidDoctorController.get(inst.targetContext)
        awaitWriterIdle(inst, controller)
        val wasEnabled = controller.status().enabled
        val results = LinkedBlockingQueue<DoctorUiResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        }
        val subscription = controller.subscribe(listener)
        fun setConsent(enabled: Boolean) {
            onMain(inst) { controller.setEnabled(enabled, subscription) }
            val result = results.poll(10L, TimeUnit.SECONDS)
                ?: throw AssertionError("View probe consent result timed out")
            check(result.operation == if (enabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE)
            check(result.success) { "View probe consent operation failed: $result" }
            awaitWriterIdle(inst, controller)
        }
        try {
            setConsent(true)
            onMain(inst) { controller.clear(subscription) }
            val cleared = results.poll(10L, TimeUnit.SECONDS) ?: error("View probe clear timed out")
            check(cleared.operation == DoctorUiOperation.CLEAR && cleared.success)
            // Sequence/action counters can repeat in a new process. Exclude retained runs.
            awaitWriterIdle(inst, controller)
            return exercise(controller)
        } finally {
            try { setConsent(wasEnabled) } finally { subscription.detach() }
        }
    }

    private fun setOrdinaryScope(controller: AndroidDoctorController) {
        val editor = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
        controller.updateInputState(editor, DoctorEventMode.LIU, true)
        controller.performanceFieldChanged(editor, true)
    }

    private fun clearScope(controller: AndroidDoctorController) {
        controller.performanceFieldChanged(null, false)
        controller.updateInputState(null, DoctorEventMode.NONE, false)
    }

    private fun exercise(
        inst: Instrumentation,
        activity: Activity,
        intervening: Intervening,
        slowControl: Boolean,
    ): String = withCapture(inst) { controller ->
        var ime: ImeView? = null
        var host: FrameLayout? = null
        val callbacks = ArrayList<String>() // Written and read on MAIN only.
        val interveningReturned = CountDownLatch(1)
        val interveningCallbackFinished = CountDownLatch(1)
        val clickFinished = CountDownLatch(1)
        val slowDrawn = CountDownLatch(1)
        val asynchronousFailure = AtomicReference<Throwable?>()
        var insideInterveningCallback = false
        var interveningQueued: Boolean? = null
        var clickQueued: Boolean? = null
        var releaseAction: InputPerformanceRecorder.Action? = null
        var clickAction: InputPerformanceRecorder.Action? = null
        val interveningLabel = when (intervening) {
            Intervening.LONG_PRESS -> "B-long-press"
            Intervening.ACCESSIBILITY_OTHER_KEY -> "B-accessibility-click"
            Intervening.ACCESSIBILITY_SAME_KEY -> "A-accessibility-click"
        }
        val expectedInterveningKey = SoftKey.Text(when (intervening) {
            Intervening.LONG_PRESS -> '2'
            Intervening.ACCESSIBILITY_OTHER_KEY -> 'w'
            Intervening.ACCESSIBILITY_SAME_KEY -> 'q'
        })
        try {
            onMain(inst) {
                setOrdinaryScope(controller)
                val created = ImeView(activity, object : ImeActions {
                    override fun onSoftKey(key: SoftKey) {
                        // The same-key case intentionally produces 'q' twice. Identify the
                        // synchronous accessibility callback by its owned invocation scope,
                        // rather than mistaking it for the later native PerformClick.
                        if (insideInterveningCallback) {
                            check(key == expectedInterveningKey) { "unexpected intervening callback key" }
                            callbacks += interveningLabel
                            interveningQueued = controller.performanceQueued
                            interveningCallbackFinished.countDown()
                        } else if (key == SoftKey.Text('q')) {
                            callbacks += "A-click"
                            clickQueued = controller.performanceQueued
                            clickAction = controller.performanceAction
                            if (slowControl) {
                                checkNotNull(ime).render(UiState(InputMode.CHINESE, "q", listOf(Candidate("測")),
                                    0, null, true, false, Language.TRADITIONAL, listOf(Language.TRADITIONAL),
                                    null, null, false, ZhuyinStage.INACTIVE, "", true, false))
                                // Background drawing is inside the actual candidate-row dispatchDraw.
                                checkNotNull(find(checkNotNull(ime), "cand:0:測")).background = object : Drawable() {
                                    private var delayed = false
                                    override fun draw(canvas: Canvas) {
                                        if (!delayed) {
                                            delayed = true
                                            SystemClock.sleep(60L)
                                            slowDrawn.countDown()
                                        }
                                    }
                                    override fun setAlpha(alpha: Int) = Unit
                                    override fun setColorFilter(colorFilter: ColorFilter?) = Unit
                                    @Deprecated("Android Drawable contract")
                                    override fun getOpacity() = PixelFormat.TRANSLUCENT
                                }
                            }
                            clickFinished.countDown()
                        }
                    }
                    override fun onCandidateTap(index: Int) = Unit
                    override fun onOpenSettings() = Unit
                    override fun onVoice() = Unit
                    override fun onPunctuation(text: String) = Unit
                    override fun onLanguage(language: Language) = Unit
                    override fun onHide() = Unit
                }, controller)
                ime = created
                created.applySettings(KeyboardSettings(keyPreview = false))
                created.render(UiState(InputMode.CHINESE, "", emptyList(), 0, null, true, false,
                    Language.TRADITIONAL, listOf(Language.TRADITIONAL), null, null, false,
                    ZhuyinStage.INACTIVE, "", true, false))
                host = FrameLayout(activity).also { container ->
                    container.addView(created, FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM,
                    ))
                    activity.addContentView(container, ViewGroup.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                    ))
                }
            }
            inst.waitForIdleSync()
            whileWriterWaits(inst, controller) {
                onMain(inst) {
                    val root = checkNotNull(ime)
                    val first = checkNotNull(find(root, "key:q"))
                    val second = checkNotNull(find(root, "key:w"))
                    check(root.isAttachedToWindow && root.isShown && first.width > 0 && first.height > 0)
                    check(controller.performanceCapturing && second.isLongClickable)
                    var posted = false
                    first.touchDelegate = object : TouchDelegate(Rect(), first) {
                        override fun onTouchEvent(event: MotionEvent): Boolean {
                            if (event.actionMasked == MotionEvent.ACTION_UP) {
                                check(!posted) { "A received duplicate UP" }
                                posted = true
                                releaseAction = checkNotNull(controller.performanceAction)
                                // Preserve the product OnTouchListener. View invokes this observer
                                // after that listener and before enqueueing its native PerformClick.
                                check(first.post {
                                    if (slowControl) SystemClock.sleep(80L)
                                    insideInterveningCallback = true
                                    try {
                                        val handled = when (intervening) {
                                            Intervening.LONG_PRESS -> second.performLongClick()
                                            Intervening.ACCESSIBILITY_OTHER_KEY -> second.performAccessibilityAction(
                                                AccessibilityNodeInfo.ACTION_CLICK, null,
                                            )
                                            Intervening.ACCESSIBILITY_SAME_KEY -> first.performAccessibilityAction(
                                                AccessibilityNodeInfo.ACTION_CLICK, null,
                                            )
                                        }
                                        check(handled) { "the real intervening framework callback was rejected" }
                                    }
                                    catch (failure: Throwable) { asynchronousFailure.set(failure) }
                                    finally {
                                        insideInterveningCallback = false
                                        interveningReturned.countDown()
                                    }
                                })
                            }
                            return false
                        }
                    }
                    val keyLocation = IntArray(2)
                    val rootLocation = IntArray(2)
                    first.getLocationInWindow(keyLocation)
                    root.getLocationInWindow(rootLocation)
                    val x = keyLocation[0] - rootLocation[0] + first.width / 2f
                    val y = keyLocation[1] - rootLocation[1] + first.height / 2f
                    val downTime = SystemClock.uptimeMillis()
                    dispatch(root, MotionEvent.ACTION_DOWN, downTime, x, y)
                    dispatch(root, MotionEvent.ACTION_UP, downTime, x, y)
                    check(posted) { "the real UP did not reach A's non-consuming TouchDelegate observer" }
                }
                check(interveningReturned.await(5L, TimeUnit.SECONDS)) { "intervening framework callback timed out" }
                asynchronousFailure.get()?.let { throw it }
                check(interveningCallbackFinished.await(5L, TimeUnit.SECONDS)) { "intervening callback did not reach ImeActions" }
                check(clickFinished.await(5L, TimeUnit.SECONDS)) { "A's framework PerformClick timed out" }
                // 主機忙碌時下一個影格可能很晚才畫；等到真的畫了，同一個主執行緒回合也記好了樣本。
                check(!slowControl || slowDrawn.await(10L, TimeUnit.SECONDS)) { "the delayed candidate row was never drawn" }
                inst.waitForIdleSync()
            }
            onMain(inst) {
                check(callbacks == listOf(interveningLabel, "A-click")) {
                    "fixture did not run $interveningLabel before the real click: $callbacks"
                }
                check(clickQueued == true && clickAction === releaseAction) {
                    "A's real queued click did not retain its release action"
                }
                check(interveningQueued == false) {
                    "an intervening $interveningLabel inherited the pending queued release context: queued=$interveningQueued"
                }
            }
            if (slowControl) {
                // Use the normal immutable export rather than the short in-memory history. The slow
                // context is exported only after its bounded post-trigger window has passed.
                val actionSequence = checkNotNull(clickAction).actionSequence
                val phases = listOf("queue_after_dispatch" to 80_000_000L, "candidate_draw" to 60_000_000L)
                fun measured(samples: List<JSONObject>, phase: String, minimum: Long) =
                    samples.filter { it.getLong("actionSequence") == actionSequence &&
                        it.getString("phase") == phase && it.getString("result") == "ok" &&
                        !it.isNull("durationNs") && it.getLong("durationNs") >= minimum }
                fun triggered(episodes: List<JSONObject>, measured: List<JSONObject>) = episodes.any { episode ->
                    val triggers = episode.getJSONArray("triggers")
                    (0 until triggers.length()).any { index -> measured.any {
                        it.getLong("sequence") == triggers.getJSONObject(index).getLong("sequence")
                    } }
                }
                val deadline = SystemClock.elapsedRealtime() + 10_000L
                var exported = exportPerformance(inst, controller)
                while (SystemClock.elapsedRealtime() < deadline && phases.any { (phase, minimum) ->
                        measured(exported.first, phase, minimum).let { it.isNotEmpty() && !triggered(exported.second, it) }
                    }) {
                    SystemClock.sleep(50L)
                    exported = exportPerformance(inst, controller)
                }
                val (samples, episodes) = exported
                for ((phase, minimum) in phases) {
                    val measured = measured(samples, phase, minimum)
                    check(measured.isNotEmpty()) { "real $phase did not capture the injected delay" }
                    check(triggered(episodes, measured)) { "real delayed $phase did not trigger a slow context" }
                }
                check(episodes.all { it.getLong("endNs") - it.getLong("startNs") <= 2_250_000_000L })
                return@withCapture "Performance actual View queue and candidate draw delay/slow-window controls verified; component fixture, not a Service-chain test."
            }
            if (intervening == Intervening.LONG_PRESS) {
                "Input performance View callback isolation verified: intervening long press and real queued click; not a Service-chain test."
            } else {
                "Input performance View accessibility callback isolation verified: $interveningLabel and real queued click; not a Service-chain test."
            }
        } finally {
            onMain(inst) {
                ime?.let { host?.removeView(it) }
                clearScope(controller)
            }
        }
    }

    private fun exerciseDrawLifecycle(
        inst: Instrumentation,
        activity: Activity,
    ): String = withCapture(inst) { controller ->
        val appearances = mapOf('q' to "測甲", 'w' to "測乙", 'e' to "測丙", 'r' to "測丁")
        val initial = UiState(InputMode.CHINESE, "", emptyList(), 0, null, true, false,
            Language.TRADITIONAL, listOf(Language.TRADITIONAL), null, null, false,
            ZhuyinStage.INACTIVE, "", true, false)
        fun state(key: Char) =
            initial.copy(composing = key.toString(), candidates = listOf(Candidate(appearances.getValue(key))))

        lateinit var ime: ImeView
        var ownedHost: FrameLayout? = null
        val callbacks = mutableListOf<Pair<SoftKey, InputPerformanceRecorder.Action>>() // MAIN only.
        fun layout() = FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM,
        )
        fun candidate(key: Char) = checkNotNull(find(ime, "cand:0:${appearances.getValue(key)}")) {
            "candidate appearance missing after clicking $key"
        }
        fun click(key: Char): InputPerformanceRecorder.Action {
            val target = checkNotNull(find(ime, "key:$key"))
            check(controller.performanceCapturing && ime.isAttachedToWindow && target.isShown &&
                target.isEnabled && target.isClickable && target.width > 0 && target.height > 0) {
                "ordinary focused capture or accessibility key $key is unavailable"
            }
            val before = callbacks.size
            check(target.performAccessibilityAction(AccessibilityNodeInfo.ACTION_CLICK, null)) {
                "framework accessibility click $key was rejected"
            }
            check(callbacks.size == before + 1 && callbacks.last().first == SoftKey.Text(key)) {
                "framework click $key did not invoke its ImeActions callback exactly once"
            }
            candidate(key)
            return callbacks.last().second.also { check(controller.performance.isCurrent(it)) }
        }
        fun drawSamples() = exportPerformance(inst, controller).first.filter { it.getString("phase") == "candidate_draw" }
        fun terminal(
            samples: List<JSONObject>,
            action: InputPerformanceRecorder.Action,
            expected: InputPerformanceRecorder.Result,
        ): Long {
            val matching = samples.filter { it.getLong("actionSequence") == action.actionSequence }
            check(matching.size == 1) {
                "expected one candidate_draw for action ${action.actionSequence}, got $matching"
            }
            val sample = matching.single()
            check(sample.getString("result") == expected.wireValue) {
                "expected ${expected.wireValue} candidate_draw for action ${action.actionSequence}, got $sample"
            }
            check(if (expected == InputPerformanceRecorder.Result.OK) {
                !sample.isNull("durationNs") && sample.getLong("durationNs") >= 0L
            } else {
                sample.has("durationNs") && sample.isNull("durationNs")
            }) { "unexpected candidate_draw duration: $sample" }
            return sample.getLong("sequence")
        }

        try {
            awaitFrame(inst) {
                setOrdinaryScope(controller)
                ime = ImeView(activity, object : ImeActions {
                    override fun onSoftKey(key: SoftKey) {
                        val input = (key as SoftKey.Text).char
                        // With no touch dispatch, the Service normally opens this scope in its
                        // callback. The fixture uses the real controller and synthetic candidates.
                        val operation = controller.beginOperation()
                        val action = checkNotNull(
                            controller.beginPerformanceAction(InputPerformanceRecorder.Source.UI, operation),
                        ) { "accessibility click did not acquire a performance action" }
                        controller.withPerformanceAction(action) {
                            callbacks += key to checkNotNull(controller.performanceAction)
                            ime.render(state(input))
                        }
                    }
                    override fun onCandidateTap(index: Int) = Unit
                    override fun onOpenSettings() = Unit
                    override fun onVoice() = Unit
                    override fun onPunctuation(text: String) = Unit
                    override fun onLanguage(language: Language) = Unit
                    override fun onHide() = Unit
                }, controller)
                ime.applySettings(KeyboardSettings(keyPreview = false))
                ime.render(initial)
                FrameLayout(activity).also { host ->
                    ownedHost = host
                    host.addView(ime, layout())
                    activity.addContentView(host, ViewGroup.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                    ))
                }
            }
            val host = checkNotNull(ownedHost)
            lateinit var first: InputPerformanceRecorder.Action
            lateinit var second: InputPerformanceRecorder.Action
            whileWriterWaits(inst, controller) {
                awaitFrame(inst) {
                    // Both native callbacks and renders happen on one main-loop turn.
                    first = click('q')
                    second = click('w')
                    check(first.actionSequence != second.actionSequence)
                    check(find(ime, "cand:0:${appearances.getValue('q')}") == null)
                    candidate('w')
                }
            }
            val coalesced = drawSamples()
            val firstCompletion = terminal(coalesced, first, InputPerformanceRecorder.Result.COALESCED)
            val secondCompletion = terminal(coalesced, second, InputPerformanceRecorder.Result.OK)
            awaitFrame(inst) {
                ime.render(state('w'))
                candidate('w')
            }

            val droppedBeforeDetach = controller.performance.snapshot().dropped
            lateinit var detached: InputPerformanceRecorder.Action
            whileWriterWaits(inst, controller) {
                awaitFrame(inst) {
                    detached = click('e')
                    host.removeView(ime)
                    check(!ime.isAttachedToWindow && !controller.performance.isCurrent(detached))
                    host
                }
            }
            val cancelled = drawSamples()
            check(terminal(cancelled, second, InputPerformanceRecorder.Result.OK) == secondCompletion) {
                "drawing the same candidate appearance changed its completion"
            }
            val detachedCompletion = terminal(cancelled, detached, InputPerformanceRecorder.Result.CANCELLED)
            check(controller.performance.snapshot().dropped == droppedBeforeDetach) {
                "detaching a pending candidate draw was counted as a drop"
            }

            awaitFrame(inst) {
                host.addView(ime, layout())
                ime
            }
            lateinit var resumed: InputPerformanceRecorder.Action
            whileWriterWaits(inst, controller) {
                awaitFrame(inst) {
                    resumed = click('r')
                    check(setOf(first.actionSequence, second.actionSequence, detached.actionSequence, resumed.actionSequence)
                        .size == 4) { "the four accessibility clicks did not acquire distinct performance actions" }
                    candidate('r')
                }
            }
            val reattached = drawSamples()
            terminal(reattached, resumed, InputPerformanceRecorder.Result.OK)
            check(terminal(reattached, first, InputPerformanceRecorder.Result.COALESCED) == firstCompletion)
            check(terminal(reattached, second, InputPerformanceRecorder.Result.OK) == secondCompletion)
            check(terminal(reattached, detached, InputPerformanceRecorder.Result.CANCELLED) == detachedCompletion) {
                "reattachment changed the detached action's completion"
            }
            "Performance actual View candidate draw lifecycle verified: 2 component cases."
        } finally {
            onMain(inst) {
                try {
                    ownedHost?.let { host -> (host.parent as? ViewGroup)?.removeView(host) }
                } finally {
                    clearScope(controller)
                }
            }
        }
    }

    private class Callback(val key: SoftKey, val operation: Long, val action: InputPerformanceRecorder.Action?)

    /** 附加在畫面上的真正 ImeView；記下每次按鍵動作當時的 Doctor 操作與效能動作（只在主執行緒存取）。 */
    private class Fixture(activity: Activity, private val controller: AndroidDoctorController) {
        val callbacks = mutableListOf<Callback>()
        var settingsOpened = 0
        val initial = UiState(InputMode.CHINESE, "", emptyList(), 0, null, true, false,
            Language.TRADITIONAL, listOf(Language.TRADITIONAL), null, null, false,
            ZhuyinStage.INACTIVE, "", true, false)
        val ime = ImeView(activity, object : ImeActions {
            override fun onSoftKey(key: SoftKey) {
                callbacks += Callback(key, controller.activeOperationId, controller.performanceAction)
            }
            override fun onCandidateTap(index: Int) = Unit
            override fun onOpenSettings() { settingsOpened++ }
            override fun onVoice() = Unit
            override fun onPunctuation(text: String) = Unit
            override fun onLanguage(language: Language) = Unit
            override fun onHide() = Unit
        }, controller)
        val host = FrameLayout(activity)
        val label get() = view("doctor_status") as TextView

        init {
            setOrdinaryScope(controller)
            ime.applySettings(KeyboardSettings(keyPreview = false))
            ime.render(initial)
            attach()
            activity.addContentView(host, ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
            ))
        }

        fun attach() = host.addView(ime, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM,
        ))

        fun view(description: String) = checkNotNull(find(ime, description)) { "$description is missing" }

        /** 從輸入畫面最外層對 [target] 中央送出同一次觸控的 [actions]，回傳各事件是否有處理；[edge] 改為左上角邊緣。 */
        fun touch(target: View, vararg actions: Int, edge: Boolean = false): List<Boolean> {
            val description = target.contentDescription
            check(target.isShown && target.width > 0 && target.height > 0) { "$description is not laid out" }
            val targetLocation = IntArray(2).also(target::getLocationInWindow)
            val rootLocation = IntArray(2).also(ime::getLocationInWindow)
            val x = targetLocation[0] - rootLocation[0] + if (edge) 1f else target.width / 2f
            val y = targetLocation[1] - rootLocation[1] + if (edge) 1f else target.height / 2f
            val downTime = SystemClock.uptimeMillis()
            return actions.map { send(ime, it, downTime, x, y) }
        }

        fun tap(description: String) =
            check(touch(view(description), MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP) == listOf(true, true)) {
                "tapping $description was not handled"
            }

        /** 點在按鍵外框與位置格邊緣之間的間隙：由位置格轉送給按鍵。 */
        fun tapGap(description: String) {
            val slot = view(description).parent as View
            check(touch(slot, MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP, edge = true) == listOf(true, true)) {
                "tapping the gap around $description was not handled"
            }
        }

        fun release() {
            (host.parent as? ViewGroup)?.removeView(host)
            clearScope(controller)
        }
    }

    private fun withFixture(
        inst: Instrumentation,
        activity: Activity,
        exercise: (AndroidDoctorController, Fixture) -> String,
    ): String = withCapture(inst) { controller ->
        lateinit var fixture: Fixture
        onMain(inst) { fixture = Fixture(activity, controller) }
        inst.waitForIdleSync()
        try {
            exercise(controller, fixture)
        } finally {
            onMain(inst) { fixture.release() }
        }
    }

    /** 點擊排入佇列後收起畫面、沒有 View 處理、Doctor 不收集、留白鍵與換欄位後才繪製：動作照常，紀錄只連到有效的觸控。 */
    private fun exerciseTouchLinks(inst: Instrumentation, activity: Activity): String =
        withFixture(inst, activity) { controller, fixture ->
            val cursor = DoctorActionsDeviceProbe.doctorRecordCursor(activity)
            fun touches(source: DoctorCallbackSource) = DoctorActionsDeviceProbe.doctorRecordsSince(activity, cursor)
                .filter { it.eventCode == DoctorEventCode.TOUCH && it.callbackSource == source }
            fun onMainThenIdle(action: () -> Unit) {
                onMain(inst, action)
                inst.waitForIdleSync()
                awaitWriterIdle(inst, controller)
            }
            fun samplesAfter(sequence: Long) =
                exportPerformance(inst, controller).first.filter { it.getLong("sequence") > sequence }
            fun lastSequence() = samplesAfter(0L).maxOfOrNull { it.getLong("sequence") } ?: 0L

            onMainThenIdle { fixture.tapGap("key:q") }
            onMainThenIdle {
                fixture.tapGap("key:w")
                // 與服務收起輸入畫面相同；w 的點擊此時還在佇列中。
                fixture.ime.cancelPerformanceUi()
            }
            onMain(inst) {
                val (linked, hidden) = fixture.callbacks
                check(linked.key == SoftKey.Text('q') && hidden.key == SoftKey.Text('w') && fixture.callbacks.size == 2)
                check(linked.operation > 0L) { "an ordinary queued click lost its touch operation" }
                check(hidden.operation == 0L) { "a click queued before hiding was linked to the old touch" }
                check(!controller.performance.isCurrent(checkNotNull(hidden.action)))
                check(touches(DoctorCallbackSource.KEY_ACTION).map { it.operationId to it.handled } ==
                    listOf(linked.operation to true)) { "only the linked click may record a key action" }
                val forwarded = touches(DoctorCallbackSource.SLOT_FORWARD)
                check(forwarded.size == 4 && forwarded.all { it.handled }) { "slot forwards: $forwarded" }
                controller.performance.setUiActive(true)
            }

            val beforeUnhandled = lastSequence()
            whileWriterWaits(inst, controller) {
                onMain(inst) {
                    check(fixture.touch(
                        fixture.view("composing"), MotionEvent.ACTION_DOWN, MotionEvent.ACTION_CANCEL,
                    ) == listOf(false, false)) {
                        "the composing text must not consume touches"
                    }
                }
                inst.waitForIdleSync()
            }
            val unhandled = samplesAfter(beforeUnhandled).filter { it.getString("phase") == "dispatch" }
            check(unhandled.map { it.getString("result") } == listOf("failed", "failed")) {
                "an unhandled touch must be recorded as failed: $unhandled"
            }
            check(touches(DoctorCallbackSource.DISPATCH).takeLast(2).none { it.handled })

            val beforePassword = lastSequence()
            val recordsBeforePassword = DoctorCallbackSource.entries.sumOf { touches(it).size }
            onMainThenIdle {
                val password =
                    DoctorEditorState(InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD, 0)
                controller.updateInputState(password, DoctorEventMode.LIU, true)
                controller.performanceFieldChanged(password, true)
                fixture.tapGap("key:e")
            }
            onMain(inst) {
                val callback = fixture.callbacks.last()
                check(fixture.callbacks.size == 3 && callback.key == SoftKey.Text('e')) { "a password key was lost" }
                check(callback.operation == 0L && callback.action == null) { "a password key was linked to diagnostics" }
            }
            check(samplesAfter(beforePassword).isEmpty()) { "a password key left performance samples" }
            check(DoctorCallbackSource.entries.sumOf { touches(it).size } == recordsBeforePassword)

            // 智慧鍵盤留白的鍵沒有動作，其餘的鍵不受影響。
            onMainThenIdle {
                setOrdinaryScope(controller)
                fixture.ime.render(fixture.initial.copy(composing = "a", nextKeys = setOf('b'), engineIsComposing = true))
                fixture.tap("key:q")
                fixture.tap("key:b")
            }
            onMain(inst) {
                check(fixture.callbacks.drop(3).map { it.key } == listOf(SoftKey.Text('b'))) {
                    "a blank key acted: ${fixture.callbacks.map { it.key }}"
                }
            }

            lateinit var stale: InputPerformanceRecorder.Action
            awaitFrame(inst) {
                stale = checkNotNull(
                    controller.beginPerformanceAction(InputPerformanceRecorder.Source.UI, controller.beginOperation()),
                )
                setOrdinaryScope(controller) // 換到另一個一般欄位
                check(!controller.performance.isCurrent(stale))
                controller.withPerformanceAction(stale) {
                    fixture.ime.render(fixture.initial.copy(composing = "a", candidates = listOf(Candidate("測戊"))))
                }
                fixture.view("cand:0:測戊")
            }
            check(samplesAfter(0L).none { it.getLong("actionSequence") == stale.actionSequence }) {
                "a draw after changing fields was attributed to the old field"
            }
            "Queued click, unhandled touch, password, blank key and stale draw links verified."
        }

    /** 狀態列依本機回報草稿與收集狀態更新；附加時重送的儲存結果不影響後續更新。 */
    private fun exerciseDoctorLabel(inst: Instrumentation, activity: Activity): String =
        withFixture(inst, activity) { controller, fixture ->
            val collecting = "Doctor 收集中"
            val report = "問題回報，點此查看"
            val results = LinkedBlockingQueue<DoctorUiResult>()
            val listener = object : DoctorRuntimeListener {
                override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
                override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
            }
            val subscription = controller.subscribe(listener)
            fun expectLabel(stage: String, text: String, clickable: Boolean) {
                inst.waitForIdleSync() // 提交失敗的回報由主佇列轉交寫入執行緒
                awaitWriterIdle(inst, controller)
                onMain(inst) {
                    val label = fixture.label
                    check(label.text.toString() == text && label.isClickable == clickable) {
                        "$stage: expected \"$text\" clickable=$clickable, got \"${label.text}\" ${label.isClickable}"
                    }
                }
            }
            fun result(operation: DoctorUiOperation, action: () -> Unit): DoctorPreparedExport? {
                action()
                val result = results.poll(10L, TimeUnit.SECONDS) ?: error("$operation timed out")
                check(result.operation == operation && result.success) { "$operation failed: $result" }
                return result.export
            }
            val rejecting = object : BaseInputConnection(fixture.ime, false) {
                override fun commitText(text: CharSequence?, newCursorPosition: Int) = false
            }
            fun rejectCommit() = check(!commitTextWithDoctor(rejecting, controller, "synthetic"))
            try {
                expectLabel("collecting", collecting, clickable = false)
                onMain(inst) {
                    check(controller.activeOperationId == 0L)
                    rejectCommit()
                }
                expectLabel("rejected outside an operation", collecting, clickable = false)
                check(controller.localReportDraft() == null) { "a rejected commit without an operation opened a report" }

                onMain(inst) {
                    val operation = controller.beginOperation()
                    controller.withOperation(operation, operation, 1, true) { rejectCommit() }
                }
                expectLabel("prepared", report, clickable = true)
                val draftId = checkNotNull(controller.localReportDraft()).draftId
                onMain(inst) { fixture.tap("doctor_status") }
                inst.waitForIdleSync()
                onMain(inst) {
                    check(fixture.settingsOpened == 1) { "the report label opened settings ${fixture.settingsOpened} times" }
                    controller.updateInputState(null, DoctorEventMode.LIU, true)
                    fixture.ime.render(fixture.initial)
                }
                expectLabel("unknown field", collecting, clickable = false)
                onMain(inst) { setOrdinaryScope(controller) }

                controller.pinLocalReport(draftId, subscription)
                expectLabel("pinned", report, clickable = true)
                controller.saveLocalReport(draftId, Target(null), subscription)
                expectLabel("save failed", report, clickable = true)
                check(controller.localReportDraft()?.lastResult?.let {
                    it.operation == DoctorLocalReportOperation.LOCAL_SAVE && it.failure != null
                } == true) { "the fixture did not fail the local save" }
                controller.saveLocalReport(draftId, Target(ByteArrayOutputStream()), subscription)
                expectLabel("saved", collecting, clickable = false)
                check(controller.localReportDraft()?.saved == true)
                controller.discardLocalReport(draftId, subscription)

                onMain(inst) { fixture.host.removeView(fixture.ime) }
                result(DoctorUiOperation.MARK) { controller.markIssue(System.currentTimeMillis(), subscription) }
                val export = checkNotNull(result(DoctorUiOperation.PREPARE) { controller.prepareExport(subscription) })
                result(DoctorUiOperation.SAVE) {
                    controller.saveExport(export.handle, Target(ByteArrayOutputStream()), subscription)
                }
                onMain(inst) { fixture.attach() }
                inst.waitForIdleSync()
                result(DoctorUiOperation.DISABLE) { controller.setEnabled(false, subscription) }
                expectLabel("disabled after replay", "Doctor 關閉", clickable = false)
                checkBenchmarkTouch(inst, controller, fixture)
                result(DoctorUiOperation.ENABLE) { controller.setEnabled(true, subscription) }
                expectLabel("enabled after replay", collecting, clickable = false)
                controller.dismissManualSave(export.handle)
                "Doctor label follows report, field, replayed save and consent."
            } finally {
                controller.localReportDraft()?.let { controller.discardLocalReport(it.draftId, subscription) }
                awaitWriterIdle(inst, controller)
                subscription.detach()
                listener.hashCode() // 訂閱只持有弱參考，保留到最後。
            }
        }

    /** Doctor 關閉時的基準測試：觸控沒有 Doctor 操作，仍量測分派與點擊排隊，且不連到 Doctor。 */
    private fun checkBenchmarkTouch(inst: Instrumentation, controller: AndroidDoctorController, fixture: Fixture) {
        lateinit var lease: AndroidDoctorController.BenchmarkLease
        onMain(inst) {
            lease = checkNotNull(controller.beginPerformanceBenchmark(InputPerformanceRecorder.Mode.BENCHMARK_OFF))
        }
        try {
            whileWriterWaits(inst, controller) {
                onMain(inst) {
                    fixture.callbacks.clear()
                    fixture.tap("key:q")
                }
                inst.waitForIdleSync()
            }
            lateinit var action: InputPerformanceRecorder.Action
            onMain(inst) {
                val callback = fixture.callbacks.single()
                check(callback.key == SoftKey.Text('q') && callback.operation == 0L)
                action = checkNotNull(callback.action) { "the benchmark lost the release action" }
                check(action.doctorLink == null) { "a touch without Doctor was linked to a Doctor operation" }
            }
            val phases = exportPerformance(inst, controller).first
                .filter { it.getLong("actionSequence") == action.actionSequence }
                .map { it.getString("phase") to it.getString("result") }
            check(phases == listOf("dispatch" to "ok", "queue_after_dispatch" to "ok")) {
                "the benchmark did not measure the touch and its queued click: $phases"
            }
        } finally {
            onMain(inst) { check(controller.endPerformanceBenchmark(lease)) }
        }
    }

    /** [output] 為 null 時模擬無法開啟的儲存位置。 */
    private class Target(private val output: OutputStream?) : DoctorExportTarget {
        override fun validate() = true
        override fun open(): OutputStream? = output
        override fun discard() = Unit
    }

    private fun awaitFrame(inst: Instrumentation, update: () -> View) {
        val completed = CountDownLatch(1)
        val main = Handler(Looper.getMainLooper())
        var observer: ViewTreeObserver? = null
        var posted = false
        val listener = ViewTreeObserver.OnDrawListener {
            if (!posted) {
                posted = true
                // OnDraw runs before the traversal paints. This post runs after dispatchDraw.
                main.post { completed.countDown() }
            }
        }
        try {
            onMain(inst) {
                val view = update()
                check(view.isAttachedToWindow) { "frame target is detached" }
                observer = view.viewTreeObserver.also { it.addOnDrawListener(listener) }
                view.invalidate()
            }
            check(completed.await(5L, TimeUnit.SECONDS)) { "View probe frame timed out" }
        } finally {
            onMain(inst) { observer?.takeIf { it.isAlive }?.removeOnDrawListener(listener) }
        }
    }

    /** 匯出的樣本與慢事件。慢事件的檔案會再附上前後的樣本，所以樣本只從一般批次讀取，才不會重複計算。 */
    private fun exportPerformance(
        inst: Instrumentation,
        controller: AndroidDoctorController,
    ): Pair<List<JSONObject>, List<JSONObject>> {
        awaitWriterIdle(inst, controller)
        fun performance(action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
            val queue = LinkedBlockingQueue<PerformanceResult>()
            action { queue.offer(it) }
            return queue.poll(10L, TimeUnit.SECONDS) ?: error("View probe export timed out")
        }
        val prepared = performance(controller::preparePerformanceExport)
        check(prepared.success)
        val data = ByteArrayOutputStream()
        val target = object : DoctorExportTarget {
            override fun validate() = true
            override fun open(): OutputStream = data
            override fun discard() = Unit
        }
        check(performance { controller.savePerformanceExport(checkNotNull(prepared.prepared).token, target, it) }.success)
        val files = linkedMapOf<String, JSONObject>()
        ZipInputStream(ByteArrayInputStream(data.toByteArray())).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                files[entry.name] = JSONObject(String(zip.readBytes(), Charsets.UTF_8))
                zip.closeEntry()
            }
        }
        val (batches, slow) = files.filterKeys { it.endsWith("-context.json") }.values
            .partition { it.getString("kind") == "batch" }
        val samples = batches.flatMap { batch ->
            val values = files.getValue(batch.getString("spanFile")).getJSONArray("samples")
            (0 until values.length()).map(values::getJSONObject)
        }
        return samples to slow.map { it.getJSONObject("episode") }
    }

    private fun find(view: View, description: String): View? {
        if (view.contentDescription == description) return view
        if (view is ViewGroup) for (index in 0 until view.childCount) {
            find(view.getChildAt(index), description)?.let { return it }
        }
        return null
    }

    private fun dispatch(root: View, action: Int, downTime: Long, x: Float, y: Float) =
        check(send(root, action, downTime, x, y)) { "product View did not handle action $action" }

    private fun send(root: View, action: Int, downTime: Long, x: Float, y: Float): Boolean {
        val event = MotionEvent.obtain(downTime, SystemClock.uptimeMillis(), action, x, y, 0)
        try { return root.dispatchTouchEvent(event) } finally { event.recycle() }
    }

    private fun onMain(inst: Instrumentation, action: () -> Unit) {
        var failure: Throwable? = null
        inst.runOnMainSync {
            try { action() } catch (caught: Throwable) { failure = caught }
        }
        failure?.let { throw it }
    }
}
