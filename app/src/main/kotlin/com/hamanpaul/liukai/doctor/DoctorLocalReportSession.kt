package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*
import com.hamanpaul.liukai.doctor.DoctorLocalReportOperation.*
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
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
    val artifactInfo: DoctorReportArtifactInfo? = null,
    val pendingOperation: DoctorLocalReportOperation? = null,
    val lastResult: DoctorLocalReportResult? = null,
    val cleanupOnly: Boolean = false,
) {
    val saved: Boolean
        get() = lastResult == DoctorLocalReportResult(LOCAL_SAVE)
}

internal data class DoctorManualSaveSnapshot(val handle: DoctorExportHandle, val result: DoctorUiResult?)

internal data class DoctorLocalReportHandoff(val draftId: Long, val prepared: DoctorPreparedExport) {
    fun replay(currentDraftId: Long?): DoctorReportResult? =
        if (draftId == currentDraftId) DoctorReportResult(DoctorReportOperation.HANDOFF, prepared) else null
}

/** Mutations run only on the existing controller writer queue; snapshots are immutable. */
internal class DoctorLocalReportSession(
    private val writer: DoctorWriterCore,
    private val reportDirectory: Path,
    private val build: DoctorBuildMetadata,
    private val androidVersion: String,
) {
    @Volatile private var current: DoctorLocalReportDraft? = null
    private var nextId = SecureRandom().nextLong().ushr(1)
    private var draftEpoch = 0L
    private var failedCommitId: Long? = null

    fun snapshot(): DoctorLocalReportDraft? = current

    fun offerManualFailure(
        handle: DoctorExportHandle,
        failure: DoctorStoreFailure,
        errorAtMs: Long,
    ): DoctorStoreResult<DoctorLocalReportDraft> = doctorResult {
        if (failure !in SAVE_FAILURES) throw DoctorRefusal(INVALID_REQUEST)
        freeSlot()
        val prepared = writer.validateManualExport(handle).orRefuse()
        val cause = DoctorLocalReportCause(DoctorLocalReportSource.MANUAL_SAVE, failure, errorAtMs, handle.epoch)
        open(cause, prepared, causeSummary(cause) + previewSummary(prepared))
    }

    fun beginRuntime(cause: DoctorLocalReportCause): DoctorStoreResult<DoctorLocalReportDraft> = doctorResult {
        val valid = when (cause.source) {
            DoctorLocalReportSource.MANUAL_SAVE -> false
            DoctorLocalReportSource.COMMIT ->
                cause.operationId != null && cause.operationId > 0L && cause.failure in SAVE_FAILURES + null
            else -> isRuntimeFailure(cause.failure)
        }
        if (!valid || cause.errorAtMs < 0L) throw DoctorRefusal(INVALID_REQUEST)
        freeSlot()
        if (writer.hasPreparedExport()) throw DoctorRefusal(EXPORT_EXISTS)
        if (cause.epoch != writer.state().epoch) throw DoctorRefusal(EPOCH_MISMATCH)
        failedCommitId = cause.operationId.takeIf { cause.source == DoctorLocalReportSource.COMMIT }
        open(cause, null, causeSummary(cause))
    }

    fun finishRuntimePreparation(
        draftId: Long,
        result: DoctorStoreResult<DoctorPreparedExport>,
    ): DoctorStoreResult<DoctorLocalReportDraft> = doctorResult {
        requireDraft(draftId, PREPARE)
        step(PREPARE) {
            val prepared = result.orRefuse()
            val verified = doctorResult { verifyPrepared(prepared) }
            if (verified.failure != null && writer.cancelReportExport(prepared.handle).failure != null) {
                update { copy(sourcePrepared = prepared, cleanupOnly = true) }
            }
            verified.orRefuse()
            finish()
        }
    }

    fun pin(draftId: Long): DoctorStoreResult<DoctorLocalReportDraft> = doctorResult {
        val draft = requireDraft(draftId)
        if (draft.cleanupOnly) throw DoctorRefusal(INVALID_SNAPSHOT)
        if (draft.saved) throw DoctorRefusal(INVALID_REQUEST)
        draft.lastResult?.takeIf { it.operation == PREPARE }?.failure?.let { throw DoctorRefusal(it) }
        step(PIN) {
            requireDraftEpoch()
            if (draft.artifactInfo != null) {
                verifyArtifact(draft.artifactInfo)
                return@step update { draft }
            }
            val prepared = draft.sourcePrepared ?: throw DoctorRefusal(INVALID_SNAPSHOT)
            if (!draft.reportOwned) {
                update { copy(pendingOperation = HANDOFF) }
                writer.handoffManualExportToReport(prepared.handle).orRefuse()
                update { copy(reportOwned = true, pendingOperation = PIN) }
            }
            val target = DoctorReportArtifactTarget(reportDirectory)
            val failure = writer.saveReportExport(prepared.handle, target).failure
            val info = target.committedInfo ?: throw DoctorRefusal(failure ?: INVALID_SNAPSHOT)
            verifyArtifact(info)
            update { copy(artifactInfo = info, sourcePrepared = prepared.takeIf { failure != null }) }
            update { copy(summaryText = bounded(summaryText + artifactSummary(info), 0)) }
            finish(failure)
        }
    }

    fun save(draftId: Long, target: DoctorExportTarget): DoctorStoreResult<DoctorLocalReportDraft> = doctorResult {
        val draft = requireDraft(draftId)
        if (draft.cleanupOnly || draft.saved) throw DoctorRefusal(INVALID_SNAPSHOT)
        step(LOCAL_SAVE) {
            requireDraftEpoch()
            val info = draft.artifactInfo ?: throw DoctorRefusal(INVALID_SNAPSHOT)
            DoctorLocalReportArchive.save(reportDirectory, info, draft.summaryText, target).orRefuse()
            // The package is already saved. Cleanup failure must not turn it into a retryable copy.
            if (cleanupOwned(draft).failure == null) update { copy(sourcePrepared = null) }
            finish()
        }
    }

    fun discard(draftId: Long): DoctorStoreResult<Unit> = doctorResult {
        if (current == null && draftId == 0L) return@doctorResult ownedFiles().forEach(Files::delete)
        val draft = requireDraft(draftId)
        step(DISCARD) { cleanupOwned(draft).orRefuse() }
        current = null
    }

    private fun freeSlot() {
        current?.let {
            if (!it.saved) throw DoctorRefusal(EXPORT_EXISTS)
            cleanupOwned(it).orRefuse()
            current = null
        }
        if (ownedFiles().isNotEmpty()) throw DoctorRefusal(EXPORT_EXISTS)
    }

    private fun open(
        cause: DoctorLocalReportCause,
        prepared: DoctorPreparedExport?,
        summary: String,
    ): DoctorLocalReportDraft {
        bounded(summary)
        draftEpoch = cause.epoch
        nextId = (nextId + 1L).coerceAtLeast(1L)
        val pending = if (prepared == null) PREPARE else null
        return DoctorLocalReportDraft(nextId, prepared, prepared == null, summary, null, pending).also { current = it }
    }

    private fun verifyPrepared(prepared: DoctorPreparedExport) {
        val verified = writer.validateReportExport(prepared.handle).orRefuse()
        if (prepared.handle.epoch != draftEpoch) throw DoctorRefusal(EPOCH_MISMATCH)
        if (verified != prepared || prepared.preview.recordCount <= 0) throw DoctorRefusal(INVALID_SNAPSHOT)
        failedCommitId?.let {
            if (!writer.hasFailedCommit(prepared, it).orRefuse()) throw DoctorRefusal(INVALID_SNAPSHOT)
        }
        update { copy(sourcePrepared = prepared, summaryText = bounded(summaryText + previewSummary(prepared))) }
    }

    private fun verifyArtifact(info: DoctorReportArtifactInfo) {
        val inspected = DoctorReportArtifactTarget.inspect(reportDirectory, info.sha256).orRefuse()
        if (inspected != info) throw DoctorRefusal(INVALID_SNAPSHOT)
    }

    private fun cleanupOwned(draft: DoctorLocalReportDraft): DoctorStoreResult<Unit> = doctorResult {
        if (draft.reportOwned && draft.sourcePrepared != null) {
            val failure = writer.cancelReportExport(draft.sourcePrepared.handle).failure
            if (failure !in GONE_FAILURES) throw DoctorRefusal(failure!!)
        }
        if (directoryExists()) draft.artifactInfo?.let { Files.deleteIfExists(reportDirectory.resolve(it.fileName)) }
    }

    private fun ownedFiles(): List<Path> {
        if (!directoryExists()) return emptyList()
        val files = Files.newDirectoryStream(reportDirectory).use { paths ->
            paths.filter { OWNED_FILE.matches(it.fileName.toString()) }
        }
        if (files.any { Files.isDirectory(it, NOFOLLOW_LINKS) }) throw IOException("Invalid report file")
        return files
    }

    private fun directoryExists(): Boolean {
        val exists = Files.exists(reportDirectory, NOFOLLOW_LINKS)
        if (exists && !Files.isDirectory(reportDirectory, NOFOLLOW_LINKS)) throw IOException("Invalid report directory")
        return exists
    }

    private fun requireDraft(id: Long, pending: DoctorLocalReportOperation? = null): DoctorLocalReportDraft {
        val draft = current?.takeIf { it.draftId == id } ?: throw DoctorRefusal(INVALID_SNAPSHOT)
        if (draft.pendingOperation != pending) throw DoctorRefusal(INVALID_REQUEST)
        return draft
    }

    private fun requireDraftEpoch() {
        if (draftEpoch != writer.state().epoch) throw DoctorRefusal(EPOCH_MISMATCH)
    }

    /** 失敗時記在當下進行中的步驟名下，畫面據此決定能否重試。 */
    private fun <T> step(operation: DoctorLocalReportOperation, action: () -> T): T {
        update { copy(pendingOperation = operation) }
        val result = doctorResult(action = action)
        result.failure?.let(::finish)
        return result.orRefuse()
    }

    private fun finish(failure: DoctorStoreFailure? = null) = update {
        copy(pendingOperation = null, lastResult = DoctorLocalReportResult(pendingOperation!!, failure))
    }

    private fun update(change: DoctorLocalReportDraft.() -> DoctorLocalReportDraft): DoctorLocalReportDraft =
        current!!.change().also { current = it }

    private fun bounded(text: String, reserved: Int = RESERVED_ARTIFACT_BYTES): String {
        val limit = DoctorLocalReportArchive.MAX_SUMMARY_BYTES - reserved
        if (text.toByteArray().size > limit) throw DoctorRefusal(INVALID_REQUEST)
        return text
    }

    private fun causeSummary(cause: DoctorLocalReportCause): String {
        val text = when (cause.source) {
            DoctorLocalReportSource.MANUAL_SAVE -> "儲存診斷失敗"
            DoctorLocalReportSource.STORE -> "診斷儲存發生錯誤"
            DoctorLocalReportSource.COLLECTION -> "診斷收集中斷"
            DoctorLocalReportSource.COMMIT -> "提交文字失敗"
        }
        val reason = cause.failure?.name ?: "COMMIT_REJECTED"
        val operation = cause.operationId?.let { "操作：$it\n" } ?: ""
        return "本機錯誤回報\n$text\n原因：$reason\n問題時間：${cause.errorAtMs}\nEpoch：${cause.epoch}\n$operation" +
            "版本：${build.version}\nBuild：${build.sourceCommit}\nAndroid $androidVersion\n"
    }

    private fun previewSummary(prepared: DoctorPreparedExport): String = with(prepared.preview) {
        "\n固定選窗：$windowStartMs..$windowEndMs\n已收集紀錄：$recordCount\n" +
            "保留範圍：$oldestRetainedMs..$newestRetainedMs\n序號缺漏：$sequenceGap\n忽略行數：$ignoredLines\n" +
            "完整原 ZIP 僅包含此固定選窗內已收集資料，未補收未來資料。\n"
    }

    companion object {
        val SAVE_FAILURES = setOf(IO_ERROR, PERMISSION_DENIED)
        private val GONE_FAILURES = setOf(null, INVALID_SNAPSHOT, EPOCH_MISMATCH, EXPORT_EXPIRED)
        private val RUNTIME_FAILURES = setOf(
            IO_ERROR, PERMISSION_DENIED, DISK_FULL, RECORD_LIMIT, TOTAL_LIMIT, EXPORT_LIMIT, INVALID_SCHEMA,
            INVALID_SNAPSHOT, TORN_TAIL,
        )
        private val RESERVED_ARTIFACT_BYTES = artifactSummary(
            DoctorReportArtifactTarget.info("0".repeat(64), DoctorStoreLimits.DEFAULT.maxExportBytes),
        ).toByteArray().size
        private val OWNED_FILE = Regex("doctor-report-[0-9a-f]{64}\\.zip|\\.doctor-report-[A-Za-z0-9_-]+\\.tmp")

        private fun artifactSummary(info: DoctorReportArtifactInfo): String =
            "\n輸出內容：summary.txt + doctor/${info.fileName}\n" +
                "原始 ZIP：${info.fileName}\n大小：${info.byteCount} bytes\nSHA-256：${info.sha256}\n"

        fun isRuntimeFailure(failure: DoctorStoreFailure?): Boolean = failure in RUNTIME_FAILURES
    }
}
