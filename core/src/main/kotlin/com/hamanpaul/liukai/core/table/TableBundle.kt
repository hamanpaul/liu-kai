package com.hamanpaul.liukai.core.table

import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.security.MessageDigest

/** 匯入來源檔的識別資訊（只記檔名與雜湊，不記內容）。 */
data class SourceFile(val name: String, val sha256: String)

/** 匯入後的字表：正規化後各區段 + 來源與統計，存成 app 私有的二進位檔。 */
data class TableBundle(
    val sections: List<TableSection>,
    val sources: List<SourceFile>,
    val stats: List<SectionStats>,
) {
    fun section(kind: SectionKind): TableSection? = sections.firstOrNull { it.kind == kind }

    /** 給使用者看的匯入報告：來源檔與載入的區段。 */
    fun report(): String = buildString {
        append("來源：\n")
        for (s in sources) append("  ${s.name}\n  sha256 ${s.sha256.take(16)}…\n")
        append("載入區段：\n")
        for (s in stats) append("  ${s.kind}：${s.uniquePairs} 組、${s.uniqueCodes} 碼、${s.uniqueTexts} 字（原始 ${s.rawRows} 列）\n")
    }

    fun write(out: OutputStream) = with(DataOutputStream(BufferedOutputStream(out))) {
        write(MAGIC)
        writeInt(VERSION)
        writeInt(sources.size)
        for ((name, sha256) in sources) {
            writeUTF(name)
            writeUTF(sha256)
        }
        writeInt(sections.size)
        sections.zip(stats) { section, stats ->
            writeUTF(section.kind.name)
            writeUTF(section.name.orEmpty())
            writeInt(stats.rawRows)
            writeInt(section.entries.size)
            for ((code, text, freq) in section.entries) {
                writeUTF(code)
                writeUTF(text)
                writeLong(freq)
            }
        }
        flush()
    }

    companion object {
        private val MAGIC = "LIUKAITB".toByteArray()
        private const val VERSION = 1

        fun read(input: InputStream): TableBundle = with(DataInputStream(BufferedInputStream(input))) {
            val magic = ByteArray(MAGIC.size).also(::readFully)
            require(magic.contentEquals(MAGIC)) { "不是 liu-kai 字表檔" }
            val version = readInt()
            require(version == VERSION) { "不支援的字表檔版本 $version" }
            val sources = List(readInt()) { SourceFile(readUTF(), readUTF()) }
            val (sections, stats) = List(readInt()) {
                val kind = SectionKind.valueOf(readUTF())
                val name = readUTF().ifEmpty { null }
                val rawRows = readInt()
                val section = TableSection(kind, name, List(readInt()) { TableEntry(readUTF(), readUTF(), readLong()) })
                section to TableNormalizer.stats(section, rawRows)
            }.unzip()
            TableBundle(sections, sources, stats)
        }
    }
}

fun sha256Hex(bytes: ByteArray): String =
    MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
