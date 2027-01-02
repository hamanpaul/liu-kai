package com.hamanpaul.liukai.ime

import android.accessibilityservice.AccessibilityServiceInfo
import android.app.Instrumentation
import android.graphics.Rect
import android.os.Bundle
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.Process
import android.os.SystemClock
import android.system.Os
import android.util.Base64
import android.util.Log
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityNodeInfo
import android.view.accessibility.AccessibilityWindowInfo
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AnalysisStore
import com.hamanpaul.liukai.analysis.AndroidAnalysisController
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.LiuEngine
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.core.table.TableImporter
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.security.MessageDigest
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.TimeoutException
import org.json.JSONObject

/** Sends hardware and touch events through the selected IME and reads its app-private snapshot. */
internal object AnalysisServiceDeviceProbe {
    fun run(inst: Instrumentation): String = Probe(inst).run()

    private class Probe(private val inst: Instrumentation) {
        private val context = inst.targetContext
        private val ui = inst.uiAutomation
        private val directory = File(context.filesDir, "analysis")
        private val store = AnalysisStore(directory)
        private lateinit var controller: AndroidAnalysisController

        fun run(): String {
            verifyFixture()
            val previous = store.load()
            check(previous == null || previous.isPriorProbeSnapshot()) { "stage=analysis_service_existing_data" }
            controller = onMain { AnalysisRuntime.get(context) }
            await("runtime_ready") { onMain { controller.state.let { it.ready && !it.pending } } }
            check(onMain { AnalysisRuntime.get(context) === controller && !controller.state.captureEnabled }) {
                "stage=analysis_service_runtime expected shared off controller"
            }
            val offBaseline = if (previous == null) AnalysisSnapshot() else {
                saved("clear_prior_fixture", controller::clearAndDisable).also {
                    check(!it.control.enabled && it.control.consentVersion == 0 && hasOnlyRejections(it, 0L)) {
                        "stage=analysis_service_clear_prior_fixture expected empty off snapshot"
                    }
                }
            }
            val originalFlags = ui.serviceInfo.flags
            var enabled = false
            var launched = false
            var failure: Throwable? = null
            try {
                ui.serviceInfo = ui.serviceInfo.apply {
                    flags = flags or AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS
                }
                val launch = shell("am start -W -f 0x10008000 -n $HOST/.HostActivity")
                launched = launch.contains("Status: ok")
                check(launched) { "stage=analysis_service_launch_host" }
                focus("plain", "ORDINARY")
                if (imeState()?.optString("mode") == "ENGLISH") key(KeyEvent.KEYCODE_SHIFT_LEFT)
                await("chinese_mode") { editorAt("plain", "ORDINARY", "", shown = true) }

                compose("plain", "ORDINARY", KeyEvent.KEYCODE_Q, "q", "")
                reject("plain", "ORDINARY", "", shown = true)
                val offText = commit("plain", "ORDINARY")
                val off = inspect()
                check(off == offBaseline && store.load() == off) { "stage=analysis_service_off recorded input" }
                Log.i(TAG, "stage=analysis_service_off scope=ORDINARY mode=CHINESE cases=1")

                clearField("plain")
                val consent = saved("enable") { controller.enable(1, it) }
                enabled = true
                check(consent.control.enabled && consent.control.consentVersion == 1 &&
                    hasOnlyRejections(consent, 0L) && store.load() == consent &&
                    onMain { controller.state.captureEnabled }) { "stage=analysis_service_saved_consent" }
                Log.i(TAG, "stage=analysis_service_saved_consent enabled=true")

                compose("plain", "ORDINARY", KeyEvent.KEYCODE_Q, "q", "")
                reject("plain", "ORDINARY", "", shown = true)
                Log.i(TAG, "stage=analysis_service_rejection_dispatched scope=ORDINARY mode=CHINESE")
                val positive = awaitPersistedObservations("observation", mapOf(REJECTION to 1L))
                check(commit("plain", "ORDINARY") == offText) { "stage=analysis_service_output_on_off" }

                // Focus change discards the old composition. The private field still runs the same Chinese rejection.
                compose("plain", "ORDINARY", KeyEvent.KEYCODE_C, "c", offText)
                focus("private", "SENSITIVE")
                await("switch_scope_resets_composition") { editorAt("private", "SENSITIVE", "", shown = true) }
                compose("private", "SENSITIVE", KeyEvent.KEYCODE_Q, "q", "")
                reject("private", "SENSITIVE", "", shown = true)
                check(commit("private", "SENSITIVE") == offText) { "stage=analysis_service_private_positive_control" }
                assertUnchanged(positive, "private")
                Log.i(TAG, "stage=analysis_service_private scope=SENSITIVE mode=CHINESE cases=1")

                focus("plain", "ORDINARY")
                clearField("plain")
                compose("plain", "ORDINARY", KeyEvent.KEYCODE_Q, "q", "")
                key(KeyEvent.KEYCODE_BACK)
                await("hidden_logical_editor") { editorAt("plain", "ORDINARY", "q", shown = false) }
                reject("plain", "ORDINARY", "", shown = false)
                val hidden = awaitPersistedObservations("hidden_observation", mapOf(REJECTION to 2L))
                assertSnapshotBytes(hidden, "hidden")
                Log.i(TAG, "stage=analysis_service_hidden scope=ORDINARY mode=CHINESE cases=1")

                focus("password", "SENSITIVE")
                awaitPasswordEditor("password_before_soft")
                tapPasswordKey("v", fromIndex = 0)
                tapPasswordKey("space", fromIndex = 1)
                assertUnchanged(hidden, "password")
                Log.i(TAG, "stage=analysis_service_password scope=SENSITIVE mode=CHINESE cases=1")

                focus("plain", "ORDINARY")
                softNoMatch("plain", "ORDINARY")
                val soft = awaitPersistedObservations("soft_observation", mapOf(REJECTION to 2L, SOFT_NO_MATCH to 1L))
                check(soft.control == hidden.control && soft.observations.filter { it.key == REJECTION } == hidden.observations) {
                    "stage=analysis_service_soft changed hardware observations"
                }
                assertSnapshotBytes(soft, "soft")
                Log.i(TAG, "stage=analysis_service_soft scope=ORDINARY mode=CHINESE cases=1 observations=1")

                focus("unknown", "UNKNOWN")
                softNoMatch("unknown", "UNKNOWN")
                assertUnchanged(soft, "unknown")
                Log.i(TAG, "stage=analysis_service_unknown scope=UNKNOWN mode=CHINESE cases=1")

                // Ending the host input session with a pending composition cannot create an observation.
                focus("plain", "ORDINARY")
                clearField("plain")
                compose("plain", "ORDINARY", KeyEvent.KEYCODE_Q, "q", "")
                shell("am force-stop $HOST")
                await("finish_input") {
                    findField("plain") == null && imeState()?.let {
                        it.optString("doctorInputScope") != "UNKNOWN" || it.optString("composing").isNotEmpty()
                    } != true
                }
                launched = false
                val hasFinishedLease = onMain {
                    val engine = LiuEngine(null)
                    controller.withEngineObservation(engine) { engine.analysisObserver != null }
                }
                if (hasFinishedLease) throw AssertionError("stage=analysis_service_finish_input stale analysis lease")
                assertSnapshotEquals(soft, inspect(), "finish_input")
                Log.i(TAG, "stage=analysis_service_finish_input cases=1")

                val disabled = saved("disable", controller::disable)
                enabled = false
                val expectedDisabled = soft.copy(control = soft.control.copy(
                    enabled = false, generation = soft.control.generation + 1L,
                ))
                assertSnapshotEquals(expectedDisabled, disabled, "disable")
                assertSnapshotBytes(disabled, "final")
                val cleared = saved("clear_fixture", controller::clearAndDisable)
                check(cleared == AnalysisSnapshot(control = AnalysisControl(generation = disabled.control.generation + 1L)) &&
                    !onMain { controller.state.captureEnabled }) { "stage=analysis_service_clear_fixture expected empty off snapshot" }
                assertSnapshotBytes(cleared, "cleared")
                return "Analysis Service hardware verified: cases=5 observations=2 pairs=0 dropped=0. " +
                    "Analysis Service soft and scope verified: cases=3 total_observations=3 rows=2 cleared=true."
            } catch (caught: Throwable) {
                failure = caught
                throw caught
            } finally {
                try {
                    if (enabled) saved("cleanup_disable", controller::disable)
                } catch (cleanup: Throwable) {
                    failure?.addSuppressed(cleanup) ?: throw cleanup
                } finally {
                    try { if (launched) shell("am force-stop $HOST") }
                    finally { ui.serviceInfo = ui.serviceInfo.apply { flags = originalFlags } }
                }
            }
        }

        private fun verifyFixture() {
            check(Looper.myLooper() != Looper.getMainLooper() && BuildConfig.DEBUG &&
                Process.myUid() >= Process.FIRST_APPLICATION_UID && Process.myUid() == context.applicationInfo.uid) {
                "stage=analysis_service_uid expected debug target app UID and instrumentation thread"
            }
            check(shell("getprop ro.kernel.qemu").trim() == "1" &&
                shell("cat /data/local/tmp/liu-kai-analysis-service-fixture").trim() == "liu-kai-analysis-service-v1") {
                "stage=analysis_service_owned_emulator"
            }
            val files = context.filesDir
            check(Os.stat(files.path).st_uid == Process.myUid()) { "stage=analysis_service_private_files" }
            val sources = listOf("synthetic-ibus.txt", "synthetic-lime.txt").map { name ->
                NamedBytes(name, context.assets.open(name).use { it.readBytes() })
            }
            val expected = ByteArrayOutputStream().also { TableImporter.import(sources).bundle.write(it) }.toByteArray()
            val table = File(files, "table.liutb")
            check(Files.isRegularFile(table.toPath(), NOFOLLOW_LINKS) && table.length() == expected.size.toLong() &&
                table.readBytes().contentEquals(expected) &&
                !Files.exists(File(files, "user_phrases.tsv").toPath(), NOFOLLOW_LINKS)) {
                "stage=analysis_service_synthetic_table expected existing unmodified fixture"
            }
            // Android may reset the selected IME when starting the instrumentation process.
            shell("ime enable $IME")
            shell("ime set $IME")
            check(shell("settings get secure default_input_method").trim() == IME) {
                "stage=analysis_service_selected_ime"
            }
        }

        private fun AnalysisSnapshot.isPriorProbeSnapshot(): Boolean = !control.enabled &&
            control.generation < Long.MAX_VALUE - 4 && (0L..2L).any { hasOnlyRejections(this, it) }

        private fun hasOnlyRejections(snapshot: AnalysisSnapshot, count: Long): Boolean =
            hasOnlyObservations(snapshot, if (count == 0L) emptyMap() else mapOf(REJECTION to count))

        private fun hasOnlyObservations(snapshot: AnalysisSnapshot, expected: Map<ObservationKey, Long>): Boolean =
            snapshot.pairs.isEmpty() && snapshot.control.dropped == 0L && snapshot.control.pruned == 0L &&
                snapshot.control.clockRollback == 0L && snapshot.observations.size == expected.size &&
                snapshot.observations.associate { it.key to it.count } == expected &&
                snapshot.observations.all { it.firstSeenUtcMs > 0L && it.lastSeenUtcMs >= it.firstSeenUtcMs }

        private fun awaitPersistedObservations(stage: String, expected: Map<ObservationKey, Long>): AnalysisSnapshot {
            var result: AnalysisSnapshot? = null
            await(stage) {
                val snapshot = try {
                    store.load()
                } catch (failure: AnalysisStore.StoreException) {
                    if (failure.failure != AnalysisStore.Failure.INCOMPLETE) throw failure
                    null // The real writer may be between its pending marker and atomic replacement.
                }
                result = snapshot?.takeIf {
                    it.control.enabled && it.control.consentVersion == 1 && hasOnlyObservations(it, expected)
                }
                result != null
            }
            return checkNotNull(result)
        }

        private fun assertUnchanged(snapshot: AnalysisSnapshot, stage: String) {
            assertSnapshotEquals(snapshot, inspect(), stage)
            assertSnapshotBytes(snapshot, stage)
        }

        private fun assertSnapshotEquals(expected: AnalysisSnapshot, actual: AnalysisSnapshot, stage: String) {
            // The controller ranks snapshot rows, while the store decodes them in TSV order.
            val expectedBytes = AnalysisCodec.encode(expected)
            val actualBytes = AnalysisCodec.encode(actual)
            check(actualBytes.contentEquals(expectedBytes)) {
                "stage=analysis_service_$stage snapshot mismatch " +
                    "expected=[${snapshotSummary(expected, expectedBytes)}] actual=[${snapshotSummary(actual, actualBytes)}]"
            }
        }

        private fun snapshotSummary(snapshot: AnalysisSnapshot, bytes: ByteArray): String {
            val rows = snapshot.observations.take(4).map { "${it.key.kind}/${it.key.reason}/${it.count}" }
            val sha256 = Base64.encodeToString(MessageDigest.getInstance("SHA-256").digest(bytes), Base64.NO_WRAP)
            return "control=${snapshot.control} pairRows=${snapshot.pairs.size} " +
                "observationRows=${snapshot.observations.size} observations=${snapshot.observations.sumOf { it.count }} " +
                "firstRows=$rows sha256Base64=$sha256"
        }

        private fun assertSnapshotBytes(snapshot: AnalysisSnapshot, stage: String) {
            val file = File(directory, "snapshot.tsv")
            check(Files.isRegularFile(file.toPath(), NOFOLLOW_LINKS) && Os.stat(file.path).st_uid == Process.myUid() &&
                file.readBytes().contentEquals(AnalysisCodec.encode(snapshot))) { "stage=analysis_service_${stage}_bytes" }
        }

        private fun compose(field: String, scope: String, code: Int, composing: String, committed: String) {
            key(code)
            val expectedText = committed + composing.uppercase()
            await("${field}_accepted_composition", details = {
                val node = findField(field)
                val state = imeState()
                val actualComposing = state?.optString("composing")
                val actualText = node?.text?.toString()
                "node=${node != null} focused=${node?.isFocused} mode=${state?.optString("mode")} " +
                    "language=${state?.optString("language")} scope=${state?.optString("doctorInputScope")} " +
                    "expectedScope=$scope tableLoaded=${state?.optBoolean("tableLoaded")} " +
                    "windowShown=${state?.optBoolean("windowShown")} composingMatches=${actualComposing == composing} " +
                    "composingLength=${actualComposing?.length} hostTextMatches=${actualText == expectedText} " +
                    "hostTextLength=${actualText?.length} expectedHostTextLength=${expectedText.length}"
            }) {
                editorAt(field, scope, composing, shown = true) && fieldText(field) == expectedText
            }
        }

        private fun reject(field: String, scope: String, committed: String, shown: Boolean) {
            // The fixture has two q candidates and no q9 prefix, so digit 9 must take the rejection branch.
            key(KeyEvent.KEYCODE_9)
            await("${field}_rejected_composition") {
                editorAt(field, scope, "", shown) && fieldText(field) == committed
            }
        }

        private fun commit(field: String, scope: String): String {
            compose(field, scope, KeyEvent.KEYCODE_Q, "q", "")
            key(KeyEvent.KEYCODE_SPACE)
            await("${field}_synthetic_commit") { fieldText(field) == "中" }
            return checkNotNull(fieldText(field))
        }

        private fun softNoMatch(field: String, scope: String) {
            // The fixture has vv but no v candidate. Space replaces the pending V with a literal space.
            tapSoftKey("v")
            await("${field}_soft_prefix") { editorAt(field, scope, "v", shown = true) && fieldText(field) == "V" }
            tapSoftKey("space")
            await("${field}_soft_confirmation") { editorAt(field, scope, "", shown = true) && fieldText(field) == " " }
        }

        private fun tapPasswordKey(key: String, fromIndex: Int) {
            var lastEdit = "none"
            val edit = try {
                ui.executeAndWaitForEvent({ tapSoftKey(key) }, { event ->
                    if (event.eventType != AccessibilityEvent.TYPE_VIEW_TEXT_CHANGED ||
                        event.packageName?.toString() != HOST
                    ) false else {
                        val source = event.source
                        val passwordField = source?.contentDescription?.toString() == "password"
                        lastEdit = "source=${source != null} passwordField=$passwordField eventPassword=${event.isPassword} " +
                            "fromIndex=${event.fromIndex} addedCount=${event.addedCount} removedCount=${event.removedCount}"
                        passwordField && event.isPassword && event.fromIndex == fromIndex &&
                            event.addedCount == 1 && event.removedCount == 0
                    }
                }, TIMEOUT_MS)
            } catch (_: TimeoutException) {
                // The framework timeout can include accessibility event payloads.
                throw AssertionError("stage=analysis_service_password_soft_${key}_edit timed out " +
                    "expectedFromIndex=$fromIndex lastEdit=[$lastEdit] ${passwordDetails()}")
            }
            edit.recycle()
            awaitPasswordEditor("password_soft_$key")
        }

        private fun awaitPasswordEditor(stage: String) = await(stage, details = ::passwordDetails) {
            editorAt("password", "SENSITIVE", "", shown = true) &&
                findField("password")?.let { it.isPassword && it.isEditable } == true
        }

        private fun passwordDetails(): String {
            val node = findField("password")
            val state = imeState()
            return "node=${node != null} focused=${node?.isFocused} editable=${node?.isEditable} password=${node?.isPassword} " +
                "mode=${state?.optString("mode")} language=${state?.optString("language")} scope=${state?.optString("doctorInputScope")} " +
                "tableLoaded=${state?.optBoolean("tableLoaded")} windowShown=${state?.optBoolean("windowShown")} " +
                "keyboardVisible=${state?.optBoolean("keyboardVisible")} composingEmpty=${state?.optString("composing") == ""}"
        }

        private fun editorAt(field: String, scope: String, composing: String, shown: Boolean): Boolean {
            if (findField(field)?.isFocused != true) return false
            val state = imeState() ?: return false
            return state.optBoolean("tableLoaded") && state.optString("mode") == "CHINESE" &&
                state.optString("language") == "TRADITIONAL" && state.optString("doctorInputScope") == scope &&
                state.optString("composing") == composing && state.getBoolean("windowShown") == shown
        }

        private fun clearField(field: String) {
            // 欄位本來就空時不做 ACTION_SET_TEXT：平台不保證此時會重新連接，硬等可能逾時。
            if (fieldText(field) == "") return
            val startsBefore = checkNotNull(imeState()) { "stage=analysis_service_${field}_state_before_clear" }
                .getLong("inputStartCount")
            val arguments = Bundle().apply {
                putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, "")
            }
            check(findField(field)?.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, arguments) == true) {
                "stage=analysis_service_${field}_clear_field"
            }
            await("${field}_empty_field") { fieldText(field) == "" }
            // 清空會讓系統重新連接輸入欄；等輸入法處理完這一次（計數超過清空前）才送下一個鍵。
            await("${field}_input_restart") { (imeState()?.optLong("inputStartCount") ?: 0L) > startsBefore }
        }

        private fun focus(field: String, scope: String) {
            await("${field}_available") { findField(field) != null }
            val node = checkNotNull(findField(field))
            if (!node.isFocused) check(node.performAction(AccessibilityNodeInfo.ACTION_FOCUS)) {
                "stage=analysis_service_${field}_focus"
            }
            check(node.performAction(AccessibilityNodeInfo.ACTION_CLICK)) { "stage=analysis_service_${field}_click" }
            await("${field}_scope") {
                findField(field)?.isFocused == true && imeState()?.let {
                    it.optString("doctorInputScope") == scope && it.optBoolean("windowShown")
                } == true
            }
        }

        private fun fieldText(field: String): String? = findField(field)?.let { it.text?.toString().orEmpty() }

        private fun findField(field: String): AccessibilityNodeInfo? = ui.windows.asSequence()
            .mapNotNull { it.root }.filter { it.packageName?.toString() == HOST }
            .firstNotNullOfOrNull { findNode(it, field) }

        private fun tapSoftKey(key: String) {
            val bounds = Rect()
            await("soft_key_$key") {
                ui.windows.asSequence().filter { it.type == AccessibilityWindowInfo.TYPE_INPUT_METHOD }
                    .mapNotNull { it.root }.firstNotNullOfOrNull { findNode(it, "key:$key") }?.getBoundsInScreen(bounds)
                !bounds.isEmpty
            }
            val down = SystemClock.uptimeMillis()
            for (action in listOf(MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP)) {
                val event = MotionEvent.obtain(down, SystemClock.uptimeMillis(), action,
                    bounds.exactCenterX(), bounds.exactCenterY(), 0).apply { source = InputDevice.SOURCE_TOUCHSCREEN }
                try { check(ui.injectInputEvent(event, true)) { "stage=analysis_service_soft_touch_$key" } }
                finally { event.recycle() }
                if (action == MotionEvent.ACTION_DOWN) SystemClock.sleep(20L)
            }
            inst.waitForIdleSync()
        }

        private fun findNode(node: AccessibilityNodeInfo, field: String): AccessibilityNodeInfo? {
            if (node.isVisibleToUser && node.contentDescription?.toString() == field) return node
            return (0 until node.childCount).asSequence().mapNotNull(node::getChild)
                .firstNotNullOfOrNull { findNode(it, field) }
        }

        private fun imeState(): JSONObject? {
            val dump = shell("dumpsys activity service $IME")
            val state = dump.lineSequence().map(String::trim).firstOrNull { it.startsWith("LIUKAI_STATE ") } ?: return null
            return JSONObject(String(Base64.decode(state.substringAfter(' '), Base64.DEFAULT), Charsets.UTF_8))
        }

        private fun key(code: Int) {
            inst.sendKeyDownUpSync(code)
            inst.waitForIdleSync()
        }

        private fun inspect(): AnalysisSnapshot = when (val reply = reply("inspect", controller::inspect)) {
            is Reply.Viewed -> reply.snapshot
            else -> throw AssertionError("stage=analysis_service_inspect expected Viewed")
        }

        private fun saved(stage: String, request: ((Reply) -> Unit) -> Unit): AnalysisSnapshot =
            when (val reply = reply(stage, request)) {
                is Reply.Saved -> reply.snapshot
                else -> throw AssertionError("stage=analysis_service_$stage expected Saved")
            }

        private fun reply(stage: String, request: ((Reply) -> Unit) -> Unit): Reply {
            val replies = ArrayBlockingQueue<Reply>(1)
            onMain { request { replies.offer(it) } }
            return replies.poll(TIMEOUT_MS, TimeUnit.MILLISECONDS)
                ?: throw AssertionError("stage=analysis_service_$stage reply timed out")
        }

        private fun <T> onMain(action: () -> T): T {
            var result: Result<T>? = null
            inst.runOnMainSync { result = runCatching(action) }
            return checkNotNull(result).getOrThrow()
        }

        private fun await(stage: String, details: (() -> String)? = null, condition: () -> Boolean) {
            val deadline = SystemClock.elapsedRealtime() + TIMEOUT_MS
            do {
                if (condition()) return
                SystemClock.sleep(40L)
            } while (SystemClock.elapsedRealtime() < deadline)
            val suffix = details?.invoke()?.let { " $it" }.orEmpty()
            throw AssertionError("stage=analysis_service_$stage timed out$suffix")
        }

        private fun shell(command: String): String = ParcelFileDescriptor.AutoCloseInputStream(ui.executeShellCommand(command))
            .bufferedReader().use { it.readText() }
    }

    private const val TAG = "AnalysisServiceTest"
    private const val HOST = "com.hamanpaul.liukai.testhost"
    private const val IME = "com.hamanpaul.liukai/.ime.LiuKaiImeService"
    private const val TIMEOUT_MS = 8_000L
    private val REJECTION = ObservationKey(ObservationKind.REJECTED, ObservationReason.INVALID_CANDIDATE_DIGIT,
        CodeKind.LIU, Language.TRADITIONAL, "q", null)
    private val SOFT_NO_MATCH = ObservationKey(ObservationKind.NO_MATCH, ObservationReason.NO_MATCH_AT_CONFIRMATION,
        CodeKind.LIU, Language.TRADITIONAL, "v", null)
}
