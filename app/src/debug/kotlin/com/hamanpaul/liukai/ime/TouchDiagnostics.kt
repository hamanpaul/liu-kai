package com.hamanpaul.liukai.ime

import android.content.Context
import android.os.SystemClock
import android.util.Log
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout

/** Debug-build-only touch trace. It deliberately records key ids and geometry, never composing text. */
internal object TouchDiagnostics {
    private var lastDispatchEventTimeMs = 0L

    private fun log(message: String) {
        Log.d("LiuKaiTouch", "phase=$message")
    }

    private fun MotionEvent.name() = MotionEvent.actionToString(actionMasked)

    private fun MotionEvent.pointers(describe: (Int) -> String) =
        (0 until pointerCount).joinToString(";") { "id=${getPointerId(it)}${describe(it)}" }

    fun startDispatch(): Long = SystemClock.elapsedRealtimeNanos()

    private fun elapsedMs(startedNs: Long) = (SystemClock.elapsedRealtimeNanos() - startedNs) / 1_000_000.0

    fun dispatchEvent(event: MotionEvent, root: View, keyboard: View, keys: Map<String, View>) {
        val now = SystemClock.uptimeMillis()
        lastDispatchEventTimeMs = event.eventTime
        val keyboardBounds = Bounds(keyboard)
        val pointers = event.pointers {
            val rawX = event.getRawX(it)
            val rawY = event.getRawY(it)
            " local=(${event.getX(it)},${event.getY(it)}) raw=($rawX,$rawY) " +
                "visual${hit(rawX, rawY, keyboardBounds, keys)}"
        }
        log(
            "dispatch action=${event.name()} actionIndex=${event.actionIndex} " +
                "eventTimeMs=${event.eventTime} uptimeMs=$now eventAgeMs=${now - event.eventTime} " +
                "pointerCount=${event.pointerCount} window=${Bounds(root)} keyboard=$keyboardBounds " +
                "pointers=[$pointers]",
        )
    }

    fun endDispatch(event: MotionEvent, startedNs: Long, handled: Boolean) = log(
        "dispatch_result action=${event.name()} eventTimeMs=${event.eventTime} handled=$handled " +
            "dispatchMs=${elapsedMs(startedNs)}",
    )

    /** 記錄位置格轉送給按鍵的結果，並原樣回傳 [handled]。 */
    fun slotForward(
        key: String, slot: View, keyView: View, event: MotionEvent, startedNs: Long, handled: Boolean,
    ): Boolean {
        val elapsedMs = elapsedMs(startedNs)
        val pointers = event.pointers {
            " slotLocal=(${event.getX(it)},${event.getY(it)}) " +
                "keyLocal=(${event.getX(it) - keyView.left},${event.getY(it) - keyView.top}) " +
                "raw=(${event.getRawX(it)},${event.getRawY(it)})"
        }
        log(
            "slot_forward target=key:$key action=${event.name()} actionIndex=${event.actionIndex} " +
                "eventTimeMs=${event.eventTime} pointers=[$pointers] slot=${Bounds(slot)} key=${Bounds(keyView)} " +
                "handled=$handled slotDispatchMs=$elapsedMs",
        )
        return handled
    }

    /** 執行按鍵的點擊；留白的鍵不會有動作，丟出例外時記為沒有處理。 */
    inline fun keyAction(key: String, blank: Boolean, action: () -> Unit) {
        val startedNs = startDispatch()
        log(
            "click key=$key lastDispatchEventTimeMs=$lastDispatchEventTimeMs " +
                "uptimeMs=${SystemClock.uptimeMillis()} blank=$blank",
        )
        var handled = false
        try {
            action()
            handled = !blank
        } finally {
            log(
                "key_action key=$key lastDispatchEventTimeMs=$lastDispatchEventTimeMs blank=$blank handled=$handled " +
                    "actionMs=${elapsedMs(startedNs)}",
            )
        }
    }

    fun beginRebuild(layer: String, force: Boolean, touching: Boolean, pending: Boolean): Long {
        val startedNs = startDispatch()
        log(
            "rebuild_begin layer=$layer force=$force touching=$touching pending=$pending " +
                "uptimeMs=${SystemClock.uptimeMillis()}",
        )
        return startedNs
    }

    fun endRebuild(layer: String, startedNs: Long, keyCount: Int, pending: Boolean) = log(
        "rebuild_end layer=$layer keyCount=$keyCount pending=$pending rebuildMs=${elapsedMs(startedNs)} " +
            "uptimeMs=${SystemClock.uptimeMillis()}",
    )

    fun gesture(key: String, phase: String, detail: String) = log(
        "key_gesture key=$key gesture=$phase lastDispatchEventTimeMs=$lastDispatchEventTimeMs " +
            "uptimeMs=${SystemClock.uptimeMillis()} $detail",
    )

    fun candidateTap(index: Int, target: View, scroller: View) = log(
        "candidate_tap index=$index bounds=${Bounds(target)} scrollBounds=${Bounds(scroller)} " +
            "scrollX=${scroller.scrollX} canScrollLeft=${scroller.canScrollHorizontally(-1)} " +
            "canScrollRight=${scroller.canScrollHorizontally(1)} uptimeMs=${SystemClock.uptimeMillis()}",
    )

    fun keyFrame(context: Context, key: String): FrameLayout = TracedKeyFrame(context, key)

    fun describeCaller(stackTrace: Array<StackTraceElement>): String {
        if (stackTrace.size < 2) return "unknown"
        val caller = stackTrace[1]
        return caller.className + "." + caller.methodName
    }

    private class TracedKeyFrame(context: Context, private val key: String) : KeyFrame(context) {
        private var lastEvent = "action=NONE eventTimeMs=0 pointerIds=[]"
        private var activeTouch = false
        private var dispatchingTouch = false

        override fun dispatchTouchEvent(event: MotionEvent): Boolean {
            val action = event.actionMasked
            if (action == MotionEvent.ACTION_DOWN) activeTouch = true
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) activeTouch = false
            val previousDispatching = dispatchingTouch
            dispatchingTouch = true
            val pressedBefore = isPressed
            val ids = (0 until event.pointerCount).joinToString(";") { event.getPointerId(it).toString() }
            lastEvent = "action=${event.name()} eventTimeMs=${event.eventTime} pointerIds=[$ids]"
            val pointers = event.pointers { " local=(${event.getX(it)},${event.getY(it)})" }
            val handled = try {
                super.dispatchTouchEvent(event)
            } finally {
                dispatchingTouch = previousDispatching
            }
            log(
                "key_touch key=$key action=${event.name()} actionIndex=${event.actionIndex} " +
                    "eventTimeMs=${event.eventTime} uptimeMs=${SystemClock.uptimeMillis()} pointers=[$pointers] " +
                    "pressedBefore=$pressedBefore pressedAfter=$isPressed focusable=$isFocusable " +
                    "focusableInTouchMode=$isFocusableInTouchMode handled=$handled",
            )
            return handled
        }

        override fun setPressed(pressed: Boolean) {
            val before = isPressed
            val stale = !pressed && activeTouch && !dispatchingTouch
            val source = if (stale) describeCaller(Throwable().stackTrace) else "direct"
            super.setPressed(pressed)
            val after = isPressed
            if (before == after && pressed == after) return
            log(
                "key_pressed key=$key from=$before requested=$pressed to=$after $lastEvent source=$source " +
                    "uptimeMs=${SystemClock.uptimeMillis()}",
            )
        }
    }

    private fun hit(x: Float, y: Float, keyboard: Bounds, keys: Map<String, View>): String {
        val boxes = keys.mapValues { Bounds(it.value) }.entries
        val target = boxes.firstOrNull { it.value.contains(x, y) }
        if (target != null) return "Hit=key:${target.key} bounds=${target.value}"
        if (!keyboard.contains(x, y)) return "Hit=outside-keyboard bounds=$keyboard"

        val row = boxes.filter { it.value.top <= y && y < it.value.bottom }
        if (row.isEmpty()) return "Hit=keyboard-gap bounds=$keyboard"
        val left = row.minBy { it.value.left }
        val right = row.maxBy { it.value.right }
        if (x < left.value.left) return "Hit=screen-side-left bounds=${left.key}${left.value}"
        if (x >= right.value.right) return "Hit=screen-side-right bounds=${right.key}${right.value}"
        val before = row.filter { it.value.right <= x }.maxBy { it.value.right }
        val after = row.filter { it.value.left > x }.minBy { it.value.left }
        return "Hit=inner-key-gap bounds=${before.key}${before.value}|${after.key}${after.value}"
    }

    private class Bounds(view: View) {
        private val location = IntArray(2).also(view::getLocationOnScreen)
        val left = location[0]
        val top = location[1]
        val right = left + view.width
        val bottom = top + view.height

        fun contains(x: Float, y: Float) = x >= left && x < right && y >= top && y < bottom
        override fun toString() = "[$left,$top,$right,$bottom]"
    }
}
