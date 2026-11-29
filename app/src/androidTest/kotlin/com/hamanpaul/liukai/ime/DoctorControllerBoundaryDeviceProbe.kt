package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.os.Looper
import android.system.Os
import android.text.InputType
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.InputPerformanceRecorder as Recorder
import com.hamanpaul.liukai.performance.InputPerformanceStore
import com.hamanpaul.liukai.performance.PerformancePreparedExport
import com.hamanpaul.liukai.performance.PerformanceResult
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import java.util.zip.ZipInputStream
import org.json.JSONObject

/** Real Controller/writer/stream/file boundaries; no private state or Service/timing claims. */
internal object DoctorControllerBoundaryDeviceProbe {
    fun run(inst: Instrumentation): String {
        check(Looper.myLooper() != Looper.getMainLooper())
        val fixture = Fixture(inst)
        var passed = 0
        fun case(name: String, action: () -> Unit) {
            try {
                action()
                passed++
            } catch (failure: Throwable) {
                throw AssertionError("Doctor Controller boundary case=$name: ${failure.message}", failure)
            }
        }
        try {
            case("worker-caller-does-not-revoke-main-lease", fixture::workerCaller)
            case("queued-enable-revokes-later-off-lease", fixture::queuedEnable)
            case("pending-disable-rejects-on-benchmark", fixture::pendingDisable)
            case("superseded-enable-cannot-unblock-capture", fixture::supersededEnable)
            case("enable-survives-performance-recovery-read-failure", fixture::recoveryReadFailure)
            case("export-local-v1-failure-revokes-benchmark", fixture::exportLocalFailure)
            return "Doctor Controller real thread/queued consent/serial/recovery/provider boundaries verified: $passed cases; component fixture, not a Service-chain or timing run."
        } finally {
            fixture.close()
        }
    }

    private data class Delivered(val result: DoctorUiResult, val capturing: Boolean)

    private class Fixture(private val inst: Instrumentation) {
        private val controller = AndroidDoctorController.get(inst.targetContext)
        private val originalEnabled: Boolean
        private val results = LinkedBlockingQueue<Delivered>()
        private val statuses = ConcurrentLinkedQueue<DoctorRuntimeStatus>()
        private val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) { statuses.offer(status) }
            override fun onDoctorResult(result: DoctorUiResult) {
                results.offer(Delivered(result, controller.performanceCapturing))
            }
        }
        private val subscription = controller.subscribe(listener)
        private val directory = File(inst.targetContext.filesDir, "performance")
        private val ordinary = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
        private var activeLease: AndroidDoctorController.BenchmarkLease? = null
        private var performanceToken: Long? = null
        private var doctorHandle: DoctorExportHandle? = null
        private var blockedTarget: BlockingTarget? = null
        private var restoreMode: Int? = null

        init {
            idle()
            originalEnabled = controller.status().enabled
        }

        fun workerCaller() {
            reset(false)
            val lease = begin(Recorder.Mode.BENCHMARK_OFF)
            // These are actual calls on the instrumentation worker, without a MAIN wrapper.
            check(controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_OFF) == null)
            check(!controller.endPerformanceBenchmark(lease))
            check(main { controller.performance.resourceLease()?.mode } == Recorder.Mode.BENCHMARK_OFF)
            marker(Recorder.Mode.BENCHMARK_OFF)
            check(main { controller.endPerformanceBenchmark(lease) })
            activeLease = null
            idle()
            check(!controller.status().enabled && !controller.performanceCapturing)
        }

        fun queuedEnable() {
            var lease: AndroidDoctorController.BenchmarkLease? = null
            var action: Recorder.Action? = null
            var resource: Recorder.ResourceLease? = null
            blockedSnapshot(off = true) {
                main {
                    check(!controller.status().enabled)
                    // No lease exists when Enable is queued, so MAIN does not stop this later lease.
                    controller.setEnabled(true, subscription)
                    lease = checkNotNull(controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_OFF))
                    activeLease = lease
                    action = checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, 0L))
                    resource = checkNotNull(controller.performance.resourceLease())
                    check(resource!!.mode == Recorder.Mode.BENCHMARK_OFF)
                }
            }
            check(next(DoctorUiOperation.ENABLE).result.success)
            settle()
            check(controller.status().enabled && controller.status().collecting)
            main {
                check(!controller.endPerformanceBenchmark(checkNotNull(lease)))
                check(!controller.performance.isCurrent(checkNotNull(action)))
                check(!controller.performance.isCurrent(checkNotNull(resource)))
                check(controller.performance.resourceLease()?.mode == Recorder.Mode.DOCTOR_ON)
            }
            activeLease = null
            marker(Recorder.Mode.DOCTOR_ON)
        }

        fun pendingDisable() {
            var retained = emptyMap<String, ByteArray>()
            blockedSnapshot(off = false) {
                retained = files()
                main {
                    check(controller.status().collecting)
                    controller.setEnabled(false, subscription)
                    // The immutable published status is still ON; the real producer is already closed.
                    check(controller.status().collecting)
                    check(controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_ON) == null)
                    check(!controller.performanceCapturing)
                }
            }
            check(next(DoctorUiOperation.DISABLE).result.success)
            settle()
            check(!controller.status().enabled && !controller.status().collecting)
            main { check(controller.beginPerformanceAction(Recorder.Source.HARDWARE, 0L) == null) }
            sameFiles(retained, files())
        }

        fun supersededEnable() {
            var retained = emptyMap<String, ByteArray>()
            blockedSnapshot(off = true) {
                retained = files()
                main {
                    controller.setEnabled(true, subscription)
                    controller.setEnabled(false, subscription)
                }
            }
            val enabled = next(DoctorUiOperation.ENABLE)
            check(enabled.result.success && !enabled.capturing) { "superseded Enable reopened capture" }
            check(next(DoctorUiOperation.DISABLE).result.success)
            settle()
            check(!controller.status().enabled && !controller.performanceCapturing)
            main { check(controller.beginPerformanceAction(Recorder.Source.HARDWARE, 0L) == null) }
            sameFiles(retained, files())
        }

        fun recoveryReadFailure() {
            try {
                blockedSnapshot(off = true) {
                    restoreMode = Os.stat(directory.absolutePath).st_mode and 0xfff
                    Os.chmod(directory.absolutePath, 0xC0) // 0300: real owner write+execute, no directory read.
                    check(!directory.canRead() && directory.canWrite() && directory.canExecute() && directory.listFiles() == null) {
                        "recovery fixture requires actual directory read permission denial"
                    }
                    main { controller.setEnabled(true, subscription) }
                }
                check(next(DoctorUiOperation.ENABLE).result.success)
                settle()
                check(controller.status().enabled && controller.status().collecting)
                check(controller.performanceStatus().failure == InputPerformanceStore.Failure.IO)
                main {
                    check(!controller.performanceCapturing)
                    check(controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_ON) == null)
                }
                val written = controller.numericSnapshot().written
                main { controller.recordInputStarted() }
                idle()
                check(controller.numericSnapshot().written > written) { "performance recover failure killed v1 collection" }
            } finally {
                restoreDirectoryMode()
            }
            enabled(true)
            check(controller.performanceStatus().failure == null)
            marker(Recorder.Mode.DOCTOR_ON)
        }

        fun exportLocalFailure() {
            reset(true)
            marker(Recorder.Mode.DOCTOR_ON)
            check(command(DoctorUiOperation.MARK) { controller.markIssue(System.currentTimeMillis(), subscription) }.success)
            val prepared = command(DoctorUiOperation.PREPARE) { controller.prepareExport(subscription) }
            check(prepared.success)
            val handle = checkNotNull(prepared.export).handle.also { doctorHandle = it }
            val snapshot = prepare()
            val captured = snapshot.files.associate { it.name to File(directory, it.name).readBytes() }
            val lease = begin(Recorder.Mode.BENCHMARK_ON)
            val action = main {
                val operation = controller.beginOperation()
                check(operation > 0L)
                checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, operation))
            }
            val target = FailingTarget()
            val holdingTarget = BlockingTarget().also { blockedTarget = it }
            val savedPerformance = LinkedBlockingQueue<PerformanceResult>()
            var holdingSaveQueued = false
            controller.saveExport(handle, target, subscription)
            try {
                check(target.entered.await(10L, TimeUnit.SECONDS)) { "v1 provider did not reach its real write" }
                statuses.clear()
                // Both commands are queued before the failing write returns. The second real
                // stream keeps any pending health/input pump from refreshing away this status.
                controller.cancelExport(handle, subscription)
                controller.savePerformanceExport(snapshot.token, holdingTarget) { savedPerformance.offer(it) }
                holdingSaveQueued = true
                target.release.countDown()
                check(holdingTarget.entered.await(10L, TimeUnit.SECONDS)) { "post-cancel writer gate was not entered" }
                val saved = next(DoctorUiOperation.SAVE).result
                check(!saved.success && saved.failure == DoctorStoreFailure.IO_ERROR)
                check(target.attempted && target.closed && target.discarded)
                check(next(DoctorUiOperation.CANCEL_EXPORT).result.success)
                doctorHandle = null
                inst.waitForIdleSync()
                check(statuses.any {
                    it.enabled && it.collecting && !it.interrupted && !it.pendingClear && it.failure == DoctorStoreFailure.IO_ERROR
                }) { "provider failure was not published while v1 collection remained healthy" }
                main {
                    check(!controller.performance.isCurrent(action))
                    check(!controller.endPerformanceBenchmark(lease))
                    check(controller.beginPerformanceBenchmark(Recorder.Mode.BENCHMARK_ON) == null)
                }
                activeLease = null
            } finally {
                target.release.countDown()
                holdingTarget.release.countDown()
                if (holdingSaveQueued) {
                    val saved = savedPerformance.poll(10L, TimeUnit.SECONDS) ?: error("post-cancel save callback timeout")
                    check(saved.success && holdingTarget.closed)
                    performanceToken = null
                    blockedTarget = null
                    checkZip(captured, holdingTarget.bytes.toByteArray())
                }
            }
            idle()
            val written = controller.numericSnapshot().written
            main { controller.recordInputStarted() }
            idle()
            check(controller.numericSnapshot().written > written)
            enabled(true)
            marker(Recorder.Mode.DOCTOR_ON)
        }

        private fun <T> main(action: () -> T): T {
            val value = AtomicReference<T>()
            inst.runOnMainSync { value.set(action()) }
            return value.get()
        }

        private fun idle() {
            check(controller.awaitWriterIdleForTest(10_000L)) { "Controller boundary writer timeout" }
            inst.waitForIdleSync()
        }

        private fun settle() { idle(); idle() }

        private fun next(operation: DoctorUiOperation): Delivered {
            val delivered = results.poll(10L, TimeUnit.SECONDS) ?: error("Controller boundary $operation callback timeout")
            check(delivered.result.operation == operation) { "expected $operation, got ${delivered.result.operation}" }
            return delivered
        }

        private fun command(operation: DoctorUiOperation, action: () -> Unit): DoctorUiResult {
            main(action)
            val result = next(operation).result
            idle()
            return result
        }

        private fun enabled(value: Boolean) {
            check(command(if (value) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                controller.setEnabled(value, subscription)
            }.success)
            activeLease = null
        }

        private fun reset(on: Boolean) {
            enabled(false)
            check(command(DoctorUiOperation.CLEAR) { controller.clear(subscription) }.success)
            performanceToken = null
            doctorHandle = null
            enabled(on)
            main {
                controller.updateInputState(ordinary, DoctorEventMode.LIU, true)
                controller.performanceFieldChanged(ordinary, true)
            }
            settle()
        }

        private fun begin(mode: Recorder.Mode): AndroidDoctorController.BenchmarkLease {
            val lease = main { checkNotNull(controller.beginPerformanceBenchmark(mode)) }
            check(lease.token > 0L && lease.mode == mode)
            activeLease = lease
            idle()
            return lease
        }

        private fun marker(mode: Recorder.Mode): Recorder.Action {
            repeat(20) {
                var dropped = 0L
                val action = main {
                    dropped = controller.performance.snapshot().dropped
                    val operation = if (mode == Recorder.Mode.BENCHMARK_OFF) 0L else controller.beginOperation()
                    if (mode != Recorder.Mode.BENCHMARK_OFF) check(operation > 0L)
                    val value = checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, operation))
                    check(value.mode == mode)
                    if (mode != Recorder.Mode.BENCHMARK_OFF) {
                        check(value.doctorLink?.operationId == operation)
                        controller.recordTouch(operation, operation, 1, true, DoctorCallbackSource.KEY_ACTION, true, 0L)
                    } else check(value.doctorLink == null)
                    controller.recordPerformance(value, Recorder.Phase.LOOKUP, controller.performance.nowNs(), 0L, Recorder.Result.OK)
                    value
                }
                idle()
                if (files().filterKeys { it.endsWith("-spans.json") }.values.any { bytes ->
                    val document = JSONObject(String(bytes, Charsets.UTF_8))
                    val samples = document.getJSONArray("samples")
                    document.getString("mode") == mode.wireValue && (0 until samples.length()).any { index ->
                        samples.getJSONObject(index).getLong("actionSequence") == action.actionSequence
                    }
                }) return action
                check(controller.performance.snapshot().dropped > dropped) { "accepted marker vanished without declared loss" }
            }
            error("Controller boundary could not persist a marker in 20 bounded attempts")
        }

        private fun performance(action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
            val delivered = LinkedBlockingQueue<PerformanceResult>()
            action { delivered.offer(it) }
            return delivered.poll(10L, TimeUnit.SECONDS) ?: error("Controller boundary performance callback timeout")
        }

        private fun prepare(): PerformancePreparedExport {
            val result = performance(controller::preparePerformanceExport)
            check(result.success)
            return checkNotNull(result.prepared).also { performanceToken = it.token }
        }

        private fun blockedSnapshot(off: Boolean, action: () -> Unit) {
            reset(true)
            marker(Recorder.Mode.DOCTOR_ON)
            val snapshot = prepare()
            val captured = snapshot.files.associate { it.name to File(directory, it.name).readBytes() }
            if (off) enabled(false)
            val target = BlockingTarget().also { blockedTarget = it }
            val saved = LinkedBlockingQueue<PerformanceResult>()
            controller.savePerformanceExport(snapshot.token, target) { saved.offer(it) }
            try {
                check(target.entered.await(10L, TimeUnit.SECONDS)) { "real export writer did not reach its stream gate" }
                check(controller.performanceStatus().writerStale)
                action()
            } finally {
                target.release.countDown()
                val result = saved.poll(10L, TimeUnit.SECONDS) ?: error("gated save callback timeout")
                check(result.success && target.closed) { "gated immutable export failed: ${result.failure}" }
                performanceToken = null
                blockedTarget = null
                checkZip(captured, target.bytes.toByteArray())
            }
        }

        private fun files(): Map<String, ByteArray> = directory.listFiles().orEmpty().filter {
            it.isFile && it.name.matches(Regex("input-performance-[0-9a-f]{32}-(spans|context)\\.json"))
        }.associate { it.name to it.readBytes() }

        private fun restoreDirectoryMode() {
            restoreMode?.let { Os.chmod(directory.absolutePath, it) }
            restoreMode = null
        }

        fun close() {
            blockedTarget?.release?.countDown()
            try {
                restoreDirectoryMode()
                main {
                    activeLease?.let { controller.endPerformanceBenchmark(it) }
                    controller.performanceFieldChanged(null, false)
                    controller.updateInputState(null, DoctorEventMode.NONE, false)
                }
                performanceToken?.let { token -> performance { controller.cancelPerformanceExport(token, it) } }
                doctorHandle?.let { controller.cancelExport(it, null) }
                main { controller.setEnabled(originalEnabled, subscription) }
                settle()
            } finally {
                subscription.detach()
                listener.hashCode() // Keep the weak subscription's real consumer alive through cleanup.
            }
        }
    }

    private class BlockingTarget : DoctorExportTarget {
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        val bytes = ByteArrayOutputStream()
        @Volatile var closed = false
        override fun validate(): Boolean {
            check(Looper.myLooper() != Looper.getMainLooper())
            return true
        }
        override fun open(): OutputStream = object : OutputStream() {
            private fun gate() {
                entered.countDown()
                check(release.await(15L, TimeUnit.SECONDS)) { "Controller boundary destination release timeout" }
            }
            override fun write(value: Int) { gate(); bytes.write(value) }
            override fun write(value: ByteArray, offset: Int, length: Int) { gate(); bytes.write(value, offset, length) }
            override fun close() { closed = true }
        }
        override fun discard() = Unit
    }

    private class FailingTarget : DoctorExportTarget {
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        @Volatile var attempted = false
        @Volatile var closed = false
        @Volatile var discarded = false
        override fun validate() = true
        override fun open(): OutputStream = object : OutputStream() {
            private fun failWrite(): Nothing {
                attempted = true
                entered.countDown()
                check(release.await(15L, TimeUnit.SECONDS)) { "v1 provider failure release timeout" }
                throw IOException("boundary provider write failure")
            }
            override fun write(value: Int) = failWrite()
            override fun write(value: ByteArray, offset: Int, length: Int) = failWrite()
            override fun close() { closed = true }
        }
        override fun discard() { discarded = true }
    }

    private fun sameFiles(expected: Map<String, ByteArray>, actual: Map<String, ByteArray>) {
        check(expected.keys == actual.keys && expected.all { (name, bytes) -> bytes.contentEquals(actual.getValue(name)) }) {
            "revoked capture changed retained performance files"
        }
    }

    private fun checkZip(expected: Map<String, ByteArray>, bytes: ByteArray) {
        val zip = unzip(bytes)
        check(zip.keys == expected.keys + "manifest.json")
        expected.forEach { (name, captured) -> check(captured.contentEquals(zip.getValue(name))) }
    }

    private fun unzip(bytes: ByteArray): Map<String, ByteArray> = buildMap {
        ZipInputStream(bytes.inputStream()).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                check(entry.name !in this)
                put(entry.name, zip.readBytes())
                zip.closeEntry()
            }
        }
    }
}
