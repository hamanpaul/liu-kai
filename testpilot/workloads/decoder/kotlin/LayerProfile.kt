import com.hamanpaul.liukai.core.engine.ImeEvent
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.LiuEngine
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.decoder.NativeIndex
import com.hamanpaul.liukai.decoder.NativeTable
import java.io.File
import java.util.zip.ZipFile

/** Compile unchanged against each checkout. Each sample owns a fresh ART process. */
object LayerProfile {
    private fun privateKiB(): Long {
        val values = File("/proc/self/smaps_rollup").readLines().associate {
            it.substringBefore(':') to it.substringAfter(':').trim().substringBefore(' ')
        }
        return values.getValue("Private_Clean").toLong() + values.getValue("Private_Dirty").toLong()
    }

    private fun ZipFile.bytes(name: String) = getInputStream(getEntry("assets/$name")).use { it.readBytes() }

    private fun load(apk: File, engine: LiuEngine): NativeIndex = ZipFile(apk).use { zip ->
        val type = NativeIndex::class.java
        val bytes = ByteArray::class.java
        val base = zip.bytes("dictionary.a2")
        val index = if (zip.getEntry("assets/overflow.a2") == null) {
            type.getConstructor(bytes).newInstance(base)
        } else {
            type.getConstructor(bytes, bytes).newInstance(base, zip.bytes("overflow.a2")).also {
                check(type.getMethod("hasOverflow").invoke(it) == true)
            }
        }
        val tables = Language.entries.associateWith { NativeTable(index, it.ordinal) }
        engine.setTables(tables.getValue(Language.TRADITIONAL), Readings.loadBundled(), tables - Language.TRADITIONAL)
        check(zip.bytes("dictionary-report.txt").toString(Charsets.UTF_8).isNotEmpty())
        index
    }

    @JvmStatic
    fun main(args: Array<String>) {
        val directory = File(args.single())
        val engine = LiuEngine(null)
        val initial = privateKiB()
        val start = System.nanoTime()
        val index = load(File(directory, "product.apk"), engine)
        val loadNs = System.nanoTime() - start
        // Measure the loaded process before allocating replay events and timers.
        val loaded = privateKiB()
        val samples = LongArray(195512)
        var count = 0
        var codes = 0
        index.use {
            File(directory, "roots.txt").forEachLine { row ->
                val language = Language.entries[row.first().digitToInt()]
                if (language != engine.language) check(engine.selectLanguage(language))
                engine.reset()
                for (root in row.drop(1)) {
                    val event = ImeEvent.Key(root)
                    val began = System.nanoTime()
                    val result = engine.handle(event)
                    val next = engine.nextKeys
                    samples[count++] = System.nanoTime() - began
                    check(result.consumed && result.commit == null && !engine.failed && next != null)
                }
                check(engine.candidates.isNotEmpty())
                codes++
            }
        }
        check(count == samples.size && codes == 56620)
        samples.sort()
        fun percentile(p: Int) = samples[(count * p + 99) / 100 - 1]
        val values = listOf(loadNs, initial, loaded, codes, count, percentile(50), percentile(95))
        println("LayerProfile " + values.joinToString(","))
    }
}
