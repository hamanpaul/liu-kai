package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.os.SystemClock
import android.text.InputType
import android.view.inputmethod.EditorInfo
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import java.io.File
import java.io.ByteArrayOutputStream
import java.io.OutputStream
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import org.json.JSONObject
import com.hamanpaul.liukai.performance.InputPerformanceRecorder as Recorder
import com.hamanpaul.liukai.performance.PerformanceResult

/** Actual platform readings through the permanent writer; scope setup is a component fixture. */
internal object InputPerformanceResourceWriterDeviceProbe {
    fun run(inst: Instrumentation): String {
        val controller = AndroidDoctorController.get(inst.targetContext)
        check(controller.awaitWriterIdleForTest(10_000L))
        inst.waitForIdleSync()
        val wasEnabled = controller.status().enabled
        val results = LinkedBlockingQueue<DoctorUiResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        }
        val subscription = controller.subscribe(listener)
        fun idle() { check(controller.awaitWriterIdleForTest(10_000L)); inst.waitForIdleSync() }
        fun control(operation: DoctorUiOperation, action: () -> Unit) {
            inst.runOnMainSync(action)
            val result = results.poll(10L, TimeUnit.SECONDS) ?: error("resource writer control timed out")
            check(result.operation == operation && result.success) { "resource writer control failed: $result" }
            idle()
        }
        fun scope(editor: DoctorEditorState?) {
            inst.runOnMainSync {
                controller.updateInputState(editor, DoctorEventMode.LIU, true)
                controller.performanceFieldChanged(editor, true)
            }
            idle()
        }
        val directory = File(inst.targetContext.filesDir, "performance")
        fun files(): Map<String, ByteArray> = directory.listFiles().orEmpty().filter {
            it.name.matches(Regex("input-performance-[0-9a-f]{32}-(spans|context)\\.json"))
        }.associate { it.name to it.readBytes() }
        fun resources(): List<JSONObject> = files().filterKeys { it.endsWith("-context.json") }.values.flatMap { bytes ->
            val context = JSONObject(String(bytes, Charsets.UTF_8))
            if (!context.has("resources")) emptyList() else context.getJSONArray("resources").let { array ->
                (0 until array.length()).map(array::getJSONObject)
            }
        }
        fun assertUnchanged(before: Map<String, ByteArray>, label: String) {
            val after = files()
            check(before.keys == after.keys && before.all { (name, bytes) -> bytes.contentEquals(after.getValue(name)) }) {
                "resource writer added data in $label"
            }
        }
        try {
            control(DoctorUiOperation.ENABLE) { controller.setEnabled(true, subscription) }
            control(DoctorUiOperation.CLEAR) { controller.clear(subscription) }
            scope(DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0))
            check(controller.performance.resourceLease() != null)
            val deadline = SystemClock.elapsedRealtime() + 8_000L
            while (resources().isEmpty() && SystemClock.elapsedRealtime() < deadline) {
                SystemClock.sleep(100L)
                idle()
            }
            val actual = resources()
            check(actual.isNotEmpty()) { "resource writer accepted safe lease but no resource documents were persisted" }
            actual.forEach { sample ->
                check(sample.getLong("cpuMs") >= 0L && sample.getLong("pssKb") > 0L) {
                    "real Android CPU/PSS readings are missing"
                }
                val start = sample.getLong("readStartNs")
                check(sample.getLong("intervalStartNs") <= start && start <= sample.getLong("readEndNs"))
                check(sample.getLong("intervalEndNs") == sample.getLong("readEndNs"))
                check(!sample.has("lease") && !sample.has("fieldGeneration"))
            }
            fun performance(action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
                val callback = LinkedBlockingQueue<PerformanceResult>()
                action { callback.offer(it) }
                return callback.poll(10L, TimeUnit.SECONDS) ?: error("blocked-export callback timed out")
            }
            // A real destination stalls the sole writer. MAIN input must still return, and
            // the next platform reading must report the missed polls instead of inventing them.
            for (resetScope in listOf(false, true)) {
                val prepared = performance(controller::preparePerformanceExport)
                check(prepared.success && prepared.prepared != null)
                val target = BlockingTarget()
                val saved = LinkedBlockingQueue<PerformanceResult>()
                controller.savePerformanceExport(prepared.prepared!!.token, target) { saved.offer(it) }
                check(target.opened.await(5L, TimeUnit.SECONDS)) { "destination never blocked the real writer" }
                val sequenceBefore = resources().maxOf { it.getLong("sequence") }
                var freshScopeNs = 0L
                try {
                    check(controller.performanceStatus().writerStale)
                    val before = files()
                    inst.runOnMainSync {
                        val operation = controller.beginOperation()
                        val action = checkNotNull(controller.beginPerformanceAction(Recorder.Source.HARDWARE, operation))
                        val start = controller.performance.nowNs()
                        controller.recordPerformance(action, Recorder.Phase.LOOKUP, start, 0L, Recorder.Result.OK)
                    }
                    SystemClock.sleep(2_200L)
                    assertUnchanged(before, "blocked destination")
                    if (resetScope) {
                        inst.runOnMainSync {
                            val password = DoctorEditorState(InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD, 0)
                            controller.updateInputState(password, DoctorEventMode.LIU, true)
                            controller.performanceFieldChanged(password, true)
                            check(controller.performance.resourceLease() == null)
                            val ordinary = DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0)
                            freshScopeNs = SystemClock.elapsedRealtimeNanos()
                            controller.updateInputState(ordinary, DoctorEventMode.LIU, true)
                            controller.performanceFieldChanged(ordinary, true)
                        }
                    }
                } finally { target.release.countDown() }
                check(saved.poll(10L, TimeUnit.SECONDS)?.success == true)
                idle()
                val deadlineAfterStall = SystemClock.elapsedRealtime() + 5_000L
                var after = resources().filter { it.getLong("sequence") > sequenceBefore }
                while (after.isEmpty() && SystemClock.elapsedRealtime() < deadlineAfterStall) {
                    SystemClock.sleep(100L)
                    idle()
                    after = resources().filter { it.getLong("sequence") > sequenceBefore }
                }
                check(after.isNotEmpty()) { "resource sampling did not resume after destination closed" }
                if (resetScope) {
                    check(after.all { it.getLong("intervalStartNs") >= freshScopeNs }) {
                        "resource delta crossed the restricted/fresh field boundary during writer stall"
                    }
                    check(after.first().getLong("gapPolls") == 0L) { "fresh lease inherited the old field's sampling gap" }
                } else {
                    check(after.any { it.getLong("gapPolls") >= 1L }) { "writer stall silently hid missed resource polls" }
                }
            }
            for ((name, editor) in listOf(
                "password" to DoctorEditorState(InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD, 0),
                "no-personalized-learning" to DoctorEditorState(InputType.TYPE_CLASS_TEXT, EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING),
                "unknown" to null,
            )) {
                scope(editor)
                check(controller.performance.resourceLease() == null)
                val retained = files()
                SystemClock.sleep(1_250L)
                idle()
                assertUnchanged(retained, name)
            }
            control(DoctorUiOperation.DISABLE) { controller.setEnabled(false, subscription) }
            scope(DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0))
            val retained = files()
            SystemClock.sleep(1_250L)
            idle()
            assertUnchanged(retained, "Doctor OFF")
            control(DoctorUiOperation.CLEAR) { controller.clear(subscription) }
            check(files().isEmpty())
            return "Performance actual Android CPU/PSS/GC writer and password/private/unknown/OFF boundaries verified; Controller component fixture, not a Service-chain test. Blocked destination gap and fresh-scope reset verified."
        } finally {
            inst.runOnMainSync {
                controller.performanceFieldChanged(null, false)
                controller.updateInputState(null, DoctorEventMode.NONE, false)
            }
            try {
                control(if (wasEnabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                    controller.setEnabled(wasEnabled, subscription)
                }
            } finally { subscription.detach() }
        }
    }

    private class BlockingTarget : DoctorExportTarget {
        val opened = CountDownLatch(1)
        val release = CountDownLatch(1)
        override fun validate() = true
        override fun open(): OutputStream {
            opened.countDown()
            check(release.await(8L, TimeUnit.SECONDS)) { "test destination release timed out" }
            return ByteArrayOutputStream()
        }
        override fun discard() = Unit
    }
}
