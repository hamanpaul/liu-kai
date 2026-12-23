package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*
import com.hamanpaul.liukai.doctor.DoctorReportArtifactIoOperation.*
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardOpenOption.READ
import java.nio.file.StandardOpenOption.WRITE
import java.security.MessageDigest
import java.util.zip.ZipFile

internal data class DoctorReportArtifactInfo(val fileName: String, val byteCount: Long, val sha256: String)

internal enum class DoctorReportArtifactIoOperation { FORCE_FILE, MOVE_TO_DIGEST, FORCE_DIRECTORY }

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
        return Files.isDirectory(reportDirectory, NOFOLLOW_LINKS)
    }

    override fun open(): OutputStream? {
        if (!validate()) return null
        val temporary = Files.createTempFile(reportDirectory, ".doctor-report-", ".tmp")
        stage = temporary
        return ReportOutputStream(Files.newOutputStream(temporary, WRITE, NOFOLLOW_LINKS), maxBytes)
            .also { output = it }
    }

    override fun complete() {
        if (committedInfo != null) return
        val temporary = stage ?: throw IOException("Report stage unavailable")
        val stream = output ?: throw IOException("Report output unavailable")
        if (!stream.closed || stream.failed) throw IOException("Report output did not close successfully")

        ioFault(FORCE_FILE)
        force(temporary, WRITE, NOFOLLOW_LINKS)
        val info = verifiedInfo(temporary, maxBytes)
        if (info.byteCount != stream.byteCount) throw IOException("Report stage size changed")
        val destination = reportDirectory.resolve(info.fileName)
        if (Files.exists(destination, NOFOLLOW_LINKS)) {
            if (verifiedInfo(destination, maxBytes) != info) throw IOException("Existing report does not match")
            Files.delete(temporary)
        } else {
            // The existing writer queue serializes all publishers in this private directory.
            ioFault(MOVE_TO_DIGEST)
            Files.move(temporary, destination, ATOMIC_MOVE)
        }
        stage = null

        ioFault(FORCE_DIRECTORY)
        force(reportDirectory, READ, NOFOLLOW_LINKS)
        val parent = reportDirectory.parent ?: throw IOException("Report parent unavailable")
        force(parent, READ, NOFOLLOW_LINKS)
        committedInfo = info
        output = null
    }

    override fun discard() {
        // Cleanup must not replace the copy or durability failure reported by the writer.
        doctorResult { output?.close() }
        doctorResult {
            // A later discard may retry this stage; complete digest files are never cleanup targets.
            stage?.let(Files::deleteIfExists)
            stage = null
            output = null
        }
    }

    private class ReportOutputStream(private val delegate: OutputStream, private val limit: Long) : OutputStream() {
        var closed = false
            private set
        var failed = false
            private set
        var byteCount = 0L
            private set

        override fun write(value: Int) = write(byteArrayOf(value.toByte()), 0, 1)

        override fun write(bytes: ByteArray, offset: Int, length: Int) =
            guarded(length) { delegate.write(bytes, offset, length) }

        override fun flush() = guarded(0, delegate::flush)

        override fun close() {
            if (closed) return
            closed = true
            try {
                delegate.close()
            } catch (failure: Exception) {
                failed = true
                throw failure
            }
        }

        /** 只有完整做完才算健康；中途拋出任何例外都讓整份輸出作廢。 */
        private fun guarded(length: Int, action: () -> Unit) {
            if (closed || failed) throw IOException("Report output is not writable")
            failed = true
            if (length > limit - byteCount) throw IOException("Report byte limit exceeded")
            action()
            byteCount += length
            failed = false
        }
    }

    companion object {
        private val SHA256 = Regex("[0-9a-f]{64}")

        /** 最近一次完整驗證通過的內容；同一個 SHA-256 就是同一份位元組，不必再解析。 */
        @Volatile private var verified: DoctorReportArtifactInfo? = null

        fun info(sha256: String, byteCount: Long) =
            DoctorReportArtifactInfo("doctor-report-$sha256.zip", byteCount, sha256)

        fun inspect(
            reportDirectory: Path,
            expectedSha256: String,
            maxBytes: Long = DoctorStoreLimits.DEFAULT.maxExportBytes,
        ): DoctorStoreResult<DoctorReportArtifactInfo> = doctorResult(ioFailure = INVALID_SNAPSHOT) {
            if (!SHA256.matches(expectedSha256) || !supportedLimit(maxBytes)) fail(INVALID_REQUEST)
            if (!Files.isDirectory(reportDirectory, NOFOLLOW_LINKS)) fail(INVALID_SNAPSHOT)
            val info = verifiedInfo(reportDirectory.resolve(info(expectedSha256, 0L).fileName), maxBytes)
            if (info.sha256 != expectedSha256) fail(INVALID_SNAPSHOT)
            info
        }

        /** 檔案必須仍與固定時記下的 [info] 完全相同。 */
        fun verify(reportDirectory: Path, info: DoctorReportArtifactInfo) {
            if (inspect(reportDirectory, info.sha256).orRefuse() != info) fail(INVALID_SNAPSHOT)
        }

        private fun supportedLimit(maxBytes: Long) = maxBytes in 1L..DoctorStoreLimits.DEFAULT.maxExportBytes

        private fun verifiedInfo(path: Path, maxBytes: Long): DoctorReportArtifactInfo {
            if (!Files.isRegularFile(path, NOFOLLOW_LINKS)) throw IOException("Report is not a regular file")
            val digest = MessageDigest.getInstance("SHA-256")
            val byteCount = Files.newInputStream(path, READ, NOFOLLOW_LINKS).use { input ->
                input.readBounded(maxBytes) { buffer, length -> digest.update(buffer, 0, length) }
            }
            val info = info(digest.digest().toHex(), byteCount)
            if (info == verified) return info
            ZipFile(path.toFile()).use { zip ->
                if (zip.entries().toList().map { it.name }.sorted() != DOCTOR_ENTRIES ||
                    DOCTOR_ENTRIES.any { zip.readStored(it) == null }
                ) {
                    throw IOException("Invalid Doctor report entries")
                }
            }
            verified = info
            return info
        }
    }
}
