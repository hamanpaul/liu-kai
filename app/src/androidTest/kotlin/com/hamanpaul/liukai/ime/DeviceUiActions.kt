package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityServiceInfo
import android.app.ActivityManager
import android.app.Instrumentation
import android.os.Build
import android.os.Bundle
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.util.Log
import android.view.accessibility.AccessibilityNodeInfo
import android.view.accessibility.AccessibilityWindowInfo

/**
 * 裝置測試共用的畫面操作。鍵盤重繪、清單重新載入和視窗轉場都會讓先前找到的節點失效，
 * 所以尋找與操作要在同一次嘗試裡完成；節點被拒絕就重新取得同一個目標再操作。
 */
internal object DeviceUiActions {
    private const val TIMEOUT_MS = 10_000L

    /** 選檔畫面是系統程式，主機負載高時單次停頓就可能超過 5 秒。 */
    const val PICKER_TIMEOUT_MS = 30_000L

    /** 系統等待目標視窗回應的上限；逾時也回傳 false。 */
    private const val RESPONSE_TIMEOUT_MS = 5_000L
    private const val MAX_STALLS = 3
    private const val DRAWER_ROOT = "android:id/title"
    private const val TAG = "DeviceUiActions"
    private val stalledWindow = Regex("Application Not Responding: ([\\w.:]+)")

    fun nodes(node: AccessibilityNodeInfo): List<AccessibilityNodeInfo> =
        listOf(node) + (0 until node.childCount).mapNotNull(node::getChild).flatMap(::nodes)

    fun pickerRoot(inst: Instrumentation): AccessibilityNodeInfo? =
        inst.uiAutomation.rootInActiveWindow?.takeIf { it.packageName?.toString()?.endsWith(".documentsui") == true }

    /** 等到條件成立；被別的程式「沒有回應」的提示蓋住時，先關掉提示再重新計時。 */
    fun await(
        inst: Instrumentation,
        timeoutMs: Long = TIMEOUT_MS,
        pollMs: Long = 50L,
        condition: () -> Boolean,
    ): Boolean {
        var started = SystemClock.uptimeMillis()
        var stalls = 0
        while (SystemClock.uptimeMillis() - started < timeoutMs) {
            if (condition()) return true
            if (stalls < MAX_STALLS && SystemClock.uptimeMillis() - started >= 1_000L && dismissStalledApp(inst)) {
                stalls += 1
                started = SystemClock.uptimeMillis()
            }
            SystemClock.sleep(pollMs)
        }
        return false
    }

    /**
     * 別的程式停頓超過 5 秒，系統會跳出「沒有回應」並一直蓋在測試畫面上，程式恢復後也不會自己消失。
     * 替它選「等待」；LiuKai 自己沒有回應就是錯誤，提示要留著讓測試失敗。
     */
    fun dismissStalledApp(inst: Instrumentation): Boolean {
        val root = inst.uiAutomation.rootInActiveWindow?.takeIf { it.packageName?.toString() == "android" } ?: return false
        val wait = root.findAccessibilityNodeInfosByViewId("android:id/aerr_wait").firstOrNull() ?: return false
        val windows = ParcelFileDescriptor.AutoCloseInputStream(
            inst.uiAutomation.executeShellCommand("dumpsys window windows"),
        ).bufferedReader().use { it.readText() }
        val stalled = stalledWindow.findAll(windows).map { it.groupValues[1] }.toSet()
        if (stalled.isEmpty() || stalled.any { it.startsWith(inst.targetContext.packageName) }) return false
        Log.w(TAG, "stalled=$stalled")
        return wait.performAction(AccessibilityNodeInfo.ACTION_CLICK)
    }

    fun click(
        inst: Instrumentation,
        label: String,
        timeoutMs: Long = TIMEOUT_MS,
        find: () -> AccessibilityNodeInfo?,
    ) = perform(inst, label, AccessibilityNodeInfo.ACTION_CLICK, null, timeoutMs, find)

    fun setText(
        inst: Instrumentation,
        label: String,
        text: String,
        timeoutMs: Long = TIMEOUT_MS,
        find: () -> AccessibilityNodeInfo?,
    ) {
        val arguments = Bundle().apply {
            putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text)
        }
        perform(inst, label, AccessibilityNodeInfo.ACTION_SET_TEXT, arguments, timeoutMs, find)
    }

    /** 動作只送出一次：被拒絕代表沒有執行，才會重試。 */
    private fun perform(
        inst: Instrumentation,
        label: String,
        action: Int,
        arguments: Bundle?,
        timeoutMs: Long,
        find: () -> AccessibilityNodeInfo?,
    ) {
        var rejected = 0
        val performed = await(inst, timeoutMs) {
            val target = find() ?: return@await false
            val started = SystemClock.uptimeMillis()
            if (target.performAction(action, arguments)) return@await true
            if (SystemClock.uptimeMillis() - started >= RESPONSE_TIMEOUT_MS) {
                // 視窗停頓時動作可能稍後才執行，不能再送一次；有沒有成效由呼叫端接著等的條件判斷。
                if (target.packageName?.toString() == inst.targetContext.packageName) {
                    throw AssertionError("$label: LiuKai window did not answer")
                }
                Log.w(TAG, "unanswered target=$label")
                return@await true
            }
            rejected += 1
            // 留下紀錄：重新取得節點不該是看不見的。
            Log.w(TAG, "rejected=$rejected target=$label")
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) inst.uiAutomation.clearCache()
            false
        }
        if (!performed) throw AssertionError("$label: rejected=$rejected before timeout")
    }

    /**
     * 用返回鍵關閉選檔畫面。返回可能只收起鍵盤、側欄或退回上層資料夾，所以可能要按好幾次；
     * 但畫面還沒有反應就再按，會在選檔畫面關閉後多出一次返回，把底下的設定頁也關掉。
     */
    fun closePicker(inst: Instrumentation) {
        val automation = inst.uiAutomation
        val flags = automation.serviceInfo.flags
        fun useFlags(value: Int) { automation.serviceInfo = automation.serviceInfo.apply { this.flags = value } }
        useFlags(flags or AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS or AccessibilityServiceInfo.FLAG_REPORT_VIEW_IDS)
        try { pressBackUntilClosed(inst) } finally { useFlags(flags) }
    }

    private fun pressBackUntilClosed(inst: Instrumentation) {
        var deadline = SystemClock.uptimeMillis() + PICKER_TIMEOUT_MS
        var stalls = 0
        var seen: Any? = null
        var pressed: Any? = null
        var presses = 0
        while (SystemClock.uptimeMillis() < deadline) {
            if (!ownsPickerTask(inst)) {
                val active = inst.uiAutomation.rootInActiveWindow?.packageName?.toString()
                if (active == inst.targetContext.packageName) return
            } else {
                val current = pickerState(inst)
                if (current != null && current == seen && current != pressed) {
                    check(inst.uiAutomation.performGlobalAction(AccessibilityService.GLOBAL_ACTION_BACK)) {
                        "picker back was rejected"
                    }
                    pressed = current
                    presses += 1
                }
                seen = current
                if (current == null && stalls < MAX_STALLS && dismissStalledApp(inst)) {
                    stalls += 1
                    deadline = SystemClock.uptimeMillis() + PICKER_TIMEOUT_MS
                }
            }
            SystemClock.sleep(150)
        }
        throw AssertionError("picker did not return to its caller: presses=$presses state=$seen")
    }

    /** 選檔畫面疊在自己的工作上；查系統的工作狀態，選檔畫面一結束就看得到，不必等視窗更新。 */
    private fun ownsPickerTask(inst: Instrumentation): Boolean =
        inst.targetContext.getSystemService(ActivityManager::class.java).appTasks
            .any { it.taskInfo.topActivity?.packageName?.endsWith(".documentsui") == true }

    /** 返回鍵會改變的部分：鍵盤、側欄與資料夾層數；選檔視窗還沒取得焦點時是 null。 */
    private fun pickerState(inst: Instrumentation): List<Any>? {
        val windows = inst.uiAutomation.windows
        val root = windows.firstOrNull { it.isFocused }?.root ?: return null
        if (root.packageName?.toString()?.endsWith(".documentsui") != true) return null
        val visible = nodes(root).filter { it.isVisibleToUser }
        return listOf(
            windows.any { it.type == AccessibilityWindowInfo.TYPE_INPUT_METHOD },
            visible.any { it.text?.toString() == Build.MODEL && it.viewIdResourceName == DRAWER_ROOT },
            visible.count { it.viewIdResourceName?.endsWith(":id/breadcrumb_text") == true },
        )
    }
}
