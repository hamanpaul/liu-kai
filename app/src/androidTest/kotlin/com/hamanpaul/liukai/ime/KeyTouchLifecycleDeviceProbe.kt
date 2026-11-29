package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.view.accessibility.AccessibilityNodeInfo
import android.widget.FrameLayout
import android.widget.PopupWindow
import com.hamanpaul.liukai.core.engine.InputMode
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.ZhuyinStage
import com.hamanpaul.liukai.core.ime.SoftKey
import com.hamanpaul.liukai.data.KeyboardSettings
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.settings.SettingsActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/** Real View callbacks, an owned non-focusable window, and the product space/repeat listeners. */
internal object KeyTouchLifecycleDeviceProbe {
    private enum class Cancellation {
        EVENT, DISABLED, FOCUS, VIEW_HIDDEN, PARENT_HIDDEN, WINDOW_HIDDEN,
        DETACHED, TEMPORARY_DETACH, PENDING_INPUT,
    }

    fun run(instrumentation: Instrumentation): String {
        val activity = instrumentation.startActivitySync(
            Intent(instrumentation.targetContext, SettingsActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
        )
        lateinit var host: FrameLayout
        val passed = mutableListOf<String>()
        fun case(name: String, action: () -> Unit) {
            try {
                action()
                passed += name
            } catch (failure: Throwable) {
                throw AssertionError("key lifecycle case=$name: ${failure.message}", failure)
            }
        }
        try {
            onMain(instrumentation) {
                host = FrameLayout(activity)
                activity.addContentView(host, ViewGroup.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                ))
            }
            instrumentation.waitForIdleSync()
            case("rapid-three-valid-gestures") {
                withKey(instrumentation, activity, host) { key, clicks ->
                    rapidThree(instrumentation, key, clicks)
                }
            }
            case("different-key-interleave") { interleave(instrumentation, activity, host) }
            case("real-not-focusable-window") { nonFocusable(instrumentation, activity) }
            case("move-out-and-back") {
                withKey(instrumentation, activity, host) { key, clicks ->
                    onMain(instrumentation) {
                        val started = down(key)
                        dispatch(key, MotionEvent.ACTION_MOVE, started,
                            key.width + ViewConfiguration.get(activity).scaledTouchSlop + 20f, 60f)
                        dispatch(key, MotionEvent.ACTION_MOVE, started)
                        dispatch(key, MotionEvent.ACTION_UP, started)
                    }
                    instrumentation.waitForIdleSync()
                    check(clicks.get() == 0) { "leaving the slop bounds must cancel the click" }
                    tap(instrumentation, key)
                    check(clicks.get() == 1) { "a fresh gesture must recover after MOVE cancellation" }
                }
            }
            for (cancellation in Cancellation.entries) {
                case("ordinary-cancel-${cancellation.name.lowercase()}") {
                    ordinaryCancellation(instrumentation, activity, host, cancellation)
                }
            }
            case("disabled-down") {
                withKey(instrumentation, activity, host) { key, clicks ->
                    onMain(instrumentation) { key.isEnabled = false }
                    tap(instrumentation, key)
                    check(clicks.get() == 0) { "a disabled key must not click" }
                    onMain(instrumentation) { key.isEnabled = true }
                    tap(instrumentation, key)
                    check(clicks.get() == 1) { "reenabling must allow a fresh gesture" }
                }
            }
            case("orphan-up-handler-contract") {
                onMain(instrumentation) {
                    for ((clickable, longClickable) in listOf(true to false, false to true, false to false)) {
                        val key = KeyFrame(activity).apply {
                            isClickable = clickable
                            isLongClickable = longClickable
                        }
                        val up = MotionEvent.obtain(0L, SystemClock.uptimeMillis(), MotionEvent.ACTION_UP, 0f, 0f, 0)
                        try {
                            check(key.dispatchTouchEvent(up) == (clickable || longClickable)) {
                                "an orphan UP must follow the key's click-handler contract"
                            }
                            check(!key.isPressed)
                        } finally { up.recycle() }
                    }
                }
            }
            case("long-click-consumed") { longClick(instrumentation, activity, host, true) }
            case("long-click-not-consumed") { longClick(instrumentation, activity, host, false) }
            case("accessibility-and-perform-click") {
                withKey(instrumentation, activity, host) { key, clicks ->
                    onMain(instrumentation) {
                        check(key.performClick()) { "performClick was rejected without a touch" }
                        check(key.performAccessibilityAction(AccessibilityNodeInfo.ACTION_CLICK, null)) {
                            "the accessibility click was rejected without a touch"
                        }
                    }
                    instrumentation.waitForIdleSync()
                    check(clicks.get() == 2) { "two explicit click actions must produce exactly two clicks" }
                }
            }
            for (cancellation in Cancellation.entries) {
                case("ime-space-cancel-${cancellation.name.lowercase()}") {
                    productListenerCancellation(instrumentation, activity, host, cancellation, repeat = false)
                }
                case("ime-repeat-cancel-${cancellation.name.lowercase()}") {
                    productListenerCancellation(instrumentation, activity, host, cancellation, repeat = true)
                }
            }
            case("ime-repeat-reentrant-pending-cancellation") {
                reentrantRepeatCancellation(instrumentation, activity, host)
            }
            return "Key touch lifecycle verified: ${passed.size} cases (${passed.joinToString()})."
        } finally {
            onMain(instrumentation) { activity.finish() }
            instrumentation.waitForIdleSync()
        }
    }

    private fun rapidThree(instrumentation: Instrumentation, key: FrameLayout, clicks: AtomicInteger) {
        var activeDown = 0L
        onMain(instrumentation) {
            val firstDown = down(key)
            dispatch(key, MotionEvent.ACTION_UP, firstDown)
            activeDown = down(key)
        }
        // These are Android's actual queued PerformClick/UnsetPressedState callbacks.
        instrumentation.waitForIdleSync()
        onMain(instrumentation) {
            check(clicks.get() == 1) { "first valid gesture produced ${clicks.get()} clicks" }
            check(key.isPressed) { "previous gesture's queued reset cleared the second active press" }
            dispatch(key, MotionEvent.ACTION_UP, activeDown)
            activeDown = down(key)
        }
        instrumentation.waitForIdleSync()
        onMain(instrumentation) {
            check(clicks.get() == 2) { "second valid gesture produced ${clicks.get()} total clicks" }
            check(key.isPressed) { "previous gesture's queued reset cleared the third active press" }
            dispatch(key, MotionEvent.ACTION_UP, activeDown)
        }
        instrumentation.waitForIdleSync()
        check(clicks.get() == 3) { "three valid gestures must produce exactly three clicks; got ${clicks.get()}" }
    }

    private fun interleave(instrumentation: Instrumentation, activity: Activity, host: FrameLayout) {
        withKey(instrumentation, activity, host) { first, firstClicks ->
            withKey(instrumentation, activity, host) { second, secondClicks ->
                var lastDown = 0L
                onMain(instrumentation) {
                    val a = down(first)
                    val b = down(second)
                    dispatch(first, MotionEvent.ACTION_UP, a)
                    dispatch(second, MotionEvent.ACTION_UP, b)
                    lastDown = down(first)
                }
                instrumentation.waitForIdleSync()
                onMain(instrumentation) {
                    check(firstClicks.get() == 1 && secondClicks.get() == 1)
                    check(first.isPressed) { "another key's completed gesture cancelled the new press" }
                    dispatch(first, MotionEvent.ACTION_UP, lastDown)
                }
                instrumentation.waitForIdleSync()
                check(firstClicks.get() == 2 && secondClicks.get() == 1)
            }
        }
    }

    private fun nonFocusable(instrumentation: Instrumentation, activity: Activity) {
        val clicks = AtomicInteger()
        lateinit var key: FrameLayout
        var popup: PopupWindow? = null
        try {
            onMain(instrumentation) {
                key = makeKey(activity, clicks)
                popup = PopupWindow(key, 160, 160, false).apply {
                    isOutsideTouchable = false
                    showAtLocation(activity.window.decorView, Gravity.TOP or Gravity.START, 0, 0)
                }
            }
            instrumentation.waitForIdleSync()
            onMain(instrumentation) {
                check(key.isAttachedToWindow && key.isShown && key.windowVisibility == View.VISIBLE)
                check(popup?.isFocusable == false && !key.hasWindowFocus()) {
                    "fixture must be an attached visible NOT_FOCUSABLE window, not merely an unfocusable child"
                }
            }
            rapidThree(instrumentation, key, clicks)
        } finally {
            onMain(instrumentation) { popup?.dismiss() }
            instrumentation.waitForIdleSync()
        }
    }

    private fun ordinaryCancellation(
        instrumentation: Instrumentation, activity: Activity, host: FrameLayout, cancellation: Cancellation,
    ) {
        withKey(instrumentation, activity, host) { key, clicks ->
            val cancels = AtomicInteger()
            val longClicks = AtomicInteger()
            var started = 0L
            onMain(instrumentation) {
                key.setOnTouchListener { _, event ->
                    if (event.actionMasked == MotionEvent.ACTION_CANCEL) cancels.incrementAndGet()
                    false
                }
                key.setOnLongClickListener { longClicks.incrementAndGet(); true }
                started = down(key)
                cancel(key, cancellation, started)
            }
            instrumentation.waitForIdleSync()
            onMain(instrumentation) {
                check(!key.isPressed) { "lifecycle cancellation must clear pressed" }
                restore(key, host, cancellation)
            }
            instrumentation.waitForIdleSync()
            onMain(instrumentation) { dispatch(key, MotionEvent.ACTION_UP, started) }
            instrumentation.waitForIdleSync()
            check(cancels.get() == 1) { "cancellation must reach the existing listener exactly once; got ${cancels.get()}" }
            check(clicks.get() == 0) { "a stale UP after cancellation must not click" }
            if (cancellation == Cancellation.PENDING_INPUT) {
                SystemClock.sleep(ViewConfiguration.getLongPressTimeout().toLong() + 120L)
                check(longClicks.get() == 0) { "pending-input cancellation left a long press queued" }
            }
            tap(instrumentation, key)
            check(clicks.get() == 1) { "the next valid gesture must recover after ${cancellation.name}" }
        }
    }

    private fun longClick(
        instrumentation: Instrumentation, activity: Activity, host: FrameLayout, consumes: Boolean,
    ) {
        withKey(instrumentation, activity, host) { key, clicks ->
            val longClicks = AtomicInteger()
            val callback = CountDownLatch(1)
            var started = 0L
            onMain(instrumentation) {
                key.setOnLongClickListener {
                    longClicks.incrementAndGet()
                    callback.countDown()
                    consumes
                }
                started = down(key)
            }
            check(callback.await(ViewConfiguration.getLongPressTimeout().toLong() + 2_000L, TimeUnit.MILLISECONDS)) {
                "a real framework long-press callback did not run"
            }
            onMain(instrumentation) { dispatch(key, MotionEvent.ACTION_UP, started) }
            instrumentation.waitForIdleSync()
            check(longClicks.get() == 1) { "one held gesture must long-click exactly once" }
            check(clicks.get() == if (consumes) 0 else 1) {
                "release click must follow the framework long-click consumed result; got ${clicks.get()}"
            }
        }
    }

    private fun productListenerCancellation(
        instrumentation: Instrumentation, activity: Activity, host: FrameLayout,
        cancellation: Cancellation, repeat: Boolean,
    ) {
        val actions = AtomicInteger()
        var ime: ImeView? = null
        lateinit var key: FrameLayout
        lateinit var keyParent: ViewGroup
        var keyReady = false
        var started = 0L
        val expected = if (repeat) SoftKey.Backspace else SoftKey.Space
        try {
            ime = attachIme(instrumentation, activity, host) { if (it == expected) actions.incrementAndGet() }
            onMain(instrumentation) {
                key = find(ime!!, if (repeat) "key:backspace" else "key:space") as FrameLayout
                keyReady = true
                keyParent = key.parent as ViewGroup
                check(key is KeyFrame && key.isAttachedToWindow && key.width > 0 && key.height > 0)
                started = down(key)
                check(actions.get() == if (repeat) 1 else 0) { "unexpected initial key action count" }
                cancel(key, cancellation, started)
            }
            // Repeat is scheduled at 400ms. A cancelled listener must not fire that work.
            if (repeat) SystemClock.sleep(500L)
            instrumentation.waitForIdleSync()
            onMain(instrumentation) {
                check(actions.get() == if (repeat) 1 else 0) { "cancelled custom listener emitted an action" }
                check(!key.isPressed)
                restore(key, keyParent, cancellation)
            }
            instrumentation.waitForIdleSync()
            onMain(instrumentation) { dispatch(key, MotionEvent.ACTION_UP, started) }
            instrumentation.waitForIdleSync()
            check(actions.get() == if (repeat) 1 else 0) { "stale UP emitted a custom key action" }
            if (repeat) {
                var nextDown = 0L
                onMain(instrumentation) { nextDown = down(key) }
                SystemClock.sleep(500L)
                onMain(instrumentation) {
                    check(actions.get() >= 3) { "fresh backspace hold must resume repeating" }
                    dispatch(key, MotionEvent.ACTION_UP, nextDown)
                }
                instrumentation.waitForIdleSync()
                val stopped = actions.get()
                SystemClock.sleep(150L)
                check(actions.get() == stopped) { "release did not stop backspace repeat" }
            } else {
                tap(instrumentation, key)
                check(actions.get() == 1) { "fresh space tap must recover exactly once" }
            }
        } finally {
            onMain(instrumentation) {
                if (keyReady) cancelFixture(key)
                ime?.let(host::removeView)
            }
            instrumentation.waitForIdleSync()
        }
    }

    private fun reentrantRepeatCancellation(
        instrumentation: Instrumentation, activity: Activity, host: FrameLayout,
    ) {
        val actions = AtomicInteger()
        var ime: ImeView? = null
        lateinit var key: FrameLayout
        var keyReady = false
        var cancelNext = true
        var started = 0L
        try {
            ime = attachIme(instrumentation, activity, host) { softKey ->
                if (softKey == SoftKey.Backspace) {
                    actions.incrementAndGet()
                    if (cancelNext) {
                        cancelNext = false
                        key.cancelPendingInputEvents()
                    }
                }
            }
            onMain(instrumentation) {
                key = find(ime!!, "key:backspace") as FrameLayout
                keyReady = true
                check(key is KeyFrame && key.isAttachedToWindow)
                started = down(key)
                check(actions.get() == 1 && !key.isPressed) {
                    "the synchronous action must cancel the active backspace gesture"
                }
            }
            SystemClock.sleep(500L)
            instrumentation.waitForIdleSync()
            check(actions.get() == 1) {
                "a repeat was posted after synchronous pending-input cancellation; got ${actions.get()} actions"
            }
            onMain(instrumentation) { dispatch(key, MotionEvent.ACTION_UP, started) }
            instrumentation.waitForIdleSync()
            check(actions.get() == 1) { "the cancelled backspace UP must not restart repeating" }
            var nextDown = 0L
            onMain(instrumentation) { nextDown = down(key) }
            SystemClock.sleep(500L)
            onMain(instrumentation) {
                check(actions.get() >= 3) { "a fresh gesture must recover after reentrant cancellation" }
                dispatch(key, MotionEvent.ACTION_UP, nextDown)
            }
            instrumentation.waitForIdleSync()
            val stopped = actions.get()
            SystemClock.sleep(150L)
            check(actions.get() == stopped) { "fresh backspace release did not stop repeat" }
        } finally {
            onMain(instrumentation) {
                if (keyReady) cancelFixture(key)
                ime?.let(host::removeView)
            }
            instrumentation.waitForIdleSync()
        }
    }

    private fun attachIme(
        instrumentation: Instrumentation, activity: Activity, host: FrameLayout,
        onAction: (SoftKey) -> Unit,
    ): ImeView {
        lateinit var created: ImeView
        onMain(instrumentation) {
            created = ImeView(activity, object : ImeActions {
                override fun onSoftKey(key: SoftKey) = onAction(key)
                override fun onCandidateTap(index: Int) = Unit
                override fun onOpenSettings() = Unit
                override fun onVoice() = Unit
                override fun onPunctuation(text: String) = Unit
                override fun onLanguage(language: Language) = Unit
                override fun onHide() = Unit
            }, AndroidDoctorController.get(activity))
            created.applySettings(KeyboardSettings(keyPreview = false))
            created.render(UiState(InputMode.CHINESE, "", emptyList(), 0, null, true, false,
                Language.TRADITIONAL, listOf(Language.TRADITIONAL), null, null, false,
                ZhuyinStage.INACTIVE, "", true, false))
            host.addView(created, FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM,
            ))
        }
        instrumentation.waitForIdleSync()
        return created
    }

    private fun cancel(key: FrameLayout, kind: Cancellation, started: Long) {
        when (kind) {
            Cancellation.EVENT -> dispatch(key, MotionEvent.ACTION_CANCEL, started)
            Cancellation.DISABLED -> key.isEnabled = false
            Cancellation.FOCUS -> key.onWindowFocusChanged(false)
            Cancellation.VIEW_HIDDEN -> key.visibility = View.INVISIBLE
            Cancellation.PARENT_HIDDEN -> (key.parent as View).visibility = View.INVISIBLE
            Cancellation.WINDOW_HIDDEN -> key.dispatchWindowVisibilityChanged(View.INVISIBLE)
            Cancellation.DETACHED -> (key.parent as ViewGroup).removeView(key)
            Cancellation.TEMPORARY_DETACH -> key.dispatchStartTemporaryDetach()
            Cancellation.PENDING_INPUT -> key.cancelPendingInputEvents()
        }
    }

    private fun restore(key: FrameLayout, parent: ViewGroup, kind: Cancellation) {
        when (kind) {
            Cancellation.DISABLED -> key.isEnabled = true
            Cancellation.FOCUS -> key.onWindowFocusChanged(true)
            Cancellation.VIEW_HIDDEN -> key.visibility = View.VISIBLE
            Cancellation.PARENT_HIDDEN -> parent.visibility = View.VISIBLE
            Cancellation.WINDOW_HIDDEN -> key.dispatchWindowVisibilityChanged(View.VISIBLE)
            Cancellation.DETACHED -> parent.addView(key)
            Cancellation.TEMPORARY_DETACH -> key.dispatchFinishTemporaryDetach()
            Cancellation.EVENT, Cancellation.PENDING_INPUT -> Unit
        }
    }

    private fun withKey(
        instrumentation: Instrumentation, activity: Activity, host: FrameLayout,
        action: (FrameLayout, AtomicInteger) -> Unit,
    ) {
        val clicks = AtomicInteger()
        var key: FrameLayout? = null
        try {
            onMain(instrumentation) {
                val created = makeKey(activity, clicks)
                key = created
                host.addView(created, FrameLayout.LayoutParams(160, 160))
            }
            instrumentation.waitForIdleSync()
            val created = key!!
            onMain(instrumentation) { check(created.isAttachedToWindow && created.width > 0 && created.height > 0) }
            action(created, clicks)
        } finally {
            onMain(instrumentation) { key?.let(host::removeView) }
            instrumentation.waitForIdleSync()
        }
    }

    private fun makeKey(activity: Activity, clicks: AtomicInteger): FrameLayout =
        TouchDiagnostics.keyFrame(activity, "rapid-lifecycle").apply {
            isClickable = true
            isFocusable = false
            isFocusableInTouchMode = false
            setOnClickListener { clicks.incrementAndGet() }
        }

    private fun find(view: View, description: String): View? {
        if (view.contentDescription == description) return view
        if (view is ViewGroup) for (index in 0 until view.childCount) {
            find(view.getChildAt(index), description)?.let { return it }
        }
        return null
    }

    private fun tap(instrumentation: Instrumentation, key: FrameLayout) {
        onMain(instrumentation) { val started = down(key); dispatch(key, MotionEvent.ACTION_UP, started) }
        instrumentation.waitForIdleSync()
    }

    /** Explicit cleanup also stops a broken listener's repeat after the expected RED assertion. */
    private fun cancelFixture(key: FrameLayout) {
        key.isEnabled = true
        dispatch(key, MotionEvent.ACTION_CANCEL, SystemClock.uptimeMillis())
    }

    private fun down(key: FrameLayout): Long = SystemClock.uptimeMillis().also {
        dispatch(key, MotionEvent.ACTION_DOWN, it)
    }

    private fun onMain(instrumentation: Instrumentation, action: () -> Unit) {
        var failure: Throwable? = null
        instrumentation.runOnMainSync {
            try { action() } catch (caught: Throwable) { failure = caught }
        }
        failure?.let { throw it }
    }

    private fun dispatch(
        key: FrameLayout, action: Int, downTime: Long,
        x: Float = key.width / 2f, y: Float = key.height / 2f,
    ) {
        val event = MotionEvent.obtain(downTime, maxOf(downTime, SystemClock.uptimeMillis()), action, x, y, 0)
        try { check(key.dispatchTouchEvent(event)) { "key did not handle action $action" } }
        finally { event.recycle() }
    }
}
