package com.hamanpaul.liukai.ime

import android.content.Context
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout

/** Keeps a previous release's queued visual reset from cancelling a newer key press. */
internal open class KeyFrame(context: Context) : FrameLayout(context) {
    private var activeTouch = false
    private var dispatchingTouch = false
    private var downTime = 0L
    private var lastX = 0f
    private var lastY = 0f

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        val action = event.actionMasked
        when (action) {
            MotionEvent.ACTION_DOWN -> {
                activeTouch = isEnabled
                downTime = event.downTime
            }
            MotionEvent.ACTION_UP -> {
                // A lifecycle cancellation also invalidates listeners which handle UP themselves.
                if (!activeTouch) return isClickable || isLongClickable
                activeTouch = false
            }
            MotionEvent.ACTION_CANCEL -> activeTouch = false
        }
        lastX = event.x
        lastY = event.y
        val previousDispatch = dispatchingTouch
        dispatchingTouch = true
        return try {
            super.dispatchTouchEvent(event)
        } finally {
            dispatchingTouch = previousDispatch
        }
    }

    override fun setPressed(pressed: Boolean) {
        // Lifecycle callbacks invalidate activeTouch before delegating to View.
        if (!pressed && activeTouch && !dispatchingTouch) return
        super.setPressed(pressed)
    }

    private fun cancelActiveTouch() {
        if (!activeTouch) return
        activeTouch = false
        // Deliver real cancellation to preview, space and repeat listeners as well as View.
        val cancel = MotionEvent.obtain(downTime, SystemClock.uptimeMillis(), MotionEvent.ACTION_CANCEL, lastX, lastY, 0)
        val previousDispatch = dispatchingTouch
        dispatchingTouch = true
        try {
            super.dispatchTouchEvent(cancel)
            super.setPressed(false)
        } finally {
            dispatchingTouch = previousDispatch
            cancel.recycle()
        }
    }

    override fun setEnabled(enabled: Boolean) {
        if (!enabled) cancelActiveTouch()
        super.setEnabled(enabled)
    }

    override fun onWindowFocusChanged(hasWindowFocus: Boolean) {
        if (!hasWindowFocus) cancelActiveTouch()
        super.onWindowFocusChanged(hasWindowFocus)
    }

    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        if (visibility != View.VISIBLE) cancelActiveTouch()
        super.onVisibilityChanged(changedView, visibility)
    }

    override fun onWindowVisibilityChanged(visibility: Int) {
        if (visibility != View.VISIBLE) cancelActiveTouch()
        super.onWindowVisibilityChanged(visibility)
    }

    override fun onDetachedFromWindow() {
        cancelActiveTouch()
        super.onDetachedFromWindow()
    }

    override fun onStartTemporaryDetach() {
        cancelActiveTouch()
        super.onStartTemporaryDetach()
    }

    override fun onCancelPendingInputEvents() {
        cancelActiveTouch()
        super.onCancelPendingInputEvents()
    }
}
