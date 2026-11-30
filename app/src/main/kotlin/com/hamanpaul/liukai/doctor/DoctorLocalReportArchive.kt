package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.Path
import java.nio.file.StandardOpenOption
import java.security.MessageDigest
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

internal object DoctorLocalReportArchive {
    private const val MAX_SUMMARY_BYTES = 16_384
    private const val BUFFER_BYTES = 8_192

    fun save(
        reportDirectory: Path,
        info: DoctorReportArtifactInfo,
        summaryText: String,
        target: DoctorExportTarget,
    ): DoctorStoreResult<Unit> {
        if (summaryText.isEmpty() || summaryText.length > MAX_SUMMARY_BYTES) {
            return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        }
        val summary = summaryText.toByteArray(Charsets.UTF_8)
        if (summary.size > MAX_SUMMARY_BYTES) {
            return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
        }
        val verified = when (val result = DoctorReportArtifactTarget.inspect(reportDirectory, info.sha256)) {
            is DoctorStoreResult.Ok -> result.value
            is DoctorStoreResult.Error -> return result
        }
        if (verified != info) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT)

        var completed = false
        try {
            if (!target.validate()) return DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST)
            Files.newInputStream(
                reportDirectory.resolve(verified.fileName), StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS,
            ).use { input ->
                val output = target.open() ?: throw IOException("Report target unavailable")
                ZipOutputStream(output).use { zip ->
                    zip.putNextEntry(ZipEntry("summary.txt").apply { time = 0L })
                    zip.write(summary)
                    zip.closeEntry()
                    zip.putNextEntry(ZipEntry("doctor/${verified.fileName}").apply { time = 0L })
                    val buffer = ByteArray(BUFFER_BYTES)
                    val digest = MessageDigest.getInstance("SHA-256")
                    var byteCount = 0L
                    while (true) {
                        val read = input.read(buffer)
                        if (read < 0) break
                        if (read == 0) continue
                        if (read.toLong() > verified.byteCount - byteCount) {
                            throw IOException("Report source size changed")
                        }
                        zip.write(buffer, 0, read)
                        digest.update(buffer, 0, read)
                        byteCount += read.toLong()
                    }
                    val sha256 = digest.digest().joinToString("") { "%02x".format(it.toInt() and 0xff) }
                    if (byteCount != verified.byteCount || sha256 != verified.sha256) {
                        throw IOException("Report source changed")
                    }
                    zip.closeEntry()
                    zip.flush()
                }
            }
            target.complete()
            completed = true
            return DoctorStoreResult.Ok(Unit)
        } catch (_: SecurityException) {
            return DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED)
        } catch (_: IOException) {
            return DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR)
        } catch (_: RuntimeException) {
            return DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR)
        } finally {
            if (!completed) {
                try {
                    target.discard()
                } catch (_: Exception) {
                    // Cleanup must preserve the primary validation, copy, or completion failure.
                }
            }
        }
    }
}
