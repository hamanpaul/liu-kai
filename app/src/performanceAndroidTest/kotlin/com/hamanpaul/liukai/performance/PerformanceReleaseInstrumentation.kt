package com.hamanpaul.liukai.performance

import android.app.Activity
import android.app.Instrumentation
import android.content.Context
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.os.SystemClock
import android.system.Os
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AnalysisStore
import com.hamanpaul.liukai.analysis.AndroidAnalysisController
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.ClearResult
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.data.ImePrefs
import com.hamanpaul.liukai.data.TableStore
import com.hamanpaul.liukai.data.UserPhraseStore
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorRuntimeSubscription
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import java.io.DataInputStream
import java.io.File
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.NoSuchFileException
import java.nio.file.StandardCopyOption
import java.nio.file.attribute.BasicFileAttributes
import java.security.MessageDigest
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import org.json.JSONObject

/** Same-signature release-only test control. Host StepExecutor owns all UI/input injection. */
class PerformanceReleaseInstrumentation : Instrumentation() {
    private data class Request(val runId: String, val mode: String, val cohort: String, val deadlineMs: Long, val analysisMode: String?)
    private data class StoredAnalysis(val snapshot: AnalysisSnapshot, val bytes: ByteArray)
    private data class Export(val bytes: Long, val sha256: String)
    private class HarnessFailure(val code: String) : RuntimeException(code)
    private var arguments = Bundle()
    // Controller subscriptions are weak; keep this one observer until cleanup finishes.
    private var doctorListener: DoctorRuntimeListener? = null

    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        this.arguments = arguments?.let(::Bundle) ?: Bundle()
        start()
    }

    override fun onStart() {
        super.onStart()
        var request: Request? = null
        var directory: File? = null
        var controller: AndroidDoctorController? = null
        var subscription: DoctorRuntimeSubscription? = null
        var originalEnabled: Boolean? = null
        var backup: SetupBackup? = null
        var setupChanged = false
        var doctorChanged = false
        var lease: AndroidDoctorController.BenchmarkLease? = null
        var preparedToken: Long? = null
        var exported: Export? = null
        var disabledQuiet: Boolean? = null
        var analysis: AnalysisRound? = null
        var analysisCost: JSONObject? = null
        var performanceOwned = false
        var failure: String? = null
        var deadline = 0L
        val doctorResults = ArrayBlockingQueue<DoctorUiResult>(4)
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { doctorResults.offer(result) }
        }
        doctorListener = listener
        try {
            val run = parseArguments()
            request = run
            val started = SystemClock.elapsedRealtime()
            requireHarness(started <= Long.MAX_VALUE - run.deadlineMs, "INVALID_ARGUMENT")
            deadline = started + run.deadlineMs
            // Reserve room for normal cleanup inside the work budget. After a failure,
            // safety controls have a separate <=10s acknowledgment wait and are still
            // submitted when this work deadline has expired; no strict total-wall bound.
            val workDeadline = deadline - minOf(10_000L, run.deadlineMs / 4L)
            val folder = createRunDirectory(run)
            directory = folder
            run.analysisMode?.let { mode ->
                verifyAnalysisFixture()
                requireEmptyPerformance()
                analysis = AnalysisRound(mode == "on")
            }
            val owner = AndroidDoctorController.get(targetContext)
            controller = owner
            idle(owner, workDeadline)
            originalEnabled = main(workDeadline) { owner.status().enabled }
            if (analysis != null) requireHarness(originalEnabled == false, "ANALYSIS_FIXTURE")
            val observer = owner.subscribe(listener)
            subscription = observer
            requireHarness(UserPhraseStore.load(targetContext).isEmpty(), "EXISTING_USER_PHRASES")
            backup = SetupBackup.capture(targetContext)
            setupChanged = true
            TableStore.import(targetContext, FIXTURES.map { name ->
                NamedBytes(name, context.assets.open(name).use { it.readBytes() })
            })
            PREFS.forEach { (key, value) -> ImePrefs.set(targetContext, key, value) }
            publish(folder, "ready.json", ready(run, "warmup"))
            awaitControl(folder, "warmup.done", "warmup_done", run, workDeadline)

            doctorChanged = true
            if (analysis == null) doctor(owner, doctorResults, DoctorUiOperation.CLEAR, workDeadline) { owner.clear(observer) }
            val enabled = run.mode == "benchmark_on"
            doctor(owner, doctorResults,
                if (enabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE, workDeadline) {
                owner.setEnabled(enabled, observer)
            }
            analysis?.let {
                it.configure(workDeadline)
                requireEmptyPerformance()
                performanceOwned = true
            }
            if (run.mode != "disabled") {
                val mode = if (enabled) InputPerformanceRecorder.Mode.BENCHMARK_ON else InputPerformanceRecorder.Mode.BENCHMARK_OFF
                lease = main(workDeadline) { owner.beginPerformanceBenchmark(mode) }
                    ?: throw HarnessFailure("BENCHMARK_REJECTED")
            } else verifyDisabled(owner, workDeadline)
            publish(folder, "ready.json", ready(run, "measuring"))
            awaitControl(folder, "finish.signal", "finish", run, workDeadline)
            settle(owner, workDeadline)
            if (run.mode == "disabled") {
                verifyDisabled(owner, workDeadline)
                disabledQuiet = true
            } else {
                val prepared = performance(workDeadline) { owner.preparePerformanceExport(it) }
                requireHarness(prepared.success && prepared.operation == PerformanceOperation.PREPARE, "EXPORT")
                val snapshot = prepared.prepared ?: throw HarnessFailure("EXPORT")
                preparedToken = snapshot.token
                requireHarness(snapshot.summary.sampleCount > 0L, "EMPTY_MEASUREMENT")
                val temporary = File(folder, "result.zip.tmp")
                val saved = performance(workDeadline) { callback ->
                    owner.savePerformanceExport(snapshot.token, FileTarget(temporary), callback)
                }
                requireHarness(saved.success && saved.operation == PerformanceOperation.SAVE, "EXPORT")
                preparedToken = null
                // SAVE closes the destination before its callback. Hash actual frozen bytes.
                exported = hash(temporary)
                checkDeadline(workDeadline)
                Files.move(temporary.toPath(), File(folder, "result.zip").toPath(), StandardCopyOption.ATOMIC_MOVE)
                val active = checkNotNull(lease)
                requireHarness(main(workDeadline) { owner.endPerformanceBenchmark(active) }, "BENCHMARK_REJECTED")
                lease = null
            }
            // The performance/resource lease is over before reading the Analysis file.
            analysisCost = analysis?.witnessAndDisable(workDeadline)
        } catch (caught: HarnessFailure) {
            failure = caught.code
        } catch (_: LinkageError) {
            failure = "LINKAGE"
        } catch (_: Exception) {
            failure = "SETUP_OR_IO"
        } finally {
            try {
                analysis?.restore(SystemClock.elapsedRealtime() + 4_000L)?.let { generation ->
                    analysisCost?.put("clearedGeneration", generation)
                }
            } catch (_: Exception) { failure = "RESTORE" }
            catch (_: LinkageError) { failure = "RESTORE" }
            val owner = controller
            val cleanupDeadline = SystemClock.elapsedRealtime() + 10_000L
            var controlsRestored = false
            // A work timeout must never veto submission of the safety controls themselves.
            // Restore control first; cancellation waits and file I/O cannot skip lease revocation.
            try {
                if (owner != null && (doctorChanged || lease != null)) {
                    restoreControls(owner, lease, originalEnabled, doctorChanged, cleanupDeadline)
                }
                controlsRestored = true
            } catch (_: Exception) { failure = "RESTORE" }
            try {
                if (owner != null) preparedToken?.let { token ->
                    performance(cleanupDeadline) { owner.cancelPerformanceExport(token, it) }
                }
            } catch (_: Exception) { failure = "RESTORE" }
            try {
                if (performanceOwned && controlsRestored) clearRoundPerformance(cleanupDeadline)
            } catch (_: Exception) { failure = "RESTORE" }
            try {
                if (setupChanged) checkNotNull(backup).restore(targetContext)
            } catch (_: Exception) { failure = "RESTORE" }
            subscription?.detach()
            doctorListener = null
        }
        val run = request
        val folder = directory
        if (run != null && folder != null) {
            try {
                val terminal = base(run, "done")
                    .put("success", failure == null).put("failure", failure ?: JSONObject.NULL)
                    .put("zipFile", if (failure == null && exported != null) "result.zip" else JSONObject.NULL)
                    .put("zipBytes", if (failure == null) exported?.bytes ?: JSONObject.NULL else JSONObject.NULL)
                    .put("zipSha256", if (failure == null) exported?.sha256 ?: JSONObject.NULL else JSONObject.NULL)
                    .put("disabledQuiet", if (failure == null) disabledQuiet ?: JSONObject.NULL else JSONObject.NULL)
                if (run.analysisMode != null) terminal
                    .put("analysisCost", if (failure == null) checkNotNull(analysisCost) else JSONObject.NULL)
                    .put("analysisCleanup", analysis?.cleanup ?: "untouched")
                publish(folder, "done.json", terminal)
            } catch (_: Exception) { failure = "MAILBOX_IO" }
        }
        finish(if (failure == null) Activity.RESULT_OK else Activity.RESULT_CANCELED, Bundle().apply {
            putString("shortMsg", if (failure == null) "RELEASE_HARNESS_COMPLETE" else "RELEASE_HARNESS_FAILED")
            putString("stream", if (failure == null) "RELEASE_HARNESS_COMPLETE\n" else "RELEASE_HARNESS_FAILED: $failure\n")
        })
    }

    private fun parseArguments(): Request {
        requireHarness(arguments.keySet().all { it in ARGUMENTS }, "INVALID_ARGUMENT")
        val runId = arguments.getString("runId") ?: throw HarnessFailure("INVALID_ARGUMENT")
        val mode = arguments.getString("mode") ?: throw HarnessFailure("INVALID_ARGUMENT")
        val cohort = arguments.getString("cohort") ?: throw HarnessFailure("INVALID_ARGUMENT")
        val workload = arguments.getString("workload") ?: "chinese"
        val analysisMode = arguments.getString("analysisMode")
        val timeout = arguments.getString("deadlineMs") ?: "120000"
        requireHarness(runId.matches(Regex("[0-9a-f]{32}")) && mode in MODES && cohort in setOf("cold", "warm") &&
            timeout.isNotEmpty() && timeout.all { it in '0'..'9' }, "INVALID_ARGUMENT")
        requireHarness(when (workload) {
            "analysis-cost" -> mode == "benchmark_off" && analysisMode in setOf("off", "on")
            "chinese" -> !arguments.containsKey("analysisMode")
            else -> false
        }, "INVALID_ARGUMENT")
        val milliseconds = timeout.toLongOrNull() ?: throw HarnessFailure("INVALID_ARGUMENT")
        requireHarness(milliseconds in 1_000L..120_000L, "INVALID_ARGUMENT")
        return Request(runId, mode, cohort, milliseconds, analysisMode)
    }

    private fun createRunDirectory(run: Request): File {
        val external = targetContext.getExternalFilesDir(null) ?: throw HarnessFailure("MAILBOX_IO")
        val parent = File(external, "performance-harness")
        requireHarness(parent.isDirectory || parent.mkdirs(), "MAILBOX_IO")
        return File(parent, run.runId).also { requireHarness(it.mkdir(), "RUN_EXISTS_OR_IO") }
    }

    private fun base(run: Request, phase: String): JSONObject = JSONObject()
        .put("schemaVersion", 1).put("runId", run.runId).put("mode", run.mode).put("cohort", run.cohort).put("phase", phase)
        .apply { run.analysisMode?.let { put("workload", "analysis-cost").put("analysisMode", it) } }
    private fun ready(run: Request, phase: String) = base(run, phase).put("deadlineMs", run.deadlineMs)

    private fun publish(folder: File, name: String, value: JSONObject) {
        val bytes = value.toString().toByteArray(Charsets.UTF_8)
        requireHarness(bytes.size in 1..4_096, "MAILBOX_IO")
        val temporary = File(folder, "$name.tmp")
        temporary.writeBytes(bytes)
        Files.move(temporary.toPath(), File(folder, name).toPath(),
            StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
    }

    private fun awaitControl(folder: File, name: String, phase: String, run: Request, deadline: Long) {
        val file = File(folder, name)
        val fields = if (run.analysisMode == null) CONTROL_FIELDS else CONTROL_FIELDS + ANALYSIS_IDENTITY_FIELDS
        while (true) {
            checkDeadline(deadline)
            if (file.exists()) {
                requireHarness(file.isFile && file.length() in 1L..4_096L, "INVALID_CONTROL")
                val bytes = file.readBytes()
                requireHarness(bytes.size in 1..4_096, "INVALID_CONTROL")
                val value = try { JSONObject(String(bytes, Charsets.UTF_8)) }
                    catch (_: Exception) { throw HarnessFailure("INVALID_CONTROL") }
                requireHarness(value.toString()?.toByteArray(Charsets.UTF_8)?.contentEquals(bytes) == true &&
                    value.keys().asSequence().toSet() == fields, "INVALID_CONTROL")
                val version = value.get("schemaVersion")
                requireHarness((version is Int || version is Long) && (version as Number).toLong() == 1L &&
                    value.get("runId") == run.runId && value.get("mode") == run.mode &&
                    value.get("cohort") == run.cohort && value.get("phase") == phase &&
                    (run.analysisMode == null || value.get("workload") == "analysis-cost" &&
                        value.get("analysisMode") == run.analysisMode), "INVALID_CONTROL")
                return
            }
            pause(deadline, 50L)
        }
    }

    private fun verifyAnalysisFixture() {
        // The host verifies the device fixture before launch and owns UI automation.
        val uid = Process.myUid()
        requireHarness(Looper.myLooper() != Looper.getMainLooper() && context.packageName == "$TARGET_PACKAGE.test" &&
            targetContext.packageName == TARGET_PACKAGE && uid >= Process.FIRST_APPLICATION_UID &&
            uid == targetContext.applicationInfo.uid, "ANALYSIS_FIXTURE")
        val files = targetContext.filesDir
        requireHarness(Files.isDirectory(files.toPath(), NOFOLLOW_LINKS) && Os.lstat(files.path).st_uid == uid &&
            listOf("user_phrases.tsv", "user_phrases.tsv.tmp", "doctor-performance-clear.pending").none { name ->
                Files.exists(File(files, name).toPath(), NOFOLLOW_LINKS)
            } && TABLE_FILES.all { name ->
                val path = File(files, name).toPath()
                !Files.exists(path, NOFOLLOW_LINKS) || Files.isRegularFile(path, NOFOLLOW_LINKS)
            }, "ANALYSIS_FIXTURE")
    }

    private fun privateEntries(directory: File, failure: String): List<File> {
        val path = directory.toPath()
        val attrs = try { Files.readAttributes(path, BasicFileAttributes::class.java, NOFOLLOW_LINKS) }
            catch (_: NoSuchFileException) { return emptyList() }
        requireHarness(attrs.isDirectory && Os.lstat(directory.path).st_uid == Process.myUid(), failure)
        return Files.newDirectoryStream(path).use { entries -> entries.map { it.toFile() } }
    }

    private fun requireEmptyPerformance() {
        requireHarness(privateEntries(File(targetContext.filesDir, "performance"), "PERFORMANCE_FIXTURE").isEmpty(),
            "PERFORMANCE_FIXTURE")
    }

    private fun clearRoundPerformance(deadline: Long) {
        checkDeadline(deadline)
        val directory = File(targetContext.filesDir, "performance")
        val entries = privateEntries(directory, "RESTORE")
        requireHarness(entries.all { OWNED_FILE.matches(it.name) && Files.isRegularFile(it.toPath(), NOFOLLOW_LINKS) &&
            Os.lstat(it.path).st_uid == Process.myUid() }, "RESTORE")
        if (entries.isNotEmpty()) {
            // The store was empty before this lease. Its existing owned-file clear is safe after lease revocation and idle.
            InputPerformanceStore(directory, InputPerformanceStore.Build(BuildConfig.VERSION_NAME,
                BuildConfig.DOCTOR_SOURCE_COMMIT, BuildConfig.DOCTOR_SOURCE_COMMIT_ORIGIN)).clear()
        }
        requireHarness(privateEntries(directory, "RESTORE").isEmpty(), "RESTORE")
        checkDeadline(deadline)
    }

    private inner class AnalysisRound(private val enabled: Boolean) {
        private val directory = File(targetContext.filesDir, "analysis")
        private val store = AnalysisStore(directory)
        private val initial = initialSnapshot()
        private val initialGeneration = initial?.control?.generation ?: 1L
        private lateinit var owner: AndroidAnalysisController
        private lateinit var baseline: StoredAnalysis
        private var disabledGeneration: Long? = null
        var cleanup = "untouched"
            private set

        private fun initialSnapshot(): AnalysisSnapshot? {
            val entries = privateEntries(directory, "ANALYSIS_FIXTURE")
            val snapshot = load("ANALYSIS_FIXTURE")
            if (snapshot == null) requireHarness(entries.isEmpty(), "ANALYSIS_FIXTURE")
            else {
                requireHarness(snapshot == emptyOff(snapshot.control.generation) &&
                    snapshot.control.generation <= Long.MAX_VALUE - 256L, "ANALYSIS_FIXTURE")
                canonicalBytes(snapshot, "ANALYSIS_FIXTURE")
            }
            return snapshot
        }

        fun configure(deadline: Long) {
            requireHarness(initialSnapshot() == initial, "ANALYSIS_FIXTURE")
            owner = main(deadline) { AnalysisRuntime.get(targetContext) }
            var state = main(deadline) { owner.state }
            while (state.pending) {
                pause(deadline, 50L)
                state = main(deadline) { owner.state }
            }
            requireHarness(state.ready && !state.captureEnabled && state.lastNotSaved == null &&
                state.savedSnapshot == initial && state.generation == initialGeneration, "ANALYSIS_FIXTURE")

            // Only the validated empty fixture is ours to clear if a control or the round fails.
            cleanup = "unconfirmed"
            val expected = AnalysisSnapshot(control = AnalysisControl(enabled, if (enabled) 1 else 0, initialGeneration + 1L))
            val reply = reply(deadline) { callback -> if (enabled) owner.enable(1, callback) else owner.disable(callback) }
            baseline = verifySaved(reply, expected, deadline, "ANALYSIS_CONTROL")
        }

        fun witnessAndDisable(deadline: Long): JSONObject {
            // Poll the persisted Store before any controller command can settle accepted observations.
            val witness = awaitWitness(minOf(deadline, SystemClock.elapsedRealtime() + 5_000L))
            val control = witness.snapshot.control
            val disabled = witness.snapshot.copy(control = control.copy(enabled = false, generation = control.generation + 1L))
            verifySaved(reply(deadline, owner::disable), disabled, deadline, "ANALYSIS_CONTROL")
            disabledGeneration = disabled.control.generation
            val observation = witness.snapshot.observations.singleOrNull()
            return JSONObject().put("baseline", fileEvidence(baseline.bytes)
                .put("generation", baseline.snapshot.control.generation)
                .put("captureEnabled", enabled).put("consentVersion", baseline.snapshot.control.consentVersion))
                .put("snapshot", fileEvidence(witness.bytes).put("pairCount", witness.snapshot.pairs.size)
                    .put("observationKeys", witness.snapshot.observations.size).put("dropped", control.dropped)
                    .put("pruned", control.pruned).put("clockRollback", control.clockRollback)
                    .put("observation", observation?.let { row ->
                        JSONObject().put("kind", row.key.kind.name).put("reason", row.key.reason.name)
                            .put("codeKind", row.key.codeKind.name).put("language", row.key.language.name)
                            .put("codeSnapshot", row.key.codeSnapshot).put("unavailableReason", JSONObject.NULL)
                            .put("count", row.count).put("firstSeenUtcMs", row.firstSeenUtcMs).put("lastSeenUtcMs", row.lastSeenUtcMs)
                    } ?: JSONObject.NULL))
                .put("disabledGeneration", disabled.control.generation)
        }

        private fun awaitWitness(deadline: Long): StoredAnalysis {
            val failure = "ANALYSIS_WITNESS"
            while (SystemClock.elapsedRealtime() + 50L < deadline) {
                val snapshot = try { store.load() ?: throw HarnessFailure(failure) }
                catch (error: AnalysisStore.StoreException) {
                    requireHarness(error.failure == AnalysisStore.Failure.INCOMPLETE, failure)
                    pause(deadline, 50L)
                    continue
                }
                val expectedKeys = if (enabled) 1 else 0
                requireHarness(snapshot.control == baseline.snapshot.control && snapshot.pairs.isEmpty() &&
                    snapshot.observations.size <= expectedKeys, failure)
                if (enabled) {
                    val observation = snapshot.observations.singleOrNull()
                    if (observation != null) requireHarness(observation.key == EXPECTED_OBSERVATION &&
                        observation.count in 1L..ANALYSIS_COUNT && observation.firstSeenUtcMs > 0L &&
                        observation.lastSeenUtcMs >= observation.firstSeenUtcMs, failure)
                    if (observation?.count != ANALYSIS_COUNT) {
                        pause(deadline, 50L)
                        continue
                    }
                }
                val bytes = canonicalBytes(snapshot, failure)
                requireHarness(enabled || bytes.contentEquals(baseline.bytes), failure)
                checkDeadline(deadline)
                return StoredAnalysis(snapshot, bytes)
            }
            throw HarnessFailure(failure)
        }

        fun restore(deadline: Long): Long? {
            if (cleanup == "untouched") return null
            // Clear revokes capture synchronously even when a timed-out control still owns the worker.
            var reply = reply(deadline, owner::clearAndDisable)
            while (reply == Reply.NotSaved(AndroidAnalysisController.Failure.BUSY)) {
                pause(deadline, 50L)
                reply = reply(deadline, owner::clearAndDisable)
            }
            val saved = reply as? Reply.Saved ?: throw HarnessFailure("RESTORE")
            val generation = saved.snapshot.control.generation
            requireHarness(saved.clearResult == ClearResult.CLEARED && generation > initialGeneration &&
                (disabledGeneration?.let { generation == it + 1L } ?: true), "RESTORE")
            verifySaved(saved, emptyOff(generation), deadline, "RESTORE")
            cleanup = "cleared"
            return generation
        }

        private fun reply(deadline: Long, request: ((Reply) -> Unit) -> Unit): Reply {
            val replies = ArrayBlockingQueue<Reply>(1)
            main(deadline) { request { replies.offer(it) } }
            return replies.poll(remaining(deadline), TimeUnit.MILLISECONDS) ?: throw HarnessFailure("DEADLINE")
        }

        private fun verifySaved(reply: Reply, expected: AnalysisSnapshot, deadline: Long, failure: String): StoredAnalysis {
            requireHarness(reply is Reply.Saved && reply.snapshot == expected, failure)
            val state = main(deadline) { owner.state }
            requireHarness(state.ready && !state.pending && state.lastNotSaved == null && state.savedSnapshot == expected &&
                state.captureEnabled == expected.control.enabled && state.generation == expected.control.generation &&
                load(failure) == expected, failure)
            return StoredAnalysis(expected, canonicalBytes(expected, failure)).also { checkDeadline(deadline) }
        }

        private fun load(failure: String): AnalysisSnapshot? = try { store.load() }
            catch (_: AnalysisStore.StoreException) { throw HarnessFailure(failure) }

        private fun canonicalBytes(snapshot: AnalysisSnapshot, failure: String): ByteArray {
            val expected = AnalysisCodec.encode(snapshot)
            val file = privateEntries(directory, failure).singleOrNull() ?: throw HarnessFailure(failure)
            val path = file.toPath()
            requireHarness(file.name == "snapshot.tsv" && Files.isRegularFile(path, NOFOLLOW_LINKS) &&
                Os.lstat(file.path).st_uid == Process.myUid() && expected.size in 1..1_048_576 &&
                snapshot.pairs.size + snapshot.observations.size <= 2_048, failure)
            val bytes = ByteArray(expected.size)
            DataInputStream(Files.newInputStream(path, NOFOLLOW_LINKS)).use { stream ->
                stream.readFully(bytes)
                requireHarness(stream.read() == -1 && bytes.contentEquals(expected), failure)
            }
            return bytes
        }

        private fun emptyOff(generation: Long) = AnalysisSnapshot(control = AnalysisControl(generation = generation))
        private fun fileEvidence(bytes: ByteArray) = JSONObject().put("bytes", bytes.size)
            .put("sha256", digestHex(MessageDigest.getInstance("SHA-256").digest(bytes)))
    }

    private fun doctor(owner: AndroidDoctorController, results: ArrayBlockingQueue<DoctorUiResult>,
        operation: DoctorUiOperation, deadline: Long, action: () -> Unit) {
        main(deadline, action)
        val result = results.poll(remaining(deadline), TimeUnit.MILLISECONDS) ?: throw HarnessFailure("DEADLINE")
        requireHarness(result.operation == operation && result.success, "DOCTOR_CONTROL")
        idle(owner, deadline)
    }

    private fun restoreControls(owner: AndroidDoctorController, active: AndroidDoctorController.BenchmarkLease?,
        originalEnabled: Boolean?, doctorChanged: Boolean, deadline: Long) {
        // Separate subscription correlates this acknowledgment even if a work command timed out.
        val results = ArrayBlockingQueue<DoctorUiResult>(1)
        val listener = object : DoctorRuntimeListener {
            override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
            override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
        }
        doctorListener = listener
        val observer = owner.subscribe(listener)
        val applied = ArrayBlockingQueue<Result<Unit>>(1)
        try {
            requireHarness(Handler(Looper.getMainLooper()).post {
                applied.offer(runCatching {
                    try { active?.let { owner.endPerformanceBenchmark(it) } }
                    finally {
                        if (doctorChanged) owner.setEnabled(checkNotNull(originalEnabled), observer)
                    }
                    Unit
                })
            }, "RESTORE")
            // The posted action has no expired-work-deadline check. Only this wait is bounded.
            (applied.poll(remaining(deadline), TimeUnit.MILLISECONDS) ?: throw HarnessFailure("RESTORE")).getOrThrow()
            if (doctorChanged) {
                val expected = if (originalEnabled == true) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE
                val result = results.poll(remaining(deadline), TimeUnit.MILLISECONDS) ?: throw HarnessFailure("RESTORE")
                requireHarness(result.operation == expected && result.success, "RESTORE")
            }
            idle(owner, deadline)
            main(deadline) {
                if (doctorChanged) requireHarness(owner.status().enabled == originalEnabled, "RESTORE")
            }
        } finally { observer.detach() }
    }

    private fun performance(deadline: Long, action: ((PerformanceResult) -> Unit) -> Unit): PerformanceResult {
        val results = ArrayBlockingQueue<PerformanceResult>(1)
        action { results.offer(it) }
        return results.poll(remaining(deadline), TimeUnit.MILLISECONDS) ?: throw HarnessFailure("DEADLINE")
    }
    private fun idle(owner: AndroidDoctorController, deadline: Long) {
        requireHarness(owner.awaitWriterIdleForTest(minOf(10_000L, remaining(deadline))), "WRITER_TIMEOUT")
    }
    private fun settle(owner: AndroidDoctorController, deadline: Long) {
        pause(deadline, 350L)
        while (true) {
            idle(owner, deadline)
            val pending = owner.performance.snapshot()
            if (pending.pendingSamples == 0 && pending.activeEpisodeSamples == 0 && pending.pendingEpisodes == 0) return
            pause(deadline, 50L)
        }
    }
    private fun verifyDisabled(owner: AndroidDoctorController, deadline: Long) {
        idle(owner, deadline)
        val status = owner.performanceStatus()
        val pending = owner.performance.snapshot()
        val files = File(targetContext.filesDir, "performance").listFiles() ?: throw HarnessFailure("DISABLED_NOT_QUIET")
        requireHarness(!owner.status().enabled && !status.capturing && !status.pendingClear && status.failure == null &&
            status.summary.sampleCount == 0L && status.summary.episodeCount == 0L && status.summary.rawBytes == 0L &&
            status.summary.fileCount == 0 && pending.pendingSamples == 0 && pending.historySamples == 0 &&
            pending.activeEpisodeSamples == 0 && pending.pendingEpisodes == 0 && pending.dropped == 0L &&
            pending.droppedEpisodes == 0L && pending.contendedDropped == 0L &&
            files.none { it.name.matches(OWNED_FILE) }, "DISABLED_NOT_QUIET")
    }

    private fun <T> main(deadline: Long, action: () -> T): T {
        val result = ArrayBlockingQueue<Result<T>>(1)
        requireHarness(Handler(Looper.getMainLooper()).post {
            result.offer(runCatching { checkDeadline(deadline); action() })
        }, "DEADLINE")
        return (result.poll(remaining(deadline), TimeUnit.MILLISECONDS) ?: throw HarnessFailure("DEADLINE")).getOrThrow()
    }
    private fun remaining(deadline: Long): Long = (deadline - SystemClock.elapsedRealtime()).also {
        requireHarness(it > 0L, "DEADLINE")
    }
    private fun checkDeadline(deadline: Long) { remaining(deadline) }
    private fun pause(deadline: Long, duration: Long) {
        requireHarness(remaining(deadline) > duration, "DEADLINE")
        SystemClock.sleep(duration)
    }
    private fun requireHarness(condition: Boolean, failure: String) { if (!condition) throw HarnessFailure(failure) }

    private fun hash(file: File): Export {
        val size = file.length()
        requireHarness(file.isFile && size in 1L..16_777_216L, "EXPORT")
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(8_192)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                digest.update(buffer, 0, count)
            }
        }
        return Export(size, digestHex(digest.digest()))
    }
    private fun digestHex(bytes: ByteArray) = bytes.joinToString("") { "%02x".format(it.toInt() and 255) }
    private class FileTarget(private val file: File) : DoctorExportTarget {
        override fun validate(): Boolean = file.parentFile?.isDirectory == true && !file.exists()
        override fun open(): OutputStream = file.outputStream()
        override fun discard() { Files.deleteIfExists(file.toPath()) }
    }

    private data class SetupBackup(val files: Map<String, ByteArray?>, val preferences: Map<String, String?>) {
        fun restore(context: Context) {
            TableStore.clear(context)
            files.forEach { (name, bytes) ->
                val target = File(context.filesDir, name)
                if (bytes == null) Files.deleteIfExists(target.toPath())
                else {
                    val temporary = File(context.filesDir, "$name.performance-restore.tmp")
                    temporary.writeBytes(bytes)
                    Files.move(temporary.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
                }
            }
            val edit = context.getSharedPreferences("liukai", Context.MODE_PRIVATE).edit()
            preferences.forEach { (key, value) -> if (value == null) edit.remove(key) else edit.putString(key, value) }
            if (!edit.commit()) throw HarnessFailure("RESTORE")
            files.forEach { (name, bytes) ->
                val target = File(context.filesDir, name)
                if (bytes == null) { if (target.exists()) throw HarnessFailure("RESTORE") }
                else if (!target.readBytes().contentEquals(bytes)) throw HarnessFailure("RESTORE")
            }
        }
        companion object {
            fun capture(context: Context): SetupBackup {
                val prefs = context.getSharedPreferences("liukai", Context.MODE_PRIVATE)
                return SetupBackup(TABLE_FILES.associateWith { name ->
                    File(context.filesDir, name).let { if (it.exists()) it.readBytes() else null }
                }, PREFS.keys.associateWith { prefs.getString(it, null) })
            }
        }
    }

    companion object {
        private const val TARGET_PACKAGE = "com.hamanpaul.liukai"
        private const val ANALYSIS_COUNT = 32L
        private val EXPECTED_OBSERVATION = ObservationKey(ObservationKind.NO_MATCH, ObservationReason.NO_MATCH_AT_CONFIRMATION,
            CodeKind.LIU, Language.TRADITIONAL, "v", null)
        private val ANALYSIS_IDENTITY_FIELDS = setOf("workload", "analysisMode")
        private val ARGUMENTS = setOf("runId", "mode", "cohort", "deadlineMs") + ANALYSIS_IDENTITY_FIELDS
        private val MODES = setOf("benchmark_off", "benchmark_on", "disabled")
        private val CONTROL_FIELDS = setOf("schemaVersion", "runId", "mode", "cohort", "phase")
        private val FIXTURES = listOf("synthetic-ibus.txt", "synthetic-lime.txt")
        private val TABLE_FILES = listOf("table.liutb", "table.seeded", "table.bundled")
        private val PREFS = mapOf(ImePrefs.AUTO_CAP to "false", ImePrefs.SMART_KEYBOARD to "false",
            ImePrefs.LANGUAGE to Language.TRADITIONAL.name)
        private val OWNED_FILE = Regex("input-performance-[0-9a-f]{32}-(spans|context)\\.json(?:\\.tmp)?")
    }
}
