package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.content.ContentProvider
import android.content.ContentResolver
import android.content.ContentValues
import android.content.Context
import android.content.ContextWrapper
import android.content.pm.ProviderInfo
import android.database.Cursor
import android.net.Uri
import android.os.Looper
import android.provider.DocumentsContract
import android.system.Os
import android.text.InputType
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorIoFaults
import com.hamanpaul.liukai.core.doctor.DoctorIoOperation
import com.hamanpaul.liukai.core.doctor.DoctorStore
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import com.hamanpaul.liukai.doctor.AndroidDoctorBuild
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorInputProducer
import com.hamanpaul.liukai.doctor.DoctorInstrumentation
import com.hamanpaul.liukai.doctor.DoctorLocalReportDraft
import com.hamanpaul.liukai.doctor.DoctorLocalReportOperation
import com.hamanpaul.liukai.doctor.DoctorPreparedExport
import com.hamanpaul.liukai.doctor.DoctorReportOperation
import com.hamanpaul.liukai.doctor.DoctorReportResult
import com.hamanpaul.liukai.doctor.DoctorRingJavaCaller
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorSafExportTarget
import com.hamanpaul.liukai.doctor.DoctorSpscRing
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.doctor.DoctorWriterCore
import com.hamanpaul.liukai.doctor.DoctorWriterPark
import com.hamanpaul.liukai.performance.InputPerformanceRecorder as Recorder
import com.hamanpaul.liukai.performance.InputPerformanceResources
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import java.util.concurrent.locks.ReentrantLock
import org.json.JSONObject

/**
 * 寫入端與主執行緒交錯時的保護。每個案例用自己的 controller 與快取目錄，在寫入端命令佇列與時鐘上安排順序，
 * 不靠等待時間碰運氣；使用者的診斷資料與同意狀態都不會碰到。
 */
internal object DoctorControllerRaceDeviceProbe {
    fun run(inst: Instrumentation): String {
        check(Looper.myLooper() != Looper.getMainLooper())
        var passed = 0
        fun case(name: String, prepare: (File) -> Unit = {}, action: (Rig) -> Unit) {
            val rig = Rig(inst, name, prepare)
            try {
                action(rig)
                rig.finish()
                passed++
            } catch (failure: Throwable) {
                throw AssertionError("Doctor Controller race case=$name: ${failure.message}", failure)
            } finally {
                rig.close()
            }
        }
        case("superseded-clear", action = ::supersededClear)
        case("late-resume-of-an-older-clear", action = ::lateResume)
        case("consent-revoked-before-resume", action = ::revokedBeforeResume)
        case("consent-revoked-behind-enable", action = ::revokedBehindEnable)
        case("storage-lost-while-clearing", action = ::storageLostWhileClearing)
        case("incomplete-record-clear", action = ::incompleteRecordClear)
        case("undeletable-report", action = ::undeletableReport)
        case("clear-intent-unavailable", action = ::clearIntentUnavailable)
        case("clear-during-enable", action = ::clearDuringEnable)
        case("status-behind-enable", action = ::statusBehindEnable)
        case("performance-recovery-fails-at-startup", { files ->
            // 上次離開時已經同意：啟動後不經啟用就會開始收集。
            val store = DoctorStore.open(File(files, "doctor").toPath(), AndroidDoctorBuild.metadata, HookClock(ArrayList()))
            check(store.enable() is DoctorStoreResult.Ok)
            File(files, "performance").writeText("x")
        }, ::startupRecoveryFailure)
        case("revoked-while-capture-starts", action = ::revokedWhileCaptureStarts)
        case("clear-requested-before-barrier", action = ::clearRequestedBeforeBarrier)
        case("revoked-under-main", action = ::revokedUnderMain)
        case("batch-taken-then-revoked", action = ::batchTakenThenRevoked)
        case("resource-only-batches", action = ::resourceOnlyBatches)
        case("live-producer-idle-barrier", action = ::liveProducerBarrier)
        case("local-report-handoff", action = ::localReportHandoff)
        case("pin-refused-by-clear", action = ::pinRefusedByClear)
        case("metrics-and-operation-context", action = ::metricsAndOperationContext)
        sharedInstance(inst)
        documentWithoutCursor(inst)
        return "Doctor Controller races verified: ${passed + 2} cases; ordered writer queue and clock hooks, not timing claims."
    }

    /** 第二次清除在第一次的復原之前提出：第一次不得恢復收集，也不得回報成功。 */
    private fun supersededClear(rig: Rig) {
        rig.enable()
        val epoch = rig.controller.status().epoch
        var gate = rig.gate()
        rig.main { rig.controller.clear(rig.subscription) }
        val requested = rig.controller.performanceStatus()
        check(requested.pendingClear && requested.writerStale && !requested.capturing) { "a queued clear is not visible yet" }
        rig.main {
            gate.open()
            rig.awaitParked()
            // 第一次清除已完成，復原還排在主執行緒；這時提出第二次。
            gate = rig.gate()
            rig.controller.clear(rig.subscription)
        }
        rig.main {
            gate.open()
            rig.awaitParked()
            check(rig.results.isEmpty()) { "the superseded clear must not answer before MAIN releases it" }
            // 兩份資料都清完、寫入端也閒著，但主執行緒還沒放行。
            check(rig.controller.performanceStatus().let { it.pendingClear && it.writerStale && it.failure == null })
        }
        val answers = List(2) { rig.next(DoctorUiOperation.CLEAR) }
        check(answers[0].failure == DoctorStoreFailure.CLEAR_INCOMPLETE && answers[1].success) { "answers=$answers" }
        rig.idle()
        check(rig.controller.status().epoch == epoch + 2L)
        rig.checkCollecting()
    }

    /** 較新的清除已放行之後，舊的復原才輪到：它仍不得代替新的清除恢復收集。 */
    private fun lateResume(rig: Rig) {
        rig.enable()
        val blocked = ConcurrentLinkedQueue<Any?>()
        rig.main {
            rig.controller.clear(rig.subscription)
            rig.awaitParked()
            val second = rig.gate()
            rig.controller.clear(rig.subscription)
            val third = rig.gate()
            rig.afterMain {
                // 佇列此時依序是：第二次清除、第三道閘門、第一次的復原。
                second.open()
                third.awaitEntered()
                rig.main {}
                check(!rig.requested().get()) { "the newer clear was not released first" }
                // 每個命令做完都會發布一次狀態：閘門、第一次的復原、第二次的復原。
                rig.clock.always("publish") { blocked += rig.get("performanceControlBlocked") }
                third.open()
            }
        }
        rig.joinBackground()
        val answers = List(2) { rig.next(DoctorUiOperation.CLEAR) }
        check(answers[0].failure == DoctorStoreFailure.CLEAR_INCOMPLETE && answers[1].success) { "answers=$answers" }
        rig.idle()
        rig.clock.disarm()
        check(blocked.take(3) == listOf(true, true, false)) { "the older resume lifted the barrier: $blocked" }
        rig.checkCollecting()
    }

    /** 啟用排在前面、撤回排在後面：先跑到的啟用不得解除撤回時設下的封鎖。 */
    private fun revokedBehindEnable(rig: Rig) {
        val first = rig.gate()
        rig.main { rig.controller.setEnabled(true, rig.subscription) }
        val second = rig.gate()
        rig.main { rig.controller.setEnabled(false, rig.subscription) }
        first.open()
        second.awaitEntered()
        val blocked = rig.get("performanceControlBlocked")
        second.open()
        check(blocked == true) { "an older enable lifted the revocation" }
        check(rig.next(DoctorUiOperation.ENABLE).success && rig.next(DoctorUiOperation.DISABLE).success)
        rig.idle()
        check(!rig.controller.status().enabled && !rig.controller.performanceCapturing)
    }

    private fun revokedBeforeResume(rig: Rig) {
        rig.enable()
        val first = rig.gate()
        rig.main { rig.controller.clear(rig.subscription) }
        val second = rig.gate()
        first.open()
        second.awaitEntered()
        rig.main {} // 放行清除，並把復原排進寫入端。
        rig.statuses.clear()
        rig.main { rig.controller.setEnabled(false, rig.subscription) }
        second.open()
        check(rig.next(DoctorUiOperation.CLEAR).success)
        check(rig.next(DoctorUiOperation.DISABLE).success)
        rig.idle()
        check(rig.statuses.isNotEmpty() && rig.statuses.none { it.collecting }) { "the resume reopened revoked consent" }
        check(!rig.controller.status().enabled)
    }

    private fun storageLostWhileClearing(rig: Rig) {
        rig.enable()
        val exports = File(rig.files, "doctor/temp")
        rig.clock.once("refreshRetention") {
            exports.deleteRecursively()
            exports.writeText("x")
        }
        rig.main {
            rig.controller.clear(rig.subscription)
            rig.awaitParked()
            // 復原之前儲存空間又能用了：收集曾經中斷，仍要由使用者重新啟用，不可自行恢復。
            check(!rig.clock.armed && exports.delete())
        }
        check(rig.next(DoctorUiOperation.CLEAR).success) { "both stores were cleared" }
        rig.settle()
        val status = rig.controller.status()
        check(status.enabled && status.interrupted && !status.collecting && !status.pendingClear) { "status=$status" }
        check(rig.get("performanceControlBlocked") == true && !rig.controller.performanceCapturing) {
            "capture resumed after an interruption"
        }
        rig.enable()
        rig.checkCollecting()
    }

    private fun incompleteRecordClear(rig: Rig) {
        rig.enable()
        rig.persistInput()
        val records = File(rig.files, "doctor/records")
        rig.withMode(records, 0x140) { // 0500：目錄可讀但不能刪除其中的檔案。
            rig.main { rig.controller.clear(rig.subscription) }
            check(rig.next(DoctorUiOperation.CLEAR).failure == DoctorStoreFailure.CLEAR_INCOMPLETE)
            rig.idle()
            val status = rig.controller.status()
            check(status.enabled && status.pendingClear && status.interrupted && !status.collecting) { "status=$status" }
            check(rig.controller.performanceStatus().pendingClear && !rig.controller.performanceCapturing)
            // 較舊的版本不會留下合併清除的意圖檔；只有診斷紀錄自己記著沒清完時，狀態仍要看得出來。
            rig.requested().set(false)
            rig.idle()
            check(rig.controller.status().pendingClear) { "an unfinished record clear is no longer visible" }
            rig.requested().set(true)
        }
        rig.clearAndResume()
    }

    private fun undeletableReport(rig: Rig) {
        rig.enable()
        rig.persistInput()
        val epoch = rig.controller.status().epoch
        val report = File(rig.files, "doctor-reports/doctor-report-${"0".repeat(64)}.zip")
        check(report.mkdirs())
        rig.main { rig.controller.clear(rig.subscription) }
        check(rig.next(DoctorUiOperation.CLEAR).failure == DoctorStoreFailure.IO_ERROR)
        rig.idle()
        // 回報刪不掉時，另外兩份資料仍要清掉，但不得當作清除完成。
        check(rig.controller.status().epoch == epoch + 1L && rig.recordBytes() == 0L)
        check(rig.controller.performanceStatus().pendingClear && !rig.controller.status().collecting)
        check(report.delete())
        rig.clearAndResume()
    }

    private fun clearIntentUnavailable(rig: Rig) {
        rig.enable()
        rig.persistInput()
        val epoch = rig.controller.status().epoch
        val bytes = rig.recordBytes()
        val intent = File(rig.files, "doctor-performance-clear.pending")
        check(bytes > 0L && intent.mkdir())
        rig.main { rig.controller.clear(rig.subscription) }
        check(rig.next(DoctorUiOperation.CLEAR).failure == DoctorStoreFailure.CLEAR_INCOMPLETE)
        rig.idle()
        check(rig.controller.status().epoch == epoch && rig.recordBytes() == bytes) { "data changed without a durable intent" }
        check(!rig.controller.status().collecting && !rig.controller.performanceCapturing)
        check(intent.delete())
        rig.clearAndResume()
    }

    /** 清除在啟用寫入同意檔的途中提出：啟用不得解除清除的封鎖。 */
    private fun clearDuringEnable(rig: Rig) {
        val step = AtomicReference<() -> Unit>()
        rig.onWriter {
            val store = DoctorStore.open(File(rig.files, "doctor").toPath(), AndroidDoctorBuild.metadata, rig.clock,
                ioFaults = DoctorIoFaults { operation ->
                    if (operation == DoctorIoOperation.PERSIST_CONTROL) step.getAndSet(null)?.invoke()
                    null
                })
            rig.set("doctor", DoctorWriterCore(store, rig.get("ring") as DoctorSpscRing,
                rig.get("producer") as DoctorInputProducer, rig.get("metrics") as DoctorInstrumentation,
                1L, 2L, 0, AndroidDoctorBuild.metadata))
        }
        fun enableWith(during: () -> Unit) = rig.main {
            step.set(during)
            rig.controller.setEnabled(true, rig.subscription)
            rig.awaitParked()
            // 清除的主執行緒部分還沒跑；啟用已經做完。
            check(step.get() == null && rig.requested().get())
            check(rig.get("performanceControlBlocked") == true) { "enable released the clear barrier" }
            check(!(rig.get("producer") as DoctorInputProducer).isCollecting)
        }
        enableWith { rig.controller.clear(rig.subscription) }
        check(rig.next(DoctorUiOperation.ENABLE).success)
        check(rig.next(DoctorUiOperation.CLEAR).success)
        rig.idle()
        rig.checkCollecting()
        // 另一個執行緒的 clear() 先取得序號，啟用之後才寫旗標：序號擋不住，只剩清除旗標。
        enableWith {
            rig.requested().set(true)
            rig.set("performanceControlBlocked", true)
        }
        check(rig.next(DoctorUiOperation.ENABLE).success)
        rig.clearAndResume()
    }

    /** 收集閘門已開而狀態還沒發布的瞬間：不得以舊狀態開始擷取，也不得發出關閉狀態的基準租約。 */
    private fun statusBehindEnable(rig: Rig) {
        rig.main {
            val lease = checkNotNull(rig.controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_OFF))
            check(rig.controller.endPerformanceBenchmark(lease))
        }
        rig.settle()
        val reached = Gate()
        rig.main {
            rig.controller.dismissManualSave(DoctorExportHandle(1L, 0L, 0L)) // 先讓一個狀態通知排在主執行緒。
            rig.awaitParked()
            rig.clock.once("recover") { reached.hold() }
            rig.controller.setEnabled(true, rig.subscription)
            reached.awaitEntered()
            check((rig.get("producer") as DoctorInputProducer).isCollecting && !rig.controller.status().enabled)
            check(rig.controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_OFF) == null)
        }
        rig.main {}
        check(!rig.controller.performanceCapturing) { "a stale status opened capture" }
        reached.open()
        check(rig.next(DoctorUiOperation.ENABLE).success)
        rig.settle()
        rig.checkCollecting()
    }

    private fun startupRecoveryFailure(rig: Rig) {
        check(rig.controller.performanceStatus().failure != null)
        check(rig.controller.status().let { it.collecting && !it.interrupted }) { "v1 must not depend on performance recovery" }
        check(!rig.controller.performanceCapturing) { "capture started without a recovered store" }
        rig.main { rig.controller.setEnabled(true, rig.subscription) }
        check(rig.next(DoctorUiOperation.ENABLE).success)
        rig.settle()
        check(rig.controller.status().collecting && !rig.controller.performanceCapturing)
        rig.persistInput()
        check(File(rig.files, "performance").delete())
        rig.enable()
        rig.checkCollecting()
    }

    /** 主執行緒通過檢查後正在啟動擷取，另一個執行緒撤回同意：擷取旗標晚寫也不得放行。 */
    private fun revokedWhileCaptureStarts(rig: Rig) {
        val lock = Recorder::class.java.getDeclaredField("stateLock").apply { isAccessible = true }
            .get(rig.controller.performance) as ReentrantLock
        val main = Looper.getMainLooper().thread
        val seen = CountDownLatch(1)
        val pending = AtomicReference<Pair<Int, Int>>()
        rig.main {
            rig.controller.setEnabled(true, rig.subscription)
            rig.awaitParked()
            lock.lockFrom(rig) {
                rig.await("main waits for the recorder") { lock.hasQueuedThread(main) }
                rig.onStatus.set {
                    rig.guarded {
                        check(rig.controller.performanceCapturing) { "the late flag write was not reproduced" }
                        check(!rig.controller.performanceStatus().capturing)
                        rig.sample()
                        val before = rig.controller.performance.snapshot().pendingSamples
                        rig.clock.advance(1_000L)
                        rig.awaitParked()
                        pending.set(before to rig.controller.performance.snapshot().pendingSamples)
                    }
                    seen.countDown()
                }
                rig.controller.setEnabled(false, rig.subscription)
            }
        }
        check(seen.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "status after revocation was not delivered" }
        rig.joinBackground()
        check(rig.next(DoctorUiOperation.ENABLE).success && rig.next(DoctorUiOperation.DISABLE).success)
        rig.idle()
        check(pending.get() == 1 to 1) { "revoked capture was persisted: ${pending.get()}" }
        check(rig.performanceFiles().isEmpty() && !rig.controller.performanceCapturing)
    }

    /** clear() 先設清除旗標、再設封鎖旗標；寫入端看到兩者之間的狀態時也不得再寫。 */
    private fun clearRequestedBeforeBarrier(rig: Rig) {
        rig.enable()
        rig.main {
            rig.awaitParked()
            val before = rig.performanceFiles().keys
            rig.sample()
            rig.requested().set(true)
            rig.clock.advance(1_000L)
            rig.round()
            check(rig.controller.performanceCapturing && rig.get("performanceControlBlocked") == false)
            check(rig.controller.performance.snapshot().pendingSamples == 1) { "the writer consumed input after a clear" }
            check(rig.performanceFiles().keys == before)
            rig.requested().set(false)
            rig.round()
            check(rig.controller.performance.snapshot().pendingSamples == 0)
            check((rig.performanceFiles().keys - before).isNotEmpty())
        }
    }

    /** 其他執行緒撤回同意時，主執行緒手上的動作與租約立刻失效，不必等它處理完排隊的停止。 */
    private fun revokedUnderMain(rig: Rig) {
        fun fromWorker(action: () -> Unit) = Thread(action).apply { start(); join(TIMEOUT_MS); check(!isAlive) }
        rig.settle()
        rig.main {
            val lease = checkNotNull(rig.controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_OFF))
            rig.awaitParked() // 租約會叫醒寫入端；等它停好，樣本才不會因為搶鎖而丟掉。
            val action = checkNotNull(rig.controller.beginPerformanceAction(Recorder.Source.HARDWARE, 0L))
            rig.controller.recordPerformanceStatus(action, Recorder.Phase.LOOKUP, Recorder.Result.CANCELLED)
            val recorded = rig.controller.performance.recentSamples().last().sequence
            fromWorker { rig.controller.setEnabled(false, rig.subscription) }
            check(rig.controller.performance.isCurrent(action)) { "the queued stop has not run yet" }
            rig.controller.recordPerformanceStatus(action, Recorder.Phase.LOOKUP, Recorder.Result.CANCELLED)
            check(rig.controller.performance.recentSamples().none { it.sequence > recorded }) { "revoked status was recorded" }
            check(!rig.controller.endPerformanceBenchmark(lease)) { "a blocked lease ended as valid" }
        }
        check(rig.next(DoctorUiOperation.DISABLE).success)
        rig.enable()
        check(rig.disable())
        rig.main {
            val lease = checkNotNull(rig.controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_OFF))
            fromWorker { rig.controller.clear(rig.subscription) }
            check(!rig.controller.endPerformanceBenchmark(lease)) { "a lease ended as valid during a clear" }
        }
        check(rig.next(DoctorUiOperation.CLEAR).success)
        rig.idle()
        check(!rig.controller.status().enabled && !rig.controller.performanceCapturing)
    }

    private fun batchTakenThenRevoked(rig: Rig) {
        rig.enable()
        var before = emptySet<String>()
        rig.main {
            rig.whileWriterWaits {
                before = rig.performanceFiles().keys
                rig.sample()
                rig.clock.advance(1_000L)
                rig.clock.once("drainBatch") { rig.controller.setEnabled(false, rig.subscription) }
            }
            rig.awaitParked()
            check(!rig.clock.armed && rig.controller.performance.snapshot().pendingSamples == 0) { "the batch was not taken" }
        }
        check(rig.next(DoctorUiOperation.DISABLE).success)
        rig.idle()
        check(rig.performanceFiles().keys == before) { "a batch taken before the revocation was persisted" }
    }

    /** 資源讀數與批次各自可能在取出途中失效：失效的不寫，仍有效的照寫。 */
    private fun resourceOnlyBatches(rig: Rig) {
        rig.enable()
        val recorder = rig.controller.performance
        /** 推進到下一次資源讀取，並回傳這一輪新寫出的說明檔。 */
        fun round(arrange: () -> Unit = {}): List<JSONObject> {
            var before = emptySet<String>()
            rig.whileWriterWaits {
                before = rig.performanceFiles().keys
                arrange()
                rig.clock.advance(1_000L)
            }
            rig.idle()
            check(!rig.clock.armed) { "the arranged step was never reached" }
            return rig.performanceFiles().filterKeys { it !in before && it.endsWith("-context.json") }.values.map(::JSONObject)
        }
        repeat(2) { round() }
        val plain = round()
        check(plain.single().getJSONArray("resources").length() == 1) { "no resource baseline: $plain" }

        // 批次有效、欄位剛換過：樣本照寫，讀數不屬於目前欄位所以不附上。
        val withoutReading = round {
            rig.main { rig.sample() }
            rig.clock.once("drainBatch") { recorder.onFieldChanged(ordinary = true, focused = true) }
        }
        check(withoutReading.single().getJSONArray("resources").length() == 0) { "a stale reading was attached" }

        // 只有讀數，而且取出途中就失效：整份不寫。
        repeat(2) { round() }
        rig.main { rig.sample() }
        rig.idle()
        val stale = round {
            rig.clock.once("drainBatch") { recorder.onFieldChanged(ordinary = true, focused = true) }
        }
        check(stale.isEmpty()) { "a stale reading was persisted alone: $stale" }

        // 取出途中換了一輪：舊世代的讀數不得寫進新的一輪。
        repeat(2) { round() }
        val restarted = round {
            rig.main { rig.sample() }
            rig.clock.once("drainBatch") {
                recorder.start(Recorder.Mode.DOCTOR_ON)
                recorder.onFieldChanged(ordinary = true, focused = true)
            }
        }
        check(restarted.isEmpty()) { "an older run was persisted: $restarted" }

        // 讀完到使用之間換了欄位：讀數在寫入前就作廢。
        val changing = AtomicBoolean()
        rig.onWriter {
            rig.set("performanceResources", InputPerformanceResources(
                rig.clock::monotonicNs, { InputPerformanceResources.Readings(pssKb = 1L) }) {
                val checking = Thread.currentThread().stackTrace.any { it.methodName == "isCurrent" }
                if (checking && changing.compareAndSet(true, false)) recorder.onFieldChanged(ordinary = true, focused = true)
                recorder.resourceLease()
            })
        }
        round()
        check(round().single().getJSONArray("resources").length() == 1)
        val expired = round { changing.set(true) }
        check(!changing.get() && expired.isEmpty()) { "a reading outlived its field: $expired" }
    }

    private fun liveProducerBarrier(rig: Rig) {
        rig.enable()
        val action = rig.main { rig.sample() }
        val drains = AtomicInteger()
        rig.clock.always("drainPerformanceQueued") {
            if (it.any { frame -> frame.methodName == "drainBatch" }) {
                drains.incrementAndGet()
                check(rig.controller.performance.recordStatus(action, Recorder.Phase.LOOKUP, Recorder.Result.CANCELLED))
            }
        }
        rig.idle()
        rig.clock.disarm()
        check(drains.get() == 8) { "an idle barrier must stop after its bounded batches: ${drains.get()}" }
        rig.checkCollecting()
    }

    private fun localReportHandoff(rig: Rig) {
        val controller = rig.controller
        rig.enable()
        rig.persistInput()
        val first = rig.prepareExport()
        controller.createLocalReport(first.handle, rig.subscription)
        rig.nextReport(DoctorReportOperation.HANDOFF, DoctorStoreFailure.INVALID_SNAPSHOT) // 還沒有儲存過
        controller.saveExport(first.handle, Target(valid = false), rig.subscription)
        check(rig.next(DoctorUiOperation.SAVE).let { !it.success && it.export == null })
        controller.createLocalReport(first.handle, rig.subscription)
        rig.nextReport(DoctorReportOperation.HANDOFF, DoctorStoreFailure.INVALID_SNAPSHOT) // 失敗但沒有留下預覽
        rig.failSave(first)
        controller.createLocalReport(first.handle.copy(token = first.handle.token + 1L), rig.subscription)
        rig.nextReport(DoctorReportOperation.HANDOFF, DoctorStoreFailure.INVALID_SNAPSHOT) // 不是同一次儲存
        controller.createLocalReport(first.handle, rig.subscription)
        check(rig.nextReport(DoctorReportOperation.HANDOFF).prepared == first)
        rig.idle()
        val pinned = checkNotNull(controller.localReportDraft())
        check(pinned.reportOwned && pinned.artifactInfo != null)
        rig.reports.clear()
        controller.pinLocalReport(pinned.draftId, rig.subscription) // 已屬於回報，只重新確認。
        rig.idle()
        check(rig.reports.all { it.operation == DoctorReportOperation.HANDOFF && it.prepared == first })
        controller.saveLocalReport(pinned.draftId, Target(), rig.subscription)
        rig.idle()
        check(checkNotNull(controller.localReportDraft()).saved)

        // 回報存好之後可以再準備下一份；換手途中訂閱的畫面不得收到上一份的交接。
        val second = rig.prepareExport()
        rig.failSave(second)
        rig.idle()
        rig.reports.clear()
        val replacing = Gate()
        rig.clock.once("offerManualFailure") { replacing.hold() }
        controller.createLocalReport(second.handle, rig.subscription)
        replacing.awaitEntered()
        val late = Observer()
        val lateSubscription = controller.subscribe(late)
        rig.main {}
        check(late.statuses.isNotEmpty() && late.drafts == listOf<DoctorLocalReportDraft?>(null))
        check(late.reports.isEmpty()) { "a replaced handoff was replayed: ${late.reports}" }
        lateSubscription.detach()
        replacing.open()
        check(rig.nextReport(DoctorReportOperation.HANDOFF).prepared == second)
        rig.idle()
        val replaced = checkNotNull(controller.localReportDraft())
        check(replaced.draftId != pinned.draftId && replaced.reportOwned)
        controller.discardLocalReport(replaced.draftId, rig.subscription)
        rig.idle()
        rig.reports.clear()
        controller.pinLocalReport(replaced.draftId, rig.subscription) // 沒有草稿
        rig.nextReport(DoctorReportOperation.PIN, DoctorStoreFailure.INVALID_SNAPSHOT)
        check(controller.localReportDraft() == null)
    }

    private fun pinRefusedByClear(rig: Rig) {
        rig.enable()
        rig.persistInput()
        val prepared = rig.prepareExport()
        rig.failSave(prepared)
        rig.idle()
        rig.main {
            rig.clock.once("offerManualFailure") { rig.controller.clear(rig.subscription) }
            rig.controller.createLocalReport(prepared.handle, rig.subscription)
            rig.awaitParked()
            val draft = checkNotNull(rig.controller.localReportDraft())
            check(!draft.reportOwned && draft.artifactInfo == null) { "a clear did not stop the pin" }
        }
        rig.nextReport(DoctorReportOperation.PIN, DoctorStoreFailure.CLEAR_INCOMPLETE)
        check(rig.next(DoctorUiOperation.CLEAR).success)
        rig.idle()
        check(rig.controller.localReportDraft() == null && rig.reports.none { it.prepared != null })
        rig.checkCollecting()
    }

    private fun metricsAndOperationContext(rig: Rig) {
        val controller = rig.controller
        rig.idle()
        rig.main {
            controller.resetInstrumentationForTest()
            fun counted() = controller.numericSnapshot().let {
                listOf(it.dispatchOff, it.dispatchOn, it.hardwareOff, it.hardwareOn).map { bins -> bins.sum() } + it.commitAttempts
            }
            fun record() {
                controller.recordDispatch(0L)
                controller.recordHardware(0L)
                controller.recordCommit(committed = true, durationUs = 1L)
            }
            record()
            check(counted() == listOf(0L, 0L, 0L, 0L, 0L)) { "metrics without collection or sampling: ${counted()}" }
            controller.setPerformanceSamplingForTest(true)
            record()
            check(counted() == listOf(1L, 0L, 1L, 0L, 1L)) { "sampling must be counted as not collecting: ${counted()}" }
            controller.setPerformanceSamplingForTest(false)
            // 不經內嵌的呼叫端也要有同樣的範圍與還原。
            val scoped = { operation: Long, block: () -> Long ->
                DoctorRingJavaCaller.withOperation(controller, operation, 8L, 1, true, block)
            }
            check(scoped(7L) { controller.activeOperationId } == 7L)
            val failure = IllegalStateException("synthetic operation failure")
            check(runCatching { scoped(9L) { throw failure } }.exceptionOrNull() === failure)
            check(controller.activeOperationId == 0L) { "operation context leaked after a failure" }
        }
    }

    /** 兩個執行緒同時第一次取用時，只能建立一個 controller。 */
    private fun sharedInstance(inst: Instrumentation) {
        val field = AndroidDoctorController::class.java.getDeclaredField("instance").apply { isAccessible = true }
        val files = Files.createTempDirectory(inst.targetContext.cacheDir.toPath(), "doctor-race-instance-").toFile()
        val building = Gate()
        val constructed = AtomicInteger()
        val context = object : ContextWrapper(inst.targetContext.applicationContext) {
            override fun getApplicationContext(): Context = this
            override fun getFilesDir(): File {
                if (Thread.currentThread().name == FIRST_CALLER) {
                    constructed.incrementAndGet()
                    building.hold()
                }
                return files
            }
        }
        val found = arrayOfNulls<AndroidDoctorController>(2)
        // 佔住主執行緒：替換期間不會有別的元件取用或建立 controller。
        inst.runOnMainSync {
            val original = field.get(null)
            try {
                field.set(null, null)
                val first = Thread({ found[0] = AndroidDoctorController.get(context) }, FIRST_CALLER).apply { start() }
                building.awaitEntered()
                val second = Thread { found[1] = AndroidDoctorController.get(context) }.apply { start() }
                await("second caller waits") { second.state == Thread.State.BLOCKED }
                building.open()
                listOf(first, second).forEach { it.join(TIMEOUT_MS) }
            } finally {
                field.set(null, original)
            }
        }
        val created = checkNotNull(found[0])
        check(created === found[1] && constructed.get() == 1) { "two callers built separate controllers" }
        check(created !== AndroidDoctorController.get(inst.targetContext))
        check(created.awaitWriterIdleForTest(TIMEOUT_MS))
        inst.waitForIdleSync()
        files.deleteRecursively()
    }

    /** 提供者死掉時查詢會回傳 null，不得當作可寫入的文件。 */
    private fun documentWithoutCursor(inst: Instrumentation) {
        val queried = AtomicInteger()
        val provider = object : ContentProvider() {
            override fun onCreate() = true
            override fun query(uri: Uri, projection: Array<String>?, selection: String?, args: Array<String>?, order: String?): Cursor? {
                queried.incrementAndGet()
                return null
            }
            override fun getType(uri: Uri): String? = null
            override fun insert(uri: Uri, values: ContentValues?): Uri? = null
            override fun delete(uri: Uri, selection: String?, args: Array<String>?) = 0
            override fun update(uri: Uri, values: ContentValues?, selection: String?, args: Array<String>?) = 0
        }
        val base = inst.targetContext.applicationContext
        provider.attachInfo(base, ProviderInfo().apply {
            authority = DOCUMENT_AUTHORITY
            applicationInfo = base.applicationInfo
            exported = true
        })
        val context = object : ContextWrapper(base) {
            override fun getApplicationContext(): Context = this
            override fun getContentResolver(): ContentResolver = ContentResolver.wrap(provider)
        }
        val uri = DocumentsContract.buildDocumentUri(DOCUMENT_AUTHORITY, "primary:synthetic")
        check(!DoctorSafExportTarget(context, uri).validate())
        check(queried.get() == 1) { "the document was rejected before its provider was asked" }
    }

    private class Observer : DoctorRuntimeListener {
        val statuses = ConcurrentLinkedQueue<DoctorRuntimeStatus>()
        val results = LinkedBlockingQueue<DoctorUiResult>()
        val reports = LinkedBlockingQueue<DoctorReportResult>()
        val drafts = mutableListOf<DoctorLocalReportDraft?>()
        val onStatus = AtomicReference<() -> Unit>()
        override fun onDoctorStatus(status: DoctorRuntimeStatus) {
            statuses.offer(status)
            onStatus.getAndSet(null)?.invoke()
        }
        override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        override fun onDoctorReportResult(result: DoctorReportResult) { reports.offer(result) }
        override fun onLocalReportChanged(draft: DoctorLocalReportDraft?) { drafts += draft }
    }

    /** 寫入端走到 [hold] 就停住，直到 [open]。 */
    private class Gate {
        private val entered = CountDownLatch(1)
        private val release = CountDownLatch(1)
        fun hold() {
            entered.countDown()
            check(release.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "race gate was never opened" }
        }
        fun awaitEntered() = check(entered.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "writer did not reach the gate" }
        fun open() = release.countDown()
    }

    /** 真實時間加上可推進的位移；寫入端在指定函式內讀時鐘時，先執行安排好的動作。 */
    private class HookClock(private val problems: MutableCollection<Throwable>) : DoctorClock {
        private class Hook(val method: String, val once: Boolean, val action: (Array<StackTraceElement>) -> Unit)

        private val hook = AtomicReference<Hook?>()
        private val running = ThreadLocal<Boolean>()
        @Volatile private var offsetMs = 0L
        @Volatile var writerReads = 0L // 只有寫入端會加
            private set
        val armed: Boolean get() = hook.get() != null

        fun advance(ms: Long) { offsetMs += ms }
        fun once(method: String, action: () -> Unit) = hook.set(Hook(method, true) { action() })
        fun always(method: String, action: (Array<StackTraceElement>) -> Unit) = hook.set(Hook(method, false, action))
        fun disarm() = hook.set(null)

        override fun wallUtcMs(): Long {
            fire()
            return System.currentTimeMillis() + offsetMs
        }

        override fun monotonicNs(): Long {
            fire()
            return android.os.SystemClock.elapsedRealtimeNanos() + offsetMs * 1_000_000L
        }

        private fun fire() {
            if (Thread.currentThread().name != WRITER || running.get() == true) return
            writerReads++
            val current = hook.get() ?: return
            val frames = Thread.currentThread().stackTrace
            if (frames.none { it.methodName == current.method }) return
            if (current.once && !hook.compareAndSet(current, null)) return
            running.set(true)
            try {
                current.action(frames)
            } catch (failure: Throwable) {
                problems += failure // 寫入執行緒不能死，留給案例結束時回報。
            } finally {
                running.remove()
            }
        }
    }

    private class Target(private val valid: Boolean = true, private val fails: Boolean = false) : DoctorExportTarget {
        override fun validate() = valid
        override fun open(): OutputStream = if (fails) throw IOException("synthetic destination failure") else ByteArrayOutputStream()
        override fun discard() = Unit
    }

    /** 專用 controller。寫入端停在開檔之前，讓時鐘與記錄器先換成可安排順序的版本。 */
    private class Rig(private val inst: Instrumentation, name: String, prepare: (File) -> Unit) {
        val files: File = Files.createTempDirectory(inst.targetContext.cacheDir.toPath(), "doctor-race-$name-").toFile()
        private val problems = ConcurrentLinkedQueue<Throwable>()
        private val background = ConcurrentLinkedQueue<Thread>()
        private val observer = Observer()
        val clock = HookClock(problems)
        val controller: AndroidDoctorController
        val subscription by lazy { controller.subscribe(observer) }
        val statuses get() = observer.statuses
        val results get() = observer.results
        val reports get() = observer.reports
        val onStatus get() = observer.onStatus

        init {
            prepare(files)
            val opened = Gate()
            val context = object : ContextWrapper(inst.targetContext.applicationContext) {
                override fun getApplicationContext(): Context = this
                override fun getFilesDir(): File {
                    if (Thread.currentThread().name == WRITER) opened.hold()
                    return files
                }
            }
            controller = AndroidDoctorController::class.java.getDeclaredConstructor(Context::class.java)
                .apply { isAccessible = true }.newInstance(context)
            set("clock", clock)
            set("park", DoctorWriterPark(clock::monotonicNs))
            set("performance", Recorder(clock::monotonicNs))
            opened.open()
            main {
                val ordinary = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
                controller.updateInputState(ordinary, DoctorEventMode.LIU, true)
                controller.performanceFieldChanged(ordinary, true)
            }
            subscription
            settle()
        }

        private fun field(name: String) =
            AndroidDoctorController::class.java.getDeclaredField(name).apply { isAccessible = true }

        fun get(name: String): Any? = field(name).get(controller)
        fun set(name: String, value: Any) = field(name).set(controller, value)
        fun requested() = get("performanceClearRequested") as AtomicBoolean

        /** 只叫醒寫入端跑一輪，不排命令；命令會順便發布狀態。 */
        fun round() {
            val before = clock.writerReads
            (get("park") as DoctorWriterPark).wake()
            await("writer round") { clock.writerReads > before && parked() }
        }

        private fun parked() = (get("writerThread") as Thread).state.let {
            it == Thread.State.WAITING || it == Thread.State.TIMED_WAITING
        }

        fun guarded(action: () -> Unit) { runCatching(action).onFailure { problems += it } }

        /** 安排好 [arrange] 的一切之前，寫入端不會往下走。 */
        fun whileWriterWaits(arrange: () -> Unit) {
            val gate = gate()
            gate.awaitEntered()
            try { arrange() } finally { gate.open() }
        }

        fun <T> main(action: () -> T): T {
            if (Looper.myLooper() == Looper.getMainLooper()) return action()
            var result: Result<T>? = null
            inst.runOnMainSync { result = runCatching(action) }
            return checkNotNull(result).getOrThrow()
        }

        fun enqueue(command: () -> Unit) {
            AndroidDoctorController::class.java.getDeclaredMethod("enqueue", Function0::class.java)
                .apply { isAccessible = true }.invoke(controller, command)
        }

        fun gate() = Gate().also { gate -> enqueue { guarded(gate::hold) } }

        fun onWriter(action: () -> Unit) {
            val done = CountDownLatch(1)
            enqueue {
                guarded(action)
                done.countDown()
            }
            check(done.await(TIMEOUT_MS, TimeUnit.MILLISECONDS))
        }

        /** 在目前的主執行緒區塊之外同時進行。 */
        fun afterMain(action: () -> Unit) {
            background += Thread { guarded(action) }.apply { start() }
        }

        fun joinBackground() {
            while (true) {
                val thread = background.poll() ?: break
                thread.join(TIMEOUT_MS)
                check(!thread.isAlive) { "background step did not finish" }
            }
            problems.poll()?.let { throw it }
        }

        fun await(what: String, condition: () -> Boolean) = DoctorControllerRaceDeviceProbe.await(what, condition)

        /** 命令都執行完、也沒有到期的工作。 */
        fun awaitParked() {
            val done = CountDownLatch(1)
            enqueue { done.countDown() }
            check(done.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "writer queue did not drain" }
            await("writer parks", ::parked)
        }

        fun idle() {
            check(controller.awaitWriterIdleForTest(TIMEOUT_MS)) { "race writer timeout" }
            inst.waitForIdleSync()
        }

        fun settle() = repeat(2) { idle() }

        fun next(operation: DoctorUiOperation): DoctorUiResult {
            val result = results.poll(TIMEOUT_MS, TimeUnit.MILLISECONDS) ?: error("$operation callback timeout")
            check(result.operation == operation) { "expected $operation, got $result" }
            return result
        }

        fun nextReport(operation: DoctorReportOperation, failure: DoctorStoreFailure? = null): DoctorReportResult {
            val result = reports.poll(TIMEOUT_MS, TimeUnit.MILLISECONDS) ?: error("$operation report callback timeout")
            check(result.operation == operation && result.failure == failure) { "expected $operation/$failure, got $result" }
            return result
        }

        fun enable() {
            main { controller.setEnabled(true, subscription) }
            check(next(DoctorUiOperation.ENABLE).success)
            settle()
        }

        fun disable(): Boolean {
            main { controller.setEnabled(false, subscription) }
            return next(DoctorUiOperation.DISABLE).success.also { idle() }
        }

        fun clearAndResume() {
            main { controller.clear(subscription) }
            check(next(DoctorUiOperation.CLEAR).success)
            settle()
            checkCollecting()
        }

        /** 收集與擷取都真的恢復：新的輸入寫得進去，也沒有留下封鎖。 */
        fun checkCollecting() {
            settle()
            val status = controller.status()
            check(status.enabled && status.collecting && !status.interrupted && !status.pendingClear) { "status=$status" }
            check(!File(files, "doctor-performance-clear.pending").exists())
            check(controller.performanceStatus().let { it.capturing && !it.pendingClear && it.failure == null })
            persistInput()
        }

        fun persistInput() {
            val before = controller.numericSnapshot().written
            main { controller.recordInputStarted() }
            idle()
            check(controller.numericSnapshot().written >= before + 2L) { "input was not persisted" }
        }

        fun recordBytes() = File(files, "doctor/records").listFiles().orEmpty().sumOf { it.length() }

        fun performanceFiles(): Map<String, String> = File(files, "performance").listFiles().orEmpty()
            .filter { it.name.startsWith("input-performance-") && it.name.endsWith(".json") }
            .associate { it.name to it.readText() }

        /** 在主執行緒上記錄一筆樣本；寫入端正好持有鎖時記錄器會丟掉它，那就再記一次。 */
        fun sample(): Recorder.Action {
            val recorder = controller.performance
            val action = checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, controller.beginOperation()))
            await("a recorded sample") {
                val before = recorder.snapshot().dropped
                controller.recordPerformance(action, Recorder.Phase.LOOKUP, recorder.nowNs(), 0L, Recorder.Result.OK)
                recorder.snapshot().dropped == before
            }
            return action
        }

        fun prepareExport(): DoctorPreparedExport {
            main { controller.markIssue(clock.wallUtcMs(), subscription) }
            check(next(DoctorUiOperation.MARK).success)
            controller.prepareExport(subscription)
            val result = next(DoctorUiOperation.PREPARE)
            check(result.success) { "prepare failed: $result" }
            return checkNotNull(result.export)
        }

        fun failSave(prepared: DoctorPreparedExport) {
            controller.saveExport(prepared.handle, Target(fails = true), subscription)
            val saved = next(DoctorUiOperation.SAVE)
            check(saved.failure == DoctorStoreFailure.IO_ERROR && saved.export == prepared) { "saved=$saved" }
        }

        fun withMode(directory: File, mode: Int, action: () -> Unit) {
            val original = Os.stat(directory.absolutePath).st_mode and 0xfff
            Os.chmod(directory.absolutePath, mode)
            try { action() } finally { Os.chmod(directory.absolutePath, original) }
        }

        fun finish() {
            joinBackground()
            settle()
            check(results.isEmpty()) { "unexpected results: $results" }
            problems.poll()?.let { throw it }
        }

        fun close() {
            clock.disarm()
            subscription.detach()
            runCatching {
                main { controller.setEnabled(false, subscription) }
                idle()
            }
            files.deleteRecursively()
        }
    }

    /** 由另一個執行緒佔住記錄器的鎖，等同寫入端正在取樣本；[action] 結束才放開。 */
    private fun ReentrantLock.lockFrom(rig: Rig, action: () -> Unit) {
        val held = CountDownLatch(1)
        rig.afterMain {
            lock()
            try {
                held.countDown()
                action()
            } finally {
                unlock()
            }
        }
        check(held.await(TIMEOUT_MS, TimeUnit.MILLISECONDS))
    }

    private fun await(what: String, condition: () -> Boolean) {
        val deadline = System.nanoTime() + TIMEOUT_MS * 1_000_000L
        while (!condition()) {
            check(System.nanoTime() < deadline) { "$what timeout" }
            Thread.sleep(2L)
        }
    }

    private const val WRITER = "liu-kai-doctor-writer"
    private const val FIRST_CALLER = "doctor-race-first-caller"
    private const val DOCUMENT_AUTHORITY = "com.android.externalstorage.documents"
    private const val TIMEOUT_MS = 10_000L
}
