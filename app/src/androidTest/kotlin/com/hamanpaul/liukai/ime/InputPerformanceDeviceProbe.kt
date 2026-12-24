package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityServiceInfo
import android.app.Instrumentation
import android.graphics.Rect
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.util.Base64
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.accessibility.AccessibilityNodeInfo
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Phase
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Result
import com.hamanpaul.liukai.performance.PerformanceResult
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.data.TableStore
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.OutputStream
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.zip.ZipInputStream
import org.json.JSONObject

/** Synthetic input through the real IME window, service, engine and remote InputConnection. */
internal object InputPerformanceDeviceProbe {
    fun run(inst: Instrumentation, delayedRead: Boolean = false): String {
        val doctor = AndroidDoctorController.get(inst.targetContext)
        check(doctor.awaitWriterIdleForTest(10_000L)) { "real-chain initial writer state timed out" }
        inst.waitForIdleSync()
        val wasEnabled = doctor.status().enabled
        val controls = LinkedBlockingQueue<DoctorUiResult>()
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { controls.offer(result) }
        }
        val subscription = doctor.subscribe(listener)
        val ui = inst.uiAutomation
        val originalFlags = ui.serviceInfo.flags
        fun shell(command: String): String = ParcelFileDescriptor.AutoCloseInputStream(
            ui.executeShellCommand(command),
        ).bufferedReader().use { it.readText() }
        fun waitFor(label: String, predicate: () -> Boolean) {
            val deadline = SystemClock.elapsedRealtime() + 10_000L
            while (SystemClock.elapsedRealtime() < deadline) {
                if (predicate()) return
                SystemClock.sleep(25L)
            }
            throw AssertionError("performance stage=$label timed out")
        }
        fun find(description: String): AccessibilityNodeInfo? = ui.findFresh(description)
        fun awaitNode(label: String, description: String): AccessibilityNodeInfo {
            lateinit var node: AccessibilityNodeInfo
            waitFor(label) { find(description)?.also { node = it } != null }
            return node
        }
        fun availableState(): JSONObject? {
            val dump = shell("dumpsys activity service com.hamanpaul.liukai/.ime.LiuKaiImeService")
            val line = dump.lineSequence().map(String::trim).firstOrNull { it.startsWith("LIUKAI_STATE ") }
                ?: return null // Binding the real IME after a fresh instrumentation process is asynchronous.
            return JSONObject(String(Base64.decode(line.substringAfter(' '), Base64.DEFAULT), Charsets.UTF_8))
        }
        fun state(): JSONObject = checkNotNull(availableState()) { "IME state unavailable after bounded focus wait" }
        fun focus(description: String, expectedScope: String) {
            val field = awaitNode("field-$description", description)
            // 欄位在查詢之後才自己取得焦點時，動作會回報沒有改變。
            if (!field.isFocused) check(field.performAction(AccessibilityNodeInfo.ACTION_FOCUS) ||
                field.refresh() && field.isFocused) {
                "field did not accept focus"
            }
            check(field.performAction(AccessibilityNodeInfo.ACTION_CLICK))
            waitFor("scope-$expectedScope") {
                find(description)?.isFocused == true && availableState()?.getString("doctorInputScope") == expectedScope
            }
        }
        fun bounds(description: String): Rect =
            Rect().also { awaitNode(description, description).getBoundsInScreen(it) }
        fun inject(action: Int, down: Long, points: List<Pair<Int, Rect>>) {
            val properties = points.map { (id, _) -> MotionEvent.PointerProperties().apply {
                this.id = id
                toolType = MotionEvent.TOOL_TYPE_FINGER
            } }.toTypedArray()
            val coordinates = points.map { (_, rect) -> MotionEvent.PointerCoords().apply {
                x = rect.exactCenterX(); y = rect.exactCenterY(); pressure = 1f; size = 1f
            } }.toTypedArray()
            val event = MotionEvent.obtain(down, SystemClock.uptimeMillis(), action, points.size,
                properties, coordinates, 0, 0, 1f, 1f, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0)
            try { check(ui.injectInputEvent(event, true)) { "real touch injection rejected" } }
            finally { event.recycle() }
        }
        fun key(code: Int) {
            inst.sendKeyDownUpSync(code)
            inst.waitForIdleSync()
        }
        /** 主執行緒處理完已送出的輸入，候選列也畫完；在 [whileWriterWaits] 裡等到這時，樣本就齊了。 */
        fun settle() {
            inst.waitForIdleSync()
            waitFor("ime-drawn", inst::imeDrawn)
        }
        fun performance(action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
            val results = LinkedBlockingQueue<PerformanceResult>()
            action { results.offer(it) }
            return results.poll(10L, TimeUnit.SECONDS) ?: error("real-chain export callback timed out")
        }
        // Normal prepare/save APIs expose persisted data. The 250 ms slow-event RAM history
        // deliberately cannot serve as a complete oracle for this multi-event input chain.
        var slowContexts = emptyList<JSONObject>()
        fun persistedSamples(): List<InputPerformanceRecorder.Sample> {
            inst.waitForIdleSync()
            check(doctor.awaitWriterIdleForTest(10_000L)) { "real-chain writer did not become idle" }
            val prepared = performance(doctor::preparePerformanceExport)
            check(prepared.success) { "real-chain prepare failed: $prepared" }
            val target = MemoryTarget()
            val saved = performance { callback -> doctor.savePerformanceExport(checkNotNull(prepared.prepared).token, target, callback) }
            check(saved.success) { "real-chain save failed: $saved" }
            val samples = mutableListOf<InputPerformanceRecorder.Sample>()
            val contexts = mutableListOf<JSONObject>()
            ZipInputStream(ByteArrayInputStream(target.data.toByteArray())).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    if (entry.name.endsWith("-spans.json")) {
                        val values = JSONObject(String(zip.readBytes(), Charsets.UTF_8)).getJSONArray("samples")
                        repeat(values.length()) { index ->
                            val value = values.getJSONObject(index)
                            val link = if (value.isNull("doctorLink")) null else value.getJSONObject("doctorLink").let {
                                InputPerformanceRecorder.DoctorLink(it.getLong("producerId"), it.getLong("sessionId"),
                                    it.getLong("epoch"), it.getLong("operationId"))
                            }
                            samples.add(InputPerformanceRecorder.Sample(value.getLong("sequence"), value.getLong("actionSequence"),
                                link, Phase.values().single { it.wireValue == value.getString("phase") }, value.getLong("startNs"),
                                if (value.isNull("durationNs")) null else value.getLong("durationNs"),
                                Result.values().single { it.wireValue == value.getString("result") }))
                        }
                    } else if (entry.name.endsWith("-context.json")) {
                        val context = JSONObject(String(zip.readBytes(), Charsets.UTF_8))
                        if (context.getString("kind") == "slow_episode") contexts.add(context)
                    }
                    zip.closeEntry()
                }
            }
            slowContexts = contexts
            // Slow-context files may intentionally repeat normal samples.
            return samples.distinctBy { it.doctorLink to it.sequence }.sortedBy { it.sequence }
        }
        fun lastSequence(): Long = persistedSamples().lastOrNull()?.sequence ?: 0L
        try {
            ui.serviceInfo = ui.serviceInfo.apply {
                flags = flags or AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS
            }
            inst.runOnMainSync { doctor.setEnabled(true, subscription) }
            waitFor("doctor-enabled") { doctor.status().collecting }
            check(controls.poll(10L, TimeUnit.SECONDS)?.let { it.operation == DoctorUiOperation.ENABLE && it.success } == true)
            inst.runOnMainSync { doctor.clear(subscription) }
            check(controls.poll(10L, TimeUnit.SECONDS)?.let { it.operation == DoctorUiOperation.CLEAR && it.success } == true)
            // Pin the dictionary and exact output. In the synthetic table c+i is not a valid
            // composition; smart-keyboard correctly suppresses i, so it cannot be a 3-action oracle.
            TableStore.import(inst.targetContext, listOf("synthetic-ibus.txt", "synthetic-lime.txt").map { name ->
                NamedBytes(name, inst.targetContext.assets.open(name).use { it.readBytes() })
            })
            shell("ime enable com.hamanpaul.liukai/.ime.LiuKaiImeService")
            shell("ime set com.hamanpaul.liukai/.ime.LiuKaiImeService")
            shell("am start -W -f 0x10008000 -n com.hamanpaul.liukai.testhost/.HostActivity --ez performance_delay_read $delayedRead")
            focus("plain", "ORDINARY")
            if (state().getString("mode") == "ENGLISH") key(KeyEvent.KEYCODE_SHIFT_LEFT)
            check(state().getString("mode") == "CHINESE") { "synthetic fixture requires Chinese mode" }
            val before = lastSequence()
            whileWriterWaits(inst, doctor) {
                // Releasing pointer zero while pointer one remains down must have its own callback context.
                val c = bounds("key:a")
                val i = bounds("key:b")
                val down = SystemClock.uptimeMillis()
                inject(MotionEvent.ACTION_DOWN, down, listOf(0 to c))
                SystemClock.sleep(20L)
                inject(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), down,
                    listOf(0 to c, 1 to i))
                SystemClock.sleep(40L)
                inject(MotionEvent.ACTION_POINTER_UP, down, listOf(0 to c, 1 to i))
                SystemClock.sleep(20L)
                inject(MotionEvent.ACTION_UP, down, listOf(1 to i))
                // 候選列畫出來之前就按空白鍵，那次繪製會被取代，量不到時間。
                waitFor("composition") { state().getString("composing") == "ab" }
                settle()
                val space = bounds("key:space")
                val spaceDown = SystemClock.uptimeMillis()
                inject(MotionEvent.ACTION_DOWN, spaceDown, listOf(0 to space))
                inject(MotionEvent.ACTION_UP, spaceDown, listOf(0 to space))
                try {
                    waitFor("actual-text-commit") { find("plain")?.text?.toString() == "天" }
                } catch (failure: AssertionError) {
                    // 欄位是空的時 text 也是 null，所以找不到欄位要另外註明。
                    val observed = find("plain")?.let { "${it.text}" }
                        ?: "no such field in windows ${ui.windows.map { it.root?.packageName }}"
                    throw AssertionError("owned synthetic field expected 天, observed=$observed", failure)
                }
                settle()
            }
            var samples = emptyList<InputPerformanceRecorder.Sample>()
            waitFor("actual-chain-spans") {
                samples = persistedSamples().filter { it.sequence > before }
                samples.any { it.phase == Phase.COMMIT_RETURN } && samples.any {
                    it.phase == Phase.CANDIDATE_DRAW && it.result == Result.OK && it.durationNs != null
                }
            }
            val required = setOf(Phase.DISPATCH, Phase.QUEUE_AFTER_DISPATCH, Phase.OWNED_POST_QUEUE,
                Phase.ENGINE_HANDLE, Phase.LOOKUP, Phase.CANDIDATE_BUILD, Phase.CANDIDATE_UPDATE,
                Phase.CANDIDATE_DRAW, Phase.IC_READ, Phase.IC_WRITE, Phase.COMMIT_RETURN, Phase.ACTION_RETURN)
            check(samples.map { it.phase }.toSet().containsAll(required)) { "real chain is missing measured phases" }
            check(samples.all { it.doctorLink != null }) { "Doctor ON must have actual operation groups" }
            if (delayedRead) {
                waitFor("real-delayed-IC-slow-context") {
                    samples = persistedSamples().filter { it.sequence > before }
                    val slowReads = samples.filter {
                        it.phase == Phase.IC_READ && it.result == Result.OK && (it.durationNs ?: 0L) >= 150_000_000L
                    }.map { it.sequence }.toSet()
                    slowReads.isNotEmpty() && slowContexts.any { context ->
                        val episode = context.getJSONObject("episode")
                        val triggers = episode.getJSONArray("triggers")
                        (0 until triggers.length()).any { triggers.getJSONObject(it).getLong("sequence") in slowReads }
                    }
                }
                check(slowContexts.all { context ->
                    val episode = context.getJSONObject("episode")
                    episode.getLong("endNs") - episode.getLong("startNs") <= 2_250_000_000L
                }) { "real delayed read created an unbounded slow window" }
            }
            samples.filter { it.phase == Phase.CANDIDATE_DRAW && it.result == Result.OK }.forEach { draw ->
                val update = samples.last { it.actionSequence == draw.actionSequence && it.phase == Phase.CANDIDATE_UPDATE }
                check(draw.startNs >= update.startNs + checkNotNull(update.durationNs)) {
                    "candidate draw timer starts before candidate update returns; frame queue delay is mixed into draw duration"
                }
            }
            val queued = samples.groupBy { it.actionSequence }.values.filter { group ->
                group.any { it.phase == Phase.QUEUE_AFTER_DISPATCH && it.result == Result.OK }
            }
            check(queued.size >= 3) { "POINTER_UP, UP and space need separate callback actions; actual positive queue groups=${queued.size}" }
            queued.forEach { group ->
                val dispatch = group.single { it.phase == Phase.DISPATCH }
                val queue = group.single { it.phase == Phase.QUEUE_AFTER_DISPATCH }
                check(queue.startNs >= dispatch.startNs + checkNotNull(dispatch.durationNs))
                check(group.any { it.phase == Phase.ACTION_RETURN })
                check(group.map { it.doctorLink }.distinct().size == 1)
            }
            val hardwareStart = lastSequence()
            whileWriterWaits(inst, doctor) {
                key(KeyEvent.KEYCODE_A)
                key(KeyEvent.KEYCODE_SPACE)
            }
            check(persistedSamples().any {
                it.sequence > hardwareStart && it.phase == Phase.ENGINE_HANDLE
            }) { "real hardware route did not reach engine timing" }
            focus("password", "SENSITIVE")
            val restrictedStart = lastSequence()
            val restrictedDropped = doctor.performance.snapshot().dropped
            key(KeyEvent.KEYCODE_A)
            key(KeyEvent.KEYCODE_SPACE)
            check(persistedSamples().none { it.sequence > restrictedStart } &&
                doctor.performance.snapshot().dropped == restrictedDropped) {
                "sensitive field produced per-action samples or implicit loss statistics"
            }
            val boundaries = if (delayedRead) {
                "Real delayed IC read triggered bounded slow context."
            } else {
                focus("plain", "ORDINARY")
                bounds("key:q")
                ImeServiceBoundaryDeviceProbe.run(inst, doctor, subscription, ::persistedSamples)
            }
            return "Input performance real-chain/POINTER_UP/IC/draw/hardware/privacy verified. $boundaries"
        } finally {
            try {
                inst.runOnMainSync { doctor.setEnabled(wasEnabled, subscription) }
                val restored = controls.poll(10L, TimeUnit.SECONDS) ?: error("real-chain consent restore timed out")
                check(restored.operation == if (wasEnabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE)
                check(restored.success && doctor.awaitWriterIdleForTest(10_000L)) { "real-chain consent restore failed" }
                inst.waitForIdleSync()
            } finally {
                subscription.detach()
                try { shell("am force-stop com.hamanpaul.liukai.testhost") }
                finally { ui.serviceInfo = ui.serviceInfo.apply { flags = originalFlags } }
            }
        }
    }

    private class MemoryTarget : DoctorExportTarget {
        val data = ByteArrayOutputStream()
        override fun validate() = true
        override fun open(): OutputStream = data
        override fun discard() = Unit
    }
}
