package com.hamanpaul.liukai.performance

import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.attribute.BasicFileAttributes

/** 記住已驗證過的成對檔案：大小、修改時間與檔案身分都沒變時，沿用上次驗證得到的事實。 */
internal class VerifiedPairs<T>(private val wallMs: () -> Long = System::currentTimeMillis) {
    private class Entry<T>(val stamps: List<List<Any?>?>, val facts: T)

    private var entries = emptyMap<String, Entry<T>>()

    fun clear() {
        entries = emptyMap()
    }

    /** 依 [pairs] 的順序回傳每一對的事實；新的、變過的或剛寫入的一律交給 [read] 重讀驗證。 */
    fun load(pairs: Map<String, List<Path>>, read: (String) -> T): List<T> {
        val loaded = pairs.mapValues { (base, files) ->
            // 先取時間再讀內容；讀取途中的修改只會讓下次多讀一次。
            val stamps = files.map(::settledStamp)
            entries[base]?.takeIf { null !in stamps && it.stamps == stamps } ?: Entry(stamps, read(base))
        }
        entries = loaded
        return loaded.values.map { it.facts }
    }

    /** 剛改過的檔案為 null：檔案系統的時間刻度可能分不出緊接著的下一次修改。 */
    private fun settledStamp(file: Path): List<Any?>? {
        val current = Files.readAttributes(file, BasicFileAttributes::class.java, NOFOLLOW_LINKS)
        val modified = current.lastModifiedTime()
        return if (wallMs() - modified.toMillis() < SETTLE_MS) null
        else listOf(current.size(), modified, current.fileKey())
    }

    companion object {
        /** Android 的 [Files] 只回報到秒，另加檔案系統的一個時間刻度（最多 10 ms）。 */
        private const val SETTLE_MS = 1_100L
    }
}
