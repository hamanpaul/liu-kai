package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure.*
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult.Error
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult.Ok
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.nio.file.AccessDeniedException
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.StandardOpenOption.READ

/** 中止一連串步驟並帶出原因；只在 doctorResult 之內拋出。 */
internal class DoctorRefusal(val reason: DoctorStoreFailure) : Exception()

internal val DoctorStoreResult<*>.failure: DoctorStoreFailure?
    get() = (this as? Error)?.reason

internal val <T> DoctorStoreResult<T>.valueOrNull: T?
    get() = (this as? Ok)?.value

internal fun <T> DoctorStoreResult<T>.orRefuse(): T = when (this) {
    is Ok -> value
    is Error -> throw DoctorRefusal(reason)
}

internal fun <T> doctorResult(
    ioFailure: DoctorStoreFailure = IO_ERROR,
    action: () -> T,
): DoctorStoreResult<T> = try {
    Ok(action())
} catch (failure: Exception) {
    Error(
        when (failure) {
            is DoctorRefusal -> failure.reason
            is AccessDeniedException, is SecurityException -> PERMISSION_DENIED
            is IOException -> ioFailure
            else -> IO_ERROR
        },
    )
}

internal interface DoctorExportTarget {
    fun validate(): Boolean
    fun open(): OutputStream?
    fun complete() = Unit
    fun discard()
}

/** 把來源檔交給 copy 寫入目標（由 copy 關閉輸出）；沒有完成就丟棄半成品，成功時回傳 null。 */
internal fun DoctorExportTarget.write(
    source: Path,
    copy: (InputStream, OutputStream) -> Unit,
): DoctorStoreFailure? {
    var completed = false
    try {
        if (!validate()) return INVALID_REQUEST
        Files.newInputStream(source, READ, NOFOLLOW_LINKS).use { input ->
            copy(input, open() ?: throw IOException("Export target unavailable"))
        }
        complete()
        completed = true
        return null
    } catch (_: SecurityException) {
        return PERMISSION_DENIED
    } catch (_: Exception) {
        // A failed external document provider must not terminate the IME process.
        return IO_ERROR
    } finally {
        if (!completed) {
            try {
                discard()
            } catch (_: Exception) {
                // Cleanup must preserve the primary validation, copy, or completion failure.
            }
        }
    }
}

/** 讀到結尾並回傳位元組數；一超過 limit 就中止，不信任檔案宣稱的大小。 */
internal fun InputStream.readBounded(limit: Long, consume: (ByteArray, Int) -> Unit): Long {
    val buffer = ByteArray(8_192)
    var total = 0L
    while (true) {
        val read = read(buffer)
        if (read < 0) return total
        if (read > limit - total) throw IOException("Report byte limit exceeded")
        consume(buffer, read)
        total += read
    }
}

internal fun ByteArray.toHex(): String = joinToString("") { "%02x".format(it) }
