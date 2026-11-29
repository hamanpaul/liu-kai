package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorBuildMetadata
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreLimits
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.IOException
import java.nio.file.AccessDeniedException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.Path
import java.security.SecureRandom

internal enum class DoctorLocalReportSource { MANUAL_SAVE, STORE, COLLECTION, COMMIT }

internal data class DoctorLocalReportCause(
    val source: DoctorLocalReportSource,
    val failure: DoctorStoreFailure?,
    val errorAtMs: Long,
    val epoch: Long,
    val operationId: Long? = null,
)

internal enum class DoctorLocalReportOperation { PREPARE, HANDOFF, PIN, LOCAL_SAVE, DISCARD }

internal data class DoctorLocalReportResult(
    val operation: DoctorLocalReportOperation,
    val failure: DoctorStoreFailure? = null,
)

internal data class DoctorLocalReportDraft(
    val draftId: Long,
    val sourcePrepared: DoctorPreparedExport?,
    val reportOwned: Boolean,
    val summaryText: String,
    val artifactInfo: DoctorReportArtifactInfo?,
    val pendingOperation: DoctorLocalReportOperation?,
    val lastResult: DoctorLocalReportResult?,
    val cleanupOnly: Boolean = false,
)

internal data class DoctorManualSaveSnapshot(val handle: DoctorExportHandle, val result: DoctorUiResult?)

internal data class DoctorLocalReportHandoff(val draftId: Long, val prepared: DoctorPreparedExport) {
    fun replay(currentDraftId: Long?): DoctorReportResult? =
        if (draftId == currentDraftId) DoctorReportResult(DoctorReportOperation.HANDOFF, prepared = prepared) else null
}

/** Mutations run only on the existing controller writer queue; snapshots are immutable. */
internal class DoctorLocalReportSession(
    private val writer: DoctorWriterCore,
    private val reportDirectory: Path,
    private val build: DoctorBuildMetadata,
    private val androidVersion: String,
) {
    @Volatile private var current: DoctorLocalReportDraft? = null
    private var nextId = SecureRandom().nextLong().ushr(1).coerceAtLeast(1L)
    private var runtimeCause: DoctorLocalReportCause? = null
    private var draftEpoch: Long? = null

    fun snapshot(): DoctorLocalReportDraft? = current

    fun offerManualFailure(
        handle: DoctorExportHandle,
        failure: DoctorStoreFailure,
        errorAtMs: Long,
    ): DoctorStoreResult<DoctorLocalReportDraft> {
        if (failure != DoctorStoreFailure.IO_ERROR && failure != DoctorStoreFailure.PERMISSION_DENIED) {
            return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        }
        val available = availableSlot()
        if (available is DoctorStoreResult.Error) return available
        val prepared = when (val result = writer.validateManualExport(handle)) {
            is DoctorStoreResult.Ok -> result.value
            is DoctorStoreResult.Error -> return result
        }
        val cause = DoctorLocalReportCause(DoctorLocalReportSource.MANUAL_SAVE, failure, errorAtMs, handle.epoch)
        val summary = causeSummary(cause) + previewSummary(prepared)
        if (!draftSummaryFits(summary)) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        draftEpoch = handle.epoch
        return publish(DoctorLocalReportDraft(newId(), prepared, false, summary, null, null, null))
    }

    fun beginRuntime(cause: DoctorLocalReportCause): DoctorStoreResult<DoctorLocalReportDraft> {
        if (cause.source == DoctorLocalReportSource.MANUAL_SAVE || cause.errorAtMs < 0L ||
            (cause.source == DoctorLocalReportSource.COMMIT && (cause.operationId == null || cause.operationId <= 0L ||
                cause.failure !in setOf(null, DoctorStoreFailure.IO_ERROR, DoctorStoreFailure.PERMISSION_DENIED))) ||
            (cause.source != DoctorLocalReportSource.COMMIT && !isRuntimeFailure(cause.failure))) {
            return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        }
        val available = availableSlot()
        if (available is DoctorStoreResult.Error) return available
        if (writer.hasPreparedExport()) return DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS)
        if (cause.epoch != writer.state().epoch) return DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH)
        val summary = causeSummary(cause)
        if (!draftSummaryFits(summary)) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        runtimeCause = cause
        draftEpoch = cause.epoch
        return publish(DoctorLocalReportDraft(newId(), null, true, summary, null, DoctorLocalReportOperation.PREPARE, null))
    }

    fun finishRuntimePreparation(
        draftId: Long,
        result: DoctorStoreResult<DoctorPreparedExport>,
    ): DoctorStoreResult<DoctorLocalReportDraft> {
        val draft = requireDraft(draftId) ?: return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
        if (draft.pendingOperation != DoctorLocalReportOperation.PREPARE) {
            return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        }
        if (result is DoctorStoreResult.Error) return failed(draft, DoctorLocalReportOperation.PREPARE, result.reason)
        val prepared = (result as DoctorStoreResult.Ok<DoctorPreparedExport>).value
        val cause = runtimeCause ?: return failed(draft, DoctorLocalReportOperation.PREPARE, DoctorStoreFailure.INVALID_SNAPSHOT)
        val verified = writer.validateReportExport(prepared.handle)
        var reason = when {
            verified is DoctorStoreResult.Error -> verified.reason
            prepared.handle.epoch != cause.epoch -> DoctorStoreFailure.EPOCH_MISMATCH
            (verified as DoctorStoreResult.Ok<DoctorPreparedExport>).value != prepared || prepared.preview.recordCount <= 0 ->
                DoctorStoreFailure.INVALID_SNAPSHOT
            else -> null
        }
        if (reason == null && cause.source == DoctorLocalReportSource.COMMIT) {
            val related = cause.operationId?.let { writer.hasFailedCommit(prepared, it) }
                ?: DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
            reason = when (related) {
                is DoctorStoreResult.Error -> related.reason
                is DoctorStoreResult.Ok -> if (related.value) null else DoctorStoreFailure.INVALID_SNAPSHOT
            }
        }
        val summary = draft.summaryText + previewSummary(prepared)
        if (reason == null && !draftSummaryFits(summary)) reason = DoctorStoreFailure.INVALID_REQUEST
        if (reason != null) {
            val cleanup = writer.cancelReportExport(prepared.handle)
            val retained = if (cleanup is DoctorStoreResult.Error) prepared else null
            return failed(draft.copy(sourcePrepared = retained, cleanupOnly = retained != null),
                DoctorLocalReportOperation.PREPARE, reason)
        }
        return publish(draft.copy(sourcePrepared = prepared, summaryText = summary, pendingOperation = null,
            lastResult = DoctorLocalReportResult(DoctorLocalReportOperation.PREPARE)))
    }

    fun pin(draftId: Long): DoctorStoreResult<DoctorLocalReportDraft> {
        var draft = requireDraft(draftId) ?: return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
        if (draft.cleanupOnly) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
        if (saved(draft) || draft.pendingOperation != null) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        draft.lastResult?.let { result ->
            if (result.operation == DoctorLocalReportOperation.PREPARE && result.failure != null) {
                return DoctorStoreResult.Error(result.failure)
            }
        }
        if (draftEpoch != writer.state().epoch) return failed(draft, DoctorLocalReportOperation.PIN, DoctorStoreFailure.EPOCH_MISMATCH)
        draft.artifactInfo?.let { info ->
            return when (val result = DoctorReportArtifactTarget.inspect(reportDirectory, info.sha256)) {
                is DoctorStoreResult.Error -> failed(draft, DoctorLocalReportOperation.PIN, result.reason)
                is DoctorStoreResult.Ok -> if (result.value == info) DoctorStoreResult.Ok(draft)
                    else failed(draft, DoctorLocalReportOperation.PIN, DoctorStoreFailure.INVALID_SNAPSHOT)
            }
        }
        var prepared = draft.sourcePrepared ?: return failed(draft, DoctorLocalReportOperation.PIN, DoctorStoreFailure.INVALID_SNAPSHOT)
        if (!draft.reportOwned) {
            current = draft.copy(pendingOperation = DoctorLocalReportOperation.HANDOFF)
            prepared = when (val result = writer.handoffManualExportToReport(prepared.handle)) {
                is DoctorStoreResult.Ok -> result.value
                is DoctorStoreResult.Error -> return failed(draft, DoctorLocalReportOperation.HANDOFF, result.reason)
            }
            draft = draft.copy(sourcePrepared = prepared, reportOwned = true)
        }
        current = draft.copy(pendingOperation = DoctorLocalReportOperation.PIN)
        val target = DoctorReportArtifactTarget(reportDirectory)
        val result = writer.saveReportExport(prepared.handle, target)
        val info = target.committedInfo
        if (info == null) {
            return failed(draft, DoctorLocalReportOperation.PIN,
                (result as? DoctorStoreResult.Error)?.reason ?: DoctorStoreFailure.INVALID_SNAPSHOT)
        }
        when (val inspected = DoctorReportArtifactTarget.inspect(reportDirectory, info.sha256)) {
            is DoctorStoreResult.Error -> return failed(draft, DoctorLocalReportOperation.PIN, inspected.reason)
            is DoctorStoreResult.Ok -> if (inspected.value != info) {
                return failed(draft, DoctorLocalReportOperation.PIN, DoctorStoreFailure.INVALID_SNAPSHOT)
            }
        }
        draft = draft.copy(artifactInfo = info, sourcePrepared = if (result is DoctorStoreResult.Ok) null else prepared)
        val summary = draft.summaryText + artifactSummary(info)
        if (!summaryFits(summary)) return failed(draft, DoctorLocalReportOperation.PIN, DoctorStoreFailure.INVALID_REQUEST)
        return publish(draft.copy(summaryText = summary, pendingOperation = null,
            lastResult = DoctorLocalReportResult(DoctorLocalReportOperation.PIN, (result as? DoctorStoreResult.Error)?.reason)))
    }

    fun save(draftId: Long, target: DoctorExportTarget): DoctorStoreResult<DoctorLocalReportDraft> {
        val draft = requireDraft(draftId) ?: return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
        if (draft.cleanupOnly) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
        if (saved(draft)) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
        if (draft.pendingOperation != null) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        if (draftEpoch != writer.state().epoch) return failed(draft, DoctorLocalReportOperation.LOCAL_SAVE, DoctorStoreFailure.EPOCH_MISMATCH)
        val info = draft.artifactInfo ?: return failed(draft, DoctorLocalReportOperation.LOCAL_SAVE, DoctorStoreFailure.INVALID_SNAPSHOT)
        current = draft.copy(pendingOperation = DoctorLocalReportOperation.LOCAL_SAVE)
        when (val result = DoctorLocalReportArchive.save(reportDirectory, info, draft.summaryText, target)) {
            is DoctorStoreResult.Error -> return failed(draft, DoctorLocalReportOperation.LOCAL_SAVE, result.reason)
            is DoctorStoreResult.Ok -> Unit
        }
        // The package is already saved. Cleanup failure must not turn it into a retryable copy.
        val cleanup = cleanupOwned(draft)
        return publish(draft.copy(sourcePrepared = if (cleanup is DoctorStoreResult.Ok) null else draft.sourcePrepared,
            pendingOperation = null, lastResult = DoctorLocalReportResult(DoctorLocalReportOperation.LOCAL_SAVE)))
    }

    fun discard(draftId: Long): DoctorStoreResult<Unit> {
        val draft = current
        if (draft == null) {
            if (draftId != 0L) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
            return fileResult { ownedFiles { Files.delete(it) } }
        }
        if (draft.draftId != draftId) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
        if (draft.pendingOperation != null) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        current = draft.copy(pendingOperation = DoctorLocalReportOperation.DISCARD)
        val result = cleanupOwned(draft)
        if (result is DoctorStoreResult.Error) {
            failed(draft, DoctorLocalReportOperation.DISCARD, result.reason)
            return result
        }
        current = null
        runtimeCause = null
        draftEpoch = null
        return DoctorStoreResult.Ok(Unit)
    }

    private fun availableSlot(): DoctorStoreResult<Unit> {
        val draft = current
        if (draft != null) {
            if (!saved(draft)) return DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS)
            val cleanup = cleanupOwned(draft)
            if (cleanup is DoctorStoreResult.Error) return cleanup
            current = null
        }
        var exists = false
        val inspected = fileResult { ownedFiles { exists = true } }
        return if (inspected is DoctorStoreResult.Error) inspected
            else if (exists) DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS)
            else DoctorStoreResult.Ok(Unit)
    }

    private fun cleanupOwned(draft: DoctorLocalReportDraft): DoctorStoreResult<Unit> {
        if (draft.reportOwned && draft.sourcePrepared != null) {
            val result = writer.cancelReportExport(draft.sourcePrepared.handle)
            if (result is DoctorStoreResult.Error && result.reason !in setOf(
                    DoctorStoreFailure.INVALID_SNAPSHOT, DoctorStoreFailure.EPOCH_MISMATCH, DoctorStoreFailure.EXPORT_EXPIRED,
                )) return result
        }
        return fileResult {
            if (Files.exists(reportDirectory, LinkOption.NOFOLLOW_LINKS) &&
                !Files.isDirectory(reportDirectory, LinkOption.NOFOLLOW_LINKS)) throw IOException("Invalid report directory")
            draft.artifactInfo?.let { Files.deleteIfExists(reportDirectory.resolve(it.fileName)) }
        }
    }

    private fun ownedFiles(action: (Path) -> Unit) {
        if (!Files.exists(reportDirectory, LinkOption.NOFOLLOW_LINKS)) return
        if (!Files.isDirectory(reportDirectory, LinkOption.NOFOLLOW_LINKS)) throw IOException("Invalid report directory")
        Files.list(reportDirectory).use { paths ->
            val iterator = paths.iterator()
            while (iterator.hasNext()) {
                val path = iterator.next()
                if (OWNED_FILE.matches(path.fileName.toString())) {
                    if (Files.isDirectory(path, LinkOption.NOFOLLOW_LINKS)) throw IOException("Invalid report file")
                    action(path)
                }
            }
        }
    }

    private fun fileResult(action: () -> Unit): DoctorStoreResult<Unit> = try {
        action()
        DoctorStoreResult.Ok(Unit)
    } catch (_: AccessDeniedException) {
        DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED)
    } catch (_: SecurityException) {
        DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED)
    } catch (_: IOException) {
        DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR)
    } catch (_: RuntimeException) {
        DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR)
    }

    private fun requireDraft(id: Long): DoctorLocalReportDraft? = current?.takeIf { it.draftId == id }

    private fun publish(draft: DoctorLocalReportDraft): DoctorStoreResult<DoctorLocalReportDraft> {
        current = draft
        return DoctorStoreResult.Ok(draft)
    }

    private fun failed(draft: DoctorLocalReportDraft, operation: DoctorLocalReportOperation,
        reason: DoctorStoreFailure): DoctorStoreResult.Error {
        current = draft.copy(pendingOperation = null, lastResult = DoctorLocalReportResult(operation, reason))
        return DoctorStoreResult.Error(reason)
    }

    private fun saved(draft: DoctorLocalReportDraft): Boolean =
        draft.lastResult == DoctorLocalReportResult(DoctorLocalReportOperation.LOCAL_SAVE)

    private fun newId(): Long {
        nextId = if (nextId == Long.MAX_VALUE) 1L else nextId + 1L
        return nextId
    }

    private fun causeSummary(cause: DoctorLocalReportCause): String {
        val text = when (cause.source) {
            DoctorLocalReportSource.MANUAL_SAVE -> "儲存診斷失敗"
            DoctorLocalReportSource.STORE -> "診斷儲存發生錯誤"
            DoctorLocalReportSource.COLLECTION -> "診斷收集中斷"
            DoctorLocalReportSource.COMMIT -> "提交文字失敗"
        }
        return "本機錯誤回報\n$text\n原因：${cause.failure?.name ?: "COMMIT_REJECTED"}\n" +
            "問題時間：${cause.errorAtMs}\nEpoch：${cause.epoch}\n" +
            (cause.operationId?.let { "操作：$it\n" } ?: "") +
            "版本：${build.version}\nBuild：${build.sourceCommit}\nAndroid $androidVersion\n"
    }

    private fun previewSummary(prepared: DoctorPreparedExport): String = with(prepared.preview) {
        "\n固定選窗：$windowStartMs..$windowEndMs\n已收集紀錄：$recordCount\n" +
            "保留範圍：$oldestRetainedMs..$newestRetainedMs\n序號缺漏：$sequenceGap\n忽略行數：$ignoredLines\n" +
            "完整原 ZIP 僅包含此固定選窗內已收集資料，未補收未來資料。\n"
    }

    private fun summaryFits(text: String): Boolean = text.length <= MAX_SUMMARY_BYTES &&
        text.toByteArray(Charsets.UTF_8).size <= MAX_SUMMARY_BYTES

    private fun draftSummaryFits(text: String): Boolean = text.length <= MAX_SUMMARY_BYTES &&
        text.toByteArray(Charsets.UTF_8).size <= MAX_SUMMARY_BYTES - RESERVED_ARTIFACT_BYTES

    companion object {
        private const val MAX_SUMMARY_BYTES = 16_384
        private val RESERVED_ARTIFACT_BYTES = artifactSummary(DoctorReportArtifactInfo(
            "doctor-report-${"0".repeat(64)}.zip", DoctorStoreLimits.DEFAULT.maxExportBytes, "0".repeat(64),
        )).toByteArray(Charsets.UTF_8).size
        private val OWNED_FILE = Regex("doctor-report-[0-9a-f]{64}\\.zip|\\.doctor-report-[A-Za-z0-9_-]+\\.tmp")

        private fun artifactSummary(info: DoctorReportArtifactInfo): String =
            "\n輸出內容：summary.txt + doctor/${info.fileName}\n" +
                "原始 ZIP：${info.fileName}\n大小：${info.byteCount} bytes\nSHA-256：${info.sha256}\n"

        fun isRuntimeFailure(failure: DoctorStoreFailure?): Boolean = failure in setOf(
            DoctorStoreFailure.IO_ERROR, DoctorStoreFailure.PERMISSION_DENIED, DoctorStoreFailure.DISK_FULL,
            DoctorStoreFailure.RECORD_LIMIT, DoctorStoreFailure.TOTAL_LIMIT, DoctorStoreFailure.EXPORT_LIMIT,
            DoctorStoreFailure.INVALID_SCHEMA, DoctorStoreFailure.INVALID_SNAPSHOT, DoctorStoreFailure.TORN_TAIL,
        )
    }
}
