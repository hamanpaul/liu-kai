package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.os.Looper
import android.os.SystemClock
import android.system.Os
import android.text.InputType
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.InputPerformanceRecorder as Recorder
import com.hamanpaul.liukai.performance.InputPerformanceStore as Store
import com.hamanpaul.liukai.performance.PerformanceOperation
import com.hamanpaul.liukai.performance.PerformanceResult
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.security.MessageDigest
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.zip.ZipInputStream
import org.json.JSONObject

/** Component test of the real controller/writer/filesystem, not a Service input-chain test. */
internal object InputPerformanceWriterDeviceProbe {
    fun run(inst: Instrumentation, leavePendingClear: Boolean = false): String {
        val controller = AndroidDoctorController.get(inst.targetContext)
        check(controller.awaitWriterIdleForTest(10_000L)) { "component initial writer state timed out" }
        inst.waitForIdleSync()
        val wasEnabled = controller.status().enabled
        val results = LinkedBlockingQueue<DoctorUiResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        }
        val subscription = controller.subscribe(listener)
        val directory = File(inst.targetContext.filesDir, "performance")
        val ordinary = DoctorEditorState(inputType = InputType.TYPE_CLASS_TEXT, imeOptions = 0)
        fun idle() {
            check(controller.awaitWriterIdleForTest(10_000L)) { "component writer idle timed out" }
            check(controller.performance.snapshot().pendingSamples == 0) {
                "component writer idle acknowledged while accepted samples remained pending"
            }
            inst.waitForIdleSync()
        }
        fun doctor(operation: DoctorUiOperation, action: () -> Unit): DoctorUiResult {
            inst.runOnMainSync { action() }
            val result = results.poll(10L, TimeUnit.SECONDS) ?: error("component Doctor result timeout")
            check(result.operation == operation)
            idle()
            return result
        }
        fun enable() {
            check(doctor(DoctorUiOperation.ENABLE) { controller.setEnabled(true, subscription) }.success)
            inst.runOnMainSync {
                controller.updateInputState(ordinary, DoctorEventMode.LIU, true)
                controller.performanceFieldChanged(ordinary, true)
            }
        }
        fun record(): Recorder.Action {
            repeat(20) {
                var accepted: Recorder.Action? = null
                inst.runOnMainSync {
                    val droppedBefore = controller.performance.snapshot().dropped
                    val operation = controller.beginOperation()
                    check(operation > 0L)
                    val action = checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, operation))
                    check(action.doctorLink?.operationId == operation)
                    val started = controller.performance.nowNs()
                    controller.recordPerformance(action, Recorder.Phase.LOOKUP, started, 0L, Recorder.Result.OK)
                    if (controller.performance.recentSamples().any { sample -> sample.actionSequence == action.actionSequence }) {
                        accepted = action
                    } else {
                        // A bounded nonblocking recorder may lose a tryLock attempt. It must say so.
                        check(controller.performance.snapshot().dropped > droppedBefore) {
                            "component silently lost a numeric sample without declaring loss"
                        }
                    }
                }
                accepted?.let { action -> return action }
                inst.waitForIdleSync()
            }
            error("component could not accept any numeric sample in 20 bounded attempts")
        }
        fun enqueueIdentifiedTouch(): Recorder.DoctorLink {
            check(Looper.myLooper() == Looper.getMainLooper())
            val operation = controller.beginOperation()
            check(operation > 0L)
            val link = checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, operation)?.doctorLink)
            controller.recordTouch(operation, 0L, 1, true, DoctorCallbackSource.DISPATCH, true, 0L)
            return link
        }
        fun files(): Map<String, ByteArray> = directory.listFiles().orEmpty().filter {
            it.isFile && it.name.matches(Regex("input-performance-[0-9a-f]{32}-(spans|context)\\.json"))
        }.associate { it.name to it.readBytes() }
        fun performance(action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
            val queue = LinkedBlockingQueue<PerformanceResult>()
            action { result ->
                check(Looper.myLooper() == Looper.getMainLooper())
                queue.offer(result)
            }
            return queue.poll(10L, TimeUnit.SECONDS) ?: error("component performance callback timed out")
        }
        fun prepare() = performance(controller::preparePerformanceExport).also {
            check(it.operation == PerformanceOperation.PREPARE && it.success && it.prepared != null)
        }.prepared!!
        try {
            enable()
            check(doctor(DoctorUiOperation.CLEAR) { controller.clear(subscription) }.success)
            val marker = record()
            idle()
            val persisted = files()
            check(persisted.isNotEmpty()) { "component accepted a numeric sample but permanent writer wrote no performance files" }
            val spans = persisted.filterKeys { it.endsWith("-spans.json") }.values.map {
                JSONObject(String(it, Charsets.UTF_8))
            }
            check(spans.any { doc ->
                doc.getJSONArray("samples").let { samples -> (0 until samples.length()).any { index ->
                    samples.getJSONObject(index).getJSONObject("doctorLink").getLong("operationId") == marker.doctorLink!!.operationId
                } }
            }) { "component persisted data did not contain the actual producer operation" }
            spans.forEach { doc ->
                check(doc.getString("mode") == "doctor_on")
                val build = doc.getJSONObject("build")
                check(build.getString("version") == BuildConfig.VERSION_NAME)
                check(build.getString("sourceCommit") == BuildConfig.DOCTOR_SOURCE_COMMIT)
                check(build.getString("sourceOrigin") == BuildConfig.DOCTOR_SOURCE_COMMIT_ORIGIN)
            }

            var mainWaitRejected = false
            inst.runOnMainSync {
                try { controller.awaitWriterIdleForTest(0L) }
                catch (_: IllegalStateException) { mainWaitRejected = true }
            }
            check(mainWaitRejected) { "writer barrier accepted a MAIN wait that could deadlock callbacks" }

            // A detached consumer can throw after receiving a valid preview. Its failure must
            // not kill MAIN or the permanent writer; the next preview replaces its bounded pin.
            val throwingConsumer = LinkedBlockingQueue<PerformanceResult>()
            controller.preparePerformanceExport { result ->
                throwingConsumer.offer(result)
                throw IllegalStateException("synthetic detached performance consumer")
            }
            val orphaned = throwingConsumer.poll(10L, TimeUnit.SECONDS)
                ?: error("throwing consumer never received its callback")
            check(orphaned.success && orphaned.prepared != null)
            inst.waitForIdleSync()

            val reviewed = prepare()
            check(reviewed.token != orphaned.prepared!!.token)
            check(reviewed.files.isNotEmpty() && reviewed.summary.sampleCount >= 1L)
            check(reviewed.summary.rawBytes <= 8_388_608L && reviewed.files.size <= 128)
            check(reviewed.expiresAtElapsedMs > SystemClock.elapsedRealtime())
            val captured = reviewed.files.associate { it.name to File(directory, it.name).readBytes() }
            reviewed.files.forEach { info ->
                val bytes = captured.getValue(info.name)
                check(info.sizeBytes == bytes.size.toLong() && info.sha256 == sha256(bytes))
            }
            record()
            idle()
            val target = MemoryTarget()
            val saved = performance { callback -> controller.savePerformanceExport(reviewed.token, target, callback) }
            check(saved.operation == PerformanceOperation.SAVE && saved.success && target.closed && target.openCount == 1)
            val zipped = unzip(target.bytes())
            check(zipped.keys == captured.keys + "manifest.json")
            captured.forEach { (name, bytes) -> check(zipped.getValue(name).contentEquals(bytes)) }
            val staleTarget = MemoryTarget()
            val stale = performance { callback -> controller.savePerformanceExport(reviewed.token, staleTarget, callback) }
            check(!stale.success && stale.failure == Store.Failure.STALE_SNAPSHOT && staleTarget.openCount == 0)

            val cancelled = prepare()
            check(performance { callback -> controller.cancelPerformanceExport(cancelled.token, callback) }.success)
            check(!performance { callback -> controller.savePerformanceExport(cancelled.token, MemoryTarget(), callback) }.success)
            val retry = prepare()
            val invalid = MemoryTarget(valid = false)
            val invalidResult = performance { callback -> controller.savePerformanceExport(retry.token, invalid, callback) }
            check(!invalidResult.success && invalidResult.failure == Store.Failure.INVALID_DATA && invalid.openCount == 0)
            val fault = MemoryTarget(failWrites = true)
            val faultResult = performance { callback -> controller.savePerformanceExport(retry.token, fault, callback) }
            check(!faultResult.success && faultResult.failure == Store.Failure.IO && fault.closed)
            check(performance { callback -> controller.savePerformanceExport(retry.token, MemoryTarget(), callback) }.success)

            // Two independent callers can request clear while a prior, already-authorized
            // export occupies the writer. Only the latest clear may release the shared intent.
            val blockedPreview = prepare()
            val entered = CountDownLatch(1)
            val release = CountDownLatch(1)
            var raceTargetClosed = false
            val blockedTarget = object : DoctorExportTarget {
                override fun validate() = true
                override fun open(): OutputStream = object : OutputStream() {
                    private fun gate() {
                        entered.countDown()
                        check(release.await(10L, TimeUnit.SECONDS)) { "clear-ordering destination stayed blocked" }
                    }
                    override fun write(value: Int) = gate()
                    override fun write(bytes: ByteArray, offset: Int, length: Int) = gate()
                    override fun close() { raceTargetClosed = true }
                }
                override fun discard() = Unit
            }
            val raceSaved = LinkedBlockingQueue<PerformanceResult>()
            val beforeClearEpoch = controller.status().epoch
            var replacedFiles = emptySet<String>()
            var queuedIdentity: Recorder.DoctorLink? = null
            controller.savePerformanceExport(blockedPreview.token, blockedTarget) { raceSaved.offer(it) }
            try {
                check(entered.await(10L, TimeUnit.SECONDS)) { "clear-ordering writer never entered destination" }
                replacedFiles = files().keys
                inst.runOnMainSync {
                    val before = controller.numericSnapshot().queueDepth
                    queuedIdentity = enqueueIdentifiedTouch()
                    check(controller.numericSnapshot().queueDepth > before) { "clear-ordering fixture had no queued input" }
                    controller.clear(subscription)
                    controller.clear(subscription)
                }
            } finally { release.countDown() }
            check(raceSaved.poll(10L, TimeUnit.SECONDS)?.success == true && raceTargetClosed)
            val supersededClear = results.poll(10L, TimeUnit.SECONDS) ?: error("first clear did not complete")
            val latestClear = results.poll(10L, TimeUnit.SECONDS) ?: error("latest clear did not complete")
            check(supersededClear.operation == DoctorUiOperation.CLEAR && !supersededClear.success &&
                supersededClear.failure == DoctorStoreFailure.CLEAR_INCOMPLETE)
            check(latestClear.operation == DoctorUiOperation.CLEAR && latestClear.success)
            idle()
            check(controller.status().collecting && !controller.status().pendingClear &&
                !controller.performanceStatus().pendingClear && controller.status().epoch > beforeClearEpoch)
            check(controller.numericSnapshot().queueDepth == 0L)
            // A resumed resource poll may create a fresh empty batch; only old files must be gone.
            check(files().keys.intersect(replacedFiles).isEmpty())
            check(!File(inst.targetContext.filesDir, "doctor-performance-clear.pending").exists())
            var freshIdentity: Recorder.DoctorLink? = null
            inst.runOnMainSync { freshIdentity = enqueueIdentifiedTouch() }
            idle()
            val afterClearRecords = DoctorActionsDeviceProbe.doctorRecordsSince(inst.targetContext, emptyMap())
            fun hasIdentity(link: Recorder.DoctorLink): Boolean = afterClearRecords.any {
                it.producerId == link.producerId && it.sessionId == link.sessionId &&
                    it.epoch == link.epoch && it.operationId == link.operationId
            }
            check(!hasIdentity(checkNotNull(queuedIdentity))) { "superseded queued operation was persisted after clear" }
            check(hasIdentity(checkNotNull(freshIdentity))) { "fresh operation was not persisted after latest clear" }

            val old = record()
            idle() // Pin this sample on disk before testing disable's persisted-data retention.
            check(doctor(DoctorUiOperation.DISABLE) { controller.setEnabled(false, subscription) }.success)
            val disabledFiles = files()
            check(disabledFiles.isNotEmpty())
            inst.runOnMainSync {
                controller.recordPerformance(old, Recorder.Phase.ACTION_RETURN, old.startNs, 0L, Recorder.Result.OK)
                check(controller.beginPerformanceAction(Recorder.Source.HARDWARE, old.doctorLink!!.operationId) == null)
            }
            idle()
            check(sameFiles(disabledFiles, files())) { "disable deleted raw data or allowed a stale batch after acknowledgment" }

            enable()
            val staleAfterClear = prepare()
            check(doctor(DoctorUiOperation.MARK) {
                controller.markIssue(System.currentTimeMillis(), subscription)
            }.success)
            val v1BeforeClear = doctor(DoctorUiOperation.PREPARE) { controller.prepareExport(subscription) }
            check(v1BeforeClear.success && v1BeforeClear.export != null)
            val originalMode = Os.stat(directory.absolutePath).st_mode and 511
            try {
                Os.chmod(directory.absolutePath, 320)
                val cleared = doctor(DoctorUiOperation.CLEAR) { controller.clear(subscription) }
                check(!cleared.success && cleared.failure == DoctorStoreFailure.CLEAR_INCOMPLETE)
                check(controller.performanceStatus().pendingClear && controller.performanceStatus().failure == Store.Failure.IO)
                check(!controller.performanceCapturing && files().isNotEmpty())
                check(controller.status().pendingClear && !controller.status().collecting) {
                    "partial combined clear allowed v1 collection to continue"
                }
                check(File(inst.targetContext.filesDir, "doctor-performance-clear.pending").isFile) {
                    "partial combined clear has no durable parent intent"
                }
                val writtenBeforePendingInput = controller.numericSnapshot().written
                inst.runOnMainSync { controller.recordInputStarted() }
                idle()
                check(controller.numericSnapshot().written == writtenBeforePendingInput) {
                    "partial combined clear allowed new v1 writes"
                }
                val blockedMark = doctor(DoctorUiOperation.MARK) {
                    controller.markIssue(System.currentTimeMillis(), subscription)
                }
                val blockedPrepare = doctor(DoctorUiOperation.PREPARE) { controller.prepareExport(subscription) }
                val blockedV1Target = MemoryTarget()
                val blockedSave = doctor(DoctorUiOperation.SAVE) {
                    controller.saveExport(v1BeforeClear.export!!.handle, blockedV1Target, subscription)
                }
                check(listOf(blockedMark, blockedPrepare, blockedSave).all {
                    !it.success && it.failure == DoctorStoreFailure.CLEAR_INCOMPLETE
                } && blockedV1Target.openCount == 0) { "pending combined clear allowed v1 mark/export access" }
                val bypass = doctor(DoctorUiOperation.ENABLE) { controller.setEnabled(true, subscription) }
                check(!bypass.success && bypass.failure == DoctorStoreFailure.CLEAR_INCOMPLETE &&
                    controller.status().pendingClear && !controller.status().collecting) {
                    "enable bypassed pending combined clear"
                }
                val rejected = MemoryTarget()
                check(!performance { callback -> controller.savePerformanceExport(staleAfterClear.token, rejected, callback) }.success)
                check(rejected.openCount == 0)
            } finally { Os.chmod(directory.absolutePath, originalMode) }
            if (leavePendingClear) return "Input performance COMPONENT pending-clear restart phase 1 persisted; both producers blocked."
            check(doctor(DoctorUiOperation.CLEAR) { controller.clear(subscription) }.success)
            check(files().isEmpty() && !controller.performanceStatus().pendingClear)
            check(!File(inst.targetContext.filesDir, "doctor-performance-clear.pending").exists())

            record()
            idle()
            val appendMode = Os.stat(directory.absolutePath).st_mode and 511
            try {
                Os.chmod(directory.absolutePath, 320)
                record()
                idle()
                check(controller.performanceStatus().failure == Store.Failure.IO)
                check(controller.status().collecting) { "performance I/O fault stopped the v1 writer" }
                val before = controller.numericSnapshot().written
                inst.runOnMainSync { controller.recordInputStarted() }
                idle()
                check(controller.numericSnapshot().written > before) { "v1 writer did not survive performance failure" }
            } finally { Os.chmod(directory.absolutePath, appendMode) }
            check(doctor(DoctorUiOperation.CLEAR) { controller.clear(subscription) }.success)
            check(controller.performanceStatus().failure == null && files().isEmpty())
            return "Input performance COMPONENT writer/real operation/files/immutable export/disable/clear/fault isolation verified; not a Service-chain test."
        } finally {
            try {
                inst.runOnMainSync {
                    controller.performanceFieldChanged(null, false)
                    controller.updateInputState(null, DoctorEventMode.NONE, false)
                }
                if (!leavePendingClear) {
                    doctor(if (wasEnabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                        controller.setEnabled(wasEnabled, subscription)
                    }
                }
            } finally { subscription.detach() }
        }
    }

    /** Run in a fresh app process after run(inst, leavePendingClear=true), before successful retry. */
    fun recoverPendingClear(inst: Instrumentation): String {
        val intent = File(inst.targetContext.filesDir, "doctor-performance-clear.pending")
        check(intent.isFile) { "restart probe needs a real failed-clear intent from phase 1" }
        val controller = AndroidDoctorController.get(inst.targetContext)
        check(controller.awaitWriterIdleForTest(10_000L))
        inst.waitForIdleSync()
        check(controller.status().pendingClear && !controller.status().collecting &&
            controller.performanceStatus().pendingClear && !controller.performanceCapturing) {
            "fresh process resumed collection despite durable combined-clear intent"
        }
        val results = LinkedBlockingQueue<DoctorUiResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        }
        val subscription = controller.subscribe(listener)
        fun idle() { check(controller.awaitWriterIdleForTest(10_000L)); inst.waitForIdleSync() }
        fun command(operation: DoctorUiOperation, action: () -> Unit): DoctorUiResult {
            inst.runOnMainSync { action() }
            val result = results.poll(10L, TimeUnit.SECONDS) ?: error("restart control timed out")
            check(result.operation == operation)
            idle()
            return result
        }
        try {
            val before = controller.numericSnapshot().written
            inst.runOnMainSync {
                val ordinary = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
                controller.updateInputState(ordinary, DoctorEventMode.LIU, true)
                controller.performanceFieldChanged(ordinary, true)
                controller.recordInputStarted()
                check(controller.beginOperation() == 0L)
            }
            idle()
            check(controller.numericSnapshot().written == before)
            val enabled = command(DoctorUiOperation.ENABLE) { controller.setEnabled(true, subscription) }
            check(!enabled.success && enabled.failure == DoctorStoreFailure.CLEAR_INCOMPLETE)
            check(controller.status().pendingClear && !controller.status().collecting && intent.isFile)
            check(command(DoctorUiOperation.CLEAR) { controller.clear(subscription) }.success)
            check(!intent.exists() && !controller.status().pendingClear && controller.status().collecting)
            val recovered = controller.numericSnapshot().written
            inst.runOnMainSync { controller.recordInputStarted() }
            idle()
            check(controller.numericSnapshot().written > recovered)
            return "Input performance COMPONENT pending-clear restart phase 2 blocked enable/input then cleared both stores and resumed."
        } finally {
            inst.runOnMainSync {
                controller.performanceFieldChanged(null, false)
                controller.updateInputState(null, DoctorEventMode.NONE, false)
            }
            subscription.detach()
        }
    }

    private class MemoryTarget(private val valid: Boolean = true, private val failWrites: Boolean = false) : DoctorExportTarget {
        private val data = ByteArrayOutputStream()
        var openCount = 0
        var closed = false
        override fun validate(): Boolean {
            check(Looper.myLooper() != Looper.getMainLooper())
            return valid
        }
        override fun open(): OutputStream {
            check(Looper.myLooper() != Looper.getMainLooper())
            openCount++
            return object : OutputStream() {
                override fun write(value: Int) {
                    if (failWrites) throw IOException("component destination fault")
                    data.write(value)
                }
                override fun write(bytes: ByteArray, offset: Int, length: Int) {
                    if (failWrites) throw IOException("component destination fault")
                    data.write(bytes, offset, length)
                }
                override fun close() { closed = true; data.close() }
            }
        }
        override fun discard() = Unit
        fun bytes() = data.toByteArray()
    }

    private fun sameFiles(a: Map<String, ByteArray>, b: Map<String, ByteArray>) =
        a.keys == b.keys && a.all { (name, bytes) -> bytes.contentEquals(b.getValue(name)) }
    private fun sha256(bytes: ByteArray) = MessageDigest.getInstance("SHA-256").digest(bytes)
        .joinToString("") { "%02x".format(it.toInt() and 255) }
    private fun unzip(bytes: ByteArray): Map<String, ByteArray> = buildMap {
        ZipInputStream(ByteArrayInputStream(bytes)).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                check(!entry.isDirectory && !containsKey(entry.name))
                put(entry.name, zip.readBytes())
                zip.closeEntry()
            }
        }
    }
}
