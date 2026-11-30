package com.hamanpaul.liukai.performance

import com.hamanpaul.liukai.doctor.DoctorExportTarget
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.NoSuchFileException
import java.nio.file.StandardOpenOption
import java.nio.file.attribute.BasicFileAttributes
import java.util.Collections

internal enum class PerformanceOperation { PREPARE, SAVE, CANCEL }

internal data class PerformancePreparedExport(
    val token: Long,
    val summary: InputPerformanceStore.Summary,
    val files: List<InputPerformanceStore.FileInfo>,
    val expiresAtElapsedMs: Long,
)

internal data class PerformanceResult(
    val operation: PerformanceOperation,
    val success: Boolean,
    val failure: InputPerformanceStore.Failure?,
    val prepared: PerformancePreparedExport? = null,
)

internal data class PerformanceStatus(
    val failure: InputPerformanceStore.Failure? = null,
    val summary: InputPerformanceStore.Summary = InputPerformanceStore.Summary(0L, 0L, 0L, 0L, 0L, 0L, 0),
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
    private data class OwnedExport(
        val preview: PerformancePreparedExport,
        val snapshot: InputPerformanceStore.Snapshot,
        val clearSerial: Long,
    )
    private var store: InputPerformanceStore? = null
    private var summary = InputPerformanceStore.Summary(0L, 0L, 0L, 0L, 0L, 0L, 0)
    private var collectionFailure: InputPerformanceStore.Failure? = null
    private var exportFailure: InputPerformanceStore.Failure? = null
    private var prepared: OwnedExport? = null
    private var nextToken = 0L
    private var initialized = false
    private var busy = false
    private var pendingClear = false
    private var lastProgressNs = 0L

    val collectionFailed: Boolean get() = collectionFailure != null || pendingClear

    fun markBusy() { busy = true }
    fun finishWriterOperation() { busy = false; progress() }
    fun markPendingClearFailure() {
        prepared = null
        pendingClear = true
        if (collectionFailure == null) collectionFailure = InputPerformanceStore.Failure.IO
        busy = false
    }

    /** Only startup/explicit recovery reads old retention; append supplies its own exact summary. */
    fun recover(): Boolean {
        if (pendingClear) { busy = false; return false }
        return collectionCall {
            summary = currentStore().createSnapshot().summary
            initialized = true
        }
    }

    fun append(batch: InputPerformanceRecorder.Batch, resources: List<InputPerformanceResources.Sample> = emptyList()): Boolean = collectionCall {
        summary = currentStore().append(batch, resources)
        initialized = true
    }

    fun clear(): Boolean {
        prepared = null
        pendingClear = true
        val cleared = collectionCall {
            currentStore().clear()
            summary = InputPerformanceStore.Summary(0L, 0L, 0L, 0L, 0L, 0L, 0)
            initialized = true
        }
        if (cleared) {
            pendingClear = false
            exportFailure = null
        }
        return cleared
    }

    fun prepare(clearSerial: Long, clearRequested: Boolean): PerformanceResult {
        if (clearRequested || pendingClear) {
            busy = false
            return failed(PerformanceOperation.PREPARE, InputPerformanceStore.Failure.STALE_SNAPSHOT)
        }
        prepared = null // exactly one retained snapshot, including when replacement fails
        busy = true
        return try {
            val snapshot = currentStore().createSnapshot()
            if (snapshot.summary.rawBytes > MAX_SNAPSHOT_BYTES || snapshot.files.size > 128 || nextToken == Long.MAX_VALUE) {
                throw InputPerformanceStore.StoreException(InputPerformanceStore.Failure.LIMIT_EXCEEDED)
            }
            val now = nowMs()
            if (now > Long.MAX_VALUE - EXPORT_TTL_MS) {
                throw InputPerformanceStore.StoreException(InputPerformanceStore.Failure.LIMIT_EXCEEDED)
            }
            nextToken++
            val preview = PerformancePreparedExport(nextToken, snapshot.summary,
                Collections.unmodifiableList(snapshot.files.toList()), now + EXPORT_TTL_MS)
            prepared = OwnedExport(preview, snapshot, clearSerial)
            summary = snapshot.summary
            exportFailure = null
            progress()
            PerformanceResult(PerformanceOperation.PREPARE, true, null, preview)
        } catch (failure: Exception) {
            val reason = storeFailure(failure)
            collectionFailure = reason
            failed(PerformanceOperation.PREPARE, reason)
        } finally { busy = false }
    }

    fun save(token: Long, target: DoctorExportTarget, clearSerial: Long, clearRequested: Boolean): PerformanceResult {
        val owned = reviewed(token, clearSerial, clearRequested) ?: run {
            busy = false
            return failed(PerformanceOperation.SAVE, InputPerformanceStore.Failure.STALE_SNAPSHOT)
        }
        busy = true
        var opened = false
        var result = try {
            if (!target.validate()) {
                failed(PerformanceOperation.SAVE, InputPerformanceStore.Failure.INVALID_DATA)
            } else {
                val output = target.open() ?: throw IOException("performance destination unavailable")
                opened = true
                output.use { currentStore().writeZip(owned.snapshot, it) }
                prepared = null
                exportFailure = null
                progress()
                PerformanceResult(PerformanceOperation.SAVE, true, null)
            }
        } catch (failure: InputPerformanceStore.StoreException) {
            failed(PerformanceOperation.SAVE, failure.failure)
        } catch (_: Exception) {
            // Document provider, stream close and permission failures remain local to this channel.
            failed(PerformanceOperation.SAVE, InputPerformanceStore.Failure.IO)
        } finally { busy = false }
        if (!result.success && opened) {
            try { target.discard() } catch (_: Exception) {
                result = failed(PerformanceOperation.SAVE, InputPerformanceStore.Failure.IO)
            }
        }
        return result
    }

    fun cancel(token: Long, clearSerial: Long, clearRequested: Boolean): PerformanceResult {
        if (reviewed(token, clearSerial, clearRequested) == null) {
            return failed(PerformanceOperation.CANCEL, InputPerformanceStore.Failure.STALE_SNAPSHOT)
        }
        prepared = null
        exportFailure = null
        progress()
        return PerformanceResult(PerformanceOperation.CANCEL, true, null)
    }

    fun status(queue: InputPerformanceRecorder.Snapshot, capturing: Boolean, clearRequested: Boolean): PerformanceStatus {
        expirePrepared()
        return PerformanceStatus(
            failure = collectionFailure ?: exportFailure, summary = summary,
            queueDepth = queue.pendingSamples, dropped = queue.dropped,
            droppedEpisodes = queue.droppedEpisodes, contendedDropped = queue.contendedDropped,
            writerStale = busy || !initialized || collectionFailed,
            lastProgressElapsedNs = lastProgressNs, prepared = prepared != null,
            pendingClear = pendingClear || clearRequested, capturing = capturing && !collectionFailed,
        )
    }

    private fun reviewed(token: Long, clearSerial: Long, clearRequested: Boolean): OwnedExport? {
        expirePrepared()
        val owned = prepared ?: return null
        if (clearRequested || owned.clearSerial != clearSerial) {
            prepared = null
            return null
        }
        return owned.takeIf { token == it.preview.token }
    }

    private fun expirePrepared() {
        val owned = prepared ?: return
        val now = elapsedNs()
        if (now < 0L || now / 1_000_000L >= owned.preview.expiresAtElapsedMs) prepared = null
    }

    private fun currentStore(): InputPerformanceStore = store ?: InputPerformanceStore(directory, build).also { store = it }
    private fun nowMs(): Long = elapsedNs().let {
        if (it < 0L) throw InputPerformanceStore.StoreException(InputPerformanceStore.Failure.INVALID_DATA)
        it / 1_000_000L
    }
    private fun progress() { elapsedNs().takeIf { it >= 0L }?.let { lastProgressNs = it } }
    private fun failed(operation: PerformanceOperation, failure: InputPerformanceStore.Failure): PerformanceResult {
        exportFailure = failure
        return PerformanceResult(operation, false, failure)
    }
    private inline fun collectionCall(action: () -> Unit): Boolean {
        busy = true
        return try {
            action()
            collectionFailure = null
            progress()
            true
        } catch (failure: Exception) {
            collectionFailure = storeFailure(failure)
            false
        } finally { busy = false }
    }
    private fun storeFailure(failure: Exception): InputPerformanceStore.Failure = when (failure) {
        is InputPerformanceStore.StoreException -> failure.failure
        is IOException, is SecurityException -> InputPerformanceStore.Failure.IO
        else -> InputPerformanceStore.Failure.INVALID_DATA
    }
    companion object {
        private const val EXPORT_TTL_MS = 15L * 60_000L
        private const val MAX_SNAPSHOT_BYTES = 8_388_608L
    }
}

/** One fixed parent intent, not an alternate store or a general filesystem transaction. */
internal class PerformanceClearIntent(directory: File) {
    private val parent = directory.toPath()
    private val path = parent.resolve("doctor-performance-clear.pending")

    fun exists(): Boolean = try {
        Files.readAttributes(path, BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
        true
    } catch (_: NoSuchFileException) { false }

    fun begin() {
        if (!Files.isDirectory(parent, LinkOption.NOFOLLOW_LINKS) ||
            (exists() && !Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS))) throw IOException("clear intent unavailable")
        // Even an interrupted write leaves an owned intent that startup treats as pending.
        FileChannel.open(path, StandardOpenOption.CREATE, StandardOpenOption.WRITE,
            StandardOpenOption.TRUNCATE_EXISTING, LinkOption.NOFOLLOW_LINKS).use { channel ->
            val bytes = ByteBuffer.wrap("liukai-combined-clear-v1\n".toByteArray(Charsets.US_ASCII))
            while (bytes.hasRemaining()) channel.write(bytes)
            channel.force(true)
        }
        forceParent()
    }

    fun complete() {
        Files.delete(path)
        try { forceParent() } catch (failure: Exception) {
            // Removal was not durably confirmed. Restore the same intent if storage permits it.
            try { begin() } catch (_: Exception) { /* caller keeps collection blocked and reports IO */ }
            throw failure
        }
    }

    private fun forceParent() { FileChannel.open(parent, StandardOpenOption.READ).use { it.force(true) } }
}
