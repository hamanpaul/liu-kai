package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorBuildMetadata
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEventCode
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorEventPhase
import com.hamanpaul.liukai.core.doctor.DoctorEventRecord
import com.hamanpaul.liukai.core.doctor.DoctorExportWindow
import com.hamanpaul.liukai.core.doctor.DoctorInputScope
import com.hamanpaul.liukai.core.doctor.DoctorResultCode
import com.hamanpaul.liukai.core.doctor.DoctorStore
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.ByteArrayOutputStream
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.attribute.PosixFilePermission
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class DoctorLocalReportSessionAdditionalTest {
    @Test
    fun `failed commit correlation requires this writer producer and session as well as epoch operation and window`() {
        for ((producer, session, expected) in listOf(Triple(9L, 102L, false), Triple(101L, 9L, false), Triple(101L, 102L, true))) {
            withFixture { f ->
                f.appendFailedCommit(producer, session)
                val prepared = f.writer.prepareReportExport(f.writer.markIssue(f.clock.wall).ok()).ok()

                assertEquals(DoctorStoreResult.Ok(expected), f.writer.hasFailedCommit(prepared, OPERATION))
                assertEquals(DoctorStoreResult.Ok(false), f.writer.hasFailedCommit(prepared, OPERATION + 1))
            }
        }
    }

    @Test
    fun `manual summary reserves the artifact metadata before accepting a near limit prefix`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        f.writer.markIssue(f.clock.wall).ok()
        val prepared = f.writer.prepareExport().ok()
        val baseline = f.session(DoctorBuildMetadata("v", "1234567"))
            .offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
        val prefixBytes = baseline.summaryText.toByteArray(Charsets.UTF_8).size
        val version = "v".repeat(16_384 - prefixBytes + 1)
        val bounded = f.session(DoctorBuildMetadata(version, "1234567"))

        assertEquals(
            DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
            bounded.offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall),
        )
        assertNull(bounded.snapshot())
        assertFalse(Files.exists(f.reports))
        assertEquals(DoctorStoreResult.Ok(prepared), f.writer.validateManualExport(prepared.handle))
    }

    @Test
    fun `cached exact handoff replays only for its still active draft and is unavailable after clear or discard`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        f.writer.markIssue(f.clock.wall).ok()
        val prepared = f.writer.prepareExport().ok()
        val handoff = DoctorLocalReportHandoff(42L, prepared)

        assertEquals(DoctorReportResult(DoctorReportOperation.HANDOFF, prepared = prepared), handoff.replay(42L))
        assertNull(handoff.replay(43L))
        assertNull(handoff.replay(null))
    }

    @Test
    fun `expired runtime preparation releases its exact report handle so later manual and runtime work can continue`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        val session = f.session(f.build)
        val cause = DoctorLocalReportCause(DoctorLocalReportSource.COLLECTION, DoctorStoreFailure.IO_ERROR,
            f.clock.wall, f.writer.state().epoch)
        val draft = session.beginRuntime(cause).ok()
        val prepared = f.writer.prepareReportExport(f.writer.markIssue(f.clock.wall).ok()).ok()
        f.clock.wall = prepared.handle.expiresAtMs

        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXPIRED),
            session.finishRuntimePreparation(draft.draftId, DoctorStoreResult.Ok(prepared)))
        assertEquals(DoctorStoreResult.Ok(Unit), session.discard(draft.draftId))
        assertFalse(f.writer.hasPreparedExport(), "discard must release even an expired runtime REPORT handle")
        f.writer.markIssue(f.clock.wall).ok()
        val manual = f.writer.prepareExport().ok()
        assertEquals(DoctorStoreResult.Ok(Unit), f.writer.cancelExport(manual.handle))
        assertTrue(session.beginRuntime(cause.copy(errorAtMs = f.clock.wall)) is DoctorStoreResult.Ok)
    }

    @Test
    fun `failed validation retains cleanup ownership when exact report cleanup fails and cannot pin that unverified preview`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        val session = f.session(f.build)
        val draft = session.beginRuntime(DoctorLocalReportCause(DoctorLocalReportSource.COLLECTION,
            DoctorStoreFailure.IO_ERROR, f.clock.wall, f.writer.state().epoch)).ok()
        val prepared = f.writer.prepareReportExport(f.writer.markIssue(f.clock.wall).ok()).ok()
        val source = Files.list(f.root.resolve("doctor/temp")).use { it.iterator().asSequence().single() }
        val original = Files.readAllBytes(source)
        Files.delete(source)
        Files.createDirectory(source)
        val obstruction = Files.write(source.resolve("synthetic-obstruction"), byteArrayOf(1))

        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
            session.finishRuntimePreparation(draft.draftId, DoctorStoreResult.Ok(prepared)))
        val failed = assertNotNull(session.snapshot())
        assertEquals(prepared, failed.sourcePrepared, "cleanup failure must retain the exact owned H")
        assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.PREPARE, DoctorStoreFailure.INVALID_SNAPSHOT), failed.lastResult)
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.pin(draft.draftId))
        assertTrue(f.writer.hasPreparedExport(), "unverified preview must not enter the pin writer path")
        assertFalse(Files.exists(f.reports))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), session.discard(draft.draftId))
        assertEquals(prepared.handle, session.snapshot()?.sourcePrepared?.handle)
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.pin(draft.draftId))
        assertTrue(f.writer.hasPreparedExport(), "failed discard must not make its cleanup-only H pinnable")
        assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.DISCARD, DoctorStoreFailure.IO_ERROR),
            session.snapshot()?.lastResult)
        Files.delete(obstruction)
        Files.delete(source)
        Files.write(source, original)
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.pin(draft.draftId))
        assertTrue(f.writer.hasPreparedExport(), "restored readable bytes must remain cleanup-only until explicit discard")
        assertFalse(Files.exists(f.reports))
        var targetTouched = false
        val target = object : DoctorExportTarget {
            override fun validate(): Boolean { targetTouched = true; return true }
            override fun open(): java.io.OutputStream? { targetTouched = true; return null }
            override fun discard() { targetTouched = true }
        }
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.save(draft.draftId, target))
        assertFalse(targetTouched)
        assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.DISCARD, DoctorStoreFailure.IO_ERROR),
            session.snapshot()?.lastResult)
        assertEquals(DoctorStoreResult.Ok(Unit), session.discard(draft.draftId))
        assertFalse(f.writer.hasPreparedExport())
        assertNull(session.snapshot())
    }

    @Test
    fun `runtime requests reject invalid causes stale epochs and commands outside their preparation phase`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        val records = f.records()
        val session = f.session(f.build)
        val cause = f.cause()
        val invalid = listOf(
            cause.copy(source = DoctorLocalReportSource.MANUAL_SAVE),
            cause.copy(errorAtMs = -1L),
            cause.copy(source = DoctorLocalReportSource.COMMIT, operationId = null),
            cause.copy(source = DoctorLocalReportSource.COMMIT, operationId = 0L),
            cause.copy(source = DoctorLocalReportSource.COMMIT, operationId = -1L),
            cause.copy(source = DoctorLocalReportSource.COMMIT, operationId = OPERATION,
                failure = DoctorStoreFailure.PRIVACY_REJECTED),
            cause.copy(source = DoctorLocalReportSource.STORE, failure = DoctorStoreFailure.INVALID_REQUEST),
        )
        invalid.forEach {
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), session.beginRuntime(it))
            assertNull(session.snapshot())
            assertFalse(f.writer.hasPreparedExport())
        }
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH),
            session.beginRuntime(cause.copy(epoch = cause.epoch + 1L)))
        assertNull(session.snapshot())
        val oversized = f.session(DoctorBuildMetadata("v".repeat(16_385), "1234567"))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), oversized.beginRuntime(cause))
        assertNull(oversized.snapshot())

        val pending = session.beginRuntime(cause).ok()
        val untouched = MemoryTarget()
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.pin(pending.draftId + 1L))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), session.pin(pending.draftId))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), session.save(pending.draftId, untouched))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), session.discard(pending.draftId))
        assertEquals(0, untouched.touches)
        assertEquals(pending, session.snapshot())
        val prepared = f.writer.prepareReportExport(f.writer.markIssue(f.clock.wall).ok()).ok()
        val ready = session.finishRuntimePreparation(pending.draftId, DoctorStoreResult.Ok(prepared)).ok()
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
            session.finishRuntimePreparation(ready.draftId, DoctorStoreResult.Ok(prepared)))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS),
            session.offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.discard(ready.draftId + 1L))
        assertEquals(ready, session.snapshot())
        assertTrue(f.writer.hasPreparedExport())
        assertEquals(DoctorStoreResult.Ok(Unit), session.discard(ready.draftId))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.discard(ready.draftId))
        assertEquals(records, f.records())
    }

    @Test
    fun `runtime preparation rejects empty unrelated or oversized previews and releases only its exact report handle`() {
        for (rejection in listOf("empty", "unrelated", "summary")) {
            withFixture { f ->
                if (rejection != "empty") f.appendFailedCommit(101L, 102L)
                val records = f.records()
                val cause = if (rejection == "unrelated") {
                    f.cause().copy(source = DoctorLocalReportSource.COMMIT, failure = null, operationId = OPERATION + 1L)
                } else f.cause()
                var session = f.session(f.build)
                var draft = session.beginRuntime(cause).ok()
                if (rejection == "summary") {
                    // Find the public runtime-prefix boundary without depending on private suffix formatting.
                    var low = 1
                    var high = 16_384
                    while (low <= high) {
                        val length = (low + high) / 2
                        val candidate = f.session(DoctorBuildMetadata("v".repeat(length), "1234567"))
                        when (val offered = candidate.beginRuntime(cause)) {
                            is DoctorStoreResult.Ok -> {
                                session = candidate
                                draft = offered.value
                                low = length + 1
                            }
                            is DoctorStoreResult.Error -> {
                                assertEquals(DoctorStoreFailure.INVALID_REQUEST, offered.reason)
                                high = length - 1
                            }
                        }
                    }
                    assertTrue(draft.summaryText.toByteArray(Charsets.UTF_8).size <= 16_384)
                }
                val prepared = f.writer.prepareReportExport(
                    f.writer.markIssue(f.clock.wall, DoctorExportWindow(300_000L, 0L)).ok(),
                ).ok()
                assertEquals(rejection == "empty", prepared.preview.recordCount == 0)
                val reason = if (rejection == "summary") DoctorStoreFailure.INVALID_REQUEST else DoctorStoreFailure.INVALID_SNAPSHOT
                assertEquals(DoctorStoreResult.Error(reason),
                    session.finishRuntimePreparation(draft.draftId, DoctorStoreResult.Ok(prepared)), rejection)
                assertFalse(f.writer.hasPreparedExport(), rejection)
                assertNull(session.snapshot()?.sourcePrepared)
                assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.PREPARE, reason), session.snapshot()?.lastResult)
                assertEquals(DoctorStoreResult.Error(reason), session.pin(draft.draftId))
                assertFalse(Files.exists(f.reports))
                assertEquals(records, f.records())
                assertEquals(DoctorStoreResult.Ok(Unit), session.discard(draft.draftId))
            }
        }
    }

    @Test
    fun `completed sessions allow a new exact source while stale sources and real report IO faults remain visible`() {
        withFixture { f ->
            f.appendFailedCommit(101L, 102L)
            val records = f.records()
            val session = f.session(f.build)
            val first = session.offerManualFailure(f.manual().handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            session.pin(first.draftId).ok()
            session.save(first.draftId, MemoryTarget()).ok()
            val next = f.manual()
            val replacement = session.offerManualFailure(next.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            assertTrue(first.draftId != replacement.draftId)
            assertEquals(next, replacement.sourcePrepared)
            assertEquals(DoctorStoreResult.Ok(next), f.writer.validateManualExport(next.handle))
            assertEquals(records, f.records())
        }
        withFixture { f ->
            f.appendFailedCommit(101L, 102L)
            val session = f.session(f.build)
            val prepared = f.manual()
            val draft = session.offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            f.clock.wall = prepared.handle.expiresAtMs
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXPIRED), session.pin(draft.draftId))
            assertEquals(prepared.handle, session.snapshot()?.sourcePrepared?.handle)
            assertFalse(assertNotNull(session.snapshot()).reportOwned)
            assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.HANDOFF, DoctorStoreFailure.EXPORT_EXPIRED),
                session.snapshot()?.lastResult)
            assertEquals(DoctorStoreResult.Ok(Unit), session.discard(draft.draftId))
            assertEquals(DoctorStoreResult.Ok(Unit), f.writer.cancelExport(prepared.handle))
        }
        withFixture { f ->
            f.appendFailedCommit(101L, 102L)
            val records = f.records()
            val session = f.session(f.build)
            val offered = session.offerManualFailure(f.manual().handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            val pinned = session.pin(offered.draftId).ok()
            Files.delete(f.reports.resolve(assertNotNull(pinned.artifactInfo).fileName))
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.pin(pinned.draftId))
            assertEquals(records, f.records())
            assertEquals(DoctorStoreResult.Ok(Unit), session.discard(pinned.draftId))
        }
        for (directoryInsteadOfFile in listOf(false, true)) {
            withFixture { f ->
                if (directoryInsteadOfFile) {
                    Files.createDirectory(f.reports)
                    Files.createDirectory(f.reports.resolve("doctor-report-${"0".repeat(64)}.zip"))
                } else Files.write(f.reports, byteArrayOf(1))
                val session = f.session(f.build)
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), session.beginRuntime(f.cause()))
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), session.discard(0L))
                assertNull(session.snapshot())
                assertFalse(f.writer.hasPreparedExport())
            }
        }
        withFixture { f ->
            Files.createDirectory(f.reports)
            val permissions = Files.getPosixFilePermissions(f.reports)
            val session = f.session(f.build)
            try {
                Files.setPosixFilePermissions(f.reports, emptySet())
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED), session.beginRuntime(f.cause()))
                assertNull(session.snapshot())
                assertFalse(f.writer.hasPreparedExport())
            } finally {
                Files.setPosixFilePermissions(f.reports, permissions)
            }
        }
    }

    @Test
    fun `pinned reports reject changed epochs and saved packages retain ACK while real cleanup permission can be retried`() {
        withFixture { f ->
            f.appendFailedCommit(101L, 102L)
            val session = f.session(f.build)
            val offered = session.offerManualFailure(f.manual().handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            val pinned = session.pin(offered.draftId).ok()
            val source = f.reports.resolve(assertNotNull(pinned.artifactInfo).fileName)
            val original = Files.readAllBytes(source)
            assertEquals(DoctorStoreResult.Ok(Unit), f.writer.clear())
            val untouched = MemoryTarget()

            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH), session.pin(pinned.draftId))
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH), session.save(pinned.draftId, untouched))
            assertEquals(0, untouched.touches)
            assertTrue(original.contentEquals(Files.readAllBytes(source)))
            assertTrue(f.records().isEmpty())
            assertEquals(DoctorStoreResult.Ok(Unit), session.discard(pinned.draftId))
        }
        withFixture { f ->
            f.appendFailedCommit(101L, 102L)
            val records = f.records()
            val session = f.session(f.build)
            val offered = session.offerManualFailure(f.manual().handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            val pinned = session.pin(offered.draftId).ok()
            val info = assertNotNull(pinned.artifactInfo)
            val source = f.reports.resolve(info.fileName)
            val original = Files.readAllBytes(source)
            val permissions = Files.getPosixFilePermissions(f.reports)
            val noWrite = permissions - setOf(PosixFilePermission.OWNER_WRITE, PosixFilePermission.GROUP_WRITE,
                PosixFilePermission.OTHERS_WRITE)
            val bytes = ByteArrayOutputStream()
            var acknowledgements = 0
            val target = object : DoctorExportTarget {
                override fun validate() = true
                override fun open(): java.io.OutputStream = bytes
                override fun complete() {
                    Files.setPosixFilePermissions(f.reports, noWrite)
                    acknowledgements++
                }
                override fun discard() = Unit
            }
            var saved: DoctorLocalReportDraft? = null
            var nextPrepared: DoctorPreparedExport? = null
            try {
                val completed = session.save(pinned.draftId, target).ok()
                saved = completed
                assertEquals(1, acknowledgements)
                assertTrue(bytes.size() > 0)
                assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.LOCAL_SAVE), completed.lastResult)
                assertEquals(info, completed.artifactInfo)
                assertTrue(completed.reportOwned)
                assertEquals(completed, session.snapshot())
                assertTrue(original.contentEquals(Files.readAllBytes(source)))
                val next = f.manual()
                nextPrepared = next
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED),
                    session.offerManualFailure(next.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall))
                assertEquals(completed, session.snapshot())
                assertEquals(DoctorStoreResult.Ok(next), f.writer.validateManualExport(next.handle))
                assertEquals(records, f.records())
            } finally {
                Files.setPosixFilePermissions(f.reports, permissions)
            }
            val next = assertNotNull(nextPrepared)
            val replacement = session.offerManualFailure(next.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            assertTrue(replacement.draftId != assertNotNull(saved).draftId)
            assertEquals(next, replacement.sourcePrepared)
            assertFalse(Files.exists(source))
            assertEquals(DoctorStoreResult.Ok(next), f.writer.validateManualExport(next.handle))
            assertEquals(records, f.records())
            assertEquals(DoctorStoreResult.Ok(Unit), session.discard(replacement.draftId))
            assertEquals(DoctorStoreResult.Ok(Unit), f.writer.cancelExport(next.handle))
        }
    }

    @Test
    fun `save before pin and pin after save are refused and leave the draft usable`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        val session = f.session(f.build)
        val draft = session.offerManualFailure(f.manual().handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
        val early = MemoryTarget()

        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.save(draft.draftId, early))
        assertEquals(0, early.touches, "nothing may reach the destination before the report is pinned")

        val pinned = session.pin(draft.draftId).ok()
        val saved = session.save(pinned.draftId, MemoryTarget()).ok()
        assertTrue(saved.saved)
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), session.pin(saved.draftId))
        assertEquals(saved, session.snapshot())
    }

    @Test
    fun `every report source introduces itself with its own reason in the summary`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        val summaries = DoctorLocalReportSource.entries.associateWith { source ->
            val session = f.session(f.build)
            val commit = source == DoctorLocalReportSource.COMMIT
            val draft = if (source == DoctorLocalReportSource.MANUAL_SAVE) {
                session.offerManualFailure(f.manual().handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
            } else {
                f.writer.cancelExport(f.manual().handle).ok()
                session.beginRuntime(DoctorLocalReportCause(source, DoctorStoreFailure.IO_ERROR.takeIf { !commit },
                    f.clock.wall, f.writer.state().epoch, OPERATION.takeIf { commit })).ok()
            }
            draft.summaryText
        }

        assertEquals(summaries.size, summaries.keys.map { it.description }.distinct().size)
        for ((source, summary) in summaries) {
            val commit = source == DoctorLocalReportSource.COMMIT
            assertTrue(source.description in summary)
            assertTrue((if (commit) "原因：COMMIT_REJECTED\n" else "原因：IO_ERROR\n") in summary)
            assertEquals(commit, "操作：$OPERATION\n" in summary)
        }
    }

    @Test
    fun `a draft whose preparation failed stays unpinnable after a failed discard replaced its last result`() = withFixture { f ->
        val session = f.session(f.build)
        val draft = session.beginRuntime(f.cause()).ok()
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_LIMIT),
            session.finishRuntimePreparation(draft.draftId, DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_LIMIT)))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_LIMIT), session.pin(draft.draftId))
        Files.write(f.reports, byteArrayOf(1))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), session.discard(draft.draftId))
        assertEquals(DoctorLocalReportOperation.DISCARD, session.snapshot()?.lastResult?.operation)

        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), session.pin(draft.draftId))

        assertNull(assertNotNull(session.snapshot()).artifactInfo)
        Files.delete(f.reports)
        assertEquals(DoctorStoreResult.Ok(Unit), session.discard(draft.draftId))
    }

    @Test
    fun `a pinned report survives a failed source cleanup and saving it later releases that source`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        val session = f.session(f.build)
        val manual = f.manual()
        val draft = session.offerManualFailure(manual.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
        val exports = f.root.resolve("doctor/temp")
        val permissions = Files.getPosixFilePermissions(exports)
        val pinned = try {
            Files.setPosixFilePermissions(exports, permissions - setOf(PosixFilePermission.OWNER_WRITE,
                PosixFilePermission.GROUP_WRITE, PosixFilePermission.OTHERS_WRITE))
            session.pin(draft.draftId).ok()
        } finally {
            Files.setPosixFilePermissions(exports, permissions)
        }

        assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.PIN, DoctorStoreFailure.PERMISSION_DENIED),
            pinned.lastResult)
        assertTrue(Files.isRegularFile(f.reports.resolve(assertNotNull(pinned.artifactInfo).fileName)))
        assertEquals(manual, pinned.sourcePrepared, "the undeleted source must keep its owner")
        assertTrue(f.writer.hasPreparedExport())
        val saved = session.save(pinned.draftId, MemoryTarget()).ok()
        assertTrue(saved.saved)
        assertNull(saved.sourcePrepared)
        assertFalse(f.writer.hasPreparedExport())
    }

    @Test
    fun `runtime preparation rejects a preview that differs from the one the writer owns`() = withFixture { f ->
        f.appendFailedCommit(101L, 102L)
        val session = f.session(f.build)
        val draft = session.beginRuntime(f.cause()).ok()
        val prepared = f.writer.prepareReportExport(f.writer.markIssue(f.clock.wall).ok()).ok()
        val altered = prepared.copy(preview = prepared.preview.copy(recordCount = prepared.preview.recordCount + 1))

        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
            session.finishRuntimePreparation(draft.draftId, DoctorStoreResult.Ok(altered)))
        assertNull(assertNotNull(session.snapshot()).sourcePrepared)
        assertFalse(f.writer.hasPreparedExport(), "the rejected snapshot must be released")
    }

    @Test
    fun `runtime preparation from after a clear cannot be attached to the older draft`() = withFixture { f ->
        val session = f.session(f.build)
        val draft = session.beginRuntime(f.cause()).ok()
        f.writer.clear().ok()
        f.writer.enable().ok()
        f.appendFailedCommit(101L, 102L)
        val prepared = f.writer.prepareReportExport(f.writer.markIssue(f.clock.wall).ok()).ok()

        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH),
            session.finishRuntimePreparation(draft.draftId, DoctorStoreResult.Ok(prepared)))
        assertFalse(f.writer.hasPreparedExport())
    }

    @Test
    fun `security refusals are reported as permission denied rather than a generic IO error`() {
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED),
            doctorResult<Unit> { throw SecurityException("synthetic") })
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR),
            doctorResult<Unit> { throw IllegalStateException("synthetic") })
    }

    private class Fixture(val root: Path) {
        val reports: Path = root.resolve("reports")
        val build = DoctorBuildMetadata("0.0.0-test", "1234567")
        val clock = MutableClock()
        private val store = DoctorStore.open(root.resolve("doctor"), build, clock)
        private val ring = DoctorSpscRing(8)
        private val metrics = DoctorInstrumentation()
        private val producer = DoctorInputProducer(ring, metrics, clock, Thread.currentThread().id) {}
        val writer = DoctorWriterCore(store, ring, producer, metrics, 101L, 102L, 0, build)

        init { writer.enable().ok() }

        fun appendFailedCommit(producerId: Long, sessionId: Long) {
            store.append(DoctorEventRecord(
                producerId, sessionId, writer.state().epoch, OPERATION, 1L, 1_000_000L, clock.wall, 0,
                DoctorEventCode.EDIT_APPLIED, DoctorCallbackSource.DISPATCH, DoctorInputScope.ORDINARY,
                DoctorEventMode.LIU, DoctorEventPhase.COMMIT, true, false, DoctorResultCode.REJECTED, 10L,
            )).ok()
        }

        fun session(metadata: DoctorBuildMetadata) = DoctorLocalReportSession(writer, reports, metadata, "30-test")
        fun records() = store.readRecords().ok()
        fun cause() = DoctorLocalReportCause(DoctorLocalReportSource.COLLECTION, DoctorStoreFailure.IO_ERROR,
            clock.wall, writer.state().epoch)
        fun manual(): DoctorPreparedExport {
            writer.markIssue(clock.wall).ok()
            return writer.prepareExport().ok()
        }
    }

    private class MemoryTarget : DoctorExportTarget {
        private val bytes = ByteArrayOutputStream()
        var touches = 0
            private set
        override fun validate(): Boolean { touches++; return true }
        override fun open(): java.io.OutputStream { touches++; return bytes }
        override fun complete() { touches++ }
        override fun discard() { touches++ }
    }

    private class MutableClock : DoctorClock {
        var wall = 1_700_000_000_000L
        override fun wallUtcMs(): Long = wall
        override fun monotonicNs(): Long = 1_000_000L
    }

    companion object {
        private const val OPERATION = 7L

        private fun withFixture(block: (Fixture) -> Unit) {
            val root = Files.createTempDirectory("doctor-local-report-additional")
            try { block(Fixture(root)) } finally { root.toFile().deleteRecursively() }
        }

        private fun <T> DoctorStoreResult<T>.ok(): T {
            assertTrue(this is DoctorStoreResult.Ok, "expected Ok, received $this")
            return (this as DoctorStoreResult.Ok<T>).value
        }
    }
}
