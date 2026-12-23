package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.content.Context
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.Process
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.analysis.AnalysisControllerTest
import com.hamanpaul.liukai.analysis.AnalysisStore
import com.hamanpaul.liukai.analysis.AnalysisStoreTest
import com.hamanpaul.liukai.analysis.AnalysisWorkerTest
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ConfirmedPair
import com.hamanpaul.liukai.core.analysis.EngineObservation
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.data.ImePrefs
import com.hamanpaul.liukai.data.TableStore
import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import java.nio.file.StandardOpenOption.CREATE_NEW
import java.nio.file.StandardOpenOption.WRITE
import org.junit.runner.JUnitCore

/** ART verification only: synthetic cache fixtures, with no application analysis/Doctor data. */
internal object AnalysisDeviceProbe {
    private const val FIXTURE_NAME = "analysis-store-device-proof"
    private const val IME_PREFS_NAME = "liukai"
    private val fixtureIdPattern = Regex("[0-9a-f]{32}")
    private val ownerRead = OsConstants.S_IRUSR
    private val ownerReadWrite = OsConstants.S_IRUSR or OsConstants.S_IWUSR
    private val ownerDirectory = ownerReadWrite or OsConstants.S_IXUSR
    private val seededTemporary = "seeded tmp residue; not interrupted writer output\n".toByteArray(Charsets.UTF_8)
    private val foreignSentinel = "synthetic foreign sentinel; preserve unchanged\n".toByteArray(Charsets.UTF_8)
    private val pendingBytes = "PENDING\n".toByteArray(Charsets.UTF_8)
    private val baseline = AnalysisSnapshot(
        pairs = listOf(ConfirmedPair(PairKey("synthetic-wrong", "synthetic-correct"), PairCategory.UNKNOWN, 2L, 100L, 200L)),
        observations = listOf(EngineObservation(
            ObservationKey(ObservationKind.REJECTED, ObservationReason.INVALID_CODE_KEY,
                CodeKind.LIU, Language.TRADITIONAL, "a", null), 1L, 100L, 100L,
        )),
        control = AnalysisControl(enabled = true, consentVersion = 1, generation = 7L),
    )
    private val recovered = AnalysisSnapshot(control = AnalysisControl(generation = 8L))

    fun run(inst: Instrumentation, mode: String, fixtureId: String?): String {
        check(Looper.myLooper() != Looper.getMainLooper()) { "stage=analysis_thread main thread is forbidden" }
        check(Process.myUid() != 0) { "stage=analysis_uid root cannot verify app permission failures" }
        check(fixtureId == null || fixtureIdPattern.matches(fixtureId)) { "stage=analysis_fixture_id invalid ID" }
        return when (mode) {
            "analysis-fixture-prepare" -> FixtureTransaction(inst, checkNotNull(fixtureId)).prepare()
            "analysis-fixture-restore" -> FixtureTransaction(inst, checkNotNull(fixtureId)).restore()
            "analysis-service" -> AnalysisServiceDeviceProbe.run(inst)
            "analysis-doctor-exclusion" -> AnalysisDoctorExclusionDeviceProbe.run(inst)
            "analysis-doctor-cold-controller" -> DoctorColdControllerDeviceProbe.run(inst)
            "analysis-ui-controls" -> AnalysisUiDeviceProbe.run(inst)
            "analysis-ui-data" -> AnalysisUiDeviceProbe.runData(inst)
            "analysis-ui-export" -> AnalysisUiDeviceProbe.runExport(inst)
            "analysis-ui-export-errors" -> AnalysisUiDeviceProbe.runExportErrors(inst)
            "analysis-ui-export-rotation" -> AnalysisUiDeviceProbe.runExportRotation(inst)
            "analysis-ui-fault-recovery" -> AnalysisUiDeviceProbe.runFaultRecovery(inst)
            "analysis-ui-load-recovery" -> AnalysisUiDeviceProbe.runLoadRecovery(inst)
            "analysis-ui-hints" -> AnalysisHintsDeviceProbe.run(inst)
            "analysis-unit" -> runUnit(inst)
            "analysis-store-leave-incomplete" -> leaveIncomplete(inst, fixtureId)
            "analysis-store-recover-incomplete" -> recoverIncomplete(inst, fixtureId)
            else -> throw AssertionError("stage=analysis_route unknown mode")
        }
    }

    /** Move only the fixture inputs aside, within the target app's own private storage. */
    private class FixtureTransaction(private val inst: Instrumentation, private val id: String) {
        private val context = inst.targetContext
        private val data = File(context.applicationInfo.dataDir).canonicalFile
        private val files = File(data, "files")
        private val analysis = File(files, "analysis")
        private val prefs = File(data, "shared_prefs")
        private val transaction = File(files, ".analysis-device-regressions")
        private val plan = File(transaction, "plan")
        private val ready = File(transaction, "ready")
        private val snapshot = File(analysis, "snapshot.tsv")
        private val residue = listOf(File(analysis, "snapshot.tsv.tmp"), File(analysis, "snapshot.pending"))
        private val inputs = listOf("table.liutb", "table.liutb.tmp", "table.bundled", "table.seeded",
            "user_phrases.tsv", "user_phrases.tsv.tmp").map { File(files, it) } +
            listOf(File(prefs, "$IME_PREFS_NAME.xml"), File(prefs, "$IME_PREFS_NAME.xml.bak"), snapshot)

        init {
            check(BuildConfig.DEBUG && Process.myUid() >= Process.FIRST_APPLICATION_UID &&
                Process.myUid() == context.applicationInfo.uid && Os.stat(data.path).st_uid == Process.myUid()) {
                "stage=analysis_fixture_uid expected debug target app UID"
            }
            check(shell("getprop ro.kernel.qemu") == "1" &&
                shell("cat /data/local/tmp/liu-kai-analysis-service-fixture") == "liu-kai-analysis-service-v1") {
                "stage=analysis_fixture_emulator dedicated synthetic emulator required"
            }
            // Context normally creates files/ on first use. Validate the direct app-data child.
            check(context.filesDir.canonicalFile == files && ownedDirectory(data, files)) {
                "stage=analysis_fixture_files invalid app files directory"
            }
        }

        fun prepare(): String {
            checkChild(files, transaction)
            check(!present(transaction)) { "stage=analysis_fixture_transaction existing transaction; preserve it" }
            val hadAnalysisDirectory = inspectInputs(allowResidue = false)
            AnalysisStore(analysis).load()?.let { existing ->
                check(existing == AnalysisSnapshot(control = AnalysisControl(generation = existing.control.generation)) &&
                    snapshot.readBytes().contentEquals(AnalysisCodec.encode(existing))) {
                    "stage=analysis_fixture_existing_data expected canonical empty OFF without consent"
                }
            }
            val originals = inputs.filter(::present)
            val sources = listOf("synthetic-ibus.txt", "synthetic-lime.txt").map { name ->
                NamedBytes(name, context.assets.open(name).use { it.readBytes() })
            }
            Files.createDirectory(transaction.toPath())
            Os.chmod(transaction.path, ownerDirectory)
            val entries = listOf(id, hadAnalysisDirectory.toString()) + originals.map { it.name }
            writeNew(plan, entries.joinToString("\n", postfix = "\n").toByteArray(Charsets.UTF_8))
            for (file in originals) Files.move(file.toPath(), backup(file).toPath(), ATOMIC_MOVE)
            writeNew(ready, ByteArray(0))
            TableStore.import(context, sources)
            // Persist before the next probe force-stops this process. ImePrefs setters use apply().
            check(context.getSharedPreferences(IME_PREFS_NAME, Context.MODE_PRIVATE).edit()
                .putString(ImePrefs.LANGUAGE, Language.TRADITIONAL.name)
                .putString(ImePrefs.SMART_KEYBOARD, "false")
                .putString(ImePrefs.AUTO_CAP, "false")
                .commit()) { "stage=analysis_fixture_preferences commit failed" }
            return "Analysis synthetic table prepared."
        }

        fun restore(): String {
            checkChild(files, transaction)
            if (!present(transaction)) return "Analysis fixture already absent."
            checkPrivateDirectory(transaction)
            checkRegular(plan)
            check(plan.length() in 1L..512L) { "stage=analysis_fixture_plan unexpected transaction plan size" }
            val entries = plan.readLines()
            val originals = entries.drop(2)
            check(entries.firstOrNull() == id && entries.getOrNull(1) in setOf("true", "false") &&
                originals.distinct() == originals && originals.all { name -> inputs.any { it.name == name } }) {
                "stage=analysis_fixture_plan foreign or invalid transaction; preserve it"
            }
            val staged = present(ready)
            if (staged) checkRegular(ready)
            check(checkNotNull(transaction.list()).all { it == plan.name || it == ready.name || it in originals }) {
                "stage=analysis_fixture_transaction unexpected transaction entry; preserve it"
            }
            val hadAnalysisDirectory = entries[1] == "true"
            val hasAnalysisDirectory = inspectInputs(allowResidue = staged)
            for (file in inputs.filter { it.name in originals }) {
                val saved = backup(file)
                if (present(saved)) checkRegular(saved) else check(present(file)) {
                    "stage=analysis_fixture_backup missing original ${file.name}"
                }
            }
            // The plan tracks which paths were originally absent even after partial restoration.
            for (file in inputs) {
                val saved = backup(file)
                if (present(saved)) Files.move(saved.toPath(), file.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
                else if (staged && file.name !in originals) Files.deleteIfExists(file.toPath())
            }
            if (staged) residue.forEach { Files.deleteIfExists(it.toPath()) }
            if (!hadAnalysisDirectory && hasAnalysisDirectory) Files.delete(analysis.toPath())
            Files.deleteIfExists(ready.toPath())
            Files.delete(plan.toPath())
            Files.delete(transaction.toPath())
            check(!present(transaction)) { "stage=analysis_fixture_transaction restore left transaction" }
            return "Analysis fixture restored."
        }

        private fun backup(file: File) = File(transaction, file.name).also { checkChild(transaction, it) }

        private fun inspectInputs(allowResidue: Boolean): Boolean {
            val hasAnalysis = ownedDirectory(files, analysis)
            ownedDirectory(data, prefs)
            if (hasAnalysis) {
                val allowed = if (allowResidue) listOf(snapshot) + residue else listOf(snapshot)
                check(checkNotNull(analysis.list()).all { name -> allowed.any { it.name == name } }) {
                    "stage=analysis_fixture_existing_data unknown analysis entry; preserve it"
                }
            }
            inputs.filter(::present).forEach { file ->
                checkChild(checkNotNull(file.parentFile), file)
                checkRegular(file)
            }
            if (allowResidue) residue.filter(::present).forEach { file ->
                checkChild(analysis, file)
                // A killed cold-start probe can leave its owned empty directory in place of tmp.
                if (file == residue.first() && Files.isDirectory(file.toPath(), NOFOLLOW_LINKS)) {
                    check(ownedDirectory(analysis, file) && checkNotNull(file.list()).isEmpty()) {
                        "stage=analysis_fixture_existing_data unexpected tmp directory; preserve it"
                    }
                } else checkRegular(file)
            }
            return hasAnalysis
        }

        private fun ownedDirectory(parent: File, path: File): Boolean {
            checkChild(parent, path)
            if (!present(path)) return false
            check(Files.isDirectory(path.toPath(), NOFOLLOW_LINKS) && Os.stat(path.path).st_uid == Process.myUid()) {
                "stage=analysis_fixture_path expected owned directory: ${path.name}"
            }
            return true
        }

        private fun present(file: File) = Files.exists(file.toPath(), NOFOLLOW_LINKS)

        private fun shell(command: String): String = ParcelFileDescriptor.AutoCloseInputStream(
            inst.uiAutomation.executeShellCommand(command),
        ).bufferedReader().use { it.readText().trim() }
    }

    private fun runUnit(inst: Instrumentation): String {
        val cache = privateCache(inst)
        val directory = Files.createTempDirectory(cache.toPath(), "analysis-unit-device-proof-").toFile()
        checkChild(cache, directory)
        Os.chmod(directory.path, ownerDirectory)
        checkPrivateDirectory(directory)
        val previous = System.getProperty("java.io.tmpdir")
        try {
            System.setProperty("java.io.tmpdir", directory.path)
            // Reuse the original 28 Store, current 62 Controller, and 4 Worker tests; do not copy their assertions.
            val result = JUnitCore.runClasses(
                AnalysisStoreTest::class.java,
                AnalysisControllerTest::class.java,
                AnalysisWorkerTest::class.java,
            )
            check(result.runCount == 101 && result.ignoreCount == 0 && result.wasSuccessful()) {
                "stage=analysis_unit tests=${result.runCount} ignored=${result.ignoreCount} failed=${result.failureCount}: " +
                    result.failures.joinToString("; ") { "${it.description.displayName}: ${it.exception.javaClass.simpleName}" }
            }
            return "Analysis ART verified: tests=101 ignored=0 successful=true uid=${Process.myUid()} pid=${Process.myPid()}."
        } finally {
            if (previous == null) System.clearProperty("java.io.tmpdir") else System.setProperty("java.io.tmpdir", previous)
            // JUnit owns its temporary folders. Leave this owned child; never recursively clean cache.
        }
    }

    private fun leaveIncomplete(inst: Instrumentation, fixtureId: String?): String {
        val directory = fixture(inst, fixtureId, create = true)
        val store = AnalysisStore(directory)
        writeNew(ownedFile(directory, "foreign.data"), foreignSentinel)
        store.save(baseline)
        check(AnalysisStore(directory).load() == baseline) { "stage=analysis_baseline reopen mismatch" }
        assertBytes(directory, "snapshot.tsv", AnalysisCodec.encode(baseline))
        checkAbsent(directory, "snapshot.tsv.tmp")
        checkAbsent(directory, "snapshot.pending")
        val temporary = ownedFile(directory, "snapshot.tsv.tmp")
        writeNew(temporary, seededTemporary)
        try {
            Os.chmod(temporary.path, ownerRead)
            checkPermissions(temporary, ownerRead)
            check(!temporary.canWrite()) { "stage=analysis_permission tmp remains writable" }
            assertPermissionDenied(temporary)
            expectStoreFailure(AnalysisStore.Failure.IO) { store.save(recovered) }
            assertIncomplete(directory)
        } finally {
            // Restore only this validated owned regular file, leaving all residue for the next process.
            val restore = ownedFile(directory, "snapshot.tsv.tmp")
            checkRegular(restore)
            Os.chmod(restore.path, ownerReadWrite)
            checkPermissions(restore, ownerReadWrite)
        }
        expectStoreFailure(AnalysisStore.Failure.INCOMPLETE) { AnalysisStore(directory).load() }
        return proof("left_incomplete permission=EACCES store=IO baseline=ON7 pending=PENDING tmp=seeded mode=0600", directory)
    }

    private fun recoverIncomplete(inst: Instrumentation, fixtureId: String?): String {
        val directory = fixture(inst, fixtureId, create = false)
        // Missing, altered, or already recovered fixtures fail here; this mode never starts fresh.
        assertIncomplete(directory)
        checkPermissions(ownedFile(directory, "snapshot.tsv.tmp"), ownerReadWrite)
        AnalysisStore(directory).save(recovered)
        check(AnalysisStore(directory).load() == recovered) { "stage=analysis_recovery independent reopen mismatch" }
        assertBytes(directory, "snapshot.tsv", AnalysisCodec.encode(recovered))
        checkAbsent(directory, "snapshot.tsv.tmp")
        checkAbsent(directory, "snapshot.pending")
        assertBytes(directory, "foreign.data", foreignSentinel)
        return proof("recovered baseline=EMPTY_OFF8 tmp=absent pending=absent foreign=unchanged", directory)
    }

    private fun assertIncomplete(directory: File) {
        expectStoreFailure(AnalysisStore.Failure.INCOMPLETE) { AnalysisStore(directory).load() }
        assertBytes(directory, "snapshot.tsv", AnalysisCodec.encode(baseline))
        assertBytes(directory, "snapshot.tsv.tmp", seededTemporary)
        assertBytes(directory, "snapshot.pending", pendingBytes)
        assertBytes(directory, "foreign.data", foreignSentinel)
    }

    private fun assertPermissionDenied(file: File) {
        try {
            val descriptor = Os.open(file.path, OsConstants.O_WRONLY or OsConstants.O_TRUNC or OsConstants.O_NOFOLLOW, 0)
            Os.close(descriptor)
        } catch (failure: ErrnoException) {
            check(failure.errno == OsConstants.EACCES) { "stage=analysis_permission expected EACCES" }
            return
        }
        throw AssertionError("stage=analysis_permission readonly tmp opened for writing")
    }

    private fun privateCache(inst: Instrumentation): File {
        val data = File(inst.targetContext.applicationInfo.dataDir).canonicalFile
        val cache = inst.targetContext.cacheDir.canonicalFile
        check(cache.parentFile == data && Files.isDirectory(cache.toPath(), NOFOLLOW_LINKS)) {
            "stage=analysis_cache expected direct app data child"
        }
        check(Os.stat(data.path).st_uid == Process.myUid() && Os.stat(cache.path).st_uid == Process.myUid()) {
            "stage=analysis_cache expected app-owned private storage"
        }
        return cache
    }

    private fun fixture(inst: Instrumentation, fixtureId: String?, create: Boolean): File {
        val cache = privateCache(inst)
        val name = if (fixtureId == null) FIXTURE_NAME else "$FIXTURE_NAME-$fixtureId"
        val directory = File(cache, name)
        checkChild(cache, directory)
        if (create) {
            check(!Files.exists(directory.toPath(), NOFOLLOW_LINKS)) { "stage=analysis_fixture already exists; preserve it" }
            Files.createDirectory(directory.toPath())
            Os.chmod(directory.path, ownerDirectory)
        }
        checkPrivateDirectory(directory)
        return directory
    }

    private fun checkChild(parent: File, child: File) {
        check(child.absoluteFile.parentFile == parent && child.canonicalFile == child.absoluteFile) {
            "stage=analysis_path expected canonical direct child"
        }
    }

    private fun checkPrivateDirectory(directory: File) {
        check(Files.isDirectory(directory.toPath(), NOFOLLOW_LINKS)) { "stage=analysis_fixture missing or unsafe directory" }
        checkPermissions(directory, ownerDirectory)
    }

    private fun checkPermissions(file: File, expected: Int) {
        val stat = Os.stat(file.path)
        check(stat.st_uid == Process.myUid() && (stat.st_mode and 0x1ff) == expected) {
            "stage=analysis_permission unexpected owner or mode"
        }
    }

    private fun ownedFile(directory: File, name: String): File = File(directory, name).also { checkChild(directory, it) }

    private fun checkRegular(file: File) {
        check(Files.isRegularFile(file.toPath(), NOFOLLOW_LINKS) && Os.stat(file.path).st_uid == Process.myUid()) {
            "stage=analysis_file expected app-owned regular file"
        }
    }

    private fun writeNew(file: File, bytes: ByteArray) {
        Files.write(file.toPath(), bytes, CREATE_NEW, WRITE, NOFOLLOW_LINKS)
        checkRegular(file)
    }

    private fun assertBytes(directory: File, name: String, expected: ByteArray) {
        val file = ownedFile(directory, name)
        checkRegular(file)
        check(file.readBytes().contentEquals(expected)) { "stage=analysis_bytes synthetic fixture mismatch: $name" }
    }

    private fun checkAbsent(directory: File, name: String) {
        check(!Files.exists(ownedFile(directory, name).toPath(), NOFOLLOW_LINKS)) { "stage=analysis_absent residue remains: $name" }
    }

    private fun expectStoreFailure(expected: AnalysisStore.Failure, action: () -> Unit) {
        try {
            action()
        } catch (failure: AnalysisStore.StoreException) {
            check(failure.failure == expected && failure.message == "analysis store: ${expected.name}") {
                "stage=analysis_store expected fixed ${expected.name} failure"
            }
            return
        }
        throw AssertionError("stage=analysis_store expected ${expected.name} failure")
    }

    private fun proof(stage: String, directory: File): String =
        "Analysis ART stage=$stage uid=${Process.myUid()} pid=${Process.myPid()} fixture=${directory.path}."
}
