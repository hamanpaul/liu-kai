package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*

internal typealias DoctorRuntimeStatus = DoctorStoreState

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

    /** [pumpOneBatch] 還會處理的事件數。 */
    val queued: Long
        get() = if (collectionFailed) 0L else ring.depth

    /** 返回時，接受的事件都已落盤。 */
    fun pumpOneBatch(limit: Int = DEFAULT_BATCH_SIZE): Int {
        if (collectionFailed) return 0
        val batch = ArrayList<DoctorEventRecord>()
        while (batch.size < limit && ring.poll { batch += it.toEventRecord(producerId, sessionId) }) Unit
        if (batch.isEmpty()) return 0
        val result = store.appendAll(batch)
        result.sizes.forEach { metrics.recordWritten(it.toLong()) }
        if (result.failure != null) {
            observedFailure = result.failure
            collectionFailed = true
            producer.close()
            // 第一筆被拒絕的事件只算遺失；之後的和佇列裡剩下的一樣，還要註記序號缺口。
            val refused = batch.drop(result.sizes.size).map { it.scope == DoctorInputScope.ORDINARY }
            producer.recordDiscarded(refused.count { it }.toLong(), refused.size > 1, resetEpoch = false)
            discardQueued()
        }
        refreshState()
        return result.sizes.size + if (collectionFailed) 1 else 0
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
        if (prepared?.report == true) fail(EXPORT_EXISTS)
        val mark = lastMark ?: fail(INVALID_REQUEST)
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
        if (verified != prepared || operationId <= 0L) fail(INVALID_SNAPSHOT)
        val window = prepared.preview.windowStartMs..prepared.preview.windowEndMs
        store.anyRecord(prepared.handle.epoch, operationId, window) { event ->
            event.producerId == producerId && event.sessionId == sessionId &&
                event.scope == DoctorInputScope.ORDINARY && event.eventCode == DoctorEventCode.EDIT_APPLIED &&
                event.phase == DoctorEventPhase.COMMIT && !event.handled
        }.orRefuse()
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

    private fun prepareReport(mark: () -> DoctorIssueMark) = doctorResult {
        if (prepared != null) fail(EXPORT_EXISTS)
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
            fail(EXPORT_EXPIRED)
        }
        val failure = target.write(snapshot.archive) { input, output ->
            output.use {
                input.copyTo(it)
                it.flush()
            }
        }
        if (failure != null) {
            if (failure != INVALID_REQUEST) observedFailure = failure
            fail(failure)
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
        if (handle.epoch != store.status().epoch) fail(EPOCH_MISMATCH)
        return prepared?.takeIf { it.handle == handle && it.report == report } ?: fail(INVALID_SNAPSHOT)
    }

    private fun invalidatePrepared() {
        val owned = prepared ?: return
        store.cancelExport(owned.snapshot)
        prepared = null
        refreshState()
    }

    private fun refreshState(refreshRetention: Boolean = false) {
        val retentionFailure = if (refreshRetention) store.refreshRetention().failure else null
        val status = store.status()
        val collecting = status.collecting && !collectionFailed
        val interrupted = collectionFailed || status.pendingClear || status.failure == EPOCH_COMMIT_FAILED ||
            (status.enabled && !collecting)
        val failure = retentionFailure ?: observedFailure ?: status.failure
        state = status.copy(collecting = collecting, interrupted = interrupted, failure = failure)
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
