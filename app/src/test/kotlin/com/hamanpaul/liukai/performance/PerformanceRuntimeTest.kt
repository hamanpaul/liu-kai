package com.hamanpaul.liukai.performance

import com.hamanpaul.liukai.doctor.DoctorExportTarget
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/** Portable control paths; JSON/store/provider execution is covered by the ART runtime probe. */
class PerformanceRuntimeTest {
    @Test
    fun `clear requested rejects prepare before touching storage and does not interrupt collection`() = fixture { f ->
        f.runtime.markBusy()
        val result = f.runtime.prepare(1L, clearRequested = true)
        assertEquals(PerformanceOperation.PREPARE, result.operation)
        assertEquals(InputPerformanceStore.Failure.STALE_SNAPSHOT, result.failure)
        assertFalse(result.success)
        assertFalse(f.directory.exists())
        assertFalse(f.runtime.collectionFailed)
        val status = f.status(clearRequested = true)
        assertTrue(status.pendingClear)
        assertFalse(status.prepared)
        assertEquals(0L, status.summary.rawBytes)
    }

    @Test
    fun `pending clear fails closed across recover prepare and capture status`() = fixture { f ->
        f.runtime.markBusy()
        f.runtime.markPendingClearFailure()
        assertTrue(f.runtime.collectionFailed)
        assertFalse(f.runtime.recover())
        assertFalse(f.runtime.prepare(1L, clearRequested = false).success)
        val status = f.status(capturing = true)
        assertEquals(InputPerformanceStore.Failure.IO, status.failure)
        assertTrue(status.writerStale && status.pendingClear)
        assertFalse(status.capturing || status.prepared)
        assertFalse(f.directory.exists())
    }

    @Test
    fun `unprepared save and cancel reject before destination access without creating files`() = fixture { f ->
        val target = object : DoctorExportTarget {
            override fun validate(): Boolean = error("stale target validation must not run")
            override fun open(): OutputStream = error("stale target open must not run")
            override fun discard() { error("unopened stale target must not be discarded") }
        }
        val saved = f.runtime.save(1L, target, 1L, clearRequested = false)
        assertEquals(PerformanceOperation.SAVE, saved.operation)
        assertEquals(InputPerformanceStore.Failure.STALE_SNAPSHOT, saved.failure)
        val cancelled = f.runtime.cancel(1L, 1L, clearRequested = false)
        assertEquals(PerformanceOperation.CANCEL, cancelled.operation)
        assertEquals(InputPerformanceStore.Failure.STALE_SNAPSHOT, cancelled.failure)
        assertFalse(f.runtime.collectionFailed)
        assertFalse(f.directory.exists())
    }

    @Test
    fun `writer progress preserves last valid monotonic value after a bad clock without inventing resources`() = fixture { f ->
        f.runtime.markBusy()
        f.runtime.finishWriterOperation()
        assertEquals(100L, f.status().lastProgressElapsedNs)
        f.time = -1L
        f.runtime.finishWriterOperation()
        assertEquals(100L, f.status().lastProgressElapsedNs)
        assertEquals(0L, f.status().summary.sampleCount)
        assertEquals(0, f.status().queueDepth)
        assertFalse(f.directory.exists())
    }

    @Test
    fun `clear intent refuses a missing parent and a directory at its fixed marker path`() = fixture { f ->
        val missing = File(f.root, "missing-parent")
        val absent = PerformanceClearIntent(missing)
        assertFalse(absent.exists())
        assertFailsWith<IOException> { absent.begin() }
        val marker = File(f.root, "doctor-performance-clear.pending")
        assertTrue(marker.mkdir())
        val intent = PerformanceClearIntent(f.root)
        assertTrue(intent.exists())
        assertFailsWith<IOException> { intent.begin() }
        assertTrue(marker.isDirectory)
    }

    @Test
    fun `clear intent cannot report completion when no durable intent exists`() = fixture { f ->
        val intent = PerformanceClearIntent(f.root)
        assertFalse(intent.exists())
        assertFailsWith<IOException> { intent.complete() }
        assertFalse(intent.exists())
    }

    private fun fixture(block: (Fixture) -> Unit) {
        val root = Files.createTempDirectory("performance-runtime-control").toFile()
        try { block(Fixture(root)) } finally { root.deleteRecursively() }
    }
    private class Fixture(val root: File) {
        var time = 100L
        val directory = File(root, "performance")
        val runtime = PerformanceRuntime(directory,
            InputPerformanceStore.Build("0.0.0", "0000000", "development-synthetic"), { time })
        private val queue = InputPerformanceRecorder({ 100L }).snapshot()
        fun status(capturing: Boolean = false, clearRequested: Boolean = false) = runtime.status(queue, capturing, clearRequested)
    }
}
