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
import android.widget.FrameLayout
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.engine.InputMode
import com.hamanpaul.liukai.core.engine.Candidate
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.ZhuyinStage
import com.hamanpaul.liukai.core.ime.SoftKey
import com.hamanpaul.liukai.data.KeyboardSettings
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.settings.SettingsActivity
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
        withOwnedActivity(inst) { activity -> exerciseDrawLifecycle(inst, activity) }

    private fun withOwnedActivity(inst: Instrumentation, exercise: (Activity) -> String): String {
        val activity = inst.startActivitySync(
            Intent(inst.targetContext, SettingsActivity::class.java)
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
                                        if (!delayed) { delayed = true; SystemClock.sleep(60L) }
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
            inst.waitForIdleSync()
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
                // Allow the real frame and bounded post-trigger window to complete, then use
                // the normal immutable export rather than the short in-memory history.
                SystemClock.sleep(500L)
                val (samples, episodes) = exportPerformance(inst, controller)
                val actionSequence = checkNotNull(clickAction).actionSequence
                for ((phase, minimum) in listOf("queue_after_dispatch" to 80_000_000L, "candidate_draw" to 60_000_000L)) {
                    val measured = samples.filter { it.getLong("actionSequence") == actionSequence &&
                        it.getString("phase") == phase && it.getString("result") == "ok" &&
                        !it.isNull("durationNs") && it.getLong("durationNs") >= minimum }
                    check(measured.isNotEmpty()) { "real $phase did not capture the injected delay" }
                    check(episodes.any { episode ->
                        val triggers = episode.getJSONArray("triggers")
                        (0 until triggers.length()).any { index -> measured.any {
                            it.getLong("sequence") == triggers.getJSONObject(index).getLong("sequence")
                        } }
                    }) { "real delayed $phase did not trigger a slow context" }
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
            awaitFrame(inst) {
                // Both native callbacks and renders happen on one main-loop turn.
                first = click('q')
                second = click('w')
                check(first.actionSequence != second.actionSequence)
                check(find(ime, "cand:0:${appearances.getValue('q')}") == null)
                candidate('w')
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
            awaitFrame(inst) {
                detached = click('e')
                host.removeView(ime)
                check(!ime.isAttachedToWindow && !controller.performance.isCurrent(detached))
                host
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
            awaitFrame(inst) {
                resumed = click('r')
                check(setOf(first.actionSequence, second.actionSequence, detached.actionSequence, resumed.actionSequence)
                    .size == 4) { "the four accessibility clicks did not acquire distinct performance actions" }
                candidate('r')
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
        val samples = mutableListOf<JSONObject>()
        val episodes = mutableListOf<JSONObject>()
        ZipInputStream(ByteArrayInputStream(data.toByteArray())).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                val value = JSONObject(String(zip.readBytes(), Charsets.UTF_8))
                if (entry.name.endsWith("-spans.json")) {
                    val values = value.getJSONArray("samples")
                    repeat(values.length()) { samples.add(values.getJSONObject(it)) }
                } else if (entry.name.endsWith("-context.json") && value.getString("kind") == "slow_episode") {
                    episodes.add(value.getJSONObject("episode"))
                }
                zip.closeEntry()
            }
        }
        return samples to episodes
    }

    private fun find(view: View, description: String): View? {
        if (view.contentDescription == description) return view
        if (view is ViewGroup) for (index in 0 until view.childCount) {
            find(view.getChildAt(index), description)?.let { return it }
        }
        return null
    }

    private fun dispatch(root: View, action: Int, downTime: Long, x: Float, y: Float) {
        val event = MotionEvent.obtain(downTime, SystemClock.uptimeMillis(), action, x, y, 0)
        try { check(root.dispatchTouchEvent(event)) { "product View did not handle action $action" } }
        finally { event.recycle() }
    }

    private fun onMain(inst: Instrumentation, action: () -> Unit) {
        var failure: Throwable? = null
        inst.runOnMainSync {
            try { action() } catch (caught: Throwable) { failure = caught }
        }
        failure?.let { throw it }
    }
}
