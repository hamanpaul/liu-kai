package com.hamanpaul.liukai.core.doctor

import com.hamanpaul.liukai.core.doctor.DoctorIoOperation.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*
import java.io.FilterOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.nio.file.*
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.*
import java.nio.file.StandardOpenOption.*
import java.util.UUID
import java.util.zip.*
import kotlin.io.path.*

interface DoctorClock {
    fun wallUtcMs(): Long
    fun monotonicNs(): Long
}

data class DoctorStoreLimits(
    val maxRawBytes: Long = 32L * 1024 * 1024,
    val maxAgeMs: Long = 7L * 24 * 60 * 60 * 1000,
    val maxRecordBytes: Long = 1024L * 1024,
    val maxExportBytes: Long = 32L * 1024 * 1024,
    val maxRawAndTempBytes: Long = 64L * 1024 * 1024,
    val exportTtlMs: Long = 15L * 60 * 1000,
) {
    init {
        require(minOf(maxRawBytes, maxRecordBytes, maxExportBytes, maxRawAndTempBytes, exportTtlMs) > 0L)
        require(maxAgeMs >= 0L)
    }

    companion object {
        val DEFAULT = DoctorStoreLimits()
    }
}

enum class DoctorIoOperation {
    PERSIST_CONTROL,
    APPEND_RECORD,
    ROTATE_RECORD,
    COMMIT_EPOCH,
    DELETE_OLD_RECORD,
    CREATE_EXPORT,
    SAVE_EXPORT,
}

enum class DoctorStoreFailure {
    DISABLED,
    PRIVACY_REJECTED,
    INVALID_SCHEMA,
    INVALID_REQUEST,
    INVALID_SNAPSHOT,
    TORN_TAIL,
    EPOCH_MISMATCH,
    EPOCH_COMMIT_FAILED,
    CLEAR_INCOMPLETE,
    DISK_FULL,
    PERMISSION_DENIED,
    IO_ERROR,
    RECORD_LIMIT,
    EXPORT_EXISTS,
    EXPORT_EXPIRED,
    EXPORT_LIMIT,
    TOTAL_LIMIT,
}

fun interface DoctorIoFaults {
    fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure?

    companion object {
        val NONE = DoctorIoFaults { null }
    }
}

sealed interface DoctorStoreResult<out T> {
    data class Ok<T>(val value: T) : DoctorStoreResult<T>
    data class Error(val reason: DoctorStoreFailure) : DoctorStoreResult<Nothing>
}

data class DoctorStoreState(
    val enabled: Boolean = false,
    val collecting: Boolean = false,
    val pendingClear: Boolean = false,
    val epoch: Long = 0L,
    val failure: DoctorStoreFailure? = null,
    val rawBytes: Long = 0L,
    val tempBytes: Long = 0L,
    val sequenceGap: Long = 0L,
    val ignoredLines: Long = 0L,
    val oldestRetainedMs: Long? = null,
    val newestRetainedMs: Long? = null,
    /** 以下兩欄由背景寫入端補上，儲存本身不知道。 */
    val interrupted: Boolean = false,
    val dropped: Long = 0L,
)

data class DoctorExportWindow(val beforeMs: Long, val afterMs: Long) {
    companion object {
        val DEFAULT = DoctorExportWindow(5L * 60 * 1000, 30_000L)
    }
}

data class DoctorIssueMark(
    val epoch: Long,
    val actionTimeMs: Long,
    val selectedIssueTimeMs: Long,
    val window: DoctorExportWindow,
)

data class DoctorExportSnapshot(
    val epoch: Long,
    val archive: Path,
    val createdAtMs: Long,
    val expiresAtMs: Long,
)

data class DoctorExportPreview(
    val epoch: Long,
    val recordCount: Int,
    val windowStartMs: Long,
    val windowEndMs: Long,
    val oldestRetainedMs: Long?,
    val newestRetainedMs: Long?,
    val ignoredLines: Long,
    val sequenceGap: Long,
)

class DoctorStore private constructor(
    private val root: Path,
    private val build: DoctorBuildMetadata,
    private val clock: DoctorClock,
    private val limits: DoctorStoreLimits,
    private val ioFaults: DoctorIoFaults,
) {
    private val controlFile = root.resolve("doctor-control-v1")
    private val records = root.resolve("records")
    private val exports = root.resolve("temp")
    private var control = DoctorControlState()
    private var runtimeFailure: DoctorStoreFailure? = null
    private var diagnosticFailure: DoctorStoreFailure? = null
    private var ignoredLines = 0L
    private var tempBytes = 0L

    /** 依序號排列；新段一律接在最後。 */
    private val summaries = linkedMapOf<Path, DoctorRecordSummary>()
    private val rawBytes get() = summaries.values.sumOf { it.bytes }

    fun status(): DoctorStoreState {
        tryRefreshTempBytes()
        val failure = runtimeFailure ?: control.failure ?: diagnosticFailure
        val epochBlocked = control.pendingClear || failure == EPOCH_COMMIT_FAILED
        val visible = if (epochBlocked) emptyList() else summaries.values
        return DoctorStoreState(
            control.enabled,
            control.enabled && !control.pendingClear && failure !in INTERRUPTING_FAILURES,
            control.pendingClear,
            control.epoch,
            failure,
            rawBytes,
            tempBytes,
            control.sequenceGap,
            ignoredLines,
            visible.mapNotNull { it.oldestMs }.minOrNull(),
            visible.mapNotNull { it.newestMs }.maxOrNull(),
        )
    }

    fun enable(): DoctorStoreResult<Unit> = setEnabled(true)

    fun disable(): DoctorStoreResult<Unit> = setEnabled(false)

    private fun setEnabled(enabled: Boolean) = storeResult {
        rememberingFailure {
            requireAccessibleEpoch(control.epoch)
            updateControl(control.copy(enabled = enabled, failure = null))
            runtimeFailure = null
        }
    }

    fun append(event: DoctorEventRecord): DoctorStoreResult<Unit> = storeResult {
        if (!control.enabled) fail(DISABLED)
        if (control.pendingClear) fail(CLEAR_INCOMPLETE)
        requireCurrentEpoch(event.epoch)
        if (EPOCH_COMMIT_FAILED in setOf(control.failure, runtimeFailure)) fail(EPOCH_COMMIT_FAILED)
        val line = when (val encoded = DoctorEventCodec.encodeLine(build, event)) {
            is DoctorEventEncode.Accepted -> encoded.line
            is DoctorEventEncode.Rejected -> when (encoded.reason) {
                DoctorEventFailure.RESTRICTED_INPUT_EVENT,
                DoctorEventFailure.RESTRICTED_CORRELATION,
                DoctorEventFailure.RESTRICTED_COUNT_FIELD -> fail(PRIVACY_REJECTED)
                else -> fail(INVALID_SCHEMA)
            }
        }
        rememberingFailure {
            cleanupRetention()
            appendLine(line, event.wallUtcMs)
            addSequenceGap(saturatingAdd(event.dropCount ?: 0L, if (event.gapFromSequence != null) 1L else 0L))
            if (control.failure in INTERRUPTING_FAILURES || runtimeFailure in INTERRUPTING_FAILURES) {
                updateControl(control.copy(failure = null))
            }
            runtimeFailure = null
            refreshTempBytes()
        }
    }

    fun readRecords(epoch: Long = status().epoch): DoctorStoreResult<List<DoctorEventRecord>> = storeResult {
        requireAccessibleEpoch(epoch)
        cleanupExpiredExports()
        cleanupRetention()
        buildList { scanRecords { add(it.event) } }
    }

    fun clear(): DoctorStoreResult<Unit> {
        if (control.pendingClear) return storeResult(::finishPendingClear)
        return storeResult {
            commitNextEpoch()
            try {
                finishPendingClear()
            } catch (failure: Exception) {
                val reason = failure.doctorStoreFailure()
                control = control.copy(pendingClear = true, failure = reason)
                runtimeFailure = reason
                tryPersistControl()
                fail(CLEAR_INCOMPLETE)
            }
        }
    }

    private fun commitNextEpoch() {
        val committed = DoctorControlState(control.enabled, control.epoch + 1, pendingClear = true)
        // 先保存清除意圖再換 epoch：就算換 epoch 與錯誤標記都寫入失敗，重開後仍必須封鎖舊資料。
        val blocked = control.copy(failure = EPOCH_COMMIT_FAILED)
        try {
            updateControl(blocked.copy(enabled = false))
        } catch (failure: Exception) {
            // 意圖沒有寫入：保留使用者的同意供明確重試，但這個寫入端仍封鎖舊資料與新輸入。
            control = blocked
            runtimeFailure = EPOCH_COMMIT_FAILED
            throw failure
        }
        runtimeFailure = null
        try {
            if (control.epoch == Long.MAX_VALUE) fail(EPOCH_COMMIT_FAILED)
            updateControl(committed, COMMIT_EPOCH)
        } catch (failure: Exception) {
            failure.doctorStoreFailure()
            tryPersistControl()
            runtimeFailure = EPOCH_COMMIT_FAILED
            fail(EPOCH_COMMIT_FAILED)
        }
    }

    fun markIssue(
        selectedIssueTimeMs: Long,
        window: DoctorExportWindow = DoctorExportWindow.DEFAULT,
    ): DoctorStoreResult<DoctorIssueMark> = storeResult {
        requireAccessibleEpoch(control.epoch)
        DoctorIssueMark(control.epoch, clock.wallUtcMs(), selectedIssueTimeMs, window).also(::requireValid)
    }

    fun prepareExport(mark: DoctorIssueMark): DoctorStoreResult<DoctorExportSnapshot> = storeResult {
        requireAccessibleEpoch(mark.epoch)
        requireValid(mark)
        cleanupExpiredExports()
        if (exportFiles().isNotEmpty()) fail(EXPORT_EXISTS)
        cleanupRetention()
        injectedFailure(CREATE_EXPORT)
        val window = exportWindow(mark.selectedIssueTimeMs, mark.window.beforeMs, mark.window.afterMs)
        val selected = buildList { scanRecords { if (it.event.wallUtcMs in window) add(it) } }
        refreshTempBytes()
        val remaining = limits.maxRawAndTempBytes - rawBytes
        if (remaining <= 0L) fail(TOTAL_LIMIT)
        val limitFailure = if (limits.maxExportBytes <= remaining) EXPORT_LIMIT else TOTAL_LIMIT
        Files.createDirectories(exports)
        val createdAtMs = clock.wallUtcMs()
        if (createdAtMs < 0L) fail(INVALID_REQUEST)
        val expiresAtMs = saturatingAdd(createdAtMs, limits.exportTtlMs)
        val archive = exports.resolve("doctor-export-${UUID.randomUUID()}.zip")
        val snapshot = DoctorExportSnapshot(control.epoch, archive, createdAtMs, expiresAtMs)
        try {
            val output = Files.newOutputStream(archive, CREATE_NEW, WRITE)
            val bounded = DoctorBoundedOutputStream(output, minOf(limits.maxExportBytes, remaining), limitFailure)
            ZipOutputStream(bounded).use { zip ->
                zip.putFixedEntry(MANIFEST_ENTRY, manifestJson(snapshot, selected.map { it.event.wallUtcMs }))
                zip.putFixedEntry(MARK_ENTRY, markJson(mark))
                zip.putFixedEntry(EVENTS_ENTRY, jsonl(selected))
            }
            force(archive, WRITE)
        } catch (failure: Throwable) {
            archive.deleteIfExists()
            throw failure
        }
        force(exports)
        refreshTempBytes()
        snapshot
    }.also { if (it is DoctorStoreResult.Error) tryRefreshTempBytes() }

    fun previewExport(snapshot: DoctorExportSnapshot): DoctorStoreResult<DoctorExportPreview> =
        storeResult { readPreview(snapshot) }

    fun saveExport(snapshot: DoctorExportSnapshot, destination: Path): DoctorStoreResult<Unit> = storeResult {
        readPreview(snapshot)
        val target = destination.toAbsolutePath().normalize()
        if (target.exists(NOFOLLOW_LINKS) && snapshot.archive.isSameFileAs(target)) fail(INVALID_REQUEST)
        injectedFailure(SAVE_EXPORT)
        val parent = target.parent?.takeIf { it.isDirectory(NOFOLLOW_LINKS) } ?: fail(INVALID_REQUEST)
        val temporary = parent.resolve(".doctor-save-${UUID.randomUUID()}.tmp")
        replaceAtomically(temporary, target) {
            snapshot.archive.copyTo(temporary, COPY_ATTRIBUTES)
            force(temporary, WRITE)
        }
        deleteDurably(snapshot.archive)
        refreshTempBytes()
    }

    fun cancelExport(snapshot: DoctorExportSnapshot): DoctorStoreResult<Unit> = storeResult {
        requireCurrentEpoch(snapshot.epoch)
        requireSnapshotLocation(snapshot.archive)
        if (snapshot.archive.exists()) snapshot.archive.deleteExisting()
        force(exports)
        refreshTempBytes()
    }

    /** 新程序的寫入端沒有前一個程序留下的預覽畫面可以接手。 */
    fun cancelPendingExports(): DoctorStoreResult<Unit> = storeResult {
        deleteExports()
        refreshTempBytes()
    }

    private fun initialize() {
        if (!existsAsDirectory(root)) Files.createDirectories(root)
        loadControl()
        if (control.pendingClear) {
            finishPendingClear()
        } else {
            deleteOwnedStaging()
            scanRecords {}
        }
        cleanupExpiredExports()
        cleanupRetention()
        refreshTempBytes()
    }

    private fun finishPendingClear() {
        diagnosticFailure = null
        ignoredLines = 0L
        deleteOwnedStaging()
        deleteExports()
        for (path in recordFiles()) {
            injectedFailure(DELETE_OLD_RECORD)
            deleteRecord(path)
        }
        summaries.clear()
        updateControl(control.copy(pendingClear = false, failure = null))
        runtimeFailure = null
        refreshTempBytes()
    }

    private fun addSequenceGap(amount: Long) {
        if (amount > 0L) updateControl(control.copy(sequenceGap = saturatingAdd(control.sequenceGap, amount)))
    }

    private fun appendLine(line: String, wallUtcMs: Long) {
        val bytes = "$line\n".toByteArray()
        if (bytes.size > minOf(limits.maxRecordBytes, limits.maxRawBytes)) fail(RECORD_LIMIT)
        Files.createDirectories(records)
        existsAsDirectory(records)
        val last = summaries.keys.lastOrNull()
        val current = summaries[last] ?: DoctorRecordSummary()
        val rotating = last == null || current.damaged ||
            current.bytes + bytes.size > limits.maxRecordBytes || rawBytes + bytes.size > limits.maxRawBytes
        if (rotating && last != null) injectedFailure(ROTATE_RECORD)
        val target = if (rotating) nextRecordPath(last) else last!!
        injectedFailure(APPEND_RECORD)
        val options = setOf(WRITE, APPEND, NOFOLLOW_LINKS)
        FileChannel.open(target, if (rotating) options + CREATE_NEW else options).writeDurably(bytes)
        force(records)
        val previous = if (rotating) DoctorRecordSummary() else current
        summaries[target] = DoctorRecordSummary(
            previous.bytes + bytes.size,
            previous.eventCount + 1,
            minOf(previous.oldestMs ?: wallUtcMs, wallUtcMs),
            maxOf(previous.newestMs ?: wallUtcMs, wallUtcMs),
        )
        cleanupRetention()
    }

    private fun nextRecordPath(last: Path?): Path {
        val ordinal = last?.let(::recordOrdinal) ?: -1L
        if (ordinal == Long.MAX_VALUE) fail(RECORD_LIMIT)
        return records.resolve("doctor-record-" + (ordinal + 1).toString().padStart(8, '0') + ".jsonl")
    }

    private fun cleanupRetention() {
        if (!existsAsDirectory(records)) {
            summaries.clear()
            return
        }
        val failures = mutableListOf<DoctorEventFailure>()
        var retainedGap = 0L
        val now = clock.wallUtcMs()
        fun expired(wallUtcMs: Long) = saturatingAdd(wallUtcMs, limits.maxAgeMs) < now
        for ((path, summary) in summaries.toList()) {
            summary.failure?.let(failures::add)
            if (summary.failure == DoctorEventFailure.TORN_LINE) repairTornTail(path)
            if (summary.eventCount > 0 && summary.newestMs?.let(::expired) != false) {
                retainedGap += summary.eventCount
                deleteRecord(path)
                continue
            }
            if (!summary.foreign && summary.oldestMs?.let(::expired) != true) continue
            val scan = scanRecord(path)
            // 摘要與重掃描述的是同一個檔案，壞行只算一次。
            if (summary.failure == null) scan.failure?.let(failures::add)
            val retained = scan.events.filter { it.event.epoch == control.epoch && !expired(it.event.wallUtcMs) }
            val removed = scan.events.size - retained.size
            if (removed == 0) continue
            retainedGap += removed
            if (retained.isEmpty()) {
                deleteRecord(path)
            } else {
                atomicWrite(path, jsonl(retained).toByteArray())
                scanRecord(path)
            }
        }
        observeDiagnostics(failures)
        while (rawBytes > limits.maxRawBytes) {
            val (oldest, summary) = summaries.entries.first()
            deleteRecord(oldest)
            retainedGap += maxOf(summary.eventCount, 1)
        }
        addSequenceGap(retainedGap)
        refreshTempBytes()
    }

    /** 逐段交出目前 epoch 的事件，只想重建摘要時不必把所有記錄留在記憶體。 */
    private fun scanRecords(visit: (DoctorEventEnvelope) -> Unit) {
        val files = recordFiles()
        summaries.keys.retainAll(files)
        val failures = files.mapNotNull { path ->
            val scan = scanRecord(path)
            scan.events.filter { it.event.epoch == control.epoch }.forEach(visit)
            scan.failure
        }
        observeDiagnostics(failures)
    }

    private fun scanRecord(path: Path): DoctorJsonlDecode {
        val text = readStrict(path)
        val decoded = DoctorEventCodec.decodeJsonl(text)
        val times = decoded.events.filter { it.event.epoch == control.epoch }.map { it.event.wallUtcMs }
        summaries[path] = DoctorRecordSummary(
            path.fileSize(),
            decoded.events.size,
            times.minOrNull(),
            times.maxOrNull(),
            foreign = times.size != decoded.events.size,
            decoded.failure,
            damaged = decoded.failure != null || text.isNotEmpty() && !text.endsWith('\n'),
        )
        return decoded
    }

    private fun repairTornTail(path: Path) {
        val end = path.readBytes().lastIndexOf('\n'.code.toByte()) + 1L
        FileChannel.open(path, WRITE).use {
            it.truncate(end)
            it.force(true)
        }
        summaries[path] = summaries.getValue(path).copy(bytes = path.fileSize(), failure = null, damaged = false)
    }

    private fun observeDiagnostics(failures: List<DoctorEventFailure>) {
        if (failures.isNotEmpty()) {
            diagnosticFailure = if (failures[0] == DoctorEventFailure.TORN_LINE) TORN_TAIL else INVALID_SCHEMA
        }
        ignoredLines = maxOf(ignoredLines, failures.size.toLong())
    }

    private fun deleteRecord(path: Path) {
        requireRegularFile(path)
        path.deleteExisting()
        summaries.remove(path)
        force(records)
    }

    private fun deleteExports() {
        for (path in exportFiles()) {
            injectedFailure(DELETE_OLD_RECORD)
            deleteDurably(path)
        }
    }

    private fun deleteOwnedStaging() {
        for (path in ownedFiles(root, CONTROL_STAGING_NAME) + ownedFiles(records, RECORD_STAGING_NAME)) {
            injectedFailure(DELETE_OLD_RECORD)
            if (isRegularFile(path)) deleteDurably(path)
        }
    }

    private fun cleanupExpiredExports() {
        val files = exportFiles()
        val now = clock.wallUtcMs()
        var active = false
        for (path in files) {
            // 列舉時已確認是自有的一般檔案；途中被換掉是 I/O 錯誤，不代表可以刪除替換物。
            requireRegularFile(path)
            val manifest = readArchive(path) { it.readManifest() }
            if (!active && manifest != null && manifest["epoch"] == control.epoch &&
                now in manifest.number("createdAtMs") until manifest.number("expiresAtMs")) {
                active = true
            } else {
                deleteDurably(path)
            }
        }
        refreshTempBytes()
    }

    private fun manifestJson(snapshot: DoctorExportSnapshot, times: List<Long>): String {
        val oldest = times.minOrNull() ?: 0L
        val newest = times.maxOrNull() ?: 0L
        return """{"schemaVersion":1,"version":"${build.version}","sourceCommit":"${build.sourceCommit}",""" +
            """"epoch":${snapshot.epoch},"createdAtMs":${snapshot.createdAtMs},""" +
            """"expiresAtMs":${snapshot.expiresAtMs},"recordCount":${times.size},""" +
            """"oldestRetainedMs":$oldest,"newestRetainedMs":$newest,""" +
            """"ignoredLines":$ignoredLines,"sequenceGap":${control.sequenceGap}}"""
    }

    private fun markJson(mark: DoctorIssueMark): String =
        """{"schemaVersion":1,"epoch":${mark.epoch},"actionTimeMs":${mark.actionTimeMs},""" +
            """"selectedIssueTimeMs":${mark.selectedIssueTimeMs},"beforeMs":${mark.window.beforeMs},""" +
            """"afterMs":${mark.window.afterMs}}"""

    private fun readPreview(snapshot: DoctorExportSnapshot): DoctorExportPreview {
        requireAccessibleEpoch(snapshot.epoch)
        requireSnapshotLocation(snapshot.archive)
        if (clock.wallUtcMs() !in snapshot.createdAtMs until snapshot.expiresAtMs) {
            snapshot.archive.deleteIfExists()
            refreshTempBytes()
            fail(EXPORT_EXPIRED)
        }
        if (!isRegularFile(snapshot.archive)) fail(INVALID_SNAPSHOT)
        return readArchive(snapshot.archive) { it.readPreview(snapshot) } ?: fail(INVALID_SNAPSHOT)
    }

    private fun requireCurrentEpoch(epoch: Long) {
        if (epoch != control.epoch) fail(EPOCH_MISMATCH)
    }

    private fun requireAccessibleEpoch(epoch: Long) {
        requireCurrentEpoch(epoch)
        if (control.pendingClear) fail(CLEAR_INCOMPLETE)
        control.failure?.let(::fail)
        if (runtimeFailure == EPOCH_COMMIT_FAILED) fail(EPOCH_COMMIT_FAILED)
    }

    private fun requireSnapshotLocation(path: Path) {
        val owned = path.toAbsolutePath().normalize().parent == exports && EXPORT_NAME.matches(path.name)
        if (!owned) fail(INVALID_SNAPSHOT)
    }

    private fun requireValid(mark: DoctorIssueMark) {
        val (beforeMs, afterMs) = mark.window
        if (minOf(mark.actionTimeMs, mark.selectedIssueTimeMs, beforeMs, afterMs) < 0L) fail(INVALID_REQUEST)
    }

    private fun loadControl() {
        if (!controlFile.exists()) return
        if (!isRegularFile(controlFile)) fail(INVALID_SCHEMA)
        val parsed = parseControl(readStrict(controlFile))
        if (parsed == null) runtimeFailure = INVALID_SCHEMA
        control = parsed ?: DoctorControlState(failure = INVALID_SCHEMA)
    }

    private fun parseControl(text: String): DoctorControlState? {
        val lines = text.lines().filter { it.isNotEmpty() }
        val fields = lines.drop(1).associate { it.substringBefore('=') to it.substringAfter('=') }
        val failure = DoctorStoreFailure.entries.find { it.name == fields["failure"] }
        if (lines.firstOrNull() != CONTROL_MAGIC || lines.size != 6 || failure == null && fields["failure"] != "NONE") {
            return null
        }
        return DoctorControlState(
            FLAGS[fields["enabled"]] ?: return null,
            nonNegative(fields["epoch"]) ?: return null,
            FLAGS[fields["pendingClear"]] ?: return null,
            failure,
            nonNegative(fields["sequenceGap"]) ?: return null,
        )
    }

    private fun updateControl(state: DoctorControlState, operation: DoctorIoOperation = PERSIST_CONTROL) {
        injectedFailure(operation)
        val enabled = if (state.enabled) 1 else 0
        val pendingClear = if (state.pendingClear) 1 else 0
        val failure = state.failure ?: "NONE"
        val text = "$CONTROL_MAGIC\nenabled=$enabled\nepoch=${state.epoch}\npendingClear=$pendingClear\n" +
            "failure=$failure\nsequenceGap=${state.sequenceGap}\n"
        Files.createDirectories(root)
        atomicWrite(controlFile, text.toByteArray())
        control = state
    }

    /** 失敗標記只能盡力保存；記憶體中的狀態已經封鎖舊資料。 */
    private fun tryPersistControl() {
        storeResult { updateControl(control) }
    }

    private fun recordFiles(): List<Path> = ownedFiles(records, RECORD_NAME).sortedBy(::recordOrdinal)

    private fun exportFiles(): List<Path> = ownedFiles(exports, EXPORT_NAME)

    private fun refreshTempBytes() {
        tempBytes = exportFiles().sumOf { it.fileSize() }
    }

    private fun tryRefreshTempBytes() {
        storeResult { rememberingFailure(::refreshTempBytes) }
    }

    private fun injectedFailure(operation: DoctorIoOperation) {
        ioFaults.failureBefore(operation)?.let(::fail)
    }

    private fun rememberingFailure(block: () -> Unit) {
        try {
            block()
        } catch (failure: Exception) {
            runtimeFailure = failure.doctorStoreFailure()
            throw failure
        }
    }

    companion object {
        fun open(
            root: Path,
            build: DoctorBuildMetadata,
            clock: DoctorClock,
            limits: DoctorStoreLimits = DoctorStoreLimits.DEFAULT,
            ioFaults: DoctorIoFaults = DoctorIoFaults.NONE,
        ): DoctorStore {
            val store = DoctorStore(root.toAbsolutePath().normalize(), build, clock, limits, ioFaults)
            storeResult { store.rememberingFailure(store::initialize) }
            return store
        }

        private const val CONTROL_MAGIC = "LIUKAI_DOCTOR_CONTROL_V1"
        private const val UUID_PATTERN = "[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}"
        private val CONTROL_STAGING_NAME = Regex("\\.doctor-control-v1(?:\\.$UUID_PATTERN)?\\.tmp")
        private val RECORD_NAME = Regex("doctor-record-[0-9]+\\.jsonl")
        private val RECORD_STAGING_NAME = Regex("\\.doctor-record-[0-9]+\\.jsonl(?:\\.$UUID_PATTERN)?\\.tmp")
        private val EXPORT_NAME = Regex("doctor-export-$UUID_PATTERN\\.zip")
        private val FLAGS = mapOf("0" to false, "1" to true)
        private val INTERRUPTING_FAILURES =
            setOf(EPOCH_COMMIT_FAILED, CLEAR_INCOMPLETE, DISK_FULL, PERMISSION_DENIED, IO_ERROR)
    }
}

private data class DoctorControlState(
    val enabled: Boolean = false,
    val epoch: Long = 0L,
    val pendingClear: Boolean = false,
    val failure: DoctorStoreFailure? = null,
    val sequenceGap: Long = 0L,
)

private data class DoctorRecordSummary(
    val bytes: Long = 0L,
    val eventCount: Int = 0,
    val oldestMs: Long? = null,
    val newestMs: Long? = null,
    /** 含有其他 epoch 的事件；時間範圍只算目前 epoch。 */
    val foreign: Boolean = false,
    val failure: DoctorEventFailure? = null,
    /** 解碼失敗或結尾缺換行的段不能再接續寫入。 */
    val damaged: Boolean = false,
)

private class DoctorBoundedOutputStream(
    output: OutputStream,
    private var remaining: Long,
    private val failure: DoctorStoreFailure,
) : FilterOutputStream(output) {
    override fun write(value: Int) {
        reserve(1)
        out.write(value)
    }

    // FilterOutputStream 預設會逐位元組呼叫 write(int)；直接轉交整塊。
    override fun write(bytes: ByteArray, offset: Int, length: Int) {
        reserve(length)
        out.write(bytes, offset, length)
    }

    private fun reserve(count: Int) {
        if (count > remaining) fail(failure)
        remaining -= count
    }
}

private const val MANIFEST_ENTRY = "doctor/manifest-v1.json"
private const val MARK_ENTRY = "doctor/mark-v1.json"
private const val EVENTS_ENTRY = "doctor/events-v1.jsonl"
val DOCTOR_ENTRIES = listOf(EVENTS_ENTRY, MANIFEST_ENTRY, MARK_ENTRY)
private val BUILD_FIELDS = setOf("version", "sourceCommit")
private val MANIFEST_FIELDS = BUILD_FIELDS + setOf("schemaVersion", "epoch", "createdAtMs", "expiresAtMs",
    "recordCount", "oldestRetainedMs", "newestRetainedMs", "ignoredLines", "sequenceGap")
private val MARK_FIELDS =
    setOf("schemaVersion", "epoch", "actionTimeMs", "selectedIssueTimeMs", "beforeMs", "afterMs")

private fun ZipOutputStream.putFixedEntry(name: String, text: String) {
    val bytes = text.toByteArray()
    val entry = ZipEntry(name)
    entry.time = 0L
    entry.method = ZipEntry.STORED
    entry.size = bytes.size.toLong()
    entry.compressedSize = entry.size
    entry.crc = crc32(bytes)
    putNextEntry(entry)
    write(bytes)
    closeEntry()
}

private fun crc32(bytes: ByteArray): Long = CRC32().apply { update(bytes) }.value

private fun <T> readArchive(path: Path, read: (ZipFile) -> T?): T? =
    try {
        ZipFile(path.toFile()).use(read)
    } catch (failure: IOException) {
        null
    }

private fun ZipFile.readManifest(): Map<String, Any>? {
    if (entries().toList().map { it.name }.sorted() != DOCTOR_ENTRIES) return null
    return readObject(MANIFEST_ENTRY, MANIFEST_FIELDS)?.takeIf {
        val build = DoctorBuildMetadata(it["version"] as String, it["sourceCommit"] as String)
        // 兩個差值都不可為負：筆數放得進 Int，時間範圍不顛倒。
        val spareCount = Int.MAX_VALUE - it.number("recordCount")
        val retainedMs = it.number("newestRetainedMs") - it.number("oldestRetainedMs")
        DoctorEventCodec.validBuild(build) && minOf(spareCount, retainedMs) >= 0L
    }
}

private fun ZipFile.readPreview(snapshot: DoctorExportSnapshot): DoctorExportPreview? {
    val manifest = readManifest() ?: return null
    val mark = readObject(MARK_ENTRY, MARK_FIELDS) ?: return null
    val decoded = DoctorEventCodec.decodeJsonl(readStored(EVENTS_ENTRY)?.decodeToString() ?: return null)
    val times = decoded.events.map { it.event.wallUtcMs }
    val oldest = times.minOrNull()
    val newest = times.maxOrNull()
    val expected = mapOf(
        "epoch" to snapshot.epoch,
        "createdAtMs" to snapshot.createdAtMs,
        "expiresAtMs" to snapshot.expiresAtMs,
        "recordCount" to times.size.toLong(),
        "oldestRetainedMs" to (oldest ?: 0L),
        "newestRetainedMs" to (newest ?: 0L),
    )
    val epochs = decoded.events.map { it.event.epoch } + mark["epoch"]
    if (decoded.failure != null || epochs.any { it != snapshot.epoch } ||
        !manifest.entries.containsAll(expected.entries)) return null
    val window = exportWindow(mark.number("selectedIssueTimeMs"), mark.number("beforeMs"), mark.number("afterMs"))
    return DoctorExportPreview(snapshot.epoch, times.size, window.first, window.last, oldest, newest,
        manifest.number("ignoredLines"), manifest.number("sequenceGap"))
}

/** 欄位必須完全相符；build 兩欄是字串，其餘都是非負整數。 */
private fun ZipFile.readObject(name: String, fields: Set<String>): Map<String, Any>? {
    val values = try {
        DoctorJsonParser(readStored(name)?.decodeToString() ?: return null).parseObject()
    } catch (failure: DoctorJsonParseFailure) {
        return null
    }
    val valid = values.keys == fields && values["schemaVersion"] == 1L &&
        values.all { (field, value) -> if (field in BUILD_FIELDS) value is String else value is Long && value >= 0L }
    return if (valid) values else null
}

/** 讀出一個未壓縮的項目；格式、長度或 CRC 不符時為 null。呼叫端已確認只有 [DOCTOR_ENTRIES] 三個項目。 */
fun ZipFile.readStored(name: String): ByteArray? {
    val entry = getEntry(name)
    // ZIP 長度是無號數；無號比較也排除代表未知長度的 -1。
    if (entry.method != ZipEntry.STORED || entry.compressedSize != entry.size ||
        entry.size.toULong() > DoctorStoreLimits.DEFAULT.maxExportBytes.toULong()) return null
    val bytes = getInputStream(entry).use { it.readBytes() }
    return bytes.takeIf { it.size.toLong() == entry.size && crc32(it) == entry.crc }
}

private fun Map<String, Any>.number(name: String): Long = getValue(name) as Long

private fun nonNegative(text: String?): Long? = text?.toLongOrNull()?.takeIf { it >= 0L }

private fun exportWindow(selectedMs: Long, beforeMs: Long, afterMs: Long): LongRange =
    (selectedMs - beforeMs).coerceAtLeast(0L)..saturatingAdd(selectedMs, afterMs)

/** 信封已通過編碼器驗證；重寫時保留各自原本的 build。 */
private fun jsonl(envelopes: List<DoctorEventEnvelope>): String = envelopes.joinToString("") {
    (DoctorEventCodec.encodeLine(it.build, it.event) as DoctorEventEncode.Accepted).line + "\n"
}

private fun recordOrdinal(path: Path): Long =
    path.name.removeSurrounding("doctor-record-", ".jsonl").toLongOrNull() ?: fail(INVALID_SCHEMA)

private fun existsAsDirectory(path: Path): Boolean {
    val exists = path.exists()
    if (exists && !path.isDirectory(NOFOLLOW_LINKS)) fail(IO_ERROR)
    return exists
}

private fun ownedFiles(directory: Path, pattern: Regex): List<Path> {
    if (!existsAsDirectory(directory)) return emptyList()
    return Files.newDirectoryStream(directory).use { paths ->
        paths.filter { pattern.matches(it.name) && isRegularFile(it) }.sorted()
    }
}

private fun isRegularFile(path: Path): Boolean = path.isRegularFile(NOFOLLOW_LINKS)

private fun requireRegularFile(path: Path) {
    if (!isRegularFile(path)) fail(IO_ERROR)
}

/** 壞編碼必須是 I/O 失敗，不可換成替代字元後繼續。 */
private fun readStrict(path: Path): String = Files.newBufferedReader(path).use { it.readText() }

fun force(path: Path, vararg access: OpenOption = arrayOf(READ)) =
    FileChannel.open(path, *access).use { it.force(true) }

private fun deleteDurably(path: Path) {
    path.deleteExisting()
    force(path.parent)
}

fun FileChannel.writeDurably(bytes: ByteArray) = use {
    val buffer = ByteBuffer.wrap(bytes)
    while (buffer.hasRemaining()) write(buffer)
    force(true)
}

private fun atomicWrite(destination: Path, bytes: ByteArray) {
    val temporary = destination.resolveSibling(".${destination.name}.${UUID.randomUUID()}.tmp")
    // CREATE_NEW 成功才擁有暫存檔；開檔失敗時沒有東西需要清理。
    val channel = FileChannel.open(temporary, CREATE_NEW, WRITE)
    replaceAtomically(temporary, destination) { channel.writeDurably(bytes) }
}

/** 失敗時只清掉這次建立、還沒換上去的暫存檔。 */
private fun replaceAtomically(temporary: Path, destination: Path, write: () -> Unit) {
    try {
        write()
        Files.move(temporary, destination, ATOMIC_MOVE, REPLACE_EXISTING)
        force(destination.parent)
    } catch (failure: Throwable) {
        if (isRegularFile(temporary)) temporary.deleteExisting()
        throw failure
    }
}

private fun saturatingAdd(first: Long, second: Long): Long =
    if (first > Long.MAX_VALUE - second) Long.MAX_VALUE else first + second

/** 中止一連串步驟並帶出原因；由外層轉成 [DoctorStoreResult.Error]。 */
class DoctorStoreException(val reason: DoctorStoreFailure) : IOException()

inline fun fail(reason: DoctorStoreFailure): Nothing = throw DoctorStoreException(reason)

private inline fun <T> storeResult(block: () -> T): DoctorStoreResult<T> =
    try {
        DoctorStoreResult.Ok(block())
    } catch (failure: Exception) {
        DoctorStoreResult.Error(failure.doctorStoreFailure())
    }

private fun Exception.doctorStoreFailure(): DoctorStoreFailure =
    when (this) {
        is DoctorStoreException -> reason
        is AccessDeniedException, is SecurityException -> PERMISSION_DENIED
        is ReadOnlyFileSystemException, is IOException -> IO_ERROR
        else -> throw this
    }
