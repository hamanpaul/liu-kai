package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.IOException
import java.nio.file.Path
import java.security.MessageDigest
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

internal object DoctorLocalReportArchive {
    const val MAX_SUMMARY_BYTES = 16_384

    fun save(
        reportDirectory: Path,
        info: DoctorReportArtifactInfo,
        summaryText: String,
        target: DoctorExportTarget,
    ): DoctorStoreResult<Unit> = doctorResult {
        val summary = summaryText.toByteArray()
        if (summary.size !in 1..MAX_SUMMARY_BYTES) throw DoctorRefusal(INVALID_REQUEST)
        val verified = DoctorReportArtifactTarget.inspect(reportDirectory, info.sha256).orRefuse()
        if (verified != info) throw DoctorRefusal(INVALID_SNAPSHOT)
        val failure = target.write(reportDirectory.resolve(info.fileName)) { input, output ->
            ZipOutputStream(output).use { zip ->
                zip.putNextEntry(ZipEntry("summary.txt").apply { time = 0L })
                zip.write(summary)
                zip.closeEntry()
                zip.putNextEntry(ZipEntry("doctor/${info.fileName}").apply { time = 0L })
                val digest = MessageDigest.getInstance("SHA-256")
                val byteCount = input.readBounded(info.byteCount) { buffer, length ->
                    zip.write(buffer, 0, length)
                    digest.update(buffer, 0, length)
                }
                if (byteCount != info.byteCount || digest.digest().toHex() != info.sha256) {
                    throw IOException("Report source changed")
                }
                zip.closeEntry()
                zip.flush()
            }
        }
        if (failure != null) throw DoctorRefusal(failure)
    }
}
