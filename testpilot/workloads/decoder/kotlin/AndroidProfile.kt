import com.hamanpaul.liukai.core.engine.*
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.*
import com.hamanpaul.liukai.decoder.NativeIndex
import com.hamanpaul.liukai.decoder.NativeTable
import java.io.DataOutputStream
import java.io.File
import java.io.OutputStream
import java.security.DigestOutputStream
import java.security.MessageDigest
import java.util.zip.ZipFile

/** One fresh ART process per sample. No user data or IME settings. */
object AndroidProfile {
    private fun rssKiB() = File("/proc/self/status").useLines { lines ->
        lines.first { it.startsWith("VmRSS:") }.substringAfter(':').trim().substringBefore(' ').toLong()
    }

    private fun ZipFile.bytes(name: String) = getInputStream(getEntry(name)).use { it.readBytes() }

    @JvmStatic
    fun main(args: Array<String>) {
        val dir = File(args[0])
        val mode = args[1]
        val cache = File(dir, "table.image")
        val seeded = File(dir, "table.liutb")
        val rss = rssKiB()
        val engine = LiuEngine(null)
        val firstKey = ImeEvent.Key('a')
        val start = System.nanoTime()
        var index: NativeIndex? = null
        if (mode == "a2") {
            ZipFile(File(dir, "candidate.apk")).use { apk ->
                val image = NativeIndex(apk.bytes("assets/dictionary.a2"))
                index = image
                val tables = Language.entries.associateWith { NativeTable(image, it.ordinal) }
                engine.setTables(tables.getValue(Language.TRADITIONAL), Readings.loadBundled(),
                    tables - Language.TRADITIONAL)
                check(apk.bytes("assets/dictionary-report.txt").toString(Charsets.UTF_8).isNotEmpty())
            }
        } else {
            val image = TableImage.open(cache, 1L) {
                check(mode == "initial")
                ZipFile(File(dir, "baseline.apk")).use { apk ->
                    seeded.writeBytes(apk.bytes("assets/bundled.liutable"))
                    val readings = Readings.parse(apk.bytes("readings.tsv").toString(Charsets.UTF_8).lineSequence())
                    TableImage.compile(TableBundle.read(seeded.readBytes().inputStream()), emptyList(), readings)
                }
            }
            check(image.report.isNotEmpty())
            engine.setTables(image.traditional, image.readings, image.others)
        }
        val ready = System.nanoTime()
        val first = engine.handle(firstKey)
        val next = engine.nextKeys
        val done = System.nanoTime()
        check(first.consumed && next != null && engine.candidates.isNotEmpty())
        val delta = rssKiB() - rss

        // Derive the identical workload after startup, outside timed intervals.
        val bundle = seeded.inputStream().use { TableBundle.read(it) }
        val digest = MessageDigest.getInstance("SHA-256")
        val sink = object : OutputStream() {
            override fun write(b: Int) = Unit
            override fun write(b: ByteArray, off: Int, len: Int) = Unit
        }
        val samples = LongArray(252132)
        var count = 0
        var keys = 0
        DataOutputStream(DigestOutputStream(sink, digest).buffered()).use { out ->
            for (language in Language.entries) {
                check(engine.selectLanguage(language))
                val firstEntries = bundle.section(language.kind)!!.entries.distinctBy { it.code }
                keys += firstEntries.size
                for (entry in firstEntries) {
                    engine.reset()
                    for (ch in entry.code + " ") {
                        val event = if (ch == ' ') ImeEvent.Space else ImeEvent.Key(ch)
                        val began = System.nanoTime()
                        val result = engine.handle(event)
                        val allowed = engine.nextKeys
                        samples[count++] = System.nanoTime() - began
                        // Check the first candidate from the published bundle independently
                        // of the cross-provider digest, and never log keys or commits.
                        check(result.consumed && !engine.failed)
                        if (ch == ' ') check(result.commit == entry.text)
                        out.writeBoolean(result.consumed)
                        out.writeUTF(result.commit.orEmpty())
                        out.writeUTF(engine.composing)
                        out.writeBoolean(engine.failed)
                        out.writeInt(engine.candidates.size)
                        for (candidate in engine.candidates) {
                            out.writeUTF(candidate.text)
                            out.writeUTF(candidate.annotation.orEmpty())
                        }
                        out.writeInt(allowed?.size ?: -1)
                        allowed?.sorted()?.forEach { out.writeChar(it.code) }
                    }
                }
            }
        }
        index?.close()
        check(count == samples.size && keys == 56620)
        val hash = digest.digest().joinToString("") { "%02x".format(it) }
        samples.sort()
        fun percentile(p: Int) = samples[(count * p + 99) / 100 - 1]
        val disk = if (mode == "a2") 0L else cache.length() + seeded.length()
        check(mode == "a2" || cache.length() > 0)
        val row = listOf(mode, ready - start, done - ready, delta, disk, keys, count,
            percentile(50), percentile(95), percentile(99), hash)
        File(dir, "sample.csv").writeText(row.joinToString(","))
    }
}
