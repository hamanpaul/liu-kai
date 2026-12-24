package com.hamanpaul.liukai.core.doctor

import com.hamanpaul.liukai.core.doctor.DoctorIoOperation.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*
import java.io.ByteArrayOutputStream
import java.io.FilterOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.nio.file.*
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.*
import java.nio.file.StandardOpenOption.*
import java.nio.file.attribute.BasicFileAttributes
import java.security.DigestInputStream
import java.security.DigestOutputStream
import java.security.MessageDigest
import java.util.UUID
import java.util.concurrent.TimeUnit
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

/** [sizes] 是依序寫入的每筆事件的位元組數；有 [failure] 時，緊接著的那一筆就是第一筆沒有寫入的事件。 */
class DoctorAppendResult(val sizes: List<Int>, val failure: DoctorStoreFailure?)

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
    private val indexFile = root.resolve(INDEX_NAME)

    /** 磁碟上的索引內容；空字串代表沒有檔案，null 代表沒有可採用的索引，下次存檔會寫入新的或刪除。 */
    private var savedIndex: String? = ""

    /** 磁碟上的索引記載的段。 */
    private var indexed = emptyMap<Path, DoctorRecordSummary>()
    private var control = DoctorControlState()
    private var runtimeFailure: DoctorStoreFailure? = null
    private var diagnosticFailure: DoctorStoreFailure? = null
    private var ignoredLines = 0L
    private var tempBytes = 0L
    private var verifiedExport: DoctorVerifiedExport? = null

    /** records 目錄目前的檔名都已落盤；之後接續寫入只需要 force 檔案本身。 */
    private var directoryForced = false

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

    fun append(event: DoctorEventRecord): DoctorStoreResult<Unit> =
        appendAll(listOf(event)).failure?.let { DoctorStoreResult.Error(it) } ?: DoctorStoreResult.Ok(Unit)

    /**
     * 依序寫入，返回時接受的事件都已落盤；第一筆失敗之後的事件都不寫。
     * 同一段的連續事件合成一次寫入與一次 force，結果與逐筆寫入相同。
     */
    fun appendAll(events: List<DoctorEventRecord>): DoctorAppendResult {
        val sizes = mutableListOf<Int>()
        val result = storeResult {
            var limit = events.size
            while (sizes.size < events.size) {
                val written = sizes.size
                appendGroup(events.subList(written, minOf(written + limit, events.size)), sizes)
                // 整組寫不完時從一筆開始逐次加倍：寫得下的前幾筆仍要留下並計入，又不必每筆各落盤一次。
                limit = if (sizes.size == written) 1 else minOf(limit * 2, events.size)
            }
        }
        return DoctorAppendResult(sizes, (result as? DoctorStoreResult.Error)?.reason)
    }

    private fun encode(event: DoctorEventRecord): ByteArray {
        if (!control.enabled) fail(DISABLED)
        if (control.pendingClear) fail(CLEAR_INCOMPLETE)
        requireCurrentEpoch(event.epoch)
        if (EPOCH_COMMIT_FAILED in setOf(control.failure, runtimeFailure)) fail(EPOCH_COMMIT_FAILED)
        return when (val encoded = DoctorEventCodec.encodeLine(build, event)) {
            is DoctorEventEncode.Accepted -> "${encoded.line}\n".toByteArray()
            is DoctorEventEncode.Rejected -> when (encoded.reason) {
                DoctorEventFailure.RESTRICTED_INPUT_EVENT,
                DoctorEventFailure.RESTRICTED_CORRELATION,
                DoctorEventFailure.RESTRICTED_COUNT_FIELD -> fail(PRIVACY_REJECTED)
                else -> fail(INVALID_SCHEMA)
            }
        }
    }

    /** 寫入 [events] 開頭能合成一次寫入的幾筆，並把接受的大小加進 [sizes]；多筆的寫入失敗時一筆也不加。 */
    private fun appendGroup(events: List<DoctorEventRecord>, sizes: MutableList<Int>) {
        val group = mutableListOf(encode(events[0]))
        var refusal: Exception? = null
        rememberingFailure {
            cleanupRetention(exact = false)
            if (group[0].size > minOf(limits.maxRecordBytes, limits.maxRawBytes)) fail(RECORD_LIMIT)
            Files.createDirectories(records)
            existsAsDirectory(records)
            val last = summaries.keys.lastOrNull()
            val current = summaries[last] ?: DoctorRecordSummary()
            val rotating = last == null || current.damaged || !fits(current, group[0].size)
            if (rotating && last != null) injectedFailure(ROTATE_RECORD)
            val target = if (rotating) nextRecordPath(last) else last!!
            val previous = if (rotating) DoctorRecordSummary() else current
            injectedFailure(APPEND_RECORD)
            // 需要另外寫控制檔的事件是一組的最後一筆，控制檔寫入失敗時才知道是哪一筆沒有完成。
            val recovering = control.failure in INTERRUPTING_FAILURES || runtimeFailure in INTERRUPTING_FAILURES
            var bytes = group[0].size
            while (group.size < events.size && !recovering && events[group.size - 1].sequenceGap() == 0L) {
                // 會被拒絕或要換段的事件留給下一組，由它自己的檢查回報原因。
                val next = (storeResult { encode(events[group.size]) } as? DoctorStoreResult.Ok)?.value ?: break
                if (!fits(previous, bytes + next.size)) break
                try {
                    injectedFailure(APPEND_RECORD)
                } catch (failure: Exception) {
                    refusal = failure
                    break
                }
                group += next
                bytes += next.size
            }
            try {
                write(target, previous, rotating, group)
            } catch (failure: IOException) {
                if (group.size == 1) throw failure
                return
            }
            val times = events.subList(0, group.size).map { it.wallUtcMs }
            summaries[target] = DoctorRecordSummary(
                previous.bytes + bytes,
                previous.eventCount + group.size,
                minOf(previous.oldestMs ?: Long.MAX_VALUE, times.min()),
                maxOf(previous.newestMs ?: 0L, times.max()),
            )
            group.dropLast(1).mapTo(sizes) { it.size }
            cleanupRetention(exact = false)
            addSequenceGap(events[group.size - 1].sequenceGap())
            if (recovering) updateControl(control.copy(failure = null))
            runtimeFailure = null
            refreshTempBytes()
            sizes += group.last().size
            if (rotating) {
                settleSummaries()
                saveIndex()
            }
        }
        refusal?.let { rememberingFailure { throw it } }
    }

    private fun fits(segment: DoctorRecordSummary, added: Int): Boolean =
        segment.bytes + added <= limits.maxRecordBytes && rawBytes + added <= limits.maxRawBytes

    /** 沒有完整落盤就截回原本的長度，之後的事件才不會接在半行後面；截不回去時由下一筆換段。 */
    private fun write(target: Path, previous: DoctorRecordSummary, create: Boolean, lines: List<ByteArray>) {
        val bytes = ByteArrayOutputStream().also { output -> lines.forEach(output::write) }.toByteArray()
        val options = setOf(WRITE, APPEND, NOFOLLOW_LINKS)
        if (create) directoryForced = false
        FileChannel.open(target, if (create) options + CREATE_NEW else options).use { channel ->
            val start = channel.size()
            try {
                channel.writeFully(bytes)
                if (!directoryForced) changeRecords {}
            } catch (failure: IOException) {
                val restored = storeResult {
                    channel.truncate(start)
                    channel.force(true)
                }
                summaries[target] = if (restored is DoctorStoreResult.Ok) previous
                    else previous.copy(bytes = start + bytes.size, damaged = true)
                throw failure
            }
        }
    }

    /** 改動 records 目錄的內容並落盤；失敗時記得還欠一次 force，由下一次寫入補上。 */
    private fun changeRecords(change: () -> Unit) {
        directoryForced = false
        change()
        force(records)
        directoryForced = true
    }

    /** 套用保留期限並重新確認每一段，但不解碼記錄；大小與時間都沒變的段不重讀。 */
    fun refreshRetention(): DoctorStoreResult<Unit> = storeResult {
        requireAccessibleEpoch(control.epoch)
        cleanupExpiredExports()
        cleanupRetention()
        scanRecords()
    }

    fun readRecords(epoch: Long = status().epoch): DoctorStoreResult<List<DoctorEventRecord>> = storeResult {
        requireAccessibleEpoch(epoch)
        cleanupExpiredExports()
        cleanupRetention()
        buildList {
            scanRecords(needed = { true }) { scan -> scan.current().mapTo(this) { scan.event(it) } }
        }
    }

    /**
     * 目前保留的全部記錄中，是否有這個操作在 [window] 內的事件符合 [match]。
     * 每一段都會確認；摘要的時間範圍已證明不可能符合的段不必再讀。
     */
    fun anyRecord(
        epoch: Long,
        operationId: Long,
        window: LongRange,
        match: (DoctorEventRecord) -> Boolean,
    ): DoctorStoreResult<Boolean> = storeResult {
        requireAccessibleEpoch(epoch)
        cleanupExpiredExports()
        cleanupRetention()
        var found = false
        scanRecords(needed = { it.overlaps(window) }) { scan ->
            found = found || scan.current().any {
                it.operationId == operationId && it.wallUtcMs in window && match(scan.event(it))
            }
        }
        found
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
        val selected = DoctorSelection()
        scanRecords(needed = { it.overlaps(window) }) { scan ->
            selected.add(scan.bytes, scan.current().filter { it.wallUtcMs in window })
        }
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
        val preview = DoctorExportPreview(control.epoch, selected.count, window.first, window.last,
            selected.oldestMs, selected.newestMs, ignoredLines, control.sequenceGap)
        val digest = MessageDigest.getInstance(DIGEST)
        try {
            val output = DigestOutputStream(Files.newOutputStream(archive, CREATE_NEW, WRITE), digest)
            val bounded = DoctorBoundedOutputStream(output, minOf(limits.maxExportBytes, remaining), limitFailure)
            ZipOutputStream(bounded).use { zip ->
                zip.putFixedEntry(MANIFEST_ENTRY, listOf(utf8(manifestJson(snapshot, preview))))
                zip.putFixedEntry(MARK_ENTRY, listOf(utf8(markJson(mark))))
                zip.putFixedEntry(EVENTS_ENTRY, selected.parts)
            }
            force(archive, WRITE)
        } catch (failure: Throwable) {
            archive.deleteIfExists()
            throw failure
        }
        force(exports)
        refreshTempBytes()
        // 這兩個條件不成立的匯出檔，讀回時本來就可能被拒絕，不能省略驗證。
        val readable = DoctorEventCodec.validBuild(build) &&
            limits.maxExportBytes <= DoctorStoreLimits.DEFAULT.maxExportBytes
        verifiedExport = if (readable) DoctorVerifiedExport(snapshot, digest.digest(), preview) else null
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
            scanRecords(loadIndex())
        }
        cleanupExpiredExports()
        cleanupRetention()
        refreshTempBytes()
        settleSummaries()
        saveIndex()
    }

    private fun finishPendingClear() {
        diagnosticFailure = null
        ignoredLines = 0L
        deleteOwnedStaging()
        deleteExports()
        val files = recordFiles()
        for (path in files) {
            injectedFailure(DELETE_OLD_RECORD)
            removeRecord(path)
        }
        // 清除意圖已落盤，中途當機會整個重做，所以全部刪完再 force 一次就夠；重做時檔案可能已經不在，仍要 force。
        if (existsAsDirectory(records)) changeRecords {}
        summaries.clear()
        savedIndex = ""
        indexed = emptyMap()
        indexFile.deleteIfExists()
        updateControl(control.copy(pendingClear = false, failure = null))
        runtimeFailure = null
        refreshTempBytes()
    }

    private fun addSequenceGap(amount: Long) {
        if (amount > 0L) updateControl(control.copy(sequenceGap = saturatingAdd(control.sequenceGap, amount)))
    }

    private fun nextRecordPath(last: Path?): Path {
        val ordinal = last?.let(::recordOrdinal) ?: -1L
        if (ordinal == Long.MAX_VALUE) fail(RECORD_LIMIT)
        return records.resolve("doctor-record-" + (ordinal + 1).toString().padStart(8, '0') + ".jsonl")
    }

    /**
     * 逾期的事件一律立刻刪除。非 [exact] 時，既然要重寫就連不久後到期的行一起移除，
     * 收集中的段才不會每寫一批就整段重寫一次。
     */
    private fun cleanupRetention(exact: Boolean = true) {
        try {
            removeExpired(exact)
        } finally {
            // 保留期限也包含索引裡的時間：段被淘汰或修剪之後，就算後續步驟失敗，索引也不能留到下次換段才改。
            if (indexed.any { (path, saved) -> summaries[path]?.oldestMs != saved.oldestMs }) saveIndex()
        }
    }

    private fun removeExpired(exact: Boolean) {
        if (!existsAsDirectory(records)) {
            summaries.clear()
            return
        }
        val failures = mutableListOf<DoctorEventFailure>()
        var retainedGap = 0L
        val now = clock.wallUtcMs()
        fun expired(wallUtcMs: Long, at: Long = now) = saturatingAdd(wallUtcMs, limits.maxAgeMs) < at
        for ((path, summary) in summaries.toList()) {
            summary.failure?.let(failures::add)
            if (summary.failure == DoctorEventFailure.TORN_LINE) repairTornTail(path)
            if (summary.eventCount > 0 && summary.newestMs?.let { expired(it) } != false) {
                retainedGap += summary.eventCount
                deleteRecord(path)
                continue
            }
            val overdue = summary.oldestMs?.let { expired(it) } == true
            if (!summary.foreign && !overdue) continue
            val scan = scanRecord(path)
            // 摘要與重掃描述的是同一個檔案，壞行只算一次。
            if (summary.failure == null) scan.failure?.let(failures::add)
            val until = if (overdue && !exact) saturatingAdd(now, limits.maxAgeMs / EARLY_TRIM_FRACTION) else now
            val retained = scan.current().filter { !expired(it.wallUtcMs, until) }
            val removed = scan.lines.size - retained.size
            if (removed == 0) continue
            retainedGap += removed
            if (retained.isEmpty()) {
                deleteRecord(path)
            } else {
                val bytes = scan.copy(retained)
                directoryForced = false
                atomicWrite(path, bytes)
                directoryForced = true
                summaries[path] = summarize(bytes.size, retained)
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

    /**
     * 依序確認每一段：大小與時間都和 [known] 相同的段沿用摘要，其餘重讀。
     * 重讀的段與 [needed] 的段都交給 [visit]。
     */
    private fun scanRecords(
        known: Map<Path, DoctorRecordSummary> = summaries,
        needed: (DoctorRecordSummary) -> Boolean = { false },
        visit: (DoctorLines) -> Unit = {},
    ) {
        val files = recordFiles()
        summaries.keys.retainAll(files)
        val failures = files.mapNotNull { path ->
            val unchanged = known[path]?.takeIf { it.stamp != null && it.stamp == settledStamp(path) }
            if (unchanged != null) summaries[path] = unchanged
            if (unchanged != null && !needed(unchanged)) null else scanRecord(path).also(visit).failure
        }
        observeDiagnostics(failures)
    }

    private fun scanRecord(path: Path): DoctorLines {
        val (summary, scan) = readRecord(path)
        summaries[path] = summary
        return scan
    }

    private fun readRecord(path: Path): Pair<DoctorRecordSummary, DoctorLines> {
        // 先取時間再讀內容；讀取途中的修改只會讓下次多讀一次。
        val stamp = settledStamp(path)
        val raw = path.readBytes()
        val scan = DoctorLines.read(raw)
        val current = scan.current()
        val foreign = current.size != scan.lines.size
        val summary = summarize(raw.size, current).copy(
            eventCount = scan.lines.size,
            foreign = foreign,
            failure = scan.failure,
            damaged = scan.damaged,
            stamp = stamp.takeUnless { foreign || scan.damaged || current.isEmpty() },
        )
        return summary to scan
    }

    private fun summarize(bytes: Int, lines: List<DoctorLine>) = DoctorRecordSummary(
        bytes.toLong(), lines.size, lines.minOfOrNull { it.wallUtcMs }, lines.maxOfOrNull { it.wallUtcMs },
    )

    /** 目前 epoch 的記錄。 */
    private fun DoctorLines.current() = lines.filter { it.epoch == control.epoch }

    /** 索引只是省下啟動時的重讀；讀不到、過大、不是一般檔案、毀損或過時都等於沒有索引。 */
    private fun loadIndex(): Map<Path, DoctorRecordSummary> = try {
        savedIndex = null
        check(indexFile.fileSize() <= MAX_INDEX_BYTES)
        val text = Files.newInputStream(indexFile, NOFOLLOW_LINKS).use { it.readBytes() }.decodeToString()
        val lines = text.lines()
        check(indexText(lines.subList(1, lines.size - 1)) == text)
        lines.subList(1, lines.size - 1).associate { line ->
            val fields = line.split(' ')
            val (bytes, modifiedNs, count, oldestMs, newestMs) = fields.drop(1).map { it.toLong() }
            records.resolve(fields[0]) to DoctorRecordSummary(
                bytes, count.toInt(), oldestMs, newestMs, stamp = DoctorStamp(bytes, modifiedNs))
        }.also {
            indexed = it
            savedIndex = text
        }
    } catch (_: Exception) {
        emptyMap()
    }

    /** 剛結束的段在下次換段時已經靜止；那時補讀一次，下次啟動就不必重讀。 */
    private fun settleSummaries() {
        storeResult {
            for ((path, known) in summaries.toList()) {
                if (known.stamp != null || settledStamp(path) == null) continue
                val summary = readRecord(path).first
                // 內容和已知的不同時留給正常的重掃回報，索引不影響狀態。
                if (summary.copy(stamp = null) == known) summaries[path] = summary
            }
        }
    }

    /** 沒有段可記、或寫不出去時就刪除，不留下舊的內容。 */
    private fun saveIndex() {
        val settled = summaries.filterValues { it.stamp != null }
        val text = if (settled.isEmpty()) "" else indexText(settled.map { (path, summary) ->
            "${path.name} ${summary.bytes} ${summary.stamp!!.modifiedNs} ${summary.eventCount} " +
                "${summary.oldestMs} ${summary.newestMs}"
        })
        if (text == savedIndex) return
        val written = text.isNotEmpty() && storeResult {
            Files.write(indexFile, text.toByteArray(), CREATE, TRUNCATE_EXISTING, WRITE, NOFOLLOW_LINKS)
        } is DoctorStoreResult.Ok
        savedIndex = if (written) text else ""
        indexed = if (written) settled else emptyMap()
        if (!written) storeResult { indexFile.deleteIfExists() }
    }

    /** 換 epoch 後舊索引整份失效；結尾的檢查碼排除只寫到一半的檔案。 */
    private fun indexText(lines: List<String>): String {
        val body = (listOf("$INDEX_MAGIC ${control.epoch}") + lines).joinToString("") { "$it\n" }
        return body + crc32(body.toByteArray())
    }

    private fun repairTornTail(path: Path) {
        val end = path.readBytes().lastIndexOf('\n'.code.toByte()) + 1L
        FileChannel.open(path, WRITE).use {
            it.truncate(end)
            it.force(true)
        }
        summaries[path] = summaries.getValue(path).copy(bytes = end, failure = null, damaged = false)
    }

    private fun observeDiagnostics(failures: List<DoctorEventFailure>) {
        if (failures.isNotEmpty()) {
            diagnosticFailure = if (failures[0] == DoctorEventFailure.TORN_LINE) TORN_TAIL else INVALID_SCHEMA
        }
        ignoredLines = maxOf(ignoredLines, failures.size.toLong())
    }

    private fun deleteRecord(path: Path) {
        changeRecords { removeRecord(path) }
    }

    /** 刪除還沒有落盤；呼叫端要 force 目錄。 */
    private fun removeRecord(path: Path) {
        requireRegularFile(path)
        path.deleteExisting()
        summaries.remove(path)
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

    private fun manifestJson(snapshot: DoctorExportSnapshot, preview: DoctorExportPreview): String =
        """{"schemaVersion":1,"version":"${build.version}","sourceCommit":"${build.sourceCommit}",""" +
            """"epoch":${snapshot.epoch},"createdAtMs":${snapshot.createdAtMs},""" +
            """"expiresAtMs":${snapshot.expiresAtMs},"recordCount":${preview.recordCount},""" +
            """"oldestRetainedMs":${preview.oldestRetainedMs ?: 0L},""" +
            """"newestRetainedMs":${preview.newestRetainedMs ?: 0L},""" +
            """"ignoredLines":${preview.ignoredLines},"sequenceGap":${preview.sequenceGap}}"""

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
        val verified = verifiedExport?.takeIf { it.snapshot == snapshot }
        return readArchive(snapshot.archive) {
            // 位元組與準備時完全相同就不必重新解析；不同時照樣完整驗證。
            if (verified != null && verified.sha256.contentEquals(sha256(snapshot.archive))) verified.preview
            else it.readPreview(snapshot)
        } ?: fail(INVALID_SNAPSHOT)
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

    private inline fun rememberingFailure(block: () -> Unit) {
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

        /** 預設保留 7 天時正好是一分鐘。 */
        private const val EARLY_TRIM_FRACTION = 7L * 24 * 60
        private const val INDEX_NAME = "doctor-index-v1"
        private const val INDEX_MAGIC = "LIUKAI_DOCTOR_INDEX_V1"

        /** 正常只有幾 KB；上限與 Windows 相同，免得被換掉的檔案耗盡記憶體。 */
        private const val MAX_INDEX_BYTES = 4L * 1024 * 1024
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
    /** 讀取內容當時的檔案狀態；只有完好、已靜止且全屬目前 epoch 的段才有。 */
    val stamp: DoctorStamp? = null,
) {
    fun overlaps(window: LongRange): Boolean = oldestMs!! <= window.last && newestMs!! >= window.first
}

private data class DoctorStamp(val bytes: Long, val modifiedNs: Long)

/** 剛改過的檔案為 null：檔案系統的時間刻度可能分不出緊接著的下一次修改。 */
private fun settledStamp(path: Path): DoctorStamp? {
    val file = Files.readAttributes(path, BasicFileAttributes::class.java, NOFOLLOW_LINKS)
    val modified = file.lastModifiedTime()
    return DoctorStamp(file.size(), modified.to(TimeUnit.NANOSECONDS))
        .takeIf { System.currentTimeMillis() - modified.toMillis() >= STAMP_SETTLE_MS }
}

private const val STAMP_SETTLE_MS = 2_000L

/** 匯出選中的行；連續的行只記錄位置，不複製。 */
private class DoctorSelection {
    val parts = mutableListOf<ByteBuffer>()
    var count = 0
        private set
    var oldestMs: Long? = null
        private set
    var newestMs: Long? = null
        private set

    fun add(bytes: ByteArray, lines: List<DoctorLine>) {
        for (line in lines) {
            val last = parts.lastOrNull()
            if (last != null && last.array() === bytes && last.limit() == line.start) last.limit(line.end)
            else parts += ByteBuffer.wrap(bytes, line.start, line.end - line.start)
            oldestMs = minOf(oldestMs ?: line.wallUtcMs, line.wallUtcMs)
            newestMs = maxOf(newestMs ?: line.wallUtcMs, line.wallUtcMs)
        }
        count += lines.size
    }
}

/** 本次準備的匯出檔內容；[preview] 就是重新解析同一份位元組會得到的結果。 */
private class DoctorVerifiedExport(
    val snapshot: DoctorExportSnapshot,
    val sha256: ByteArray,
    val preview: DoctorExportPreview,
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

private fun utf8(text: String): ByteBuffer = ByteBuffer.wrap(text.toByteArray())

private fun ZipOutputStream.putFixedEntry(name: String, parts: List<ByteBuffer>) {
    val entry = ZipEntry(name)
    entry.time = 0L
    entry.method = ZipEntry.STORED
    entry.size = parts.sumOf { it.remaining().toLong() }
    entry.compressedSize = entry.size
    entry.crc = CRC32().apply { parts.forEach { update(it.duplicate()) } }.value
    putNextEntry(entry)
    parts.forEach { write(it.array(), it.position(), it.remaining()) }
    closeEntry()
}

private fun crc32(bytes: ByteArray): Long = CRC32().apply { update(bytes) }.value

private const val DIGEST = "SHA-256"

private fun sha256(path: Path): ByteArray {
    val digest = MessageDigest.getInstance(DIGEST)
    val buffer = ByteArray(64 * 1024)
    DigestInputStream(Files.newInputStream(path), digest).use { while (it.read(buffer) >= 0) Unit }
    return digest.digest()
}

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
    val scan = DoctorLines.read(readStored(EVENTS_ENTRY) ?: return null)
    val oldest = scan.lines.minOfOrNull { it.wallUtcMs }
    val newest = scan.lines.maxOfOrNull { it.wallUtcMs }
    val expected = mapOf(
        "epoch" to snapshot.epoch,
        "createdAtMs" to snapshot.createdAtMs,
        "expiresAtMs" to snapshot.expiresAtMs,
        "recordCount" to scan.lines.size.toLong(),
        "oldestRetainedMs" to (oldest ?: 0L),
        "newestRetainedMs" to (newest ?: 0L),
    )
    if (scan.failure != null || scan.lines.any { it.epoch != snapshot.epoch } || mark["epoch"] != snapshot.epoch ||
        !manifest.entries.containsAll(expected.entries)) return null
    val window = exportWindow(mark.number("selectedIssueTimeMs"), mark.number("beforeMs"), mark.number("afterMs"))
    return DoctorExportPreview(snapshot.epoch, scan.lines.size, window.first, window.last, oldest, newest,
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

private fun DoctorEventRecord.sequenceGap(): Long =
    saturatingAdd(dropCount ?: 0L, if (gapFromSequence != null) 1L else 0L)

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

fun FileChannel.writeDurably(bytes: ByteArray) = use { writeFully(bytes) }

private fun FileChannel.writeFully(bytes: ByteArray) {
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
