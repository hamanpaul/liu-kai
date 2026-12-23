package com.hamanpaul.liukai.doctor

import java.util.concurrent.locks.LockSupport

/**
 * 寫入執行緒沒有工作時停住，直到被喚醒或下一個期限。
 *
 * 喚醒端先發布工作再讀 [parked]；寫入端先設 [parked] 再看工作。四步都是 volatile，
 * 所以要嘛寫入端看到工作，要嘛喚醒端看到它停住，不會兩邊都錯過。
 */
internal class DoctorWriterPark(private val clockNs: () -> Long) {
    @Volatile private var parked: Thread? = null

    /** 寫入端沒有停住時只讀一個欄位。 */
    fun wake() = LockSupport.unpark(parked)

    /** 沒有工作才停；[deadlineNs] 為 Long.MAX_VALUE 表示只等喚醒。醒來不代表有工作，呼叫端要重新檢查。 */
    fun await(queued: () -> Long, deadlineNs: () -> Long) {
        parked = Thread.currentThread()
        if (queued() == 0L) {
            val deadline = deadlineNs()
            if (deadline == Long.MAX_VALUE) LockSupport.park(this)
            else LockSupport.parkNanos(this, minOf(deadline - clockNs(), RECHECK_NS))
        }
        parked = null
    }

    companion object {
        /** 期限的時鐘包含裝置睡眠，停住的時間不包含；較遠的期限要定時對時。 */
        private const val RECHECK_NS = 60_000_000_000L
    }
}
