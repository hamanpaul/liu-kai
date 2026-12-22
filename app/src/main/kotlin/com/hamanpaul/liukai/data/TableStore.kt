package com.hamanpaul.liukai.data

import android.content.Context
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.*
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption.*

/**
 * 已載入的字表，給 IME 與設定頁使用。[bundled]：目前字表來自 APK 內建（尚未匯入其他字表）；
 * [stamp]：編譯時字表檔與自訂字詞的變更戳記。
 */
class LoadedTables(val image: TableImage, val bundled: Boolean, internal val stamp: Long)

/** 讀完整個串流後關閉。 */
fun InputStream.readAllAndClose(): ByteArray {
    val bytes = readBytes()
    close()
    return bytes
}

/**
 * 先寫到同目錄的暫存檔，再以原子搬移（ATOMIC_MOVE＋REPLACE_EXISTING）取代目標檔：寫入途中當機或被結束時
 * 原檔不受影響；搬移失敗時丟出例外（不像 renameTo 只回傳 false、各裝置覆蓋行為不一）。
 */
internal fun writeAtomically(target: File, bytes: ByteArray) {
    val tmp = File(target.path + ".tmp")
    tmp.writeBytes(bytes)
    Files.move(tmp.toPath(), target.toPath(), REPLACE_EXISTING, ATOMIC_MOVE)
}

/** 檔案的變更戳記；沒有檔案時為 0。 */
internal fun stamp(file: File): Long = file.lastModified() xor file.length()

/**
 * 字表存放於 app 私有目錄 `files/table.liutb`（不備份、不外流）。
 * 以檔案修改時間與大小判斷是否需要重新載入，讓設定頁匯入後 IME 下次啟動輸入即生效。
 *
 * 內建字表：本機建置時若有使用者自建字表，會編譯成 `assets/bundled.liutable` 內建進 APK。
 * 第一次載入且還沒有字表時複製為目前字表（裝好就能打中文）；清除字表後下次載入改回內建字表。
 * 建置時沒有字表（例如 CI）就沒有內建字表，複製失敗即略過，需在設定頁匯入。
 */
object TableStore {
    private const val TABLE = "table.liutb"
    /** 已套用過內建字表的標記：有這個標記就不再自動套用（清除字表時一併刪除）。 */
    private const val SEEDED_MARKER = "table.seeded"
    /** 目前字表來自內建的標記（匯入其他字表時刪除）。 */
    private const val BUNDLED_FLAG = "table.bundled"

    private var cached: LoadedTables? = null

    private fun file(context: Context, name: String) = File(context.filesDir, name)

    /** 字表檔編譯後的索引；可隨時刪除。 */
    private fun image(context: Context) = File(context.cacheDir, "table.image")

    /** 依匯入的來源檔建立字表並以原子搬移存檔，回傳匯入報告。失敗時丟出 TableImportException。 */
    fun import(context: Context, files: List<NamedBytes>): ImportResult {
        val result = TableImporter.import(files)
        writeAtomically(file(context, TABLE), ByteArrayOutputStream().also(result.bundle::write).toByteArray())
        file(context, BUNDLED_FLAG).delete()
        invalidate(context)
        return result
    }

    /** 清除匯入的字表；下次載入時改回內建字表。 */
    fun clear(context: Context) {
        listOf(TABLE, SEEDED_MARKER, BUNDLED_FLAG).forEach { file(context, it).delete() }
        invalidate(context)
    }

    /** 還沒有字表、也還沒套用過內建字表時，把 APK 內建的字表複製為目前字表；成功才留下標記，失敗時下次載入再試。 */
    internal fun seedBundled(dir: File, open: () -> InputStream) {
        val target = File(dir, TABLE)
        val marker = File(dir, SEEDED_MARKER)
        if (target.exists() || marker.exists()) return
        runCatching {
            writeAtomically(target, open().readAllAndClose())
            File(dir, BUNDLED_FLAG).writeText("")
            marker.writeText("")
        }
    }

    /** 沒有字表時回傳 null；字表檔損毀或缺少繁中區段時丟出例外。 */
    @Synchronized
    fun load(context: Context): LoadedTables? {
        val table = file(context, TABLE)
        seedBundled(context.filesDir) { context.assets.open("bundled.liutable") }
        if (!table.exists()) {
            cached = null
            return null
        }
        // 字表檔或自訂字詞（加字加詞）有變更時重新編譯
        val stamp = stamp(table) * 31 + UserPhraseStore.stamp(context)
        cached?.let { if (it.stamp == stamp) return it }
        // 編譯結果存在快取目錄，下次啟動直接對應到記憶體；app 更新（APK 檔變更）後重新編譯
        val imageStamp = stamp * 31 + File(context.packageCodePath).lastModified()
        val image = TableImage.open(image(context), imageStamp) {
            val bundle = TableBundle.read(table.readBytes().inputStream())
            TableImage.compile(bundle, UserPhraseStore.load(context), Readings.loadBundled())
        }
        return LoadedTables(image, file(context, BUNDLED_FLAG).exists(), stamp).also { cached = it }
    }

    @Synchronized
    private fun invalidate(context: Context) {
        cached = null
        image(context).delete()
    }
}
