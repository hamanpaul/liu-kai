package com.hamanpaul.liukai.doctor

/** 只有大小或保留時間變動的狀態，每 [intervalNs] 最多通知一次；其餘變動立即通知。 */
internal class DoctorStatusThrottle(private val intervalNs: Long) {
    private var sent: DoctorRuntimeStatus? = null
    private var sentNs = 0L

    /** 有變動還沒通知時，最晚要再呼叫 [shouldSend] 的時刻；否則為 Long.MAX_VALUE。 */
    var deadlineNs = Long.MAX_VALUE
        private set

    fun shouldSend(status: DoctorRuntimeStatus, force: Boolean, nowNs: Long): Boolean {
        val dueNs = sentNs + intervalNs
        if (!force && nowNs < dueNs && status.withoutRetention() == sent?.withoutRetention()) {
            deadlineNs = if (status == sent) Long.MAX_VALUE else dueNs
            return false
        }
        sent = status
        sentNs = nowNs
        deadlineNs = Long.MAX_VALUE
        return true
    }

    private fun DoctorRuntimeStatus.withoutRetention() =
        copy(rawBytes = 0L, tempBytes = 0L, oldestRetainedMs = null, newestRetainedMs = null)
}
