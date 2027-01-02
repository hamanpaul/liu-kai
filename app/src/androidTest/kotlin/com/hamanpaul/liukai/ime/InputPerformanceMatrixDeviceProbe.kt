package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityServiceInfo
import android.app.Instrumentation
import android.graphics.Rect
import android.os.Bundle
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.util.Base64
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.accessibility.AccessibilityNodeInfo
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.data.ImePrefs
import com.hamanpaul.liukai.data.TableStore
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.PerformanceOperation
import com.hamanpaul.liukai.performance.PerformancePreparedExport
import com.hamanpaul.liukai.performance.PerformanceResult
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.OutputStream
import java.security.MessageDigest
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.zip.ZipInputStream
import org.json.JSONObject

/** Fixed synthetic oracles through the actual Service/window/remote IC, never direct recording. */
internal object InputPerformanceMatrixDeviceProbe {
    fun run(inst: Instrumentation, blockedExport: Boolean = false): String {
        val doctor = AndroidDoctorController.get(inst.targetContext)
        check(doctor.awaitWriterIdleForTest(10_000L))
        val originalEnabled = doctor.status().enabled
        val controls = ArrayBlockingQueue<DoctorUiResult>(4)
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { controls.offer(result) }
        }
        val subscription = doctor.subscribe(listener)
        val ui = inst.uiAutomation
        val originalFlags = ui.serviceInfo.flags
        val prefs = inst.targetContext.getSharedPreferences("liukai", android.content.Context.MODE_PRIVATE)
        val savedPrefs = listOf(ImePrefs.LANGUAGE, ImePrefs.SMART_KEYBOARD, ImePrefs.AUTO_CAP)
            .associateWith { prefs.getString(it, null) }
        var releaseBlockedWrite: CountDownLatch? = null
        var preparedToken: Long? = null

        fun shell(command: String) = ParcelFileDescriptor.AutoCloseInputStream(ui.executeShellCommand(command))
            .bufferedReader().use { it.readText() }
        fun waitFor(label: String, predicate: () -> Boolean) {
            val deadline = SystemClock.elapsedRealtime() + 10_000L
            while (SystemClock.elapsedRealtime() < deadline) {
                if (predicate()) return
                SystemClock.sleep(25L)
            }
            error("performance matrix stage=$label timed out")
        }
        fun find(description: String) = ui.findFresh(description)
        fun awaitNode(label: String, description: String): AccessibilityNodeInfo {
            lateinit var node: AccessibilityNodeInfo
            waitFor(label) { find(description)?.also { node = it } != null }
            return node
        }
        fun stateOrNull(): JSONObject? {
            val dump = shell("dumpsys activity service com.hamanpaul.liukai/.ime.LiuKaiImeService")
            val line = dump.lineSequence().map(String::trim).firstOrNull { it.startsWith("LIUKAI_STATE ") }
                ?: return null
            return JSONObject(String(Base64.decode(line.substringAfter(' '), Base64.DEFAULT), Charsets.UTF_8))
        }
        fun state() = checkNotNull(stateOrNull())
        fun focus(description: String) {
            val field = awaitNode("field-$description", description)
            // 欄位在查詢之後才自己取得焦點時，動作會回報沒有改變。
            if (!field.isFocused) check(field.performAction(AccessibilityNodeInfo.ACTION_FOCUS) ||
                field.refresh() && field.isFocused)
            check(field.performAction(AccessibilityNodeInfo.ACTION_CLICK))
            waitFor("ordinary-$description") {
                find(description)?.isFocused == true && stateOrNull()?.optString("doctorInputScope") == "ORDINARY"
            }
        }
        fun key(code: Int) { inst.sendKeyDownUpSync(code); inst.waitForIdleSync() }
        /** 主執行緒處理完已送出的輸入，候選列也畫完；在 [whileWriterWaits] 裡等到這時，樣本就齊了。 */
        fun settle() {
            inst.waitForIdleSync()
            waitFor("ime-drawn", inst::imeDrawn)
        }
        fun tap(description: String) {
            val node = try {
                awaitNode(description, description)
            } catch (failure: IllegalStateException) {
                val snapshot = runCatching(::stateOrNull).getOrNull()
                val imeWindowPresent = runCatching {
                    ui.windows.any { it.type == android.view.accessibility.AccessibilityWindowInfo.TYPE_INPUT_METHOD }
                }.getOrNull()
                val plainFocused = runCatching { find("plain")?.isFocused }.getOrNull()
                val letterC = snapshot?.optJSONObject("keys")?.optJSONObject("c")
                val letterCLaidOut = letterC?.let { it.optInt("w") > 0 && it.optInt("h") > 0 }
                throw IllegalStateException(
                    "${failure.message}; plainFocused=$plainFocused imeWindowPresent=$imeWindowPresent " +
                        "windowShown=${snapshot?.optBoolean("windowShown")} " +
                        "keyboardVisible=${snapshot?.optBoolean("keyboardVisible")} " +
                        "lettersLayer=${snapshot?.optString("layer")?.equals("letters")} letterCLaidOut=$letterCLaidOut",
                    failure,
                )
            }
            val rect = Rect().also(node::getBoundsInScreen)
            val down = SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP)) {
                val event = MotionEvent.obtain(down, SystemClock.uptimeMillis(), action,
                    rect.exactCenterX(), rect.exactCenterY(), 0).apply { source = InputDevice.SOURCE_TOUCHSCREEN }
                try { check(ui.injectInputEvent(event, true)) { "matrix real touch rejected" } }
                finally { event.recycle() }
                if (action == MotionEvent.ACTION_DOWN) SystemClock.sleep(20L)
            }
            inst.waitForIdleSync()
        }
        fun choices(expected: List<String>) {
            waitFor("candidates-$expected") {
                stateOrNull()?.optJSONArray("candidates")?.let { values ->
                    (0 until values.length()).map { values.getJSONObject(it).getString("text") } == expected
                } == true
            }
            settle() // 候選列畫出來之前就選字，那次繪製會被取代，量不到時間。
        }
        fun exactText(expected: String, field: String = "plain") {
            try {
                waitFor("text-$field") {
                    val node = find(field)
                    node != null && (node.text?.toString() ?: "") == expected
                }
            } catch (failure: IllegalStateException) {
                val node = find(field)
                val actual = node?.text?.toString()?.take(80) ?: "<null>"
                throw AssertionError("synthetic field=$field present=${node != null} expected=${expected.take(80)} actual=$actual", failure)
            }
        }
        fun clearField() {
            val before = state()
            // Idle Escape passes through to the host. Some active queries display no composing text.
            if (before.getString("composing").isNotEmpty() ||
                !before.isNull("homophoneOf") || before.getString("layer") == "zhuyin"
            ) {
                key(KeyEvent.KEYCODE_ESCAPE)
            }
            val text = Bundle().apply {
                putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, "")
            }
            // The IME window can briefly cover the field after focus or a layer change.
            val node = awaitNode("clear-plain", "plain")
            // 欄位本來就空時不做 ACTION_SET_TEXT：平台不保證此時會重新連接，硬等可能逾時。
            // 空欄位的 text 是 null，不代表讀不到。
            if ((node.text?.toString() ?: "").isEmpty()) {
                waitFor("empty-composition") { stateOrNull()?.optString("composing") == "" }
                return
            }
            val startsBefore = state().getLong("inputStartCount")
            check(node.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, text))
            inst.waitForIdleSync()
            exactText("")
            // 清空會讓系統重新連接輸入欄；等輸入法處理完這一次（計數超過清空前）才送下一個鍵。
            waitFor("input-restart") { (stateOrNull()?.optLong("inputStartCount") ?: 0L) > startsBefore }
            waitFor("empty-composition") { stateOrNull()?.optString("composing") == "" }
        }
        fun control(operation: DoctorUiOperation, action: () -> Unit) {
            inst.runOnMainSync(action)
            val result = controls.poll(10L, TimeUnit.SECONDS) ?: error("matrix Doctor control timed out")
            check(result.operation == operation && result.success) { "matrix Doctor control failed: $result" }
            check(doctor.awaitWriterIdleForTest(10_000L))
        }
        fun performance(action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
            val result = ArrayBlockingQueue<PerformanceResult>(1)
            action { result.offer(it) }
            return result.poll(10L, TimeUnit.SECONDS) ?: error("matrix performance callback timed out")
        }
        fun prepare(): PerformancePreparedExport {
            inst.waitForIdleSync()
            check(doctor.awaitWriterIdleForTest(10_000L))
            val result = performance(doctor::preparePerformanceExport)
            check(result.success && result.operation == PerformanceOperation.PREPARE)
            return checkNotNull(result.prepared).also { preparedToken = it.token }
        }
        fun raw(snapshot: PerformancePreparedExport) = snapshot.files.associate { file ->
            val bytes = File(File(inst.targetContext.filesDir, "performance"), file.name).readBytes()
            check(file.sizeBytes == bytes.size.toLong() && file.sha256 == sha256(bytes))
            file.name to bytes
        }
        fun samples(): List<JSONObject> {
            val snapshot = prepare()
            val target = MemoryTarget()
            val saved = performance { doctor.savePerformanceExport(snapshot.token, target, it) }
            check(saved.success && saved.operation == PerformanceOperation.SAVE && target.closed)
            preparedToken = null
            return normalSamples(unzip(target.data.toByteArray()))
        }
        fun cursor() = samples().maxOfOrNull { it.getLong("sequence") } ?: 0L
        fun measured(value: JSONObject) = value.getString("result") == "ok" && !value.isNull("durationNs") &&
            value.getLong("durationNs") >= 0L
        fun typedGroup(values: List<JSONObject>) = values.groupBy { it.getLong("actionSequence") }.values
            .firstOrNull { group ->
                setOf("engine_handle", "lookup", "candidate_build", "candidate_update", "candidate_draw", "action_return")
                    .all { phase -> group.any { it.getString("phase") == phase && measured(it) } }
            }
        fun hasCommitGroup(values: List<JSONObject>) = values.groupBy { it.getLong("actionSequence") }.values.any { group ->
            group.any { it.getString("phase") == "commit_return" && measured(it) } &&
                group.any { it.getString("phase") == "ic_write" && measured(it) } &&
                group.any { it.getString("phase") == "action_return" && measured(it) }
        }
        fun checkRoute(label: String, before: Long) {
            val values = samples().filter { it.getLong("sequence") > before }
            check(values.isNotEmpty() && values.all { !it.isNull("doctorLink") }) { "$label lost real producer links" }
            val groups = values.groupBy { it.getLong("actionSequence") }
            check(typedGroup(values) != null) { "$label has no measured engine/lookup/build/update/draw action group" }
            check(hasCommitGroup(values)) { "$label lacks a measured real commit group" }
            groups.values.forEach { group ->
                check(group.map { value ->
                    val link = value.getJSONObject("doctorLink")
                    listOf("producerId", "sessionId", "epoch", "operationId").map(link::getLong)
                }.distinct().size == 1) {
                    "$label changed producer group inside one action"
                }
            }
        }
        fun assertRoute(label: String, before: Long, expected: String, input: () -> Unit) {
            whileWriterWaits(inst, doctor) {
                input()
                exactText(expected)
                settle()
            }
            checkRoute(label, before)
        }
        fun assertQuery(label: String, confirm: () -> Unit, select: () -> Unit) {
            // Composition/entry work is outside this cursor. Only the actual query may
            // supply its lookup/build/draw group; later normal q+space is also excluded.
            val before = cursor()
            whileWriterWaits(inst, doctor) {
                confirm()
                choices(listOf("中", "鐘", "忠"))
            }
            var selectionStart = before
            waitFor("$label-query-group") {
                val query = samples().filter { it.getLong("sequence") > before }
                selectionStart = query.maxOfOrNull { it.getLong("sequence") } ?: before
                typedGroup(query) != null
            }
            whileWriterWaits(inst, doctor) {
                select()
                exactText("忠")
                settle()
            }
            check(hasCommitGroup(samples().filter { it.getLong("sequence") > selectionStart })) {
                "$label selection lacks its own measured commit group"
            }
            checkRoute(label, before)
        }

        try {
            ui.serviceInfo = ui.serviceInfo.apply { flags = flags or AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS }
            control(DoctorUiOperation.ENABLE) { doctor.setEnabled(true, subscription) }
            control(DoctorUiOperation.CLEAR) { doctor.clear(subscription) }
            TableStore.import(inst.targetContext, listOf("synthetic-ibus.txt", "synthetic-lime.txt").map { name ->
                NamedBytes(name, inst.targetContext.assets.open(name).use { it.readBytes() })
            })
            ImePrefs.setLanguage(inst.targetContext, Language.TRADITIONAL)
            ImePrefs.set(inst.targetContext, ImePrefs.SMART_KEYBOARD, "false")
            ImePrefs.set(inst.targetContext, ImePrefs.AUTO_CAP, "false")
            shell("ime enable com.hamanpaul.liukai/.ime.LiuKaiImeService")
            shell("ime set com.hamanpaul.liukai/.ime.LiuKaiImeService")
            shell("am start -W -f 0x10008000 -n com.hamanpaul.liukai.testhost/.HostActivity")
            focus("plain")
            if (state().getString("mode") == "ENGLISH") key(KeyEvent.KEYCODE_SHIFT_LEFT)
            check(state().getString("mode") == "CHINESE")
            clearField()

            if (blockedExport) {
                key(KeyEvent.KEYCODE_Q); key(KeyEvent.KEYCODE_SPACE)
                exactText("中")
                val a = prepare()
                val capturedA = raw(a)
                val samplesA = normalSamples(capturedA)
                val lastA = samplesA.maxOf { it.getLong("sequence") }
                val target = BlockingTarget()
                releaseBlockedWrite = target.release
                val saved = ArrayBlockingQueue<PerformanceResult>(1)
                doctor.savePerformanceExport(a.token, target) { saved.offer(it) }
                check(target.entered.await(10L, TimeUnit.SECONDS)) { "real writer never reached blocked destination.write" }
                try {
                    // The permanent writer is inside OutputStream.write: these are actual Service
                    // callbacks and remote commits while no writer drain/export command can run.
                    val inputStarted = SystemClock.elapsedRealtime()
                    key(KeyEvent.KEYCODE_Q); key(KeyEvent.KEYCODE_SPACE)
                    exactText("中中")
                    // Generous deadlock guard while write is latched, not a performance SLA.
                    check(SystemClock.elapsedRealtime() - inputStarted < 5_000L) {
                        "real Service input waited behind blocked export beyond the safety bound"
                    }
                    check(target.release.count == 1L && saved.isEmpty()) { "destination was not blocked during real input" }
                    check(doctor.performance.snapshot().pendingSamples > 0) { "blocked writer input produced no accepted samples" }
                } finally { target.release.countDown() }
                val result = saved.poll(10L, TimeUnit.SECONDS) ?: error("blocked export did not finish after release")
                check(result.success && result.operation == PerformanceOperation.SAVE && target.closed)
                preparedToken = null
                val exportedA = unzip(target.data.toByteArray())
                check(exportedA.keys == capturedA.keys + "manifest.json")
                capturedA.forEach { (name, bytes) -> check(exportedA.getValue(name).contentEquals(bytes)) {
                    "pinned export bytes changed while real Service input was accepted"
                } }
                val manifest = JSONObject(String(exportedA.getValue("manifest.json"), Charsets.UTF_8))
                val files = manifest.getJSONArray("files")
                check(files.length() == a.files.size)
                a.files.forEach { expected ->
                    val file = (0 until files.length()).map(files::getJSONObject).single { it.getString("name") == expected.name }
                    check(file.getLong("sizeBytes") == expected.sizeBytes && file.getString("sha256") == expected.sha256)
                }
                val b = prepare()
                val samplesB = normalSamples(raw(b)).filter { it.getLong("sequence") > lastA }
                check(b.summary.sampleCount > a.summary.sampleCount && samplesB.any {
                    it.getString("phase") == "commit_return" && measured(it)
                }) { "new prepare omitted input accepted while writer export was blocked" }
                check(performance { doctor.cancelPerformanceExport(b.token, it) }.success)
                preparedToken = null
                return "Input performance real Service input during blocked export preserved pinned A bytes/hashes and new B snapshot."
            }

            // These exact texts/candidate lists are the existing synthetic YAML oracles.
            assertRoute("soft-multi-candidate", cursor(), "火土") {
                tap("key:c"); choices(listOf("水", "火", "土")); tap("cand:1:火")
                tap("key:c"); choices(listOf("水", "火", "土")); tap("cand:2:土")
            }
            clearField()
            assertRoute("hardware-multi-candidate", cursor(), "火土") {
                key(KeyEvent.KEYCODE_C); choices(listOf("水", "火", "土")); key(KeyEvent.KEYCODE_1)
                key(KeyEvent.KEYCODE_C); choices(listOf("水", "火", "土")); key(KeyEvent.KEYCODE_2)
            }
            clearField()
            tap("key:homophone"); tap("key:q")
            assertQuery("soft-homophone", confirm = { tap("key:space") }, select = { tap("cand:2:忠") })
            check(state().getString("codeHint") == "忠 qa")
            clearField()
            key(KeyEvent.KEYCODE_Q)
            assertQuery("hardware-homophone", confirm = { key(KeyEvent.KEYCODE_GRAVE) }, select = { key(KeyEvent.KEYCODE_2) })
            clearField()
            tap("key:homophone"); tap("key:zhuyin")
            tap("key:zhuyin:ㄓ"); tap("key:zhuyin:ㄨ"); tap("key:zhuyin:ㄥ")
            assertQuery("soft-zhuyin", confirm = { tap("key:space") }, select = { tap("cand:2:忠") })
            check(state().getString("codeHint") == "忠 qa")
            tap("key:q"); tap("key:space")
            exactText("忠中") // Original continuation oracle; cannot satisfy the earlier query measurement.
            clearField()
            tap("key:homophone"); tap("key:zhuyin")
            key(KeyEvent.KEYCODE_5); key(KeyEvent.KEYCODE_J); key(KeyEvent.KEYCODE_SLASH)
            assertQuery("hardware-zhuyin", confirm = { key(KeyEvent.KEYCODE_SPACE) }, select = { key(KeyEvent.KEYCODE_2) })
            check(state().getString("codeHint") == "忠 qa")
            key(KeyEvent.KEYCODE_Q); key(KeyEvent.KEYCODE_SPACE)
            exactText("忠中")

            val beforeFocus = samples()
            val sequence = beforeFocus.maxOf { it.getLong("sequence") }
            val oldAction = beforeFocus.maxOf { it.getLong("actionSequence") }
            val oldLease = checkNotNull(doctor.performance.resourceLease())
            whileWriterWaits(inst, doctor) {
                focus("multiline")
                waitFor("ordinary-new-field-lease") { !doctor.performance.isCurrent(oldLease) }
                settle()
            }
            val focusValues = samples().filter { it.getLong("sequence") > sequence }
            check(focusValues.groupBy { it.getLong("actionSequence") }.values.any { group ->
                setOf("focus_transition", "table_load", "action_return").all { phase ->
                    group.any { it.getString("phase") == phase && measured(it) }
                }
            }) { "actual new ordinary field did not measure focus transition and table load together" }
            check(focusValues.all { it.getLong("actionSequence") > oldAction && !it.isNull("doctorLink") }) {
                "old ordinary action emitted a new callback after the field transition"
            }
            key(KeyEvent.KEYCODE_Q); key(KeyEvent.KEYCODE_SPACE)
            exactText("中", "multiline")
            return "Input performance measured real soft/hardware candidate/homophone/zhuyin and ordinary-field focus/table matrix verified: 7 cases."
        } finally {
            releaseBlockedWrite?.countDown()
            try {
                control(if (originalEnabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                    doctor.setEnabled(originalEnabled, subscription)
                }
            } finally {
                try {
                    preparedToken?.let { token -> performance { doctor.cancelPerformanceExport(token, it) } }
                } finally {
                    subscription.detach()
                    try {
                        val edit = prefs.edit()
                        savedPrefs.forEach { (key, value) -> if (value == null) edit.remove(key) else edit.putString(key, value) }
                        check(edit.commit()) { "matrix preferences restore failed" }
                    } finally {
                        try { shell("am force-stop com.hamanpaul.liukai.testhost") }
                        finally { ui.serviceInfo = ui.serviceInfo.apply { flags = originalFlags } }
                    }
                }
            }
        }
    }

    private fun normalSamples(files: Map<String, ByteArray>): List<JSONObject> = files.entries
        .filter { it.key.endsWith("-context.json") }.flatMap { (name, bytes) ->
            val context = JSONObject(String(bytes, Charsets.UTF_8))
            if (context.getString("kind") != "batch") emptyList()
            else {
                val spans = JSONObject(String(files.getValue(context.getString("spanFile")), Charsets.UTF_8))
                check(name == context.getString("spanFile").replace("-spans.json", "-context.json"))
                check(spans.getString("mode") == "doctor_on")
                val values = spans.getJSONArray("samples")
                (0 until values.length()).map(values::getJSONObject)
            }
        }.sortedBy { it.getLong("sequence") }

    private fun unzip(bytes: ByteArray): Map<String, ByteArray> {
        val files = linkedMapOf<String, ByteArray>()
        ZipInputStream(ByteArrayInputStream(bytes)).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                check(!entry.isDirectory && entry.name !in files)
                files[entry.name] = zip.readBytes()
                zip.closeEntry()
            }
        }
        return files
    }

    private fun sha256(bytes: ByteArray) = MessageDigest.getInstance("SHA-256").digest(bytes)
        .joinToString("") { "%02x".format(it.toInt() and 255) }

    private open class MemoryTarget : DoctorExportTarget {
        val data = ByteArrayOutputStream()
        @Volatile var closed = false
        override fun validate() = true
        override fun open(): OutputStream = object : OutputStream() {
            override fun write(value: Int) { beforeWrite(); data.write(value) }
            override fun write(bytes: ByteArray, offset: Int, count: Int) { beforeWrite(); data.write(bytes, offset, count) }
            override fun close() { closed = true }
        }
        open fun beforeWrite() = Unit
        override fun discard() = Unit
    }

    private class BlockingTarget : MemoryTarget() {
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        private val first = AtomicBoolean(true)
        override fun beforeWrite() {
            if (first.compareAndSet(true, false)) {
                entered.countDown()
                check(release.await(15L, TimeUnit.SECONDS)) { "blocked export release timed out" }
            }
        }
    }
}
