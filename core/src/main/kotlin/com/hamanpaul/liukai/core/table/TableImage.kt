package com.hamanpaul.liukai.core.table

import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.languageTables
import com.hamanpaul.liukai.core.reading.Readings
import java.io.File
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.nio.file.Files
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardOpenOption.CREATE
import java.nio.file.StandardOpenOption.READ
import java.nio.file.StandardOpenOption.TRUNCATE_EXISTING
import java.nio.file.StandardOpenOption.WRITE
import java.util.zip.CRC32

/**
 * 編譯好的各語言模式字表、讀音與匯入報告。存成檔案後以記憶體對應開啟，不需解析；
 * 檔案只是字表檔的衍生資料，戳記不符、內容損壞或被清除時重新編譯即可。
 *
 * 檔案配置：識別碼、戳記、其後內容的 CRC-32（皆為 long），之後各部分依序為長度（long）與補齊到 8 位元組的內容，
 * 沒有該部分時長度為 0。
 */
class TableImage private constructor(private val parts: List<ByteBuffer>) {
    val report: String get() = Charsets.UTF_8.decode(parts[0].duplicate()).toString()
    val readings = Readings(lazy { CompiledTable(parts[1]) })
    /** 繁中字表（自訂字詞排在同碼候選前面）。 */
    val traditional = CompiledTable(parts[2])
    /** 繁中以外的語言模式字表（无／台／日），切換到該模式時才展開。 */
    val others: Map<Language, CompiledTable> = OnDemand(
        Language.entries.drop(1).filter { parts[2 + it.ordinal].hasRemaining() }.associateWith { lazy { CompiledTable(parts[2 + it.ordinal]) } },
    )

    private class OnDemand(private val tables: Map<Language, Lazy<CompiledTable>>) : AbstractMap<Language, CompiledTable>() {
        override val entries get() = tables.mapValues { it.value.value }.entries
        override fun containsKey(key: Language) = key in tables
        override fun get(key: Language) = tables[key]?.value
    }

    /** 先寫暫存檔並同步到磁碟，再以原子搬移取代，讀取端不會看到寫到一半的檔案。 */
    private fun save(file: File, stamp: Long) {
        val temporary = File(file.path + ".tmp").toPath()
        FileChannel.open(temporary, CREATE, READ, WRITE, TRUNCATE_EXISTING).use { channel ->
            fun write(data: ByteBuffer) { while (data.hasRemaining()) channel.write(data) }
            write(ByteBuffer.allocate(HEADER))
            for (part in parts) {
                write(ByteBuffer.allocate(8).putLong(part.remaining().toLong()).rewind())
                write(part.duplicate())
                write(ByteBuffer.allocate(padding(part.remaining())))
            }
            val checksum = checksum(channel)
            channel.position(0)
            write(ByteBuffer.allocate(HEADER).putLong(MAGIC).putLong(stamp).putLong(checksum).rewind())
            channel.force(true)
        }
        Files.move(temporary, file.toPath(), ATOMIC_MOVE)
    }

    companion object {
        /** 檔案配置或排序規則改變時須更新尾碼。 */
        private const val MAGIC = 0x4C49554B41490001L
        private const val HEADER = 24

        private fun padding(length: Int) = -length and 7

        /** 以一般讀取計算，不把整個檔案留在程序的記憶體對應中。 */
        private fun checksum(channel: FileChannel): Long {
            val crc = CRC32()
            val buffer = ByteBuffer.allocate(1 shl 16)
            channel.position(HEADER.toLong())
            while (channel.read(buffer) >= 0) {
                buffer.flip()
                crc.update(buffer)
                buffer.clear()
            }
            return crc.value
        }

        fun compile(bundle: TableBundle, phrases: List<UserPhrase>, readings: Readings): TableImage {
            val traditional = CompiledTable.build(UserPhrases.merge(bundle.section(SectionKind.TRADITIONAL)!!.entries, phrases))
            val others = bundle.languageTables()
            return TableImage(
                listOf(ByteBuffer.wrap(bundle.report().toByteArray()), readings.data.data, traditional.data) +
                    Language.entries.drop(1).map { others[it]?.data ?: ByteBuffer.allocate(0) },
            )
        }

        /** 開啟 [file]；內容損壞或不是以同一個 [stamp] 存檔時以 [compile] 重建並存檔（存不了就只留在記憶體）。 */
        fun open(file: File, stamp: Long, compile: () -> TableImage): TableImage =
            runCatching { map(file, stamp) }.getOrElse {
                val image = compile()
                runCatching { image.save(file, stamp); map(file, stamp) }.getOrDefault(image)
            }

        private fun map(file: File, stamp: Long): TableImage {
            val data = FileChannel.open(file.toPath()).use { channel ->
                channel.map(FileChannel.MapMode.READ_ONLY, 0, channel.size()).also {
                    check(it.getLong() == MAGIC && it.getLong() == stamp && it.getLong() == checksum(channel))
                }
            }
            return TableImage(
                List(2 + Language.entries.size) {
                    val length = data.getLong().toInt()
                    val part = data.slice().limit(length)
                    data.position(data.position() + length + padding(length))
                    part.slice()
                },
            )
        }
    }
}
