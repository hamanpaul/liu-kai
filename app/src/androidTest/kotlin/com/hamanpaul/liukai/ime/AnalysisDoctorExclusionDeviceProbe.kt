package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.Process
import android.os.SystemClock
import android.system.Os
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AnalysisStore
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.doctor.DoctorEventCode
import com.hamanpaul.liukai.core.doctor.DoctorEventCodec
import com.hamanpaul.liukai.core.doctor.DoctorEventPhase
import com.hamanpaul.liukai.core.doctor.DoctorEventRecord
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.core.table.TableImporter
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorRuntimeSubscription
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.zip.ZipInputStream
import org.json.JSONObject

/** Verify the actual Doctor export archive using an in-memory destination. */
internal object AnalysisDoctorExclusionDeviceProbe {
    fun run(inst: Instrumentation): String = Probe(inst).run()

    private class Probe(private val inst: Instrumentation) : DoctorRuntimeListener {
        private val context = inst.targetContext
        private val analysisDir = File(context.filesDir, "analysis")
        private val store = AnalysisStore(analysisDir)
        private val replies = DoctorUiOperation.entries.associateWith { ArrayBlockingQueue<DoctorUiResult>(1) }
        private var pendingExport: DoctorExportHandle? = null // Main thread only

        fun run(): String {
            verifyFixture()
            val previous = store.load()
            check(previous == null || (
                previous.isEmptyOff() && previous.control.generation <= Long.MAX_VALUE - 3 &&
                    snapshotBytes().contentEquals(AnalysisCodec.encode(previous))
                )) { "stage=analysis_doctor_existing_data expected canonical empty off Analysis" }

            val analysis = onMain { AnalysisRuntime.get(context) }
            val deadline = SystemClock.elapsedRealtime() + TIMEOUT_MS
            while (onMain { analysis.state.let { !it.ready || it.pending } }) {
                check(SystemClock.elapsedRealtime() < deadline) { "stage=analysis_doctor_analysis_ready timeout" }
                SystemClock.sleep(40L)
            }
            check(onMain { analysis.state.let { !it.captureEnabled && it.savedSnapshot == previous } }) {
                "stage=analysis_doctor_analysis_ready expected shared off Analysis"
            }

            val originalDoctorEnabled = verifyDoctorFilesBeforeStartup()
            var ownedDoctor: AndroidDoctorController? = null
            var ownedSubscription: DoctorRuntimeSubscription? = null
            var failure: Throwable? = null
            try {
                val doctor = onMain { AndroidDoctorController.get(context) }.also { ownedDoctor = it }
                val subscription = doctor.subscribe(this).also { ownedSubscription = it }
                check(doctor.awaitWriterIdleForTest(TIMEOUT_MS) &&
                    doctor.isAtConsentWithoutPreview(originalDoctorEnabled)) {
                    "stage=analysis_doctor_initial_doctor expected original Doctor consent without a pending preview"
                }
                doctorAck(DoctorUiOperation.DISABLE) { doctor.setEnabled(false, subscription) }
                check(doctor.awaitWriterIdleForTest(TIMEOUT_MS) && doctor.isAtConsentWithoutPreview(false)) {
                    "stage=analysis_doctor_initial_disable expected off Doctor without a pending preview"
                }
                val enabled = analysisSaved("enable") { analysis.enable(1, it) }
                check(enabled.control.enabled && enabled.control.consentVersion == 1 &&
                    enabled.pairs.isEmpty() && enabled.observations.isEmpty()) {
                    "stage=analysis_doctor_enable expected empty enabled Analysis"
                }
                val confirmed = analysisSaved("confirm") { analysis.confirmPair(PAIR, it) }
                val pinned = analysisSaved("disable", analysis::disable)
                val pair = pinned.pairs.singleOrNull()
                check(!pinned.control.enabled && pinned.control.consentVersion == 1 &&
                    pair != null && pair.key == PAIR && pair.count == 1L && pinned.pairs == confirmed.pairs &&
                    pinned.observations.isEmpty() && store.load() == pinned &&
                    onMain { analysis.state.let { !it.captureEnabled && !it.pending && it.savedSnapshot == pinned } }) {
                    "stage=analysis_doctor_pair expected one persisted Analysis pair"
                }
                val pinnedBytes = snapshotBytes()
                check(pinnedBytes.contentEquals(AnalysisCodec.encode(pinned))) {
                    "stage=analysis_doctor_pair expected canonical Analysis bytes"
                }

                doctorAck(DoctorUiOperation.ENABLE) { doctor.setEnabled(true, subscription) }
                check(doctor.awaitWriterIdleForTest(TIMEOUT_MS) && doctor.status().collecting) {
                    "stage=analysis_doctor_collecting expected active Doctor writer"
                }
                // Retention can rewrite or remove files while recording these events.
                val baseline = DoctorActionsDeviceProbe.doctorRecordsSince(context, cursor = emptyMap()).toSet()
                onMain { doctor.recordInputStarted() }
                check(doctor.awaitWriterIdleForTest(TIMEOUT_MS)) { "stage=analysis_doctor_events writer idle timeout" }
                val newLifecycle = DoctorActionsDeviceProbe.doctorRecordsSince(context, cursor = emptyMap())
                    .filter { it.phase == DoctorEventPhase.LIFECYCLE && it !in baseline }
                    .sortedBy { it.sequence }
                check(newLifecycle.map { it.eventCode } == listOf(DoctorEventCode.ACTIVATE_BEGIN, DoctorEventCode.FOCUS)) {
                    "stage=analysis_doctor_events expected new input start and focus records"
                }

                val markTime = System.currentTimeMillis()
                doctorAck(DoctorUiOperation.MARK) { doctor.markIssue(markTime, subscription) }
                val prepared = doctorAck(DoctorUiOperation.PREPARE) { doctor.prepareExport(subscription) }
                val handle = checkNotNull(prepared.export) { "stage=analysis_doctor_prepare missing handle" }.handle
                val output = ByteArrayOutputStream()
                val destination = object : DoctorExportTarget {
                    override fun validate() = true
                    override fun open() = output
                    override fun discard() = output.reset()
                }
                doctorAck(DoctorUiOperation.SAVE) { doctor.saveExport(handle, destination, subscription) }
                verifyZip(output.toByteArray(), markTime, newLifecycle)
                check(store.load() == pinned && snapshotBytes().contentEquals(pinnedBytes)) {
                    "stage=analysis_doctor_snapshot Doctor export changed Analysis"
                }
            } catch (error: Throwable) {
                failure = error
            } finally {
                fun cleanup(action: () -> Unit) {
                    try {
                        action()
                    } catch (error: Throwable) {
                        val primary = failure
                        if (primary == null) failure = error else primary.addSuppressed(error)
                    }
                }
                val doctor = ownedDoctor
                if (doctor != null) {
                    cleanup {
                        val subscription = ownedSubscription ?: doctor.subscribe(this).also { ownedSubscription = it }
                        doctorAck(DoctorUiOperation.DISABLE) { doctor.setEnabled(false, subscription) }
                    }
                    cleanup {
                        // A late PREPARE or SAVE result precedes the DISABLE result on the main thread.
                        val handle = onMain { pendingExport }
                        if (handle != null) {
                            val subscription = checkNotNull(ownedSubscription)
                            doctorAck(DoctorUiOperation.CANCEL_EXPORT) { doctor.cancelExport(handle, subscription) }
                        }
                    }
                    cleanup {
                        if (originalDoctorEnabled) {
                            val subscription = checkNotNull(ownedSubscription)
                            doctorAck(DoctorUiOperation.ENABLE) { doctor.setEnabled(true, subscription) }
                        }
                        check(doctor.awaitWriterIdleForTest(TIMEOUT_MS) &&
                            doctor.isAtConsentWithoutPreview(originalDoctorEnabled)) {
                            "stage=analysis_doctor_cleanup_doctor expected original Doctor consent without a pending preview"
                        }
                    }
                } else {
                    cleanup {
                        check(verifyDoctorFilesBeforeStartup() == originalDoctorEnabled) {
                            "stage=analysis_doctor_cleanup_startup Doctor consent changed during failed startup"
                        }
                    }
                }
                cleanup { ownedSubscription?.detach() }
                cleanup {
                    val cleared = analysisSaved("cleanup_analysis", analysis::clearAndDisable)
                    check(cleared.isEmptyOff() && store.load() == cleared &&
                        snapshotBytes().contentEquals(AnalysisCodec.encode(cleared)) &&
                        onMain { analysis.state.let { !it.captureEnabled && !it.pending && it.savedSnapshot == cleared } }) {
                        "stage=analysis_doctor_cleanup_analysis expected persisted empty off Analysis"
                    }
                }
            }
            failure?.let { throw it }
            return "Analysis Doctor exclusion verified: actual_zip=true entries=3 doctor_positive=true " +
                "analysis_pairs=1 analysis_content_absent=true snapshot_unchanged=true " +
                "cleanup_analysis_off=true cleanup_doctor_restored=true original_doctor_enabled=$originalDoctorEnabled."
        }

        override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit

        override fun onDoctorResult(result: DoctorUiResult) {
            if (result.success) {
                when (result.operation) {
                    DoctorUiOperation.PREPARE -> pendingExport = result.export?.handle
                    DoctorUiOperation.SAVE, DoctorUiOperation.CANCEL_EXPORT -> pendingExport = null
                    else -> Unit
                }
            }
            replies.getValue(result.operation).add(result)
        }

        private fun doctorAck(operation: DoctorUiOperation, request: () -> Unit): DoctorUiResult {
            onMain(request)
            val result = replies.getValue(operation).poll(TIMEOUT_MS, TimeUnit.MILLISECONDS)
                ?: throw AssertionError("stage=analysis_doctor_$operation timeout")
            check(result.success) { "stage=analysis_doctor_$operation failed: ${result.failure}" }
            return result
        }

        private fun analysisSaved(stage: String, request: ((Reply) -> Unit) -> Unit): AnalysisSnapshot {
            val reply = ArrayBlockingQueue<Reply>(1)
            onMain { request { reply.add(it) } }
            return when (val result = reply.poll(TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
                is Reply.Saved -> result.snapshot
                is Reply.NotSaved -> throw AssertionError("stage=analysis_doctor_$stage failed: ${result.reason}")
                else -> throw AssertionError("stage=analysis_doctor_$stage missing saved acknowledgement")
            }
        }

        private fun verifyFixture() {
            check(Looper.myLooper() != Looper.getMainLooper() && BuildConfig.DEBUG &&
                Process.myUid() >= Process.FIRST_APPLICATION_UID && Process.myUid() == context.applicationInfo.uid) {
                "stage=analysis_doctor_uid expected debug target app UID and instrumentation thread"
            }
            check(shell("getprop ro.kernel.qemu") == "1" &&
                shell("cat /data/local/tmp/liu-kai-analysis-service-fixture") == "liu-kai-analysis-service-v1") {
                "stage=analysis_doctor_owned_emulator"
            }
            val files = context.filesDir
            check(Os.stat(files.path).st_uid == Process.myUid()) { "stage=analysis_doctor_private_files" }
            val sources = listOf("synthetic-ibus.txt", "synthetic-lime.txt").map { name ->
                NamedBytes(name, context.assets.open(name).use { it.readBytes() })
            }
            val expected = ByteArrayOutputStream().also { TableImporter.import(sources).bundle.write(it) }.toByteArray()
            val table = File(files, "table.liutb").toPath()
            check(Files.isRegularFile(table, NOFOLLOW_LINKS) && Files.size(table) == expected.size.toLong() &&
                Files.newInputStream(table, NOFOLLOW_LINKS).use { it.readBytes() }.contentEquals(expected) &&
                listOf("user_phrases.tsv", "user_phrases.tsv.tmp").none { Files.exists(File(files, it).toPath(), NOFOLLOW_LINKS) }) {
                "stage=analysis_doctor_synthetic_table expected existing unmodified fixture"
            }
        }

        private fun verifyDoctorFilesBeforeStartup(): Boolean {
            // Opening Doctor normally recovers pending clears and discards previews from a previous process.
            val directory = File(context.filesDir, "doctor").toPath()
            if (!Files.exists(directory, NOFOLLOW_LINKS)) return false
            check(Files.isDirectory(directory, NOFOLLOW_LINKS)) { "stage=analysis_doctor_private_doctor" }
            var enabled = false
            val control = directory.resolve("doctor-control-v1")
            if (Files.exists(control, NOFOLLOW_LINKS)) {
                check(Files.isRegularFile(control, NOFOLLOW_LINKS) && Files.size(control) <= 512L) {
                    "stage=analysis_doctor_control expected bounded Doctor control"
                }
                val lines = Files.newInputStream(control, NOFOLLOW_LINKS).bufferedReader().use { it.readLines() }
                val enabledLine = lines.singleOrNull { it.startsWith("enabled=") }
                check(lines.firstOrNull() == "LIUKAI_DOCTOR_CONTROL_V1" &&
                    enabledLine in setOf("enabled=0", "enabled=1") &&
                    lines.singleOrNull { it.startsWith("pendingClear=") } == "pendingClear=0") {
                    "stage=analysis_doctor_control expected valid Doctor consent without a pending clear"
                }
                enabled = enabledLine == "enabled=1"
            }
            val temp = directory.resolve("temp")
            if (Files.exists(temp, NOFOLLOW_LINKS)) {
                check(Files.isDirectory(temp, NOFOLLOW_LINKS) &&
                    Files.newDirectoryStream(temp, "doctor-export-*.zip").use { !it.iterator().hasNext() }) {
                    "stage=analysis_doctor_preview expected no Doctor preview before writer startup"
                }
            }
            return enabled
        }

        private fun snapshotBytes(): ByteArray =
            Files.newInputStream(File(analysisDir, "snapshot.tsv").toPath(), NOFOLLOW_LINKS).use { it.readBytes() }

        private fun <T> onMain(action: () -> T): T {
            var result: Result<T>? = null
            inst.runOnMainSync { result = runCatching(action) }
            return checkNotNull(result).getOrThrow()
        }

        private fun shell(command: String): String =
            ParcelFileDescriptor.AutoCloseInputStream(inst.uiAutomation.executeShellCommand(command))
                .bufferedReader().use { it.readText().trim() }
    }

    private fun verifyZip(bytes: ByteArray, markTime: Long, positiveControls: List<DoctorEventRecord>) {
        val entries = mutableMapOf<String, String>()
        ZipInputStream(bytes.inputStream()).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                check(!entry.isDirectory && entry.name in ENTRY_NAMES && entry.name !in entries) {
                    "stage=analysis_doctor_zip unexpected or duplicate entry"
                }
                val content = zip.readBytes().toString(Charsets.UTF_8)
                check(ANALYSIS_MARKERS.none { it in content }) { "stage=analysis_doctor_zip found Analysis content" }
                entries[entry.name] = content
                zip.closeEntry()
            }
        }
        check(entries.keys == ENTRY_NAMES) { "stage=analysis_doctor_zip missing expected Doctor entries" }
        val decoded = DoctorEventCodec.decodeJsonl(entries.getValue(EVENTS))
        check(decoded.failure == null && decoded.events.map { it.event }.containsAll(positiveControls)) {
            "stage=analysis_doctor_zip missing new Doctor lifecycle records or invalid Doctor JSONL"
        }
        check(JSONObject(entries.getValue(MANIFEST)).getInt("recordCount") == decoded.events.size &&
            JSONObject(entries.getValue(MARK)).getLong("selectedIssueTimeMs") == markTime) {
            "stage=analysis_doctor_zip manifest count or issue mark mismatch"
        }
    }

    private fun AnalysisSnapshot.isEmptyOff() =
        this == AnalysisSnapshot(control = AnalysisControl(generation = control.generation))

    private fun AndroidDoctorController.isAtConsentWithoutPreview(enabled: Boolean) = status().let {
        it.enabled == enabled && it.collecting == enabled && !it.interrupted && !it.pendingClear && it.tempBytes == 0L
    }

    private const val TIMEOUT_MS = 10_000L
    private const val MANIFEST = "doctor/manifest-v1.json"
    private const val MARK = "doctor/mark-v1.json"
    private const val EVENTS = "doctor/events-v1.jsonl"
    private val ENTRY_NAMES = setOf(MANIFEST, MARK, EVENTS)
    private val PAIR = PairKey("doctor-exclusion-wrong-v1", "doctor-exclusion-correct-v1")
    private val ANALYSIS_MARKERS = listOf(PAIR.wrong, PAIR.correct, "LIUKAI_ANALYSIS", "PAIR\t", "OBS\t", "snapshot.tsv")
}
