package com.hamanpaul.liukai.performance

import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.performance.InputPerformanceStore.Failure.*
import com.hamanpaul.liukai.performance.PerformanceOperation.*
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.NoSuchFileException
import java.nio.file.StandardOpenOption.*
import java.nio.file.attribute.BasicFileAttributes

internal enum class PerformanceOperation { PREPARE, SAVE, CANCEL }

internal data class PerformancePreparedExport(
    val token: Long,
    val summary: InputPerformanceStore.Summary,
    val files: List<InputPerformanceStore.FileInfo>,
    val expiresAtElapsedMs: Long,
)

internal data class PerformanceResult(
    val operation: PerformanceOperation,
    val failure: InputPerformanceStore.Failure? = null,
    val prepared: PerformancePreparedExport? = null,
) {
    val success get() = failure == null
}

internal data class PerformanceStatus(
    val failure: InputPerformanceStore.Failure? = null,
    val summary: InputPerformanceStore.Summary = InputPerformanceStore.Summary(),
    val queueDepth: Int = 0,
    val dropped: Long = 0L,
    val droppedEpisodes: Long = 0L,
    val contendedDropped: Long = 0L,
    val writerStale: Boolean = true,
    val lastProgressElapsedNs: Long = 0L,
    val prepared: Boolean = false,
    val pendingClear: Boolean = false,
    val capturing: Boolean = false,
)

/** Writer-thread-only store/export state. The existing permanent Doctor loop owns this object. */
internal class PerformanceRuntime(
    private val directory: File,
    private val build: InputPerformanceStore.Build,
    private val elapsedNs: () -> Long,
) {
    private class OwnedExport(
        val preview: PerformancePreparedExport,
        val snapshot: InputPerformanceStore.Snapshot,
        val clearSerial: Long,
    )

    private val store by lazy { InputPerformanceStore(directory, build) }
    private var summary = InputPerformanceStore.Summary()
    private var collectionFailure: InputPerformanceStore.Failure? = null
    private var exportFailure: InputPerformanceStore.Failure? = null
    private var prepared: OwnedExport? = null
    private var nextToken = 0L
    private var initialized = false
    private var busy = false
    private var pendingClear = false
    private var lastProgressNs = 0L

    val collectionFailed: Boolean get() = collectionFailure != null || pendingClear

    fun markBusy() {
        busy = true
    }

    fun finishWriterOperation() {
        busy = false
        progress()
    }

    fun markPendingClearFailure() {
        prepared = null
        pendingClear = true
        collectionFailure = collectionFailure ?: IO
        busy = false
    }

    /** Only startup/explicit recovery reads old retention; append supplies its own exact summary. */
    fun recover(): Boolean {
        if (!pendingClear) return collect { summary = store.createSnapshot().summary }
        busy = false
        return false
    }

    fun append(
        batch: InputPerformanceRecorder.Batch,
        resources: List<InputPerformanceResources.Sample> = emptyList(),
    ): Boolean = collect { summary = store.append(batch, resources) }

    fun clear(): Boolean {
        prepared = null
        pendingClear = true
        return collect {
            store.clear()
            summary = InputPerformanceStore.Summary()
            pendingClear = false
            exportFailure = null
        }
    }

    fun prepare(clearSerial: Long, clearRequested: Boolean): PerformanceResult {
        if (clearRequested || pendingClear) {
            busy = false
            return finish(PREPARE, STALE_SNAPSHOT)
        }
        prepared = null // exactly one retained snapshot, including when replacement fails
        val failure = attempt {
            val snapshot = store.createSnapshot()
            val now = elapsedNs()
            if (now < 0L) throw InputPerformanceStore.StoreException(INVALID_DATA)
            nextToken++
            val preview = PerformancePreparedExport(
                nextToken, snapshot.summary, snapshot.files, now / NS_PER_MS + EXPORT_TTL_MS,
            )
            prepared = OwnedExport(preview, snapshot, clearSerial)
            summary = snapshot.summary
        }
        return finish(PREPARE, failure, prepared?.preview)
    }

    fun save(
        token: Long,
        target: DoctorExportTarget,
        clearSerial: Long,
        clearRequested: Boolean,
    ): PerformanceResult {
        val owned = reviewed(token, clearSerial, clearRequested)
        busy = false
        if (owned == null) return finish(SAVE, STALE_SNAPSHOT)
        var opened = false
        val failure = try {
            if (target.validate()) {
                val output = target.open() ?: throw IOException("performance destination unavailable")
                opened = true
                output.use { store.writeZip(owned.snapshot, it) }
                prepared = null
                return finish(SAVE)
            }
            INVALID_DATA
        } catch (failure: InputPerformanceStore.StoreException) {
            failure.failure
        } catch (_: Exception) {
            // Document provider, stream close and permission failures remain local to this channel.
            IO
        }
        if (opened) {
            try {
                target.discard()
            } catch (_: Exception) {
                return finish(SAVE, IO)
            }
        }
        return finish(SAVE, failure)
    }

    fun cancel(token: Long, clearSerial: Long, clearRequested: Boolean): PerformanceResult {
        if (reviewed(token, clearSerial, clearRequested) == null) return finish(CANCEL, STALE_SNAPSHOT)
        prepared = null
        return finish(CANCEL)
    }

    fun status(
        queue: InputPerformanceRecorder.Snapshot,
        capturing: Boolean,
        clearRequested: Boolean,
    ): PerformanceStatus {
        expirePrepared()
        return PerformanceStatus(
            failure = collectionFailure ?: exportFailure,
            summary = summary,
            queueDepth = queue.pendingSamples,
            dropped = queue.dropped,
            droppedEpisodes = queue.droppedEpisodes,
            contendedDropped = queue.contendedDropped,
            writerStale = busy || !initialized || collectionFailed,
            lastProgressElapsedNs = lastProgressNs,
            prepared = prepared != null,
            pendingClear = pendingClear || clearRequested,
            capturing = capturing && !collectionFailed,
        )
    }

    private fun reviewed(token: Long, clearSerial: Long, clearRequested: Boolean): OwnedExport? {
        expirePrepared()
        if (clearRequested || prepared?.clearSerial != clearSerial) prepared = null
        return prepared?.takeIf { token == it.preview.token }
    }

    private fun expirePrepared() {
        val owned = prepared ?: return
        val now = elapsedNs()
        if (now < 0L || now / NS_PER_MS >= owned.preview.expiresAtElapsedMs) prepared = null
    }

    private fun progress() {
        val now = elapsedNs()
        if (now >= 0L) lastProgressNs = now
    }

    private fun finish(
        operation: PerformanceOperation,
        failure: InputPerformanceStore.Failure? = null,
        preview: PerformancePreparedExport? = null,
    ): PerformanceResult {
        exportFailure = failure
        if (failure == null) progress()
        return PerformanceResult(operation, failure, preview)
    }

    private fun collect(action: () -> Unit): Boolean = attempt {
        action()
        initialized = true
        collectionFailure = null
        progress()
    } == null

    private fun attempt(action: () -> Unit): InputPerformanceStore.Failure? {
        val failure = try {
            action()
            null
        } catch (failure: InputPerformanceStore.StoreException) {
            failure.failure
        } catch (_: Exception) {
            INVALID_DATA
        }
        busy = false
        if (failure != null) collectionFailure = failure
        return failure
    }

    companion object {
        private const val NS_PER_MS = 1_000_000L
        private const val EXPORT_TTL_MS = 15L * 60_000L
    }
}

/** One fixed parent intent, not an alternate store or a general filesystem transaction. */
internal class PerformanceClearIntent(directory: File) {
    private val parent = directory.toPath()
    private val path = parent.resolve("doctor-performance-clear.pending")

    fun exists(): Boolean = try {
        Files.readAttributes(path, BasicFileAttributes::class.java, NOFOLLOW_LINKS)
        true
    } catch (_: NoSuchFileException) {
        false
    }

    fun begin() {
        if (!Files.isDirectory(parent, NOFOLLOW_LINKS) || (exists() && !Files.isRegularFile(path, NOFOLLOW_LINKS))) {
            throw IOException("clear intent unavailable")
        }
        // Even an interrupted write leaves an owned intent that startup treats as pending.
        FileChannel.open(path, CREATE, WRITE, TRUNCATE_EXISTING, NOFOLLOW_LINKS).use { channel ->
            val bytes = ByteBuffer.wrap("liukai-combined-clear-v1\n".toByteArray())
            while (bytes.hasRemaining()) channel.write(bytes)
            channel.force(true)
        }
        forceParent()
    }

    fun complete() {
        Files.delete(path)
        try {
            forceParent()
        } catch (failure: Exception) {
            // Removal was not durably confirmed. Restore the same intent if storage permits it.
            try {
                begin()
            } catch (_: Exception) {
                /* caller keeps collection blocked and reports IO */
            }
            throw failure
        }
    }

    private fun forceParent() = FileChannel.open(parent, READ).use { it.force(true) }
}
