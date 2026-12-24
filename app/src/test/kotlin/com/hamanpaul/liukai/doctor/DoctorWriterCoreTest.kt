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
import com.hamanpaul.liukai.core.doctor.DoctorIoFaults
import com.hamanpaul.liukai.core.doctor.DoctorIoOperation
import com.hamanpaul.liukai.core.doctor.DoctorIssueMark
import com.hamanpaul.liukai.core.doctor.DoctorResultCode
import com.hamanpaul.liukai.core.doctor.DoctorStore
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreLimits
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.attribute.PosixFilePermission
import java.security.MessageDigest
import java.util.zip.ZipInputStream
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

class DoctorWriterCoreTest {
    @Test
    fun `write failure stops the batch and remains visibly interrupted until explicit retry`() {
        var failurePending = true
        withFixture(faults = object : DoctorIoFaults {
            override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? =
                if (operation == DoctorIoOperation.APPEND_RECORD && failurePending) {
                    failurePending = false
                    DoctorStoreFailure.IO_ERROR
                } else null
        }) { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.enqueueTouch()

            assertEquals(1, fixture.writer.pumpOneBatch())
            assertEquals(0L, fixture.ring.depth)
            assertTrue(fixture.writer.state().enabled)
            assertFalse(fixture.writer.state().collecting)
            assertTrue(fixture.writer.state().interrupted)
            assertFalse(fixture.producer.isCollecting)
            assertTrue(fixture.records().isEmpty())

            fixture.writer.enable().okValue()
            assertTrue(fixture.writer.state().collecting)
            assertFalse(fixture.writer.state().interrupted)
            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())
            assertEquals(1, fixture.records().size)
        }
    }

    @Test
    fun `restricted lifecycle write failures stay non ordinary and recover to persisted ordinary input`() {
        listOf(DoctorInputScope.SENSITIVE, DoctorInputScope.UNKNOWN).forEach { scope ->
            var failurePending = true
            withFixture(faults = object : DoctorIoFaults {
                override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? =
                    if (operation == DoctorIoOperation.APPEND_RECORD && failurePending) {
                        failurePending = false
                        DoctorStoreFailure.IO_ERROR
                    } else {
                        null
                    }
            }) { fixture ->
                fixture.writer.enable().okValue()
                fixture.producer.setInputState(scope, DoctorEventMode.NONE, focus = false)
                assertTrue(fixture.producer.recordLifecycle(
                    com.hamanpaul.liukai.core.doctor.DoctorEventCode.FOCUS,
                ))

                assertEquals(1, fixture.writer.pumpOneBatch())

                val failed = fixture.writer.state()
                assertTrue(failed.enabled)
                assertFalse(failed.collecting)
                assertTrue(failed.interrupted)
                assertFalse(failed.pendingClear)
                assertEquals(DoctorStoreFailure.IO_ERROR, failed.failure)
                assertFalse(fixture.producer.isCollecting)
                assertEquals(0L, fixture.metrics.snapshot().dropped)
                assertEquals(0L, fixture.metrics.snapshot().written)
                assertEquals(0L, fixture.ring.depth)
                assertTrue(fixture.records().isEmpty())

                fixture.producer.setInputState(
                    DoctorInputScope.ORDINARY,
                    DoctorEventMode.LIU,
                    focus = true,
                )
                fixture.writer.enable().okValue()
                assertTrue(fixture.producer.isOrdinaryCollecting)
                assertTrue(fixture.writer.state().collecting)
                assertFalse(fixture.writer.state().interrupted)
                assertEquals(null, fixture.writer.state().failure)

                fixture.enqueueTouch()
                assertEquals(1, fixture.writer.pumpOneBatch())

                val persisted = fixture.records().single()
                assertEquals(DoctorInputScope.ORDINARY, persisted.scope)
                assertEquals(fixture.writer.state().epoch, persisted.epoch)
                assertEquals(0L, fixture.metrics.snapshot().dropped)
                assertEquals(1L, fixture.metrics.snapshot().written)
                assertTrue(fixture.metrics.snapshot().writtenBytes > 0L)
            }
        }
    }

    @Test
    fun `an oversized record closes collection although the store itself would accept more input`() {
        withFixture(limits = DoctorStoreLimits(maxRecordBytes = 1L)) { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()

            assertEquals(1, fixture.writer.pumpOneBatch())

            assertTrue(fixture.store.status().collecting, "a record limit alone does not stop the store")
            val state = fixture.writer.state()
            assertTrue(state.enabled && state.interrupted)
            assertFalse(state.collecting || fixture.producer.isCollecting)
            assertEquals(DoctorStoreFailure.RECORD_LIMIT, state.failure)
            assertTrue(fixture.records().isEmpty())
        }
    }

    @Test
    fun `unreadable export storage interrupts collection before any write fails and enable recovers it`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())
            val exports = fixture.root.resolve("temp")
            Files.deleteIfExists(exports)
            Files.write(exports, byteArrayOf(1))

            fixture.writer.refresh()

            val state = fixture.writer.state()
            assertTrue(state.enabled && state.interrupted)
            assertFalse(state.collecting || state.pendingClear || fixture.producer.isCollecting)
            assertNotNull(state.failure)
            Files.delete(exports)
            fixture.writer.enable().okValue()
            assertTrue(fixture.writer.state().collecting && fixture.producer.isCollecting)
            assertFalse(fixture.writer.state().interrupted)
            assertEquals(1, fixture.records().size)
        }
    }

    @Test
    fun `synthetic default build metadata remains writable`() {
        withFixture(
            build = DoctorBuildMetadata("0.0.0-test", "0000000"),
        ) { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()

            assertEquals(1, fixture.writer.pumpOneBatch())

            assertEquals(1, fixture.records().size)
            assertTrue(fixture.writer.state().collecting)
            assertTrue(fixture.writer.state().rawBytes > 0L)
            assertFalse(fixture.writer.state().interrupted)
        }
    }

    @Test
    fun `export provider failure does not report an interrupted input collector`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val prepared = fixture.writer.prepareExport().okValue()
            val unavailable = object : DoctorExportTarget {
                override fun validate(): Boolean = throw IOException("provider unavailable")
                override fun open(): OutputStream = error("must not open")
                override fun discard() = Unit
            }
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR),
                fixture.writer.saveExport(prepared.handle, unavailable))
            fixture.writer.refresh()
            assertTrue(fixture.writer.state().collecting)
            assertFalse(fixture.writer.state().interrupted)
            assertTrue(fixture.producer.isCollecting)
        }
    }

    @Test
    fun `visible retained range advances when rotation removes the oldest segment`() {
        withFixture { measure ->
            measure.writer.enable()
            measure.enqueueTouch()
            measure.writer.pumpOneBatch()
            val oneRecord = measure.writer.state().rawBytes
            assertTrue(oneRecord > 0)
            val root = Files.createTempDirectory("doctor-app-rotation")
            try {
                val limited = Fixture(root, DoctorIoFaults.NONE, DoctorStoreLimits.DEFAULT.copy(
                    maxRawBytes = oneRecord + 16, maxRecordBytes = oneRecord + 16))
                limited.writer.enable()
                repeat(3) {
                    limited.clock.wall += 1_000
                    limited.enqueueTouch()
                    assertEquals(1, limited.writer.pumpOneBatch())
                }
                val remaining = limited.records()
                assertEquals(1, remaining.size)
                assertEquals(remaining.single().wallUtcMs, limited.writer.state().oldestRetainedMs)
                assertEquals(remaining.single().wallUtcMs, limited.writer.state().newestRetainedMs)
            } finally { root.toFile().deleteRecursively() }
        }
    }

    @Test
    fun `new process writer cancels orphan preview without clearing raw history or consent`() {
        withFixture { fixture ->
            fixture.writer.enable()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            fixture.writer.markIssue(fixture.clock.wall)
            fixture.writer.prepareExport().okValue()
            val history = fixture.records()
            val restarted = Fixture(fixture.root, DoctorIoFaults.NONE)
            assertEquals(0L, restarted.writer.state().tempBytes)
            assertEquals(history, restarted.records())
            assertTrue(restarted.writer.state().enabled)
            restarted.writer.markIssue(restarted.clock.wall)
            assertTrue(restarted.writer.prepareExport() is DoctorStoreResult.Ok)
        }
    }

    @Test
    fun `startup orphan cleanup failure retains evidence and next process retries`() {
        var failCleanup = false
        val faults = object : DoctorIoFaults {
            override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? =
                if (failCleanup && operation == DoctorIoOperation.DELETE_OLD_RECORD) {
                    DoctorStoreFailure.IO_ERROR
                } else {
                    null
                }
        }
        withFixture(faults = faults) { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            fixture.writer.prepareExport().okValue()
            val history = fixture.records()
            assertTrue(fixture.writer.state().tempBytes > 0L)

            failCleanup = true
            val interruptedRestart = Fixture(fixture.root, faults)

            assertEquals(DoctorStoreFailure.IO_ERROR, interruptedRestart.writer.state().failure)
            assertTrue(interruptedRestart.writer.state().tempBytes > 0L)
            assertEquals(history, interruptedRestart.records())

            failCleanup = false
            val recoveredRestart = Fixture(fixture.root, faults)
            assertEquals(null, recoveredRestart.writer.state().failure)
            assertEquals(0L, recoveredRestart.writer.state().tempBytes)
            assertEquals(history, recoveredRestart.records())
        }
    }

    @Test
    fun `provider validation failures do not escape the writer or prevent later input and retry`() {
        for (failure in listOf(IOException("provider gone"), SecurityException("permission revoked"),
            IllegalStateException("provider unavailable"))) {
            withFixture { fixture ->
                fixture.writer.enable()
                fixture.enqueueTouch()
                fixture.writer.pumpOneBatch()
                fixture.writer.markIssue(fixture.clock.wall)
                val prepared = fixture.writer.prepareExport().okValue()
                var opened = false
                var discarded = false
                val target = object : DoctorExportTarget {
                    override fun validate(): Boolean = throw failure
                    override fun open(): OutputStream { opened = true; return ByteArrayOutputStream() }
                    override fun discard() { discarded = true }
                }
                val expected = if (failure is SecurityException) DoctorStoreFailure.PERMISSION_DENIED
                    else DoctorStoreFailure.IO_ERROR
                assertEquals(DoctorStoreResult.Error(expected), fixture.writer.saveExport(prepared.handle, target))
                assertFalse(opened)
                assertTrue(discarded)
                fixture.enqueueTouch()
                assertEquals(1, fixture.writer.pumpOneBatch())
                assertTrue(fixture.writer.saveExport(prepared.handle, RecordingTarget()) is DoctorStoreResult.Ok)
            }
        }
    }

    @Test
    fun `disable discards queued events without deleting history`() {
        withFixture { fixture ->
            fixture.writer.enable()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            val before = fixture.records().size
            fixture.enqueueTouch()

            assertTrue(fixture.writer.disable() is DoctorStoreResult.Ok)

            assertEquals(before, fixture.records().size)
            assertEquals(0L, fixture.ring.depth)
            assertFalse(fixture.producer.isOrdinaryCollecting)
        }
    }

    @Test
    fun `discarded queued touches annotate only the next persisted same epoch record`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            val epoch = fixture.writer.state().epoch
            fixture.enqueueTouch()
            fixture.enqueueTouch()
            assertEquals(2L, fixture.ring.depth)
            assertTrue(fixture.records().isEmpty())

            fixture.writer.disable().okValue()

            assertEquals(0L, fixture.ring.depth)
            assertFalse(fixture.producer.isCollecting)
            assertEquals(2L, fixture.metrics.snapshot().dropped)
            assertTrue(fixture.records().isEmpty())

            fixture.writer.enable().okValue()
            assertEquals(epoch, fixture.writer.state().epoch)
            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())

            val afterDiscard = fixture.records().single()
            assertEquals(epoch, afterDiscard.epoch)
            assertEquals(2L, afterDiscard.sequence)
            assertEquals(1L, afterDiscard.gapFromSequence)
            assertEquals(null, afterDiscard.dropCount)
            assertEquals(2L, fixture.metrics.snapshot().dropped)

            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())

            val persisted = fixture.records()
            assertEquals(listOf(2L, 3L), persisted.map { it.sequence })
            assertEquals(1L, persisted.first().gapFromSequence)
            assertEquals(null, persisted.last().gapFromSequence)
            assertEquals(null, persisted.last().dropCount)
            assertEquals(2L, fixture.metrics.snapshot().written)
            assertEquals(2L, fixture.metrics.snapshot().dropped)
        }
    }

    @Test
    fun `disable preserves retained history and permits a fixed snapshot export`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            val retained = fixture.records()

            fixture.writer.disable().okValue()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val prepared = fixture.writer.prepareExport().okValue()

            assertFalse(fixture.writer.state().enabled)
            assertFalse(fixture.writer.state().collecting)
            assertEquals(retained.size, prepared.preview.recordCount)
            assertEquals(retained, fixture.records())
            assertTrue(fixture.writer.cancelExport(prepared.handle) is DoctorStoreResult.Ok)
        }
    }

    @Test
    fun `zero batch limit leaves the queue and counters unchanged`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            val before = fixture.metrics.snapshot()

            assertEquals(0, fixture.writer.pumpOneBatch(limit = 0))

            assertEquals(1L, fixture.ring.depth)
            assertEquals(before, fixture.metrics.snapshot())
            assertEquals(1, fixture.writer.pumpOneBatch())
            assertEquals(1L, fixture.metrics.snapshot().written)
        }
    }

    @Test
    fun `prepare without a mark is rejected without owned temporary data`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()

            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
                fixture.writer.prepareExport(),
            )
            assertEquals(0L, fixture.writer.state().tempBytes)

            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
                fixture.writer.markIssue(-1L),
            )
            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
                fixture.writer.prepareExport(),
            )
        }
    }

    @Test
    fun `clear consumes the mark and requires a new issue mark for export`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.writer.markIssue(fixture.clock.wall).okValue()

            fixture.writer.clear().okValue()

            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
                fixture.writer.prepareExport(),
            )
            assertEquals(0L, fixture.writer.state().tempBytes)
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            assertTrue(fixture.writer.prepareExport() is DoctorStoreResult.Ok)
        }
    }

    @Test
    fun `validation rejection preserves the owned snapshot for a later save`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val prepared = fixture.writer.prepareExport().okValue()
            var opened = false
            var discarded = false
            val rejected = object : DoctorExportTarget {
                override fun validate(): Boolean = false
                override fun open(): OutputStream {
                    opened = true
                    return ByteArrayOutputStream()
                }

                override fun discard() {
                    discarded = true
                }
            }

            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
                fixture.writer.saveExport(prepared.handle, rejected),
            )
            assertFalse(opened)
            assertTrue(discarded)
            assertTrue(fixture.writer.state().tempBytes > 0L)
            assertTrue(
                fixture.writer.saveExport(prepared.handle, RecordingTarget()) is
                    DoctorStoreResult.Ok,
            )
        }
    }

    @Test
    fun `active previews reject another purpose and report replacement without changing source bytes`() {
        for ((owner, requester) in listOf(
            ExportOwner.MANUAL to ExportOwner.REPORT,
            ExportOwner.REPORT to ExportOwner.MANUAL,
            ExportOwner.REPORT to ExportOwner.REPORT,
        )) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.enqueueTouch()
                fixture.writer.pumpOneBatch()
                fixture.writer.markIssue(fixture.clock.wall).okValue()
                val reportMark = fixture.store.markIssue(
                    fixture.clock.wall - 1_000L,
                    DoctorExportWindow(beforeMs = 100L, afterMs = 50L),
                ).okValue()
                val prepared = fixture.prepare(owner, reportMark).okValue()
                val source = fixture.preparedArchive()
                val sourceBytes = Files.readAllBytes(source)
                val tempBytes = fixture.writer.state().tempBytes
                val history = fixture.records()

                assertEquals(
                    DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS),
                    fixture.prepare(requester, reportMark),
                    "$requester must preserve the active $owner preview",
                )

                assertTrue(sourceBytes.contentEquals(Files.readAllBytes(source)))
                assertEquals(source, fixture.preparedArchive())
                assertEquals(tempBytes, fixture.writer.state().tempBytes)
                assertEquals(history, fixture.records())
                val target = RecordingTarget()
                assertEquals(DoctorStoreResult.Ok(Unit), fixture.save(owner, prepared.handle, target))
                assertTrue(sourceBytes.contentEquals(target.bytes))
                assertEquals(1, target.completed)
                assertFalse(Files.exists(source))
            }
        }
    }

    @Test
    fun `runtime report creation preserves the manual marker and does not invent one`() {
        for (hasManualMark in listOf(false, true)) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.enqueueTouch()
                fixture.writer.pumpOneBatch()
                val manualTime = fixture.clock.wall
                val manualWindow = DoctorExportWindow(beforeMs = 200L, afterMs = 300L)
                if (hasManualMark) fixture.writer.markIssue(manualTime, manualWindow).okValue()
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
                    fixture.writer.prepareReportExport(-1L, DoctorExportWindow.DEFAULT))
                val reportTime = manualTime - 5_000L
                val report = fixture.writer.prepareReportExport(reportTime,
                    DoctorExportWindow(beforeMs = 17L, afterMs = 29L)).okValue()
                assertEquals(reportTime - 17L, report.preview.windowStartMs)
                assertEquals(reportTime + 29L, report.preview.windowEndMs)
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS),
                    fixture.writer.prepareReportExport(manualTime, DoctorExportWindow.DEFAULT))
                assertEquals(report, fixture.writer.validateReportExport(report.handle).okValue())
                fixture.writer.cancelReportExport(report.handle).okValue()
                val manual = fixture.writer.prepareExport()
                if (hasManualMark) {
                    val prepared = manual.okValue()
                    assertEquals(manualTime - 200L, prepared.preview.windowStartMs)
                    assertEquals(manualTime + 300L, prepared.preview.windowEndMs)
                    assertEquals(1, prepared.preview.recordCount)
                    fixture.writer.cancelExport(prepared.handle).okValue()
                } else {
                    assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), manual)
                }
            }
        }
    }

    @Test
    fun `report preparation uses only its explicit mark and leaves the manual mark unchanged`() {
        for (hasManualMark in listOf(false, true)) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.enqueueTouch()
                fixture.writer.pumpOneBatch()
                val manualTime = fixture.clock.wall
                val manualWindow = DoctorExportWindow(beforeMs = 200L, afterMs = 300L)
                if (hasManualMark) fixture.writer.markIssue(manualTime, manualWindow).okValue()
                fixture.clock.wall += 10L
                val reportMark = fixture.store.markIssue(
                    manualTime - 5_000L,
                    DoctorExportWindow(beforeMs = 17L, afterMs = 29L),
                ).okValue()
                fixture.clock.wall += 10L

                val result = fixture.writer.prepareReportExport(reportMark)

                assertTrue(result is DoctorStoreResult.Ok, "report preparation needs no manual mark")
                val report = result.okValue()
                assertEquals(reportMark.selectedIssueTimeMs - 17L, report.preview.windowStartMs)
                assertEquals(reportMark.selectedIssueTimeMs + 29L, report.preview.windowEndMs)
                assertEquals(0, report.preview.recordCount)
                ZipInputStream(Files.newInputStream(fixture.preparedArchive())).use { zip ->
                    var markText: String? = null
                    while (true) {
                        val entry = zip.nextEntry ?: break
                        if (entry.name == "doctor/mark-v1.json") {
                            markText = zip.readBytes().toString(Charsets.UTF_8)
                        }
                        zip.closeEntry()
                    }
                    assertTrue(markText.orEmpty().contains("\"actionTimeMs\":${reportMark.actionTimeMs}"))
                }
                fixture.writer.cancelReportExport(report.handle).okValue()

                val manual = fixture.writer.prepareExport()
                if (hasManualMark) {
                    val prepared = manual.okValue()
                    assertEquals(manualTime - 200L, prepared.preview.windowStartMs)
                    assertEquals(manualTime + 300L, prepared.preview.windowEndMs)
                    assertEquals(1, prepared.preview.recordCount)
                    fixture.writer.cancelExport(prepared.handle).okValue()
                } else {
                    assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), manual)
                }
            }
        }
    }

    @Test
    fun `failed manual save hands off the same fixed preview and complete ZIP for report pin`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            val selected = fixture.clock.wall + 10_000L
            val window = DoctorExportWindow(beforeMs = 200L, afterMs = 300L)
            for (offset in listOf(-201L, -200L, 0L, 300L, 301L)) {
                fixture.clock.wall = selected + offset
                fixture.enqueueTouch()
                assertEquals(1, fixture.writer.pumpOneBatch())
            }
            fixture.clock.wall = selected + 500L
            fixture.writer.markIssue(selected, window).okValue()
            val manual = fixture.writer.prepareExport().okValue()
            val source = fixture.preparedArchive()
            val original = Files.readAllBytes(source)
            val originalTempBytes = fixture.writer.state().tempBytes
            assertEquals(selected - 200L, manual.preview.windowStartMs)
            assertEquals(selected + 300L, manual.preview.windowEndMs)
            assertEquals(3, manual.preview.recordCount)
            val failedTarget = RecordingTarget(failDuring = OutputFailure.WRITE)
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR),
                fixture.writer.saveExport(manual.handle, failedTarget))
            assertEquals(1, failedTarget.discarded)
            assertEquals(0, failedTarget.completed)
            assertTrue(original.contentEquals(Files.readAllBytes(source)))

            // New collection and a different mark must not become the report snapshot.
            val nextSelected = selected + 10_000L
            val nextWindow = DoctorExportWindow(beforeMs = 7L, afterMs = 11L)
            fixture.clock.wall = nextSelected
            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())
            fixture.writer.markIssue(nextSelected, nextWindow).okValue()
            val history = fixture.records()
            val rawBytes = fixture.writer.state().rawBytes

            val handedOff = fixture.writer.handoffManualExportToReport(manual.handle)

            assertEquals(DoctorStoreResult.Ok(manual), handedOff,
                "handoff must preserve the exact handle, expiry and public preview")
            assertEquals(source, fixture.preparedArchive())
            assertTrue(original.contentEquals(Files.readAllBytes(source)))
            assertEquals(originalTempBytes, fixture.writer.state().tempBytes)
            assertEquals(rawBytes, fixture.writer.state().rawBytes)
            assertEquals(history, fixture.records())
            val manualTarget = RecordingTarget()
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                fixture.writer.saveExport(manual.handle, manualTarget))
            manualTarget.assertUntouched()
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                fixture.writer.cancelExport(manual.handle))
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                fixture.writer.handoffManualExportToReport(manual.handle))
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS),
                fixture.writer.prepareExport())
            assertTrue(original.contentEquals(Files.readAllBytes(source)))

            val reportDirectory = fixture.root.resolve("reports")
            val target = DoctorReportArtifactTarget(reportDirectory)
            assertEquals(DoctorStoreResult.Ok(Unit),
                fixture.writer.saveReportExport(manual.handle, target))
            val info = assertNotNull(target.committedInfo)
            val expectedHash = MessageDigest.getInstance("SHA-256").digest(original)
                .joinToString("") { "%02x".format(it.toInt() and 0xff) }
            assertEquals(expectedHash, info.sha256)
            assertEquals(original.size.toLong(), info.byteCount)
            assertTrue(original.contentEquals(Files.readAllBytes(reportDirectory.resolve(info.fileName))))
            assertEquals(info, DoctorReportArtifactTarget.inspect(reportDirectory, info.sha256).okValue())
            assertFalse(Files.exists(source))
            assertEquals(0L, fixture.writer.state().tempBytes)
            assertEquals(rawBytes, fixture.writer.state().rawBytes)
            assertEquals(history, fixture.records())

            val nextManual = fixture.writer.prepareExport().okValue()
            assertEquals(nextSelected - 7L, nextManual.preview.windowStartMs)
            assertEquals(nextSelected + 11L, nextManual.preview.windowEndMs)
            assertEquals(1, nextManual.preview.recordCount, "handoff must leave the latest manual mark unchanged")
            fixture.writer.cancelExport(nextManual.handle).okValue()
        }
    }

    @Test
    fun `handoff just before expiry cannot extend the original manual snapshot TTL`() {
        withFixture(limits = DoctorStoreLimits.DEFAULT.copy(exportTtlMs = 1_000L)) { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val manual = fixture.writer.prepareExport().okValue()
            val source = fixture.preparedArchive()
            val original = Files.readAllBytes(source)
            val history = fixture.records()
            fixture.clock.wall = manual.handle.expiresAtMs - 1L

            assertEquals(DoctorStoreResult.Ok(manual),
                fixture.writer.handoffManualExportToReport(manual.handle))
            assertTrue(original.contentEquals(Files.readAllBytes(source)))
            fixture.clock.wall = manual.handle.expiresAtMs
            val target = RecordingTarget()
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXPIRED),
                fixture.writer.saveReportExport(manual.handle, target))
            target.assertUntouched()
            assertFalse(Files.exists(source), "the existing store TTL still owns expired source cleanup")
            assertEquals(history, fixture.records())
        }
    }

    @Test
    fun `rejected handoffs preserve the active purpose and latest manual mark`() {
        for (rejection in HandoffRejection.entries) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.enqueueTouch()
                fixture.writer.pumpOneBatch()
                val initialMark = fixture.writer.markIssue(fixture.clock.wall).okValue()
                val owner = if (rejection == HandoffRejection.REPORT) ExportOwner.REPORT else ExportOwner.MANUAL
                val initial = fixture.prepare(ExportOwner.MANUAL, initialMark).okValue()
                if (rejection == HandoffRejection.REPORT) {
                    assertEquals(DoctorStoreResult.Ok(initial),
                        fixture.writer.handoffManualExportToReport(initial.handle))
                }
                val requested = when (rejection) {
                    HandoffRejection.TOKEN -> initial.handle.copy(token = initial.handle.token + 1L)
                    HandoffRejection.EXPIRY_FIELD -> initial.handle.copy(expiresAtMs = initial.handle.expiresAtMs + 1L)
                    HandoffRejection.EPOCH -> initial.handle.copy(epoch = initial.handle.epoch + 1L)
                    else -> initial.handle
                }
                if (rejection == HandoffRejection.CLEAR) fixture.writer.clear().okValue()
                val selected = fixture.clock.wall + 10_000L
                fixture.clock.wall = selected
                fixture.enqueueTouch()
                assertEquals(1, fixture.writer.pumpOneBatch())
                val nextMark = fixture.writer.markIssue(selected,
                    DoctorExportWindow(beforeMs = 13L, afterMs = 17L)).okValue()
                val active = if (rejection == HandoffRejection.CLEAR) {
                    fixture.writer.prepareExport().okValue()
                } else initial
                val source = fixture.preparedArchive()
                val original = Files.readAllBytes(source)
                val history = fixture.records()
                val rawBytes = fixture.writer.state().rawBytes
                if (rejection == HandoffRejection.EXPIRED) fixture.clock.wall = active.handle.expiresAtMs
                if (rejection == HandoffRejection.MISSING) Files.delete(source)
                val expected = when (rejection) {
                    HandoffRejection.EPOCH, HandoffRejection.CLEAR -> DoctorStoreFailure.EPOCH_MISMATCH
                    HandoffRejection.EXPIRED -> DoctorStoreFailure.EXPORT_EXPIRED
                    else -> DoctorStoreFailure.INVALID_SNAPSHOT
                }

                assertEquals(DoctorStoreResult.Error(expected),
                    fixture.writer.handoffManualExportToReport(requested), rejection.name)

                val sourceRetained = rejection != HandoffRejection.EXPIRED && rejection != HandoffRejection.MISSING
                assertEquals(sourceRetained, Files.exists(source), rejection.name)
                if (sourceRetained) assertTrue(original.contentEquals(Files.readAllBytes(source)), rejection.name)
                assertEquals(history, fixture.records(), rejection.name)
                assertEquals(rawBytes, fixture.writer.state().rawBytes, rejection.name)
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS),
                    fixture.writer.prepareReportExport(nextMark), "failed handoff must not release the active $owner owner")
                val foreign = if (owner == ExportOwner.MANUAL) ExportOwner.REPORT else ExportOwner.MANUAL
                val foreignTarget = RecordingTarget()
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                    fixture.save(foreign, active.handle, foreignTarget), rejection.name)
                foreignTarget.assertUntouched()
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                    fixture.cancel(foreign, active.handle), rejection.name)
                assertEquals(DoctorStoreResult.Ok(Unit), fixture.cancel(owner, active.handle), rejection.name)

                val manual = fixture.writer.prepareExport().okValue()
                assertEquals(selected - 13L, manual.preview.windowStartMs, rejection.name)
                assertEquals(selected + 17L, manual.preview.windowEndMs, rejection.name)
                assertEquals(1, manual.preview.recordCount, rejection.name)
                fixture.writer.cancelExport(manual.handle).okValue()
            }
        }
    }

    @Test
    fun `foreign purpose save and cancel reject before target access or expired source cleanup`() {
        for (owner in ExportOwner.entries) {
            for (expired in listOf(false, true)) {
                withFixture { fixture ->
                    fixture.writer.enable().okValue()
                    fixture.enqueueTouch()
                    fixture.writer.pumpOneBatch()
                    val mark = fixture.writer.markIssue(fixture.clock.wall).okValue()
                    val prepared = fixture.prepare(owner, mark).okValue()
                    val source = fixture.preparedArchive()
                    val sourceBytes = Files.readAllBytes(source)
                    val tempBytes = fixture.writer.state().tempBytes
                    val history = fixture.records()
                    if (expired) fixture.clock.wall = prepared.handle.expiresAtMs
                    val foreign = if (owner == ExportOwner.MANUAL) ExportOwner.REPORT else ExportOwner.MANUAL
                    val target = RecordingTarget()

                    assertEquals(
                        DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                        fixture.save(foreign, prepared.handle, target),
                        "foreign $foreign save must leave $owner untouched, expired=$expired",
                    )
                    target.assertUntouched()
                    assertEquals(
                        DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                        fixture.cancel(foreign, prepared.handle),
                    )
                    assertTrue(sourceBytes.contentEquals(Files.readAllBytes(source)))
                    assertEquals(tempBytes, fixture.writer.state().tempBytes)
                    assertEquals(history, fixture.records())

                    if (expired) {
                        assertEquals(DoctorStoreResult.Ok(Unit), fixture.cancel(owner, prepared.handle))
                    } else {
                        val retry = RecordingTarget()
                        assertEquals(DoctorStoreResult.Ok(Unit), fixture.save(owner, prepared.handle, retry))
                        assertTrue(sourceBytes.contentEquals(retry.bytes))
                    }
                    assertFalse(Files.exists(source))
                    assertEquals(0L, fixture.writer.state().tempBytes)
                }
            }
        }
    }

    @Test
    fun `report invalid handles expiry and clear reject before target access and allow owner recovery`() {
        for (rejection in ReportRejection.entries) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.enqueueTouch()
                fixture.writer.pumpOneBatch()
                val mark = fixture.writer.markIssue(fixture.clock.wall).okValue()
                val prepared = fixture.writer.prepareReportExport(mark).okValue()
                val source = fixture.preparedArchive()
                val sourceBytes = Files.readAllBytes(source)
                val requestedHandle = when (rejection) {
                    ReportRejection.TOKEN -> prepared.handle.copy(token = prepared.handle.token + 1L)
                    ReportRejection.EPOCH -> prepared.handle.copy(epoch = prepared.handle.epoch + 1L)
                    else -> prepared.handle
                }
                if (rejection == ReportRejection.CLEAR) {
                    fixture.writer.clear().okValue()
                } else {
                    fixture.clock.wall = prepared.handle.expiresAtMs
                }
                val expected = when (rejection) {
                    ReportRejection.TOKEN -> DoctorStoreFailure.INVALID_SNAPSHOT
                    ReportRejection.EPOCH, ReportRejection.CLEAR -> DoctorStoreFailure.EPOCH_MISMATCH
                    ReportRejection.EXPIRED -> DoctorStoreFailure.EXPORT_EXPIRED
                }
                val target = RecordingTarget()

                assertEquals(DoctorStoreResult.Error(expected),
                    fixture.writer.saveReportExport(requestedHandle, target))
                target.assertUntouched()

                if (rejection == ReportRejection.TOKEN || rejection == ReportRejection.EPOCH) {
                    assertEquals(DoctorStoreResult.Error(expected),
                        fixture.writer.cancelReportExport(requestedHandle))
                    assertTrue(sourceBytes.contentEquals(Files.readAllBytes(source)))
                    fixture.writer.cancelReportExport(prepared.handle).okValue()
                } else {
                    assertFalse(Files.exists(source))
                    val cancelFailure = if (rejection == ReportRejection.CLEAR) {
                        DoctorStoreFailure.EPOCH_MISMATCH
                    } else {
                        DoctorStoreFailure.INVALID_SNAPSHOT
                    }
                    assertEquals(DoctorStoreResult.Error(cancelFailure),
                        fixture.writer.cancelReportExport(prepared.handle))
                }
                assertEquals(0L, fixture.writer.state().tempBytes)
                val retryMark = fixture.store.markIssue(fixture.clock.wall).okValue()
                val retry = fixture.writer.prepareReportExport(retryMark)
                assertTrue(retry is DoctorStoreResult.Ok, "report owner can prepare after $rejection")
                fixture.writer.cancelReportExport(retry.okValue().handle).okValue()
                assertEquals(0L, fixture.writer.state().tempBytes)
            }
        }
    }

    @Test
    fun `manual preparation still replaces its own previous preview`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val previous = fixture.writer.prepareExport().okValue()
            val previousSource = fixture.preparedArchive()
            fixture.writer.markIssue(fixture.clock.wall - 1_000L).okValue()

            val replacement = fixture.writer.prepareExport().okValue()

            assertNotEquals(previous.handle, replacement.handle)
            assertFalse(Files.exists(previousSource))
            val target = RecordingTarget()
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                fixture.writer.saveExport(previous.handle, target))
            target.assertUntouched()
            assertEquals(DoctorStoreResult.Ok(Unit),
                fixture.writer.saveExport(replacement.handle, RecordingTarget()))
        }
    }

    @Test
    fun `disable counts only queued ordinary records as dropped`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.producer.setInputState(
                DoctorInputScope.UNKNOWN,
                DoctorEventMode.NONE,
                focus = false,
            )
            assertTrue(fixture.producer.recordLifecycle(
                com.hamanpaul.liukai.core.doctor.DoctorEventCode.FOCUS,
            ))

            fixture.writer.disable().okValue()

            assertEquals(1L, fixture.metrics.snapshot().dropped)
            assertEquals(0L, fixture.ring.depth)
        }
    }

    @Test
    fun `restricted lifecycle persists with fixed correlation and real written bytes`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.producer.setInputState(
                DoctorInputScope.SENSITIVE,
                DoctorEventMode.NONE,
                focus = false,
            )
            assertTrue(fixture.producer.recordLifecycle(
                com.hamanpaul.liukai.core.doctor.DoctorEventCode.FOCUS,
            ))

            assertEquals(1, fixture.writer.pumpOneBatch())

            val record = fixture.records().single()
            assertEquals(DoctorInputScope.SENSITIVE, record.scope)
            assertEquals(0L, record.operationId)
            assertEquals(DoctorCallbackSource.NONE, record.callbackSource)
            assertEquals(0L, fixture.metrics.snapshot().dropped)
            assertTrue(fixture.metrics.snapshot().writtenBytes > 0L)
        }
    }

    @Test
    fun `numeric written bytes match successful persisted bytes`() {
        withFixture { fixture ->
            fixture.writer.enable()
            fixture.enqueueTouch()

            assertEquals(1, fixture.writer.pumpOneBatch())

            val snapshot = fixture.metrics.snapshot()
            assertTrue(snapshot.writtenBytes > 0L)
            assertEquals(fixture.writer.state().rawBytes, snapshot.writtenBytes)
        }
    }

    @Test
    fun `clear discards the old epoch and reopens only on the committed new epoch`() {
        withFixture { fixture ->
            fixture.writer.enable()
            val oldEpoch = fixture.writer.state().epoch
            fixture.enqueueTouch()

            assertTrue(fixture.writer.clear() is DoctorStoreResult.Ok)

            val state = fixture.writer.state()
            assertEquals(oldEpoch + 1L, state.epoch)
            assertTrue(state.collecting)
            assertTrue(fixture.producer.isOrdinaryCollecting)
            assertEquals(0L, fixture.ring.depth)
            assertTrue(fixture.records().isEmpty())
        }
    }

    @Test
    fun `incomplete clear stays closed and retry resumes collection on the same new epoch`() {
        var failDeletion = false
        withFixture(
            faults = object : DoctorIoFaults {
                override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? =
                    if (operation == DoctorIoOperation.DELETE_OLD_RECORD && failDeletion) {
                        DoctorStoreFailure.PERMISSION_DENIED
                    } else {
                        null
                    }
            },
        ) { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())
            val oldEpoch = fixture.writer.state().epoch
            failDeletion = true

            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.CLEAR_INCOMPLETE),
                fixture.writer.clear(),
            )

            val blocked = fixture.writer.state()
            assertEquals(oldEpoch + 1L, blocked.epoch)
            assertTrue(blocked.enabled)
            assertTrue(blocked.pendingClear)
            assertTrue(blocked.interrupted)
            assertFalse(blocked.collecting)
            assertFalse(fixture.producer.isCollecting)
            assertEquals(DoctorStoreFailure.CLEAR_INCOMPLETE, blocked.failure)

            failDeletion = false
            assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.clear())

            val recovered = fixture.writer.state()
            assertEquals(blocked.epoch, recovered.epoch)
            assertFalse(recovered.pendingClear)
            assertFalse(recovered.interrupted)
            assertTrue(recovered.collecting)
            assertTrue(fixture.producer.isCollecting)
            assertTrue(fixture.records().isEmpty())

            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())
            assertEquals(recovered.epoch, fixture.records().single().epoch)
            assertTrue(fixture.writer.state().collecting)
        }
    }

    @Test
    fun `epoch commit failure keeps the producer closed`() {
        withFixture(
            faults = object : DoctorIoFaults {
                override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? =
                    if (operation == DoctorIoOperation.COMMIT_EPOCH) {
                        DoctorStoreFailure.EPOCH_COMMIT_FAILED
                    } else {
                        null
                    }
            },
        ) { fixture ->
            fixture.writer.enable()

            val result = fixture.writer.clear()

            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_COMMIT_FAILED), result)
            assertFalse(fixture.producer.isOrdinaryCollecting)
            assertTrue(fixture.writer.state().interrupted)
        }
    }

    @Test
    fun `save copies and deletes the same prepared snapshot`() {
        withFixture { fixture ->
            fixture.writer.enable()
            fixture.clock.wall = 1_700_000_000_000L
            fixture.writer.markIssue(1_699_999_900_000L)
            val prepared = fixture.writer.prepareExport().okValue()
            val target = RecordingTarget()

            assertTrue(fixture.writer.saveExport(prepared.handle, target) is DoctorStoreResult.Ok)

            assertEquals(1, target.opened)
            assertTrue(target.bytes.isNotEmpty())
            assertEquals(0L, fixture.writer.state().tempBytes)
            assertTrue(fixture.writer.cancelExport(prepared.handle) is DoctorStoreResult.Error)
        }
    }

    @Test
    fun `save completes the target after output flush and close`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val prepared = fixture.writer.prepareExport().okValue()
            val target = RecordingTarget()

            assertEquals(
                DoctorStoreResult.Ok(Unit),
                fixture.writer.saveExport(prepared.handle, target),
            )

            assertEquals(listOf("flush", "close", "complete"), target.lifecycle)
            assertEquals(1, target.completed)
            assertEquals(0, target.discarded)
        }
    }

    @Test
    fun `completion receives the full archive before prepared source cleanup`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val prepared = fixture.writer.prepareExport().okValue()
            val source = Files.list(fixture.root.resolve("temp")).use { paths ->
                paths.iterator().asSequence().single()
            }
            val sourceBytes = Files.readAllBytes(source)
            val target = RecordingTarget(duringComplete = { bytes ->
                assertTrue(Files.isRegularFile(source))
                assertTrue(sourceBytes.contentEquals(Files.readAllBytes(source)))
                assertTrue(sourceBytes.contentEquals(bytes))
                ZipInputStream(bytes.inputStream()).use { zip ->
                    val entries = buildList {
                        while (true) {
                            val entry = zip.nextEntry ?: break
                            assertTrue(zip.readBytes().isNotEmpty())
                            add(entry.name)
                            zip.closeEntry()
                        }
                    }
                    assertEquals(
                        listOf(
                            "doctor/manifest-v1.json",
                            "doctor/mark-v1.json",
                            "doctor/events-v1.jsonl",
                        ),
                        entries,
                    )
                }
            })

            assertEquals(
                DoctorStoreResult.Ok(Unit),
                fixture.writer.saveExport(prepared.handle, target),
            )

            assertEquals(1, target.completed)
            assertFalse(Files.exists(source))
            assertEquals(0L, fixture.writer.state().tempBytes)
        }
    }

    @Test
    fun `completion failures discard the target and preserve the prepared source for retry`() {
        for (failure in listOf(
            IOException("completion failed"),
            SecurityException("completion permission revoked"),
            IllegalStateException("completion provider unavailable"),
        )) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.enqueueTouch()
                assertEquals(1, fixture.writer.pumpOneBatch())
                val history = fixture.records()
                fixture.writer.markIssue(fixture.clock.wall).okValue()
                val prepared = fixture.writer.prepareExport().okValue()
                val source = Files.list(fixture.root.resolve("temp")).use { paths ->
                    paths.iterator().asSequence().single()
                }
                val sourceBytes = Files.readAllBytes(source)
                val target = RecordingTarget(duringComplete = {
                    assertTrue(Files.isRegularFile(source))
                    throw failure
                })
                val expected = if (failure is SecurityException) {
                    DoctorStoreFailure.PERMISSION_DENIED
                } else {
                    DoctorStoreFailure.IO_ERROR
                }

                assertEquals(
                    DoctorStoreResult.Error(expected),
                    fixture.writer.saveExport(prepared.handle, target),
                )

                assertEquals(listOf("flush", "close", "complete"), target.lifecycle)
                assertEquals(1, target.completed)
                assertEquals(1, target.discarded)
                assertTrue(Files.isRegularFile(source))
                assertTrue(sourceBytes.contentEquals(Files.readAllBytes(source)))
                assertEquals(history, fixture.records())
                assertTrue(fixture.writer.state().tempBytes > 0L)
                assertTrue(fixture.writer.state().collecting)

                val retry = RecordingTarget()
                assertEquals(
                    DoctorStoreResult.Ok(Unit),
                    fixture.writer.saveExport(prepared.handle, retry),
                )
                assertEquals(1, retry.completed)
                assertEquals(0, retry.discarded)
                assertTrue(sourceBytes.contentEquals(retry.bytes))
                assertFalse(Files.exists(source))
                assertEquals(0L, fixture.writer.state().tempBytes)
            }
        }
    }

    @Test
    fun `output write flush and close failures never complete the target`() {
        for (failure in OutputFailure.entries) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.writer.markIssue(fixture.clock.wall).okValue()
                val prepared = fixture.writer.prepareExport().okValue()
                val source = Files.list(fixture.root.resolve("temp")).use { paths ->
                    paths.iterator().asSequence().single()
                }
                val sourceBytes = Files.readAllBytes(source)
                val target = RecordingTarget(failDuring = failure)

                assertEquals(
                    DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR),
                    fixture.writer.saveExport(prepared.handle, target),
                )

                assertEquals(1, target.closed)
                assertEquals(0, target.completed)
                assertFalse(target.lifecycle.contains("complete"))
                assertEquals(1, target.discarded)
                assertTrue(Files.isRegularFile(source))
                assertTrue(sourceBytes.contentEquals(Files.readAllBytes(source)))
                val retry = RecordingTarget()
                assertEquals(
                    DoctorStoreResult.Ok(Unit),
                    fixture.writer.saveExport(prepared.handle, retry),
                )
                assertTrue(sourceBytes.contentEquals(retry.bytes))
            }
        }
    }

    @Test
    fun `completed save remains delivered when preview cleanup fails`() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            val history = fixture.records()
            val epoch = fixture.writer.state().epoch
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val prepared = fixture.writer.prepareExport().okValue()
            val exportDirectory = fixture.root.resolve("temp")
            val originalPermissions = Files.getPosixFilePermissions(exportDirectory)
            assertTrue(originalPermissions.containsAll(setOf(
                PosixFilePermission.OWNER_READ,
                PosixFilePermission.OWNER_WRITE,
                PosixFilePermission.OWNER_EXECUTE,
            )))
            val noWrite = originalPermissions - setOf(
                PosixFilePermission.OWNER_WRITE,
                PosixFilePermission.GROUP_WRITE,
                PosixFilePermission.OTHERS_WRITE,
            )
            val target = RecordingTarget {
                Files.setPosixFilePermissions(exportDirectory, noWrite)
                check(Files.getPosixFilePermissions(exportDirectory) == noWrite)
            }
            val saveResult = try {
                fixture.writer.saveExport(prepared.handle, target)
            } finally {
                Files.setPosixFilePermissions(exportDirectory, originalPermissions)
            }
            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED),
                saveResult,
            )
            assertEquals(1, target.validated)
            assertEquals(1, target.opened)
            assertEquals(1, target.closed)
            assertEquals(0, target.discarded)
            assertTrue(target.bytes.isNotEmpty())
            ZipInputStream(target.bytes.inputStream()).use { zip ->
                val entries = buildList {
                    while (true) {
                        val entry = zip.nextEntry ?: break
                        assertTrue(zip.readBytes().isNotEmpty())
                        add(entry.name)
                        zip.closeEntry()
                    }
                }
                assertEquals(
                    listOf(
                        "doctor/manifest-v1.json",
                        "doctor/mark-v1.json",
                        "doctor/events-v1.jsonl",
                    ),
                    entries,
                )
            }
            assertEquals(history, fixture.records())
            val failedCleanupState = fixture.writer.state()
            assertTrue(failedCleanupState.enabled)
            assertEquals(epoch, failedCleanupState.epoch)
            assertTrue(failedCleanupState.collecting)
            assertFalse(failedCleanupState.interrupted)
            assertFalse(failedCleanupState.pendingClear)
            assertEquals(null, failedCleanupState.failure)
            assertTrue(failedCleanupState.tempBytes > 0L)
            assertEquals(history.last().wallUtcMs, failedCleanupState.newestRetainedMs)

            assertEquals(
                DoctorStoreResult.Ok(Unit),
                fixture.writer.cancelExport(prepared.handle),
            )
            assertEquals(0L, fixture.writer.state().tempBytes)
            assertEquals(history, fixture.records())
            fixture.enqueueTouch()
            assertEquals(1, fixture.writer.pumpOneBatch())
            assertEquals(2, fixture.records().size)
            assertTrue(fixture.writer.state().collecting)
            assertTrue(fixture.producer.isOrdinaryCollecting)
        }
    }

    @Test
    fun `stale snapshot is rejected before destination access after clear`() {
        withFixture { fixture ->
            fixture.writer.enable()
            fixture.writer.markIssue(fixture.clock.wall)
            val prepared = fixture.writer.prepareExport().okValue()
            fixture.writer.clear()
            val target = RecordingTarget()

            val result = fixture.writer.saveExport(prepared.handle, target)

            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH), result)
            assertEquals(0, target.validated)
            assertEquals(0, target.opened)
            assertNotEquals(prepared.handle.epoch, fixture.writer.state().epoch)
            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.EPOCH_MISMATCH),
                fixture.writer.cancelExport(prepared.handle),
            )
        }
    }

    @Test
    fun expiredPreviewRejectsProviderAndCanPrepareAgain() {
        withFixture { fixture ->
            fixture.writer.enable().okValue()
            fixture.enqueueTouch()
            fixture.writer.pumpOneBatch()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val prepared = fixture.writer.prepareExport().okValue()
            fixture.clock.wall = prepared.handle.expiresAtMs
            val target = RecordingTarget()
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXPIRED),
                fixture.writer.saveExport(prepared.handle, target))
            assertEquals(0, target.validated)
            assertEquals(0, target.opened)
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                fixture.writer.saveExport(prepared.handle, target))
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            assertTrue(fixture.writer.prepareExport() is DoctorStoreResult.Ok)
        }
    }

    @Test
    fun immediatePreviewExpiryRemovesOwnedTempAndAllowsRetry() {
        withFixture(limits = DoctorStoreLimits.DEFAULT.copy(exportTtlMs = 1L)) { fixture ->
            fixture.writer.enable().okValue()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            fixture.clock.advanceWallPerRead = 1L

            assertEquals(
                DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXPIRED),
                fixture.writer.prepareExport(),
            )
            assertEquals(0L, fixture.writer.state().tempBytes)
            assertTrue(fixture.writer.state().collecting)

            fixture.clock.advanceWallPerRead = 0L
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            val retry = fixture.writer.prepareExport().okValue()
            assertTrue(fixture.writer.cancelExport(retry.handle) is DoctorStoreResult.Ok)
            assertEquals(0L, fixture.writer.state().tempBytes)
        }
    }

    @Test
    fun failedOutputOpenOrWriteDiscardsTargetAndAllowsRetry() {
        for (case in 0..2) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.writer.markIssue(fixture.clock.wall).okValue()
                val prepared = fixture.writer.prepareExport().okValue()
                var discarded = false
                val target = object : DoctorExportTarget {
                    override fun validate() = true
                    override fun open(): OutputStream? = when (case) {
                        0 -> null
                        1 -> throw SecurityException("revoked")
                        else -> object : OutputStream() {
                            override fun write(value: Int) { throw IOException("write failed") }
                        }
                    }
                    override fun discard() { discarded = true }
                }
                val expected = if (case == 1) DoctorStoreFailure.PERMISSION_DENIED else DoctorStoreFailure.IO_ERROR
                assertEquals(DoctorStoreResult.Error(expected), fixture.writer.saveExport(prepared.handle, target))
                assertTrue(discarded)
                assertTrue(fixture.writer.state().collecting)
                assertTrue(fixture.writer.saveExport(prepared.handle, RecordingTarget()) is DoctorStoreResult.Ok)
            }
        }
    }

    @Test
    fun exportCreationFailureLeavesNoPreparedHandleAndRetryWorks() {
        var fail = false
        withFixture(faults = object : DoctorIoFaults {
            override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? =
                if (fail && operation == DoctorIoOperation.CREATE_EXPORT) DoctorStoreFailure.IO_ERROR else null
        }) { fixture ->
            fixture.writer.enable().okValue()
            fixture.writer.markIssue(fixture.clock.wall).okValue()
            fail = true
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), fixture.writer.prepareExport())
            assertEquals(0L, fixture.writer.state().tempBytes)
            assertTrue(fixture.writer.state().collecting)
            fail = false
            val prepared = fixture.writer.prepareExport().okValue()
            assertTrue(fixture.writer.cancelExport(prepared.handle) is DoctorStoreResult.Ok)
            assertEquals(0L, fixture.writer.state().tempBytes)
        }
    }

    @Test
    fun enableControlFailureLeavesCollectionClosedUntilRetry() {
        var fail = false
        withFixture(faults = object : DoctorIoFaults {
            override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? =
                if (fail && operation == DoctorIoOperation.PERSIST_CONTROL) DoctorStoreFailure.PERMISSION_DENIED else null
        }) { fixture ->
            fail = true
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED), fixture.writer.enable())
            assertFalse(fixture.writer.state().collecting)
            assertFalse(fixture.producer.isCollecting)
            fail = false
            assertTrue(fixture.writer.enable() is DoctorStoreResult.Ok)
            assertTrue(fixture.writer.state().collecting)
            assertTrue(fixture.producer.isCollecting)
        }
    }

    @Test
    fun `failed commit lookup rejects expired missing and zero operation requests without releasing its report owner`() {
        for (rejection in listOf("expired", "missing", "operation")) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                fixture.enqueueTouch()
                fixture.writer.pumpOneBatch()
                val records = fixture.records()
                val mark = fixture.writer.markIssue(fixture.clock.wall).okValue()
                val prepared = fixture.writer.prepareReportExport(mark).okValue()
                assertEquals(DoctorStoreResult.Ok(false), fixture.writer.hasFailedCommit(prepared, 1L))
                when (rejection) {
                    "expired" -> fixture.clock.wall = prepared.handle.expiresAtMs
                    "missing" -> Files.delete(fixture.preparedArchive())
                }
                val reason = if (rejection == "expired") DoctorStoreFailure.EXPORT_EXPIRED else DoctorStoreFailure.INVALID_SNAPSHOT
                assertEquals(DoctorStoreResult.Error(reason),
                    fixture.writer.hasFailedCommit(prepared, if (rejection == "operation") 0L else 1L), rejection)
                assertTrue(fixture.writer.hasPreparedExport(), "a rejected lookup must retain the exact report owner")
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), fixture.writer.cancelExport(prepared.handle))
                assertEquals(records, fixture.records())
                assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.cancelReportExport(prepared.handle))
                assertFalse(fixture.writer.hasPreparedExport())
                assertEquals(records, fixture.records())
            }
        }
    }

    @Test
    fun `failed commit lookup refuses a preview that differs from the one the writer owns`() = withFixture { fixture ->
        fixture.writer.enable().okValue()
        fixture.enqueueTouch()
        fixture.writer.pumpOneBatch()
        val prepared = fixture.writer
            .prepareReportExport(fixture.writer.markIssue(fixture.clock.wall).okValue()).okValue()
        val altered = prepared.copy(preview = prepared.preview.copy(windowStartMs = 0L))

        assertEquals(
            DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
            fixture.writer.hasFailedCommit(altered, 1L),
        )
        assertEquals(DoctorStoreResult.Ok(false), fixture.writer.hasFailedCommit(prepared, 1L))
    }

    @Test
    fun `failed commit lookup matches only a refused commit inside the preview window`() {
        val variants = listOf<Pair<String, (DoctorEventRecord) -> DoctorEventRecord>>(
            "before the window" to { it.copy(wallUtcMs = it.wallUtcMs - 600_000L) },
            "another phase" to { it.copy(phase = DoctorEventPhase.COMPOSITION) },
            "accepted" to { it.copy(handled = true, resultCode = DoctorResultCode.OK) },
        )
        for ((name, change) in variants) {
            withFixture { fixture ->
                fixture.writer.enable().okValue()
                val refused = DoctorEventRecord(
                    101L, 102L, fixture.writer.state().epoch, 7L, 1L, 1_000_000L, fixture.clock.wall, 0,
                    DoctorEventCode.EDIT_APPLIED, DoctorCallbackSource.DISPATCH, DoctorInputScope.ORDINARY,
                    DoctorEventMode.LIU, DoctorEventPhase.COMMIT, true, false, DoctorResultCode.REJECTED, 10L,
                )
                fixture.store.append(change(refused)).okValue()
                fixture.store.append(refused.copy(operationId = 8L, sequence = 2L)).okValue()
                val prepared = fixture.writer
                    .prepareReportExport(fixture.writer.markIssue(fixture.clock.wall).okValue()).okValue()

                assertEquals(DoctorStoreResult.Ok(false), fixture.writer.hasFailedCommit(prepared, 7L), name)
                assertEquals(DoctorStoreResult.Ok(true), fixture.writer.hasFailedCommit(prepared, 8L), name)
            }
        }
    }

    private fun withFixture(
        faults: DoctorIoFaults = DoctorIoFaults.NONE,
        limits: DoctorStoreLimits = DoctorStoreLimits.DEFAULT,
        build: DoctorBuildMetadata = DoctorBuildMetadata("0.0.0-test", "1234567"),
        block: (Fixture) -> Unit,
    ) {
        val root = Files.createTempDirectory("doctor-app-writer")
        try {
            block(Fixture(root, faults, limits, build))
        } finally {
            root.toFile().deleteRecursively()
        }
    }

    private class Fixture(
        val root: Path,
        faults: DoctorIoFaults,
        limits: DoctorStoreLimits = DoctorStoreLimits.DEFAULT,
        val build: DoctorBuildMetadata = DoctorBuildMetadata("0.0.0-test", "1234567"),
    ) {
        val clock = MutableClock()
        val store = DoctorStore.open(
            root = root,
            build = build,
            clock = clock,
            limits = limits,
            ioFaults = faults,
        )
        val ring = DoctorSpscRing(8)
        val metrics = DoctorInstrumentation()
        val producer = DoctorInputProducer(ring, metrics, clock, Thread.currentThread().id) {}
        val writer = DoctorWriterCore(
            store = store,
            ring = ring,
            producer = producer,
            metrics = metrics,
            producerId = 101L,
            sessionId = 102L,
            timezoneOffsetMinutes = 0,
            build = build,
        )

        init {
            producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, focus = true)
        }

        fun enqueueTouch() {
            val operation = producer.beginOperation()
            assertTrue(
                producer.recordTouch(
                    operation,
                    operation,
                    1,
                    true,
                    DoctorCallbackSource.DISPATCH,
                    true,
                    10L,
                ),
            )
        }

        fun records() = (store.readRecords() as DoctorStoreResult.Ok).value

        fun preparedArchive(): Path = Files.list(root.resolve("temp")).use { paths ->
            paths.iterator().asSequence().single()
        }

        fun prepare(owner: ExportOwner, mark: DoctorIssueMark): DoctorStoreResult<DoctorPreparedExport> =
            if (owner == ExportOwner.REPORT) writer.prepareReportExport(mark) else writer.prepareExport()

        fun save(owner: ExportOwner, handle: DoctorExportHandle, target: DoctorExportTarget): DoctorStoreResult<Unit> =
            if (owner == ExportOwner.REPORT) writer.saveReportExport(handle, target) else writer.saveExport(handle, target)

        fun cancel(owner: ExportOwner, handle: DoctorExportHandle): DoctorStoreResult<Unit> =
            if (owner == ExportOwner.REPORT) writer.cancelReportExport(handle) else writer.cancelExport(handle)
    }

    private enum class ExportOwner { MANUAL, REPORT }

    private enum class ReportRejection { TOKEN, EPOCH, EXPIRED, CLEAR }

    private enum class HandoffRejection { TOKEN, EXPIRY_FIELD, EPOCH, CLEAR, REPORT, EXPIRED, MISSING }

    private enum class OutputFailure { WRITE, FLUSH, CLOSE }

    private class RecordingTarget(
        private val failDuring: OutputFailure? = null,
        private val duringComplete: (ByteArray) -> Unit = {},
        private val afterClose: () -> Unit = {},
    ) : DoctorExportTarget {
        val output = ByteArrayOutputStream()
        val lifecycle = mutableListOf<String>()
        var validated = 0
        var opened = 0
        var closed = 0
        var completed = 0
        var discarded = 0
        val bytes: ByteArray get() = output.toByteArray()

        override fun validate(): Boolean {
            validated += 1
            return true
        }

        override fun open(): OutputStream {
            opened += 1
            return object : OutputStream() {
                override fun write(value: Int) {
                    if (failDuring == OutputFailure.WRITE) throw IOException("write failed")
                    output.write(value)
                }

                override fun write(bytes: ByteArray, offset: Int, length: Int) {
                    if (failDuring == OutputFailure.WRITE) throw IOException("write failed")
                    output.write(bytes, offset, length)
                }

                override fun flush() {
                    lifecycle += "flush"
                    if (failDuring == OutputFailure.FLUSH) throw IOException("flush failed")
                    output.flush()
                }

                override fun close() {
                    lifecycle += "close"
                    closed += 1
                    if (failDuring == OutputFailure.CLOSE) throw IOException("close failed")
                    output.flush()
                    output.close()
                    afterClose()
                }
            }
        }

        override fun complete() {
            lifecycle += "complete"
            completed += 1
            duringComplete(bytes)
        }

        override fun discard() {
            discarded += 1
        }

        fun assertUntouched() {
            assertEquals(0, validated)
            assertEquals(0, opened)
            assertEquals(0, closed)
            assertEquals(0, completed)
            assertEquals(0, discarded)
            assertTrue(bytes.isEmpty())
        }
    }

    private class MutableClock : DoctorClock {
        var wall = 1_700_000_000_000L
        var monotonic = 1_000_000L
        var advanceWallPerRead = 0L
        override fun wallUtcMs(): Long {
            val value = wall
            wall += advanceWallPerRead
            return value
        }
        override fun monotonicNs(): Long {
            monotonic += 1_000L
            return monotonic
        }
    }

    private fun <T> DoctorStoreResult<T>.okValue(): T = (this as DoctorStoreResult.Ok).value
}
