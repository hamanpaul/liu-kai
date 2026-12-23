package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.AccessibilityServiceInfo
import android.app.ActivityManager
import android.app.Instrumentation
import android.os.Build
import android.os.Bundle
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

    /** 系統等待目標視窗回應的上限；逾時也回傳 false，但動作可能已經執行，不能再做一次。 */
    private const val RESPONSE_TIMEOUT_MS = 5_000L
    private const val DRAWER_ROOT = "android:id/title"

    fun nodes(node: AccessibilityNodeInfo): List<AccessibilityNodeInfo> =
        listOf(node) + (0 until node.childCount).mapNotNull(node::getChild).flatMap(::nodes)

    fun click(inst: Instrumentation, label: String, find: () -> AccessibilityNodeInfo?) =
        perform(inst, label, AccessibilityNodeInfo.ACTION_CLICK, null, find)

    fun setText(inst: Instrumentation, label: String, text: String, find: () -> AccessibilityNodeInfo?) {
        val arguments = Bundle().apply {
            putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text)
        }
        perform(inst, label, AccessibilityNodeInfo.ACTION_SET_TEXT, arguments, find)
    }

    /** 動作只會成功一次：被拒絕代表沒有執行，才會重試。 */
    private fun perform(
        inst: Instrumentation,
        label: String,
        action: Int,
        arguments: Bundle?,
        find: () -> AccessibilityNodeInfo?,
    ) {
        val deadline = SystemClock.uptimeMillis() + TIMEOUT_MS
        var rejected = 0
        while (SystemClock.uptimeMillis() < deadline) {
            val target = find()
            if (target != null) {
                val started = SystemClock.uptimeMillis()
                if (target.performAction(action, arguments)) return
                if (SystemClock.uptimeMillis() - started >= RESPONSE_TIMEOUT_MS) {
                    throw AssertionError("$label: target window did not answer; refusing to repeat the action")
                }
                rejected += 1
                // 留下紀錄：重新取得節點不該是看不見的。
                Log.w("DeviceUiActions", "rejected=$rejected target=$label")
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) inst.uiAutomation.clearCache()
            }
            SystemClock.sleep(50)
        }
        throw AssertionError("$label: rejected=$rejected before timeout")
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
        val deadline = SystemClock.uptimeMillis() + 3 * TIMEOUT_MS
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
