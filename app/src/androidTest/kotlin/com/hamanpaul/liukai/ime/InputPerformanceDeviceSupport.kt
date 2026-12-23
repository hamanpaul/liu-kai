package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.app.UiAutomation
import android.os.Build
import android.view.accessibility.AccessibilityNodeInfo
import android.view.inspector.WindowInspector
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * 讓寫入執行緒停在一個命令裡時執行 [input]，結束後才放行排空。輸入路徑記錄樣本時不等鎖：寫入執行緒正好在取走樣本，
 * 就直接捨棄並計數。要求樣本齊全的步驟先讓寫入執行緒停住，就不會搶鎖；[input] 裡不可等寫入執行緒，
 * 結束前要等到最後一筆樣本已記錄。
 */
internal fun <T> whileWriterWaits(inst: Instrumentation, doctor: AndroidDoctorController, input: () -> T): T {
    val entered = CountDownLatch(1)
    val release = CountDownLatch(1)
    val hold = {
        entered.countDown()
        release.await(60L, TimeUnit.SECONDS)
        Unit
    }
    // 讀計數也要取得記錄器的鎖：在唯一會記錄的主執行緒上讀，才不會反過來與記錄搶鎖。
    fun contended() = inst.onMain { doctor.performance.snapshot().contendedDropped }
    AndroidDoctorController::class.java.getDeclaredMethod("enqueue", Function0::class.java)
        .apply { isAccessible = true }.invoke(doctor, hold)
    try {
        check(entered.await(10L, TimeUnit.SECONDS)) { "performance writer did not reach the hold" }
        val before = contended()
        val result = input()
        val after = contended()
        check(after == before) { "samples were lost to contention while the writer waited: $before -> $after" }
        return result
    } finally {
        release.countDown()
    }
}

internal fun <T> Instrumentation.onMain(action: () -> T): T {
    var result: Result<T>? = null
    runOnMainSync { result = runCatching(action) }
    return checkNotNull(result).getOrThrow()
}

/** 輸入法畫面沒有待排版或待繪製的內容；候選列的繪製樣本與繪製在同一個主執行緒回合記錄，所以這時已經記好。 */
internal fun Instrumentation.imeDrawn(): Boolean = onMain {
    val ime = WindowInspector.getGlobalWindowViews().flatMap(DoctorExportRetryDeviceProbe::views)
        .filterIsInstance<ImeView>().single { it.context is LiuKaiImeService }
    !ime.isLayoutRequested && !ime.isDirty
}

/**
 * 找畫面上看得到的節點，一律重新向各視窗查詢。鍵盤剛出現時，輸入法視窗會短暫蓋滿整個畫面，這時查不到測試欄位；
 * 無障礙用戶端又會快取視窗與節點，所以每次都先清掉快取，不沿用那時的內容。
 */
internal fun UiAutomation.findFresh(description: String): AccessibilityNodeInfo? {
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) clearCache()
    fun tree(node: AccessibilityNodeInfo): List<AccessibilityNodeInfo> =
        listOf(node) + (0 until node.childCount).mapNotNull(node::getChild).flatMap(::tree)
    return windows.flatMap { window -> window.root?.let(::tree) ?: emptyList() }
        .firstOrNull { it.isVisibleToUser && it.contentDescription?.toString() == description }
        ?.takeIf { it.refresh() } // API 34 之前沒有 clearCache，至少讓找到的節點是最新的。
}
