package com.hamanpaul.liukai.analysis

import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.NoSuchFileException
import java.nio.file.Path
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import java.nio.file.StandardOpenOption.CREATE
import java.nio.file.StandardOpenOption.READ
import java.nio.file.StandardOpenOption.TRUNCATE_EXISTING
import java.nio.file.StandardOpenOption.WRITE
import java.nio.file.attribute.BasicFileAttributes

internal class AnalysisStore(directory: File) {
    private val directory = directory.toPath()
    private val snapshotFile = this.directory.resolve("snapshot.tsv")
    private val temporaryFile = this.directory.resolve("snapshot.tsv.tmp")
    private val pendingFile = this.directory.resolve("snapshot.pending")

    fun load(): AnalysisSnapshot? = withIoFailure {
        if (!checkDirectory()) return@withIoFailure null
        if (!hasCompleteSnapshot()) return@withIoFailure null
        val bytes = readBounded()
        val snapshot = try {
            AnalysisCodec.decode(bytes)
        } catch (_: IllegalArgumentException) {
            fail(Failure.INVALID_CONTENT)
        }
        if (!checkDirectory() || !hasCompleteSnapshot()) fail(Failure.IO)
        snapshot
    }

    fun save(snapshot: AnalysisSnapshot) {
        val bytes = try {
            AnalysisCodec.encode(snapshot)
        } catch (_: IllegalArgumentException) {
            fail(Failure.INVALID_SNAPSHOT)
        }
        withIoFailure {
            if (!checkDirectory()) {
                Files.createDirectories(directory)
                if (!checkDirectory()) fail(Failure.IO)
            }
            inspectOwnedPaths()
            // 先強制保存未完成標記，之後的失敗不清除它，以免舊同意狀態被當作成功。
            writeForced(pendingFile, "PENDING\n".toByteArray(Charsets.UTF_8))
            writeForced(temporaryFile, bytes)
            val ready = inspectOwnedPaths()
            if (temporaryFile !in ready || pendingFile !in ready) fail(Failure.IO)
            Files.move(temporaryFile, snapshotFile, ATOMIC_MOVE, REPLACE_EXISTING)
            val replaced = inspectOwnedPaths()
            if (temporaryFile in replaced || pendingFile !in replaced) fail(Failure.IO)
            Files.delete(pendingFile)
        }
    }

    private fun checkDirectory(): Boolean {
        val attributes = attributes(directory) ?: return false
        if (!attributes.isDirectory) fail(Failure.UNSAFE_PATH)
        return true
    }

    private fun inspectOwnedPaths(): Set<Path> {
        val present = HashSet<Path>(3)
        for (path in listOf(snapshotFile, temporaryFile, pendingFile)) {
            val attributes = attributes(path) ?: continue
            if (!attributes.isRegularFile) fail(Failure.UNSAFE_PATH)
            present.add(path)
        }
        return present
    }

    private fun hasCompleteSnapshot(): Boolean {
        val present = inspectOwnedPaths()
        if (temporaryFile in present || pendingFile in present) fail(Failure.INCOMPLETE)
        return snapshotFile in present
    }

    private fun attributes(path: Path): BasicFileAttributes? = try {
        Files.readAttributes(path, BasicFileAttributes::class.java, NOFOLLOW_LINKS)
    } catch (_: NoSuchFileException) {
        null
    }

    private fun readBounded(): ByteArray {
        val output = ByteArrayOutputStream()
        val buffer = ByteArray(8192)
        Files.newInputStream(snapshotFile, READ, NOFOLLOW_LINKS).use { input ->
            while (output.size() < MAX_READ_BYTES) {
                val count = input.read(buffer, 0, minOf(buffer.size, MAX_READ_BYTES - output.size()))
                if (count < 0) break
                output.write(buffer, 0, count)
            }
        }
        return output.toByteArray()
    }

    private fun writeForced(path: Path, bytes: ByteArray) {
        FileChannel.open(path, CREATE, WRITE, TRUNCATE_EXISTING, NOFOLLOW_LINKS).use { channel ->
            val buffer = ByteBuffer.wrap(bytes)
            while (buffer.hasRemaining()) channel.write(buffer)
            channel.force(true)
        }
    }

    private inline fun <T> withIoFailure(action: () -> T): T = try {
        action()
    } catch (failure: StoreException) {
        throw failure
    } catch (_: IOException) {
        fail(Failure.IO)
    } catch (_: SecurityException) {
        fail(Failure.IO)
    }

    private fun fail(failure: Failure): Nothing = throw StoreException(failure)

    enum class Failure { INVALID_SNAPSHOT, INVALID_CONTENT, INCOMPLETE, IO, UNSAFE_PATH }

    class StoreException(val failure: Failure) : IOException("analysis store: ${failure.name}")

    private companion object {
        const val MAX_READ_BYTES = 1024 * 1024 + 1
    }
}
