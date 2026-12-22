package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*

internal data class DoctorRuntimeStatus(
    val enabled: Boolean = false,
    val collecting: Boolean = false,
    val interrupted: Boolean = false,
    val pendingClear: Boolean = false,
    val epoch: Long = 0L,
    val failure: DoctorStoreFailure? = null,
    val rawBytes: Long = 0L,
    val tempBytes: Long = 0L,
    val sequenceGap: Long = 0L,
    val ignoredLines: Long = 0L,
    val oldestRetainedMs: Long? = null,
    val newestRetainedMs: Long? = null,
    val dropped: Long = 0L,
)

internal data class DoctorExportHandle(val token: Long, val epoch: Long, val expiresAtMs: Long)

internal data class DoctorPreparedExport(val handle: DoctorExportHandle, val preview: DoctorExportPreview)

internal class DoctorWriterCore(
    private val store: DoctorStore,
    private val ring: DoctorSpscRing,
    private val producer: DoctorInputProducer,
    private val metrics: DoctorInstrumentation,
    private val producerId: Long,
    private val sessionId: Long,
    private val timezoneOffsetMinutes: Int,
    private val build: DoctorBuildMetadata,
) {
    private var state = DoctorRuntimeStatus()
    private var lastMark: DoctorIssueMark? = null
    private var prepared: OwnedExport? = null
    private var nextHandle = 0L
    private var observedFailure = store.cancelPendingExports().failure
    private var collectionFailed = false

    init {
        refresh()
    }

    fun state(): DoctorRuntimeStatus = state

    fun enable(): DoctorStoreResult<Unit> = applyControl(store.enable())

    fun disable(): DoctorStoreResult<Unit> {
        producer.close()
        discardQueued()
        return applyControl(store.disable())
    }

    fun clear(): DoctorStoreResult<Unit> {
        producer.close()
        invalidatePrepared()
        discardQueued()
        lastMark = null
        return applyControl(store.clear(), refreshRetention = true)
    }

    fun pumpOneBatch(limit: Int = DEFAULT_BATCH_SIZE): Int {
        var processed = 0
        while (processed < limit && !collectionFailed && ring.poll(::append)) processed += 1
        if (processed > 0) {
            if (collectionFailed) discardQueued()
            refreshState()
        }
        return processed
    }

    /** 佇列中的事件不再寫入；下一筆一般事件會註記遺失與序號缺口。 */
    fun discardQueued(): Int {
        var count = 0
        var ordinary = 0L
        ring.discard {
            count += 1
            if (it.scope == DoctorInputScope.ORDINARY) ordinary += 1L
        }
        producer.recordDiscarded(ordinary, count > 0, resetEpoch = false)
        return count
    }

    fun markIssue(
        selectedIssueTimeMs: Long,
        window: DoctorExportWindow = DoctorExportWindow.DEFAULT,
    ): DoctorStoreResult<DoctorIssueMark> = doctorResult {
        store.markIssue(selectedIssueTimeMs, window).orRefuse().also { lastMark = it }
    }

    fun prepareExport(): DoctorStoreResult<DoctorPreparedExport> = doctorResult {
        if (prepared?.report == true) throw DoctorRefusal(EXPORT_EXISTS)
        val mark = lastMark ?: throw DoctorRefusal(INVALID_REQUEST)
        invalidatePrepared()
        prepare(mark, report = false)
    }

    fun prepareReportExport(mark: DoctorIssueMark): DoctorStoreResult<DoctorPreparedExport> = prepareReport { mark }

    fun prepareReportExport(
        selectedIssueTimeMs: Long,
        window: DoctorExportWindow,
    ): DoctorStoreResult<DoctorPreparedExport> =
        prepareReport { store.markIssue(selectedIssueTimeMs, window).orRefuse() }

    fun hasPreparedExport(): Boolean = prepared != null

    fun validateManualExport(handle: DoctorExportHandle): DoctorStoreResult<DoctorPreparedExport> =
        doctorResult { preview(owned(handle, report = false)) }

    fun validateReportExport(handle: DoctorExportHandle): DoctorStoreResult<DoctorPreparedExport> =
        doctorResult { preview(owned(handle, report = true)) }

    fun hasFailedCommit(prepared: DoctorPreparedExport, operationId: Long): DoctorStoreResult<Boolean> = doctorResult {
        val verified = validateReportExport(prepared.handle).orRefuse()
        if (verified != prepared || operationId <= 0L) throw DoctorRefusal(INVALID_SNAPSHOT)
        store.readRecords(prepared.handle.epoch).orRefuse().any { event ->
            event.producerId == producerId && event.sessionId == sessionId && event.operationId == operationId &&
                event.wallUtcMs in prepared.preview.windowStartMs..prepared.preview.windowEndMs &&
                event.scope == DoctorInputScope.ORDINARY && event.eventCode == DoctorEventCode.EDIT_APPLIED &&
                event.phase == DoctorEventPhase.COMMIT && !event.handled
        }
    }

    fun handoffManualExportToReport(handle: DoctorExportHandle): DoctorStoreResult<DoctorPreparedExport> =
        doctorResult {
            val owned = owned(handle, report = false)
            preview(owned).also { prepared = owned.copy(report = true) }
        }

    fun saveReportExport(handle: DoctorExportHandle, target: DoctorExportTarget): DoctorStoreResult<Unit> =
        save(handle, target, report = true)

    fun saveExport(handle: DoctorExportHandle, target: DoctorExportTarget): DoctorStoreResult<Unit> =
        save(handle, target, report = false)

    fun cancelReportExport(handle: DoctorExportHandle): DoctorStoreResult<Unit> = cancel(handle, report = true)

    fun cancelExport(handle: DoctorExportHandle): DoctorStoreResult<Unit> = cancel(handle, report = false)

    fun refresh() {
        refreshState(refreshRetention = true)
        syncProducer()
    }

    private fun applyControl(
        result: DoctorStoreResult<Unit>,
        refreshRetention: Boolean = false,
    ): DoctorStoreResult<Unit> {
        if (result.failure == null) {
            collectionFailed = false
            observedFailure = null
        }
        refreshState(refreshRetention)
        syncProducer(result.failure == null)
        return result
    }

    private fun syncProducer(allowed: Boolean = true) {
        if (allowed && state.collecting) {
            producer.activate(state.epoch, producerId, sessionId, timezoneOffsetMinutes)
        } else {
            producer.close()
        }
    }

    private fun append(slot: DoctorQueueSlot) {
        val event = slot.toEventRecord(producerId, sessionId)
        val encoded = DoctorEventCodec.encodeLine(build, event)
        val failure = store.append(event).failure
        if (failure == null) {
            // 儲存成功代表同一份編碼已被接受；多出的一個位元組是換行。
            metrics.recordWritten((encoded as DoctorEventEncode.Accepted).line.toByteArray().size + 1L)
            return
        }
        if (event.scope == DoctorInputScope.ORDINARY) metrics.recordDrop()
        observedFailure = failure
        collectionFailed = true
        producer.close()
    }

    private fun prepareReport(mark: () -> DoctorIssueMark) = doctorResult {
        if (prepared != null) throw DoctorRefusal(EXPORT_EXISTS)
        prepare(mark(), report = true)
    }

    private fun prepare(mark: DoctorIssueMark, report: Boolean): DoctorPreparedExport {
        val snapshot = store.prepareExport(mark).orRefuse()
        nextHandle += 1L
        val owned = OwnedExport(DoctorExportHandle(nextHandle, snapshot.epoch, snapshot.expiresAtMs), snapshot, report)
        prepared = owned
        val result = doctorResult { preview(owned) }
        if (result.failure == null) refreshState() else invalidatePrepared()
        return result.orRefuse()
    }

    private fun preview(owned: OwnedExport): DoctorPreparedExport {
        val preview = store.previewExport(owned.snapshot)
        if (preview.failure != null) refreshState()
        return DoctorPreparedExport(owned.handle, preview.orRefuse())
    }

    private fun save(handle: DoctorExportHandle, target: DoctorExportTarget, report: Boolean) = doctorResult {
        val snapshot = owned(handle, report).snapshot
        if (store.previewExport(snapshot).failure != null) {
            invalidatePrepared()
            throw DoctorRefusal(EXPORT_EXPIRED)
        }
        val failure = target.write(snapshot.archive) { input, output ->
            output.use {
                input.copyTo(it)
                it.flush()
            }
        }
        if (failure != null) {
            if (failure != INVALID_REQUEST) observedFailure = failure
            throw DoctorRefusal(failure)
        }
        store.cancelExport(snapshot).orRefuse()
        prepared = null
        refreshState()
    }

    private fun cancel(handle: DoctorExportHandle, report: Boolean) = doctorResult {
        val result = store.cancelExport(owned(handle, report).snapshot)
        if (result.failure == null) prepared = null
        refreshState()
        result.orRefuse()
    }

    private fun owned(handle: DoctorExportHandle, report: Boolean): OwnedExport {
        if (handle.epoch != store.status().epoch) throw DoctorRefusal(EPOCH_MISMATCH)
        return prepared?.takeIf { it.handle == handle && it.report == report } ?: throw DoctorRefusal(INVALID_SNAPSHOT)
    }

    private fun invalidatePrepared() {
        val owned = prepared ?: return
        store.cancelExport(owned.snapshot)
        prepared = null
        refreshState()
    }

    private fun refreshState(refreshRetention: Boolean = false) {
        val retentionFailure = if (refreshRetention) store.readRecords().failure else null
        val status = store.status()
        val collecting = status.collecting && !collectionFailed
        val interrupted = collectionFailed || status.pendingClear || status.failure == EPOCH_COMMIT_FAILED ||
            (status.enabled && !collecting)
        state = DoctorRuntimeStatus(
            status.enabled, collecting, interrupted, status.pendingClear, status.epoch,
            retentionFailure ?: observedFailure ?: status.failure,
            status.rawBytes, status.tempBytes, status.sequenceGap, status.ignoredLines,
            status.oldestRetainedMs, status.newestRetainedMs,
        )
        if (collecting) observedFailure = null
    }

    private data class OwnedExport(
        val handle: DoctorExportHandle,
        val snapshot: DoctorExportSnapshot,
        val report: Boolean,
    )

    companion object {
        private const val DEFAULT_BATCH_SIZE = 32
    }
}
