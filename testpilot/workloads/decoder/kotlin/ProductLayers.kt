import com.hamanpaul.liukai.core.engine.EngineConfig
import com.hamanpaul.liukai.core.engine.ImeEvent
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.LiuEngine
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.UserPhrase
import com.hamanpaul.liukai.decoder.NativeIndex
import com.hamanpaul.liukai.decoder.NativeTable
import java.io.File

// Exercise the full shared key set without changing Android's default VRSF mapping.
private val allKeys = EngineConfig(vrsf = "vrsfwlcb".mapIndexed { i, key -> key to i + 1 }.toMap())

private fun LiuEngine.type(code: String): String? {
    reset()
    var result: String? = null
    for (key in code) {
        check(result == null) { "Unexpected early selection" }
        result = handle(ImeEvent.Key(key)).commit
        check(!failed)
    }
    return result
}

private fun contract(index: NativeIndex, cases: File) {
    val tables = Language.entries.map { NativeTable(index, it.ordinal) }
    var checked = 0
    for (line in cases.readLines().drop(1)) {
        val (mode, operation, input, expected) = line.split('\t')
        val table = tables[mode.toInt()]
        val engine = LiuEngine(table, config = allKeys)
        val actual = when (operation) {
            "base", "extra" -> continue
            "exact" -> {
                check(engine.type(input) == null && engine.composing == input)
                engine.candidates.joinToString("") { it.text }
            }
            "assist" -> engine.type(input)
            "next" -> {
                check(table.hasPrefix(input))
                table.nextChars(input).sorted().joinToString("")
            }
            "reverse" -> table.codesOf(input).joinToString(",")
            "rank" -> {
                val rows = input.codePoints().toArray().map { "${String(Character.toChars(it))}\tㄇㄚ\t1" }
                Readings.parse(rows.asSequence()).homophonesByReading("ㄇㄚ", table).joinToString("")
            }
            else -> error("Unknown operation $operation")
        }
        check(actual == expected) { "$mode $operation $input: $actual != $expected" }
        checked++
    }
    check(checked > 0)
    val table = tables.first()
    val engine = LiuEngine(table)
    engine.type("a")
    engine.handle(ImeEvent.PageDown)
    engine.handle(ImeEvent.PageDown)
    check(engine.pageStart == 10 && engine.handle(ImeEvent.Key('9')).commit == "戌")
    check(engine.type("av") == "乙")
    check(engine.type("xv") == null && engine.handle(ImeEvent.Space).commit == "江")
    engine.type("qz")
    check(engine.nextKeys == setOf('y'))
    check(table.wildcard("qz*", 5) == listOf("雲" to "qzy", "海" to "qzyx"))

    val custom = table.withUserPhrases(listOf(
        UserPhrase("bb", "詞"), UserPhrase("bb", "字"), UserPhrase("avt", "自訂"),
        UserPhrase("zzzz", "雲"), UserPhrase("k", "河"),
    ))
    check(custom.candidates("bb") == listOf("詞", "字", "霧") && custom.selectionCount("bb") == 2)
    check(custom.codesOf("雲") == listOf("zzzz") && custom.readingRank("雲") == ("zzzz" to 0L))
    check(custom.codesOf("河") == listOf("k", "hhh") && custom.readingRank("河")!!.first == "k")
    check(custom.codesOf("海") == listOf("qzyx") && custom.readingRank("海")!!.first == "qzyx")
    val overlay = LiuEngine(custom)
    check(overlay.type("bbv") == "字")
    check(overlay.type("avt") == null && overlay.handle(ImeEvent.Space).commit == "自訂")
    println("Android contract cases=$checked")
}

private fun verifyProduct(before: NativeIndex, after: NativeIndex) {
    check(after.hasOverflow())
    var rows = 0
    var codes = 0
    var selections = 0
    for (language in Language.entries) {
        val base = NativeTable(before, language.ordinal)
        val both = NativeTable(after, language.ordinal)
        val engine = LiuEngine(both, config = allKeys)
        // Walk only the original trie. Derive expected commits from the old
        // prefix rule independently of the new selection methods.
        fun visit(prefix: String) {
            val original = base.candidates(prefix)
            if (original.isNotEmpty()) {
                val merged = both.candidates(prefix)
                check(merged.take(original.size) == original && merged.size <= 20)
                rows += original.size
                codes++
                for ((key, position) in allKeys.vrsf) {
                    val extended = prefix + key
                    val expected = if (base.hasPrefix(extended)) null else original.getOrNull(position)
                    engine.type(prefix)
                    val actual = engine.handle(ImeEvent.Key(key)).commit
                    check(actual == expected) { "$language $extended: selection mismatch" }
                    if (actual != null) selections++
                }
            }
            for (key in base.nextChars(prefix)) visit(prefix + key)
        }
        visit("")
        if (language == Language.TRADITIONAL) {
            check(!base.isCode("aby"))
            check(engine.type("aby") == null && engine.handle(ImeEvent.Space).commit == "坐")
        }
    }
    check(rows == 71897)
    println("Android rows=$rows codes=$codes assistChecks=${codes * allKeys.vrsf.size} selections=$selections")
}

fun main(args: Array<String>) {
    require(args.size == 3 || args.size == 5)
    val base = File(args[0]).readBytes()
    val extra = File(args[1]).readBytes()
    NativeIndex(base, extra).use { index ->
        check(index.hasOverflow())
        contract(index, File(args[2]))
    }
    val damaged = extra.copyOf().apply { this[lastIndex] = (last().toInt() xor 1).toByte() }
    for (missing in listOf(null, damaged)) {
        NativeIndex(base, missing).use { index ->
            check(!index.hasOverflow())
            val table = NativeTable(index, 0)
            check(!table.hasPrefix("qz") && table.candidates("a").size == 9)
            check(LiuEngine(table).type("av") == "乙")
        }
    }
    if (args.size == 5) {
        val product = File(args[3]).readBytes()
        NativeIndex(product).use { before ->
            NativeIndex(product, File(args[4]).readBytes()).use { after -> verifyProduct(before, after) }
        }
    }
}
