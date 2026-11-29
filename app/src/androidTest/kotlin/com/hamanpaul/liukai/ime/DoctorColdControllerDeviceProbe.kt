package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.content.Context
import android.content.ContextWrapper
import android.os.Looper
import android.text.InputType
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorExportWindow
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorReportOperation
import com.hamanpaul.liukai.doctor.DoctorReportResult
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorRuntimeSubscription
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.util.Comparator
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

/** Run alone in a fresh instrumentation process; its singleton belongs to this cache fixture. */
internal object DoctorColdControllerDeviceProbe {
    fun run(inst: Instrumentation): String {
        check(Looper.myLooper() != Looper.getMainLooper())
        val realControl = inst.targetContext.filesDir.toPath().resolve("doctor/doctor-control-v1")
        val originalControl = controlBytes(realControl)
        val cache = inst.targetContext.cacheDir.canonicalFile.toPath()
        val owned = Files.createTempDirectory(cache, "doctor-cold-")
        val context = ColdContext(inst.targetContext.applicationContext, owned.toFile())
        val consent = ConcurrentLinkedQueue<Boolean>()
        val replies = LinkedBlockingQueue<DoctorUiResult>()
        val reportReplies = ConcurrentLinkedQueue<DoctorReportResult>()
        val unrelatedReplies = ConcurrentLinkedQueue<DoctorReportResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) { consent.offer(status.enabled) }
            override fun onDoctorResult(result: DoctorUiResult) { replies.offer(result) }
            override fun onDoctorReportResult(result: DoctorReportResult) { reportReplies.offer(result) }
        }
        val unrelatedListener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) = Unit
            override fun onDoctorReportResult(result: DoctorReportResult) { unrelatedReplies.offer(result) }
        }
        var controller: AndroidDoctorController? = null
        var subscription: DoctorRuntimeSubscription? = null
        var unrelatedSubscription: DoctorRuntimeSubscription? = null
        var lease: AndroidDoctorController.BenchmarkLease? = null
        var manualHandle: DoctorExportHandle? = null
        var failure: Throwable? = null
        fun ack(operation: DoctorUiOperation, action: () -> Unit): DoctorUiResult {
            main(inst, action)
            val result = replies.poll(TIMEOUT_MS, TimeUnit.MILLISECONDS) ?: error("cold $operation callback timeout")
            check(result.operation == operation) { "cold expected $operation, got ${result.operation}" }
            return result
        }
        try {
            val candidate = main(inst) { AndroidDoctorController.get(context) }
            // Existing get() returns without using this Context. Never operate on that singleton.
            check(context.constructorRead.get()) { "cold Controller requires an unused singleton in a fresh process" }
            controller = candidate
            check(context.writerEntered.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "cold writer did not reach filesDir" }
            subscription = main(inst) { candidate.subscribe(listener) }
            main(inst) {
                check(candidate.beginPerformanceBenchmark(InputPerformanceRecorder.Mode.BENCHMARK_OFF) == null)
                check(candidate.beginPerformanceBenchmark(InputPerformanceRecorder.Mode.BENCHMARK_ON) == null)
                check(!candidate.status().enabled && !candidate.status().collecting && !candidate.performanceCapturing)
            }
            check(!Files.exists(owned.resolve("doctor/doctor-control-v1"), NOFOLLOW_LINKS)) {
                "cold negative control ran after Doctor storage initialization"
            }
            context.release.countDown()
            check(candidate.awaitWriterIdleForTest(TIMEOUT_MS)) { "cold writer initialization timed out" }
            inst.waitForIdleSync()
            main(inst) {
                check(!candidate.status().enabled && !candidate.status().collecting && !candidate.status().pendingClear)
                val active = checkNotNull(candidate.beginPerformanceBenchmark(InputPerformanceRecorder.Mode.BENCHMARK_OFF)) {
                    "healthy initialized OFF Controller still rejected its benchmark"
                }
                lease = active
                check(active.token > 0L && active.mode == InputPerformanceRecorder.Mode.BENCHMARK_OFF)
                check(candidate.endPerformanceBenchmark(active))
                lease = null
            }
            check(candidate.awaitWriterIdleForTest(TIMEOUT_MS))
            inst.waitForIdleSync()
            check(consent.isNotEmpty() && consent.none { it }) { "cold benchmark changed Doctor consent" }

            // Exercise active-pin Clear against only this owned store, using a real failed adapter.
            val subscriber = checkNotNull(subscription)
            check(ack(DoctorUiOperation.ENABLE) { candidate.setEnabled(true, subscriber) }.success)
            main(inst) {
                val editor = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
                candidate.updateInputState(editor, DoctorEventMode.LIU, true)
                candidate.performanceFieldChanged(editor, true)
                val operation = candidate.beginOperation()
                check(operation > 0L)
                candidate.recordTouch(operation, operation, 1, true, DoctorCallbackSource.DISPATCH, true, 0L)
            }
            idle(inst, candidate)
            val manualTime = System.currentTimeMillis() - 2_000L
            val manualWindow = DoctorExportWindow(beforeMs = 7_000L, afterMs = 11_000L)
            check(ack(DoctorUiOperation.MARK) { candidate.markIssue(manualTime, subscriber, manualWindow) }.success)
            val runtimeTime = System.currentTimeMillis()
            candidate.offerRuntimeError(com.hamanpaul.liukai.doctor.DoctorLocalReportCause(
                com.hamanpaul.liukai.doctor.DoctorLocalReportSource.STORE, DoctorStoreFailure.IO_ERROR,
                runtimeTime, candidate.status().epoch))
            idle(inst, candidate)
            val automatic = checkNotNull(candidate.localReportDraft())
            val automaticPrepared = checkNotNull(automatic.sourcePrepared)
            check(automatic.reportOwned && automatic.artifactInfo == null && automatic.pendingOperation == null &&
                automatic.lastResult?.failure == null && automaticPrepared.preview.recordCount > 0) {
                "runtime report did not fix its own available diagnostics"
            }
            check(automaticPrepared.preview.windowStartMs == runtimeTime - 300_000L &&
                automaticPrepared.preview.windowEndMs == runtimeTime) {
                "runtime report must use its own five-minute-before zero-after window"
            }
            candidate.discardLocalReport(automatic.draftId, subscriber)
            idle(inst, candidate)
            check(candidate.localReportDraft() == null) { "runtime report discard retained its draft" }
            val restored = ack(DoctorUiOperation.PREPARE) { candidate.prepareExport(subscriber) }
            check(restored.success)
            val restoredManual = checkNotNull(restored.export).also { manualHandle = it.handle }
            check(restoredManual.preview.windowStartMs == manualTime - manualWindow.beforeMs &&
                restoredManual.preview.windowEndMs == manualTime + manualWindow.afterMs) {
                "runtime report replaced the manual mark: expected ${manualTime - manualWindow.beforeMs}.." +
                    "${manualTime + manualWindow.afterMs}, got ${restoredManual.preview.windowStartMs}.." +
                    "${restoredManual.preview.windowEndMs}"
            }
            check(ack(DoctorUiOperation.CANCEL_EXPORT) { candidate.cancelExport(restoredManual.handle, subscriber) }.success)
            manualHandle = null
            idle(inst, candidate)
            check(ack(DoctorUiOperation.MARK) { candidate.markIssue(System.currentTimeMillis(), subscriber) }.success)
            val prepared = ack(DoctorUiOperation.PREPARE) { candidate.prepareExport(subscriber) }
            check(prepared.success && checkNotNull(prepared.export).preview.recordCount > 0)
            val handle = checkNotNull(prepared.export).handle.also { manualHandle = it }
            val adapterOpens = AtomicInteger(0)
            val brokenAdapter = object : DoctorExportTarget {
                override fun validate() = true
                override fun open(): OutputStream {
                    adapterOpens.incrementAndGet()
                    throw IOException("synthetic document adapter unavailable")
                }
                override fun discard() = Unit
            }
            val saved = ack(DoctorUiOperation.SAVE) { candidate.saveExport(handle, brokenAdapter, subscriber) }
            check(adapterOpens.get() == 1 && !saved.success && saved.failure == DoctorStoreFailure.IO_ERROR && saved.export?.handle == handle)
            candidate.createLocalReport(handle, subscriber) // Explicit consent to the same validated H.
            idle(inst, candidate)
            val draft = checkNotNull(candidate.localReportDraft())
            val info = checkNotNull(draft.artifactInfo)
            val reports = owned.resolve("doctor-reports")
            val pin = reports.resolve(info.fileName)
            check(Files.isRegularFile(pin, NOFOLLOW_LINKS) && Files.size(pin) == info.byteCount && info.byteCount > 0L)
            check(ack(DoctorUiOperation.DISABLE) { candidate.setEnabled(false, subscriber) }.success)
            idle(inst, candidate) // Keep the real raw bytes quiescent while checking rejected commands.
            val pinBytes = Files.readAllBytes(pin)
            fun rawBytes() = Files.newDirectoryStream(owned.resolve("doctor/records")).use { entries ->
                entries.associate { it.fileName.toString() to Files.readAllBytes(it).toList() }
            }
            val rawBefore = rawBytes()
            check(rawBefore.isNotEmpty())
            unrelatedSubscription = main(inst) { candidate.subscribe(unrelatedListener) }
            inst.waitForIdleSync()
            val handoff = DoctorReportResult(DoctorReportOperation.HANDOFF, prepared = prepared.export)
            check(unrelatedReplies.toList() == listOf(handoff)) { "active pin did not replay its exact H to the new subscriber" }
            val reportFaultCalls = AtomicInteger()
            val draftFaultCalls = AtomicInteger()
            val reportFaultListener = object : DoctorRuntimeListener {
                override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
                override fun onDoctorResult(result: DoctorUiResult) = Unit
                override fun onDoctorReportResult(result: DoctorReportResult) {
                    check(result == handoff)
                    reportFaultCalls.incrementAndGet()
                    throw IllegalStateException("owned report listener failure")
                }
            }
            val draftFaultListener = object : DoctorRuntimeListener {
                override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
                override fun onDoctorResult(result: DoctorUiResult) = Unit
                override fun onLocalReportChanged(value: com.hamanpaul.liukai.doctor.DoctorLocalReportDraft?) {
                    check(value == draft)
                    draftFaultCalls.incrementAndGet()
                    throw IllegalStateException("owned draft listener failure")
                }
            }
            val reportFaultSubscription = candidate.subscribe(reportFaultListener)
            val draftFaultSubscription = candidate.subscribe(draftFaultListener)
            try {
                idle(inst, candidate)
                check(reportFaultCalls.get() == 1 && draftFaultCalls.get() == 1)
                main(inst) {
                    reportFaultSubscription.deliverReportResult(handoff)
                    draftFaultSubscription.deliverLocalReport(draft)
                }
                check(reportFaultCalls.get() == 1 && draftFaultCalls.get() == 1) { "throwing report listeners were not detached" }
                val blockedPreview = ack(DoctorUiOperation.PREPARE) { candidate.prepareExport(subscriber) }
                check(!blockedPreview.success && blockedPreview.failure == DoctorStoreFailure.EXPORT_EXISTS && blockedPreview.export == null)
                val beforeDuplicate = reportReplies.size
                val beforeUnrelatedDuplicate = unrelatedReplies.size
                candidate.offerRuntimeError(com.hamanpaul.liukai.doctor.DoctorLocalReportCause(
                    com.hamanpaul.liukai.doctor.DoctorLocalReportSource.STORE, checkNotNull(saved.failure),
                    System.currentTimeMillis(), candidate.status().epoch))
                idle(inst, candidate)
                val duplicateError = DoctorReportResult(DoctorReportOperation.PREPARE, failure = DoctorStoreFailure.EXPORT_EXISTS)
                check(reportReplies.toList().drop(beforeDuplicate) == listOf(duplicateError) &&
                    unrelatedReplies.toList().drop(beforeUnrelatedDuplicate) == listOf(duplicateError)) {
                    "duplicate runtime error was not rejected through the normal runtime notification"
                }
                check(reportFaultCalls.get() == 1 && draftFaultCalls.get() == 1)
                check(candidate.localReportDraft() == draft && pinBytes.contentEquals(Files.readAllBytes(pin)) && rawBytes() == rawBefore)
            } finally {
                reportFaultSubscription.detach(); draftFaultSubscription.detach()
                reportFaultListener.hashCode(); draftFaultListener.hashCode()
            }
            val legitimateRuntimeErrors = unrelatedReplies.count { it.failure != null }
            val requestBaseline = reportReplies.size
            val unrelatedBaseline = unrelatedReplies.size
            val wrongId = if (draft.draftId == Long.MAX_VALUE) draft.draftId - 1L else draft.draftId + 1L
            candidate.pinLocalReport(wrongId, subscriber)
            candidate.discardLocalReport(wrongId, subscriber)
            idle(inst, candidate)
            val requested = reportReplies.toList().drop(requestBaseline)
            check(requested.filter { it.failure != null } == listOf(
                DoctorReportResult(DoctorReportOperation.PIN, failure = DoctorStoreFailure.INVALID_SNAPSHOT),
                DoctorReportResult(DoctorReportOperation.CANCEL, failure = DoctorStoreFailure.INVALID_SNAPSHOT),
            )) { "wrong draft PIN/DISCARD did not deliver exact typed errors to their requester" }
            check(requested.filter { it.failure == null }.all { it == handoff })
            check(unrelatedReplies.toList().drop(unrelatedBaseline).all { it == handoff }) {
                "request error leaked to an unrelated subscriber"
            }
            check(candidate.localReportDraft() == draft && pinBytes.contentEquals(Files.readAllBytes(pin)) && rawBytes() == rawBefore) {
                "rejected PIN/DISCARD changed the active draft, pin, or raw diagnostics"
            }
            val epoch = candidate.status().epoch
            check(ack(DoctorUiOperation.CLEAR) { candidate.clear(subscriber) }.success)
            idle(inst, candidate)
            manualHandle = null
            check(candidate.status().epoch > epoch && candidate.localReportDraft() == null && candidate.lastManualSave() == null)
            check(!Files.exists(pin, NOFOLLOW_LINKS))
            if (Files.exists(reports, NOFOLLOW_LINKS)) {
                check(Files.isDirectory(reports, NOFOLLOW_LINKS))
                Files.newDirectoryStream(reports).use { check(!it.iterator().hasNext()) { "Clear retained owned pin/stage" } }
            }
            // Re-subscribe the same real consumer: Clear must not replay the old SAVE/HANDOFF caches.
            subscription?.detach()
            val clearedReportBaseline = reportReplies.size
            check(replies.isEmpty())
            subscription = main(inst) { candidate.subscribe(listener) }
            inst.waitForIdleSync()
            check(replies.isEmpty() && reportReplies.size == clearedReportBaseline) { "Clear replayed a retired export capability" }
            val touched = AtomicInteger(0)
            val obsoleteOutput = ByteArrayOutputStream()
            val obsoleteTarget = object : DoctorExportTarget {
                override fun validate(): Boolean { touched.incrementAndGet(); return true }
                override fun open(): OutputStream { touched.incrementAndGet(); return obsoleteOutput }
                override fun discard() { touched.incrementAndGet() }
            }
            val staleSaveBaseline = reportReplies.size
            candidate.saveLocalReport(draft.draftId, obsoleteTarget, checkNotNull(subscription))
            idle(inst, candidate)
            check(reportReplies.toList().drop(staleSaveBaseline) == listOf(
                DoctorReportResult(DoctorReportOperation.PIN, failure = DoctorStoreFailure.INVALID_SNAPSHOT)))
            check(touched.get() == 0 && obsoleteOutput.size() == 0 && candidate.localReportDraft() == null) {
                "stale draft accessed its destination or resurrected a cleared report"
            }
            val staleCreateBaseline = reportReplies.size
            candidate.createLocalReport(handle, checkNotNull(subscription)) // Real pre-Clear H, not a forged handle.
            idle(inst, candidate)
            check(reportReplies.toList().drop(staleCreateBaseline) == listOf(
                DoctorReportResult(DoctorReportOperation.HANDOFF, failure = DoctorStoreFailure.INVALID_SNAPSHOT)))
            check(candidate.localReportDraft() == null && candidate.lastManualSave() == null && !Files.exists(pin, NOFOLLOW_LINKS))
            check(unrelatedReplies.count { it.failure != null } == legitimateRuntimeErrors) { "stale request error leaked to an unrelated subscriber" }
        } catch (error: Throwable) {
            failure = error
        } finally {
            fun cleanup(action: () -> Unit) {
                try { action() } catch (error: Throwable) {
                    val primary = failure
                    if (primary == null) failure = error else primary.addSuppressed(error)
                }
            }
            context.release.countDown()
            cleanup {
                controller?.let { ownedController ->
                    val subscriber = subscription ?: main(inst) { ownedController.subscribe(listener) }.also { subscription = it }
                    main(inst) {
                        lease?.let { ownedController.endPerformanceBenchmark(it) }
                        ownedController.performanceFieldChanged(null, false)
                        ownedController.updateInputState(null, DoctorEventMode.NONE, false)
                        ownedController.setEnabled(false, subscriber)
                    }
                    idle(inst, ownedController)
                    ownedController.localReportDraft()?.let { ownedController.discardLocalReport(it.draftId, subscriber) }
                    manualHandle?.let { ownedController.cancelExport(it, null) }
                    idle(inst, ownedController)
                    check(!ownedController.status().enabled && !ownedController.status().collecting &&
                        !ownedController.performanceCapturing && ownedController.localReportDraft() == null) {
                        "cold cleanup left capture or an owned draft active"
                    }
                }
            }
            cleanup { subscription?.detach(); listener.hashCode() }
            cleanup { unrelatedSubscription?.detach(); unrelatedListener.hashCode() }
            cleanup {
                val after = controlBytes(realControl)
                check(if (originalControl == null) after == null else after != null && originalControl.contentEquals(after)) {
                    "cold fixture changed real app Doctor control"
                }
            }
            cleanup {
                check(owned.parent == cache && Files.isDirectory(owned, NOFOLLOW_LINKS))
                // Default Files.walk never follows symlinks; delete only this newly allocated root.
                Files.walk(owned).use { paths -> paths.sorted(Comparator.reverseOrder()).forEach { Files.delete(it) } }
            }
        }
        failure?.let { throw it }
        return "Doctor cold Controller and active-pin Clear verified: pre-core rejected, initialized OFF lease valid, exact-H report pin cleared, stale draft destination untouched, real consent unchanged, owned cache removed." +
            " Typed PIN/DISCARD/HANDOFF errors isolated; throwing report listeners detached and active draft rejects duplicate work."
    }

    private class ColdContext(base: Context, private val ownedFiles: File) : ContextWrapper(base) {
        val constructorRead = AtomicBoolean(false)
        val writerEntered = CountDownLatch(1)
        val release = CountDownLatch(1)
        override fun getApplicationContext(): Context = this
        override fun getFilesDir(): File {
            if (Thread.currentThread().name == "liu-kai-doctor-writer") {
                writerEntered.countDown()
                check(release.await(15L, TimeUnit.SECONDS)) { "cold storage gate release timeout" }
            } else if (Looper.myLooper() == Looper.getMainLooper()) {
                constructorRead.set(true)
            }
            return ownedFiles
        }
    }

    private fun controlBytes(path: Path): ByteArray? {
        if (!Files.exists(path, NOFOLLOW_LINKS)) return null
        check(Files.isRegularFile(path, NOFOLLOW_LINKS) && Files.size(path) <= 512L) { "real Doctor control is not bounded regular storage" }
        return Files.newInputStream(path, NOFOLLOW_LINKS).use { it.readBytes() }
    }

    private fun <T> main(inst: Instrumentation, action: () -> T): T {
        var result: Result<T>? = null
        inst.runOnMainSync { result = runCatching(action) }
        return checkNotNull(result).getOrThrow()
    }

    private fun idle(inst: Instrumentation, controller: AndroidDoctorController) {
        check(controller.awaitWriterIdleForTest(TIMEOUT_MS)) { "cold writer idle timeout" }
        inst.waitForIdleSync()
    }

    private const val TIMEOUT_MS = 10_000L
}
