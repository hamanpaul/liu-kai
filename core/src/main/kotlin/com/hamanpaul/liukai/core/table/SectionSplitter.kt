package com.hamanpaul.liukai.core.table

import com.hamanpaul.liukai.core.kana.Kana

class SectionMismatchException(message: String) : IllegalArgumentException(message)

/**
 * 以 CIN／LIME 的區段邊界切分 IBus 資料流：
 * 各區段 (code,text) 依序串接後必須與 IBus 資料逐筆相同，否則拒絕（不猜測邊界）。
 * 真實的 liu_ibus_final.txt 由 LIME 檔整份轉出，每段開頭夾帶 `%keyname` 的按鍵顯示名稱列（a → Ａ…）；
 * 若 IBus 筆數等於「資料＋keyname」合計，就連同 keyname 一起對齊，再把 keyname 列丟棄。
 * 切分結果沿用 IBus 的頻率欄。
 */
object SectionSplitter {
    fun split(ibus: List<TableEntry>, sections: List<CinSection>): List<TableSection> {
        val dataTotal = sections.sumOf { it.entries.size }
        val withKeynames = dataTotal + sections.sumOf { it.keynames.size }
        if (ibus.size != dataTotal && ibus.size != withKeynames) {
            throw SectionMismatchException(
                "區段筆數合計 $dataTotal（含 keyname $withKeynames）與 IBus 筆數 ${ibus.size} 不符",
            )
        }
        val rows = ibus.iterator().withIndex()
        fun take(cin: TableEntry): TableEntry {
            val (index, ib) = rows.next()
            if (cin.code.equals(ib.code, ignoreCase = true) && cin.text == ib.text) return ib
            throw SectionMismatchException(
                "第 ${index + 1} 筆不一致：CIN(${cin.code},${cin.text}) vs IBus(${ib.code},${ib.text})",
            )
        }
        return sections.mapIndexed { index, section ->
            if (ibus.size != dataTotal) section.keynames.forEach(::take)
            val merged = section.entries.map(::take)
            TableSection(guessKind(index, section.cname, section.ename, merged), section.cname, merged)
        }
    }

    /**
     * 名稱含「日」／jp，或輸出字多為假名者視為日文；名稱含「台簡」為打繁出簡、含「簡」為簡體；
     * lime_liu7.txt 的打繁出簡段名稱只有「蝦」（與 liu70_tw_cn.cin 比對 99.8% 相同），第二段以後名為「蝦」者也視為打繁出簡；
     * 其餘第一段視為繁中、其他為 OTHER。
     */
    fun guessKind(index: Int, cname: String?, ename: String?, entries: List<TableEntry>): SectionKind {
        val names = listOfNotNull(cname, ename).joinToString(" ").lowercase()
        val kana = entries.count { it.text.any(Kana::isKana) }
        return when {
            "日" in names || "jp" in names || "japan" in names -> SectionKind.JAPANESE
            "台簡" in names -> SectionKind.TW_SIMPLIFIED
            "簡" in names -> SectionKind.SIMPLIFIED
            index > 0 && cname == "蝦" -> SectionKind.TW_SIMPLIFIED
            entries.isNotEmpty() && kana * 3 >= entries.size -> SectionKind.JAPANESE
            index == 0 -> SectionKind.TRADITIONAL
            else -> SectionKind.OTHER
        }
    }
}

/** 每區段的統計，寫入匯入報告與 manifest。 */
data class SectionStats(
    val kind: SectionKind,
    val name: String?,
    val rawRows: Int,
    val uniquePairs: Int,
    val uniqueCodes: Int,
    val uniqueTexts: Int,
)

object TableNormalizer {
    /** 字碼轉小寫後去重。 */
    fun normalize(entries: List<TableEntry>): List<TableEntry> = distinct(entries.map { it.copy(code = it.code.lowercase()) })

    /** 同一 (code,text) 只保留首次出現的位置（即候選順位），頻率取最大值。 */
    internal fun distinct(entries: List<TableEntry>): List<TableEntry> {
        val index = LinkedHashMap<TableEntry, TableEntry>()
        for (e in entries) index.merge(e.copy(freq = 0), e) { old, new -> if (new.freq > old.freq) new else old }
        return index.values.toList()
    }

    /** section 須為已正規化的區段；rawRows 為正規化前的原始列數。 */
    fun stats(section: TableSection, rawRows: Int): SectionStats = with(section) {
        val codes = entries.distinctBy { it.code }.size
        SectionStats(kind, name, rawRows, entries.size, codes, entries.distinctBy { it.text }.size)
    }
}
