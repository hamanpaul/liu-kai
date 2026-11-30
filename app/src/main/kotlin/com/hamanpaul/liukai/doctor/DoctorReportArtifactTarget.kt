package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreLimits
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.IOException
import java.io.OutputStream
import java.nio.channels.FileChannel
import java.nio.file.AccessDeniedException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.Path
import java.nio.file.StandardCopyOption
import java.nio.file.StandardOpenOption
import java.security.MessageDigest
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipFile

internal data class DoctorReportArtifactInfo(
    val fileName: String,
    val byteCount: Long,
    val sha256: String,
)

internal enum class DoctorReportArtifactIoOperation {
    FORCE_FILE,
    MOVE_TO_DIGEST,
    FORCE_DIRECTORY,
}

internal class DoctorReportArtifactTarget(
    private val reportDirectory: Path,
    private val maxBytes: Long = DoctorStoreLimits.DEFAULT.maxExportBytes,
    private val ioFault: (DoctorReportArtifactIoOperation) -> Unit = {},
) : DoctorExportTarget {
    private var stage: Path? = null
    private var output: ReportOutputStream? = null
    var committedInfo: DoctorReportArtifactInfo? = null
        private set

    override fun validate(): Boolean {
        if (!supportedLimit(maxBytes) || stage != null || committedInfo != null) return false
        Files.createDirectories(reportDirectory)
        return Files.isDirectory(reportDirectory, LinkOption.NOFOLLOW_LINKS)
    }

    override fun open(): OutputStream? {
        if (!validate()) return null
        val temporary = Files.createTempFile(reportDirectory, ".doctor-report-", ".tmp")
        stage = temporary
        return ReportOutputStream(
            Files.newOutputStream(temporary, StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS),
            maxBytes,
        ).also { output = it }
    }

    override fun complete() {
        if (committedInfo != null) return
        val temporary = stage ?: throw IOException("Report stage unavailable")
        val stream = output ?: throw IOException("Report output unavailable")
        if (!stream.closed || stream.failed) throw IOException("Report output did not close successfully")

        ioFault(DoctorReportArtifactIoOperation.FORCE_FILE)
        FileChannel.open(temporary, StandardOpenOption.WRITE, LinkOption.NOFOLLOW_LINKS).use { it.force(true) }
        val info = verifiedInfo(temporary, maxBytes)
        if (info.byteCount != stream.byteCount) throw IOException("Report stage size changed")
        val destination = reportDirectory.resolve(info.fileName)
        if (Files.exists(destination, LinkOption.NOFOLLOW_LINKS)) {
            if (verifiedInfo(destination, maxBytes) != info) throw IOException("Existing report does not match")
            Files.delete(temporary)
        } else {
            // The existing writer queue serializes all publishers in this private directory.
            ioFault(DoctorReportArtifactIoOperation.MOVE_TO_DIGEST)
            Files.move(temporary, destination, StandardCopyOption.ATOMIC_MOVE)
        }
        stage = null

        ioFault(DoctorReportArtifactIoOperation.FORCE_DIRECTORY)
        FileChannel.open(reportDirectory, StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS).use { it.force(true) }
        val parent = reportDirectory.parent ?: throw IOException("Report parent unavailable")
        FileChannel.open(parent, StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS).use { it.force(true) }
        committedInfo = info
        output = null
    }

    override fun discard() {
        try {
            output?.close()
        } catch (_: Exception) {
            // Cleanup must not replace the copy or durability failure reported by the writer.
        }
        val temporary = stage ?: return
        try {
            Files.deleteIfExists(temporary)
            stage = null
            output = null
        } catch (_: Exception) {
            // A later discard may retry this stage; complete digest files are never cleanup targets.
        }
    }

    private class ReportOutputStream(
        private val delegate: OutputStream,
        private val limit: Long,
    ) : OutputStream() {
        var closed = false
            private set
        var failed = false
            private set
        var byteCount = 0L
            private set

        override fun write(value: Int) {
            requireCapacity(1)
            try {
                delegate.write(value)
                byteCount += 1L
            } catch (failure: Exception) {
                failed = true
                throw failure
            }
        }

        override fun write(bytes: ByteArray, offset: Int, length: Int) {
            if (offset < 0 || length < 0 || offset > bytes.size - length) {
                failed = true
                throw IndexOutOfBoundsException()
            }
            requireCapacity(length)
            try {
                delegate.write(bytes, offset, length)
                byteCount += length.toLong()
            } catch (failure: Exception) {
                failed = true
                throw failure
            }
        }

        override fun flush() {
            requireCapacity(0)
            try {
                delegate.flush()
            } catch (failure: Exception) {
                failed = true
                throw failure
            }
        }

        override fun close() {
            if (closed) return
            try {
                delegate.close()
            } catch (failure: Exception) {
                failed = true
                throw failure
            } finally {
                closed = true
            }
        }

        private fun requireCapacity(additionalBytes: Int) {
            if (closed || failed) throw IOException("Report output is not writable")
            if (additionalBytes.toLong() > limit - byteCount) {
                failed = true
                throw IOException("Report byte limit exceeded")
            }
        }
    }

    companion object {
        private const val BUFFER_BYTES = 8192
        private val SHA256 = Regex("[0-9a-f]{64}")
        private val ZIP_ENTRIES = setOf(
            "doctor/manifest-v1.json",
            "doctor/mark-v1.json",
            "doctor/events-v1.jsonl",
        )

        fun inspect(
            reportDirectory: Path,
            expectedSha256: String,
            maxBytes: Long = DoctorStoreLimits.DEFAULT.maxExportBytes,
        ): DoctorStoreResult<DoctorReportArtifactInfo> {
            if (!SHA256.matches(expectedSha256) || !supportedLimit(maxBytes)) {
                return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
            }
            return try {
                if (!Files.isDirectory(reportDirectory, LinkOption.NOFOLLOW_LINKS)) {
                    return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
                }
                val info = verifiedInfo(reportDirectory.resolve(fileName(expectedSha256)), maxBytes)
                if (info.sha256 != expectedSha256) {
                    DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
                } else {
                    DoctorStoreResult.Ok(info)
                }
            } catch (_: AccessDeniedException) {
                DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED)
            } catch (_: SecurityException) {
                DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED)
            } catch (_: IOException) {
                DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)
            } catch (_: RuntimeException) {
                DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR)
            }
        }

        private fun supportedLimit(maxBytes: Long): Boolean =
            maxBytes in 1L..DoctorStoreLimits.DEFAULT.maxExportBytes

        private fun fileName(sha256: String): String = "doctor-report-$sha256.zip"

        private fun verifiedInfo(path: Path, maxBytes: Long): DoctorReportArtifactInfo {
            if (!Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS)) {
                throw IOException("Report is not a regular file")
            }
            val buffer = ByteArray(BUFFER_BYTES)
            val digest = MessageDigest.getInstance("SHA-256")
            var byteCount = 0L
            Files.newInputStream(path, StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS).use { input ->
                while (true) {
                    val read = input.read(buffer)
                    if (read < 0) break
                    if (read.toLong() > maxBytes - byteCount) throw IOException("Report byte limit exceeded")
                    byteCount += read.toLong()
                    digest.update(buffer, 0, read)
                }
            }
            ZipFile(path.toFile()).use { zip ->
                val names = mutableSetOf<String>()
                val entries = zip.entries()
                while (entries.hasMoreElements()) {
                    val entry = entries.nextElement()
                    if (!ZIP_ENTRIES.contains(entry.name) || !names.add(entry.name) ||
                        entry.method != ZipEntry.STORED || entry.size < 0L || entry.size > maxBytes ||
                        entry.compressedSize != entry.size
                    ) {
                        throw IOException("Invalid Doctor report entry")
                    }
                    val crc = CRC32()
                    var entryBytes = 0L
                    zip.getInputStream(entry).use { input ->
                        while (true) {
                            val read = input.read(buffer)
                            if (read < 0) break
                            if (read.toLong() > entry.size - entryBytes) throw IOException("Report entry size changed")
                            entryBytes += read.toLong()
                            crc.update(buffer, 0, read)
                        }
                    }
                    if (entryBytes != entry.size || crc.value != entry.crc) {
                        throw IOException("Report entry size or CRC mismatch")
                    }
                }
                if (names != ZIP_ENTRIES) throw IOException("Doctor report entries missing")
            }
            val sha256 = digest.digest().joinToString("") { "%02x".format(it.toInt() and 0xff) }
            return DoctorReportArtifactInfo(fileName(sha256), byteCount, sha256)
        }
    }
}
