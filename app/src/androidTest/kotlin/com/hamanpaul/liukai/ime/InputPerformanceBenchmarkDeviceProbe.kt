package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.os.SystemClock
import android.system.Os
import android.text.InputType
import android.view.inputmethod.EditorInfo
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.InputPerformanceRecorder as Recorder
import java.io.File
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import org.json.JSONObject

/** Numeric Controller/writer/filesystem component fixture, not a Service-chain or timing run. */
internal object InputPerformanceBenchmarkDeviceProbe {
    fun run(inst: Instrumentation): String {
        val controller = AndroidDoctorController.get(inst.targetContext)
        check(controller.awaitWriterIdleForTest(10_000L))
        inst.waitForIdleSync()
        val wasEnabled = controller.status().enabled
        val results = LinkedBlockingQueue<DoctorUiResult>()
        val consentEvents = ConcurrentLinkedQueue<Boolean>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) { consentEvents.add(status.enabled) }
            override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        }
        val subscription = controller.subscribe(listener)
        val directory = File(inst.targetContext.filesDir, "performance")
        val ordinary = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
        var active: AndroidDoctorController.BenchmarkLease? = null
        var passed = 0
        fun idle() { check(controller.awaitWriterIdleForTest(10_000L)); inst.waitForIdleSync() }
        fun command(operation: DoctorUiOperation, action: () -> Unit): DoctorUiResult {
            inst.runOnMainSync { action() }
            val result = results.poll(10L, TimeUnit.SECONDS) ?: error("benchmark component control timed out")
            check(result.operation == operation)
            idle()
            return result
        }
        fun enabled(value: Boolean) {
            check(command(if (value) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                controller.setEnabled(value, subscription)
            }.success)
            active = null
        }
        fun clear() {
            check(command(DoctorUiOperation.CLEAR) { controller.clear(subscription) }.success)
            active = null
        }
        fun scope(editor: DoctorEditorState?) {
            inst.runOnMainSync {
                controller.updateInputState(editor, DoctorEventMode.LIU, true)
                controller.performanceFieldChanged(editor, true)
            }
            idle()
        }
        fun begin(mode: Recorder.Mode): AndroidDoctorController.BenchmarkLease? {
            inst.waitForIdleSync()
            val before = controller.status().enabled
            consentEvents.clear()
            var lease: AndroidDoctorController.BenchmarkLease? = null
            inst.runOnMainSync { lease = controller.beginPerformanceBenchmark(mode) }
            idle()
            check(controller.status().enabled == before && consentEvents.all { it == before }) {
                "benchmark begin changed Doctor consent"
            }
            lease?.let { check(it.token > 0L && it.mode == mode); active = it }
            return lease
        }
        fun end(lease: AndroidDoctorController.BenchmarkLease): Boolean {
            inst.waitForIdleSync()
            val before = controller.status().enabled
            consentEvents.clear()
            var ended = false
            inst.runOnMainSync { ended = controller.endPerformanceBenchmark(lease) }
            idle()
            check(controller.status().enabled == before && consentEvents.all { it == before }) {
                "benchmark end changed Doctor consent"
            }
            if (ended && active?.token == lease.token) active = null
            return ended
        }
        fun files(): Map<String, ByteArray> = directory.listFiles().orEmpty().filter {
            it.isFile && it.name.matches(Regex("input-performance-[0-9a-f]{32}-(spans|context)\\.json"))
        }.associate { it.name to it.readBytes() }
        fun unchanged(before: Map<String, ByteArray>, label: String) {
            val after = files()
            check(before.keys == after.keys && before.all { (name, bytes) -> bytes.contentEquals(after.getValue(name)) }) {
                "benchmark component wrote data in $label"
            }
        }
        fun resourceCount(mode: Recorder.Mode): Int {
            val documents = files().mapValues { JSONObject(String(it.value, Charsets.UTF_8)) }
            return documents.filterKeys { it.endsWith("-context.json") }.values.sumOf { context ->
                val span = documents.getValue(context.getString("spanFile"))
                if (span.getString("mode") == mode.wireValue) context.optJSONArray("resources")?.length() ?: 0 else 0
            }
        }
        fun rows(action: Recorder.Action): List<Pair<String, JSONObject>> = files()
            .filterKeys { it.endsWith("-spans.json") }.values.flatMap { bytes ->
                val span = JSONObject(String(bytes, Charsets.UTF_8))
                val samples = span.getJSONArray("samples")
                (0 until samples.length()).map { index -> span.getString("mode") to samples.getJSONObject(index) }
            }.filter { it.second.getLong("actionSequence") == action.actionSequence }
        fun marker(mode: Recorder.Mode): Recorder.Action {
            repeat(20) {
                var attempted: Recorder.Action? = null
                var dropped = 0L
                inst.runOnMainSync {
                    dropped = controller.performance.snapshot().dropped
                    val operation = if (mode == Recorder.Mode.BENCHMARK_OFF) 123L else controller.beginOperation()
                    if (mode != Recorder.Mode.BENCHMARK_OFF) check(operation > 0L)
                    val action = checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, operation))
                    check(action.mode == mode)
                    if (mode == Recorder.Mode.BENCHMARK_OFF) check(action.doctorLink == null)
                    else {
                        val link = checkNotNull(action.doctorLink)
                        check(link.producerId > 0L && link.sessionId > 0L && link.epoch == controller.status().epoch &&
                            link.operationId == operation)
                        controller.recordTouch(operation, operation, 1, true, DoctorCallbackSource.KEY_ACTION, true, 0L)
                    }
                    val start = controller.performance.nowNs()
                    controller.recordPerformance(action, Recorder.Phase.LOOKUP, start, 0L, Recorder.Result.OK)
                    attempted = action
                }
                idle()
                val action = checkNotNull(attempted)
                // Durability is the oracle; a 250 ms preview window is not an acceptance counter.
                if (rows(action).isNotEmpty()) return action
                check(controller.performance.snapshot().dropped > dropped) { "numeric marker silently vanished" }
            }
            error("benchmark component could not accept a numeric marker in 20 attempts")
        }
        fun persisted(action: Recorder.Action, mode: Recorder.Mode) {
            idle()
            val persistedRows = rows(action)
            check(persistedRows.isNotEmpty() && persistedRows.all { it.first == mode.wireValue })
            persistedRows.forEach { (_, sample) ->
                if (mode == Recorder.Mode.BENCHMARK_OFF) check(sample.isNull("doctorLink"))
                else {
                    val expected = checkNotNull(action.doctorLink)
                    val actual = sample.getJSONObject("doctorLink")
                    check(actual.getLong("producerId") == expected.producerId && actual.getLong("sessionId") == expected.sessionId &&
                        actual.getLong("epoch") == expected.epoch && actual.getLong("operationId") == expected.operationId)
                }
            }
        }
        fun case(name: String, action: () -> Unit) {
            try { action(); passed++ } catch (failure: Throwable) {
                throw AssertionError("benchmark COMPONENT case=$name: ${failure.message}", failure)
            }
        }
        try {
            case("mode-and-consent-guards") {
                enabled(false); clear(); scope(ordinary)
                check(begin(Recorder.Mode.DOCTOR_ON) == null)
                check(begin(Recorder.Mode.BENCHMARK_ON) == null)
                check(!controller.status().enabled && controller.performance.resourceLease() == null)
                enabled(true); scope(ordinary)
                check(begin(Recorder.Mode.DOCTOR_ON) == null)
                check(begin(Recorder.Mode.BENCHMARK_OFF) == null)
                check(controller.status().enabled && controller.status().collecting)
                check(controller.performance.resourceLease()?.mode == Recorder.Mode.DOCTOR_ON)
            }
            case("full-off-has-no-timing-or-resources") {
                enabled(false); clear(); scope(ordinary)
                val retained = files()
                val dropped = controller.performance.snapshot().dropped
                inst.runOnMainSync {
                    check(controller.beginPerformanceAction(Recorder.Source.HARDWARE, 123L) == null)
                    check(controller.performance.resourceLease() == null)
                }
                SystemClock.sleep(1_250L); idle()
                unchanged(retained, "complete OFF")
                check(controller.performance.snapshot().pendingSamples == 0 && controller.performance.snapshot().dropped == dropped)
            }
            case("off-benchmark-null-link-writer-publish-and-resources") {
                val lease = checkNotNull(begin(Recorder.Mode.BENCHMARK_OFF)) { "healthy Doctor OFF rejected benchmark OFF" }
                repeat(3) { idle(); check(controller.performance.resourceLease()?.mode == Recorder.Mode.BENCHMARK_OFF) }
                persisted(marker(Recorder.Mode.BENCHMARK_OFF), Recorder.Mode.BENCHMARK_OFF)
                val deadline = SystemClock.elapsedRealtime() + 5_000L
                while (resourceCount(Recorder.Mode.BENCHMARK_OFF) == 0 && SystemClock.elapsedRealtime() < deadline) {
                    SystemClock.sleep(100L); idle()
                }
                check(resourceCount(Recorder.Mode.BENCHMARK_OFF) > 0)
                check(!controller.status().enabled && !controller.status().collecting)
                check(end(lease) && controller.performance.resourceLease() == null)
            }
            case("on-benchmark-actual-v1-group-and-normal-restore") {
                enabled(true); clear(); scope(ordinary)
                val lease = checkNotNull(begin(Recorder.Mode.BENCHMARK_ON))
                repeat(3) { idle(); check(controller.performance.resourceLease()?.mode == Recorder.Mode.BENCHMARK_ON) }
                val action = marker(Recorder.Mode.BENCHMARK_ON)
                persisted(action, Recorder.Mode.BENCHMARK_ON)
                val link = checkNotNull(action.doctorLink)
                val actualV1 = File(inst.targetContext.filesDir, "doctor/records").listFiles().orEmpty()
                    .filter { it.isFile && it.name.startsWith("doctor-record-") }.flatMap { file ->
                        file.readLines().mapNotNull { line -> runCatching { JSONObject(line) }.getOrNull() }
                    }.firstOrNull { row -> row.optLong("operationId", -1L) == link.operationId && row.optLong("epoch", -1L) == link.epoch }
                check(actualV1 != null && actualV1.getLong("producerId") == link.producerId &&
                    actualV1.getLong("sessionId") == link.sessionId) { "benchmark ON link did not match an actual v1 producer record" }
                check(end(lease) && controller.status().enabled && controller.status().collecting)
                check(controller.performance.resourceLease()?.mode == Recorder.Mode.DOCTOR_ON)
                persisted(marker(Recorder.Mode.DOCTOR_ON), Recorder.Mode.DOCTOR_ON)
            }
            case("nested-and-stale-end-cannot-stop-new-lease") {
                enabled(false); clear(); scope(ordinary)
                val old = checkNotNull(begin(Recorder.Mode.BENCHMARK_OFF))
                check(begin(Recorder.Mode.BENCHMARK_OFF) == null)
                check(controller.performance.resourceLease()?.mode == Recorder.Mode.BENCHMARK_OFF)
                check(end(old))
                val fresh = checkNotNull(begin(Recorder.Mode.BENCHMARK_OFF))
                check(fresh.token != old.token)
                check(!end(old))
                persisted(marker(Recorder.Mode.BENCHMARK_OFF), Recorder.Mode.BENCHMARK_OFF)
                check(end(fresh) && !end(fresh))
            }
            case("set-enabled-including-same-value-invalidates-benchmark") {
                for (on in listOf(false, true)) {
                    enabled(on); clear(); scope(ordinary)
                    val mode = if (on) Recorder.Mode.BENCHMARK_ON else Recorder.Mode.BENCHMARK_OFF
                    val lease = checkNotNull(begin(mode))
                    val action = marker(mode)
                    enabled(on)
                    check(!end(lease) && !controller.performance.isCurrent(action))
                    if (on) check(controller.performance.resourceLease()?.mode == Recorder.Mode.DOCTOR_ON)
                    else {
                        check(controller.performance.resourceLease() == null)
                        val retained = files(); SystemClock.sleep(1_250L); idle(); unchanged(retained, "OFF after setEnabled")
                    }
                }
            }
            case("clear-invalidates-action-resource-and-benchmark-without-changing-consent") {
                for (on in listOf(false, true)) {
                    enabled(on); scope(ordinary)
                    val mode = if (on) Recorder.Mode.BENCHMARK_ON else Recorder.Mode.BENCHMARK_OFF
                    val lease = checkNotNull(begin(mode))
                    val action = marker(mode)
                    val resource = checkNotNull(controller.performance.resourceLease())
                    val result = command(DoctorUiOperation.CLEAR) {
                        controller.clear(subscription)
                        check(!controller.endPerformanceBenchmark(lease)) { "stale end bypassed an in-flight clear" }
                    }
                    active = null
                    check(result.success && controller.status().enabled == on)
                    check(!end(lease) && !controller.performance.isCurrent(action) && !controller.performance.isCurrent(resource))
                    check(files().isEmpty())
                    if (on) check(controller.performance.resourceLease()?.mode == Recorder.Mode.DOCTOR_ON)
                    else check(controller.performance.resourceLease() == null)
                }
            }
            case("scope-changes-preserve-benchmark-but-revoke-action-and-resource-data") {
                enabled(false); clear(); scope(ordinary)
                val lease = checkNotNull(begin(Recorder.Mode.BENCHMARK_OFF))
                val action = marker(Recorder.Mode.BENCHMARK_OFF)
                val resource = checkNotNull(controller.performance.resourceLease())
                scope(ordinary)
                check(!controller.performance.isCurrent(action) && !controller.performance.isCurrent(resource))
                check(controller.performance.resourceLease()?.mode == Recorder.Mode.BENCHMARK_OFF)
                for (editor in listOf(
                    DoctorEditorState(InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD, 0),
                    DoctorEditorState(InputType.TYPE_CLASS_TEXT, EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING), null,
                )) {
                    scope(editor)
                    val retained = files()
                    val dropped = controller.performance.snapshot().dropped
                    inst.runOnMainSync {
                        check(controller.beginPerformanceAction(Recorder.Source.HARDWARE, 123L) == null)
                        controller.recordPerformance(action, Recorder.Phase.ACTION_RETURN, action.startNs, 0L, Recorder.Result.OK)
                    }
                    SystemClock.sleep(1_250L); idle()
                    unchanged(retained, "restricted benchmark scope")
                    check(controller.performance.resourceLease() == null && controller.performance.snapshot().dropped == dropped)
                }
                scope(ordinary)
                check(controller.performance.resourceLease()?.mode == Recorder.Mode.BENCHMARK_OFF)
                persisted(marker(Recorder.Mode.BENCHMARK_OFF), Recorder.Mode.BENCHMARK_OFF)
                check(end(lease) && !controller.status().enabled)
            }
            case("pending-clear-rejects-begin-and-stale-end") {
                enabled(false); clear(); scope(ordinary)
                val lease = checkNotNull(begin(Recorder.Mode.BENCHMARK_OFF))
                persisted(marker(Recorder.Mode.BENCHMARK_OFF), Recorder.Mode.BENCHMARK_OFF)
                val original = Os.stat(directory.absolutePath).st_mode and 511
                try {
                    Os.chmod(directory.absolutePath, 320)
                    val result = command(DoctorUiOperation.CLEAR) { controller.clear(subscription) }
                    check(!result.success && result.failure == DoctorStoreFailure.CLEAR_INCOMPLETE)
                    check(controller.status().pendingClear && !controller.status().enabled)
                    check(!end(lease) && begin(Recorder.Mode.BENCHMARK_OFF) == null)
                    check(controller.performance.resourceLease() == null)
                } finally { Os.chmod(directory.absolutePath, original) }
                clear()
                check(!controller.status().enabled && files().isEmpty())
            }
            case("real-perf-and-v1-collection-failures-revoke-benchmark") {
                enabled(true); clear(); scope(ordinary)
                val perfLease = checkNotNull(begin(Recorder.Mode.BENCHMARK_ON))
                persisted(marker(Recorder.Mode.BENCHMARK_ON), Recorder.Mode.BENCHMARK_ON)
                val original = Os.stat(directory.absolutePath).st_mode and 511
                try {
                    Os.chmod(directory.absolutePath, 320)
                    inst.runOnMainSync {
                        val operation = controller.beginOperation()
                        controller.beginPerformanceAction(Recorder.Source.HARDWARE, operation)?.let { action ->
                            controller.recordPerformance(action, Recorder.Phase.LOOKUP, controller.performance.nowNs(), 0L, Recorder.Result.OK)
                        }
                    }
                    idle()
                    check(controller.performanceStatus().failure != null && controller.status().collecting)
                    check(!end(perfLease) && controller.performance.resourceLease() == null)
                } finally { Os.chmod(directory.absolutePath, original) }
                enabled(false)
                check(begin(Recorder.Mode.BENCHMARK_OFF) == null) { "OFF benchmark bypassed unresolved collection error" }
                clear()
                enabled(true); scope(ordinary)
                val v1Lease = checkNotNull(begin(Recorder.Mode.BENCHMARK_ON))
                persisted(marker(Recorder.Mode.BENCHMARK_ON), Recorder.Mode.BENCHMARK_ON)
                val record = File(inst.targetContext.filesDir, "doctor/records").listFiles().orEmpty()
                    .filter { it.isFile && it.name.startsWith("doctor-record-") }.maxByOrNull { it.name }!!
                val recordMode = Os.stat(record.absolutePath).st_mode and 511
                try {
                    Os.chmod(record.absolutePath, 256)
                    inst.runOnMainSync { controller.recordInputStarted() }
                    idle()
                    check(controller.status().enabled && controller.status().interrupted && !controller.status().collecting)
                    check(!end(v1Lease) && begin(Recorder.Mode.BENCHMARK_ON) == null)
                    check(controller.performance.resourceLease() == null)
                } finally { Os.chmod(record.absolutePath, recordMode) }
                clear()
            }
            return "Performance benchmark COMPONENT lease/consent/OFF-null/ON-real-link/mode/publish/privacy/control/fault boundaries verified: $passed cases; not a Service-chain or timing run."
        } finally {
            try {
                active?.let { lease -> inst.runOnMainSync { controller.endPerformanceBenchmark(lease) } }
                inst.runOnMainSync {
                    controller.performanceFieldChanged(null, false)
                    controller.updateInputState(null, DoctorEventMode.NONE, false)
                }
                enabled(wasEnabled)
            } finally { subscription.detach() }
        }
    }
}
