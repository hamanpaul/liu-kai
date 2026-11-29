package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorBuildMetadata
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorInputScope
import com.hamanpaul.liukai.core.doctor.DoctorStore
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.Path
import java.util.zip.ZipInputStream
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class DoctorLocalReportSessionTest {
    @Test
    fun `manual failure offer keeps the exact manual source until consent is pinned`() = withFixture { f ->
        val prepared = f.manual()
        val source = f.source()
        val bytes = Files.readAllBytes(source)
        val records = f.store.readRecords().ok()
        val draft = f.session.offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()

        assertEquals(prepared, draft.sourcePrepared)
        assertFalse(draft.reportOwned)
        assertEquals(draft, f.session.snapshot())
        assertTrue("0.0.0-test" in draft.summaryText)
        assertTrue("1234567" in draft.summaryText)
        assertTrue("Android 30-test" in draft.summaryText)
        assertContentEquals(bytes, Files.readAllBytes(source))
        assertEquals(records, f.store.readRecords().ok())
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), f.writer.cancelReportExport(prepared.handle))
        assertEquals(DoctorStoreResult.Ok(Unit), f.writer.saveExport(prepared.handle, MemoryTarget()))
    }

    @Test
    fun `pin and retry export preserve frozen summary and full ZIP then retain terminal success`() = withFixture { f ->
        val prepared = f.manual()
        val original = Files.readAllBytes(f.source())
        val records = f.store.readRecords().ok()
        val offered = f.session.offerManualFailure(prepared.handle, DoctorStoreFailure.PERMISSION_DENIED, f.clock.wall).ok()
        val pinned = f.session.pin(offered.draftId).ok()
        val info = assertNotNull(pinned.artifactInfo)
        assertTrue(pinned.reportOwned)
        assertNull(pinned.sourcePrepared)
        assertTrue(info.fileName in pinned.summaryText)
        assertTrue(info.sha256 in pinned.summaryText)
        assertTrue("summary.txt" in pinned.summaryText)
        f.clock.wall += 20_000L
        assertEquals(pinned, f.session.pin(pinned.draftId).ok())
        val failed = MemoryTarget(fail = true)
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), f.session.save(pinned.draftId, failed))
        assertEquals(pinned.summaryText, f.session.snapshot()?.summaryText)
        assertContentEquals(original, Files.readAllBytes(f.reports.resolve(info.fileName)))
        val target = MemoryTarget()
        val saved = f.session.save(pinned.draftId, target).ok()
        val entries = unpack(target.bytes.toByteArray())
        assertEquals(listOf("summary.txt", "doctor/${info.fileName}"), entries.keys.toList())
        assertContentEquals(pinned.summaryText.toByteArray(Charsets.UTF_8), entries.getValue("summary.txt"))
        assertContentEquals(original, entries.getValue("doctor/${info.fileName}"))
        assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.LOCAL_SAVE), saved.lastResult)
        assertEquals(saved, f.session.snapshot())
        assertFalse(Files.exists(f.reports.resolve(info.fileName)))
        assertEquals(records, f.store.readRecords().ok())
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), f.session.save(saved.draftId, MemoryTarget()))
    }

    @Test
    fun `pin failure keeps report ownership and same source for explicit retry while slot rejects replacement`() = withFixture { f ->
        val prepared = f.manual()
        val source = f.source()
        val original = Files.readAllBytes(source)
        val offered = f.session.offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
        Files.write(f.reports, byteArrayOf(1))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), f.session.pin(offered.draftId))
        val failed = assertNotNull(f.session.snapshot())
        assertTrue(failed.reportOwned)
        assertEquals(prepared.handle, failed.sourcePrepared?.handle)
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), f.writer.handoffManualExportToReport(prepared.handle))
        assertContentEquals(original, Files.readAllBytes(source))
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS), f.session.beginRuntime(f.cause()))
        assertEquals(failed, f.session.snapshot())
        val untouched = MemoryTarget()
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), f.session.save(offered.draftId + 1, untouched))
        assertEquals(0, untouched.opens)
        Files.delete(f.reports)
        val pinned = f.session.pin(offered.draftId).ok()
        assertContentEquals(original, Files.readAllBytes(f.reports.resolve(assertNotNull(pinned.artifactInfo).fileName)))
        assertEquals(DoctorStoreResult.Ok(Unit), f.session.discard(pinned.draftId))
        assertNull(f.session.snapshot())
    }

    @Test
    fun `runtime reservation survives preparation completion and rejects wrong draft or occupied writer`() = withFixture { f ->
        val reserved = f.session.beginRuntime(f.cause()).ok()
        assertEquals(DoctorLocalReportOperation.PREPARE, reserved.pendingOperation)
        assertEquals(reserved, f.session.snapshot())
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS), f.session.beginRuntime(f.cause()))
        val mark = f.writer.markIssue(f.clock.wall).ok()
        val prepared = f.writer.prepareReportExport(mark).ok()
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), f.session.finishRuntimePreparation(reserved.draftId + 1, DoctorStoreResult.Ok(prepared)))
        assertEquals(reserved, f.session.snapshot())
        val ready = f.session.finishRuntimePreparation(reserved.draftId, DoctorStoreResult.Ok(prepared)).ok()
        assertEquals(prepared, ready.sourcePrepared)
        assertTrue(ready.reportOwned)
        assertNull(ready.pendingOperation)
        assertTrue("已收集" in ready.summaryText)
        assertEquals(DoctorStoreResult.Ok(Unit), f.session.discard(ready.draftId))
        val manual = f.manual()
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS), f.session.beginRuntime(f.cause()))
        assertEquals(DoctorStoreResult.Ok(Unit), f.writer.cancelExport(manual.handle))
        val next = f.session.beginRuntime(f.cause()).ok()
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), f.session.finishRuntimePreparation(next.draftId, DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR)))
        assertEquals(DoctorLocalReportResult(DoctorLocalReportOperation.PREPARE, DoctorStoreFailure.IO_ERROR), f.session.snapshot()?.lastResult)
    }

    @Test
    fun `only genuine save failures with valid snapshots and bounded summary can create a draft`() = withFixture { f ->
        val prepared = f.manual()
        for (reason in listOf(DoctorStoreFailure.PRIVACY_REJECTED, DoctorStoreFailure.INVALID_REQUEST, DoctorStoreFailure.EXPORT_EXPIRED)) {
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), f.session.offerManualFailure(prepared.handle, reason, f.clock.wall))
            assertNull(f.session.snapshot())
        }
        val oversized = DoctorLocalReportSession(f.writer, f.reports, DoctorBuildMetadata("界".repeat(6_000), "1234567"), "30-test")
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), oversized.offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall))
        assertNull(oversized.snapshot())
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT), f.session.offerManualFailure(prepared.handle.copy(token = prepared.handle.token + 1), DoctorStoreFailure.IO_ERROR, f.clock.wall))
        f.clock.wall = prepared.handle.expiresAtMs
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXPIRED), f.session.offerManualFailure(prepared.handle, DoctorStoreFailure.IO_ERROR, f.clock.wall))
        assertNull(f.session.snapshot())
    }

    @Test
    fun `lost in memory draft blocks new reports until explicit owned orphan cleanup preserving raw and foreign files`() = withFixture { f ->
        val offered = f.session.offerManualFailure(f.manual().handle, DoctorStoreFailure.IO_ERROR, f.clock.wall).ok()
        val pinned = f.session.pin(offered.draftId).ok()
        val info = assertNotNull(pinned.artifactInfo)
        val foreign = f.reports.resolve("foreign.zip")
        Files.write(foreign, byteArrayOf(9, 8, 7))
        val records = f.store.readRecords().ok()
        val restarted = DoctorLocalReportSession(f.writer, f.reports, f.build, "30-test")
        assertNull(restarted.snapshot())
        assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXISTS), restarted.beginRuntime(f.cause()))
        assertEquals(DoctorStoreResult.Ok(Unit), restarted.discard(0L))
        assertFalse(Files.exists(f.reports.resolve(info.fileName)))
        assertContentEquals(byteArrayOf(9, 8, 7), Files.readAllBytes(foreign))
        assertEquals(records, f.store.readRecords().ok())
        assertTrue(restarted.beginRuntime(f.cause()) is DoctorStoreResult.Ok)
    }

    private class Fixture(val root: Path) {
        val reports: Path = root.resolve("reports")
        val build = DoctorBuildMetadata("0.0.0-test", "1234567")
        val clock = MutableClock()
        val store = DoctorStore.open(root.resolve("doctor"), build, clock)
        private val ring = DoctorSpscRing(8)
        private val metrics = DoctorInstrumentation()
        private val producer = DoctorInputProducer(ring, metrics, clock, Thread.currentThread().id) {}
        val writer = DoctorWriterCore(store, ring, producer, metrics, 101L, 102L, 0, build)
        val session = DoctorLocalReportSession(writer, reports, build, "30-test")

        init {
            producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, focus = true)
            writer.enable().ok()
            val operation = producer.beginOperation()
            assertTrue(producer.recordTouch(operation, operation, 1, true, DoctorCallbackSource.DISPATCH, true, 10L))
            assertEquals(1, writer.pumpOneBatch())
        }

        fun manual(): DoctorPreparedExport {
            writer.markIssue(clock.wall).ok()
            return writer.prepareExport().ok()
        }

        fun source(): Path = Files.list(root.resolve("doctor/temp")).use { it.iterator().asSequence().single() }
        fun cause() = DoctorLocalReportCause(DoctorLocalReportSource.COLLECTION, DoctorStoreFailure.IO_ERROR, clock.wall, writer.state().epoch)
    }

    private class MutableClock : DoctorClock {
        var wall = 1_700_000_000_000L
        override fun wallUtcMs(): Long = wall
        override fun monotonicNs(): Long = 1_000_000L
    }

    private class MemoryTarget(private val fail: Boolean = false) : DoctorExportTarget {
        val bytes = ByteArrayOutputStream()
        var opens = 0
        override fun validate() = true
        override fun open(): OutputStream {
            opens++
            if (fail) throw IOException("synthetic target failure")
            return bytes
        }
        override fun discard() = Unit
    }

    companion object {
        private fun withFixture(block: (Fixture) -> Unit) {
            val root = Files.createTempDirectory("doctor-local-report-session")
            try { block(Fixture(root)) } finally { root.toFile().deleteRecursively() }
        }

        private fun <T> DoctorStoreResult<T>.ok(): T {
            assertTrue(this is DoctorStoreResult.Ok, "expected Ok, received $this")
            return (this as DoctorStoreResult.Ok<T>).value
        }

        private fun unpack(bytes: ByteArray): Map<String, ByteArray> = ZipInputStream(bytes.inputStream()).use { zip ->
            val entries = linkedMapOf<String, ByteArray>()
            while (true) {
                val entry = zip.nextEntry ?: break
                assertFalse(entry.name in entries)
                entries[entry.name] = zip.readBytes()
            }
            entries
        }
    }
}
