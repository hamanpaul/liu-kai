import com.hamanpaul.liukai.core.engine.*
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.*
import com.hamanpaul.liukai.decoder.NativeIndex
import com.hamanpaul.liukai.decoder.NativeTable
import java.io.File

// Exercise the actual Android state machine with either provider. Never log text or keys.
private fun snapshot(engine: LiuEngine, event: EngineEvent) = with(engine) {
    listOf(handle(event), composing, displayComposing, candidates, pageStart, nextKeys, codeHint,
        failed, homophoneOf, zhuyinStage, zhuyinText, language, mode)
}

private fun replay(before: CodeLookup, after: CodeLookup, scripts: List<String>): Int {
    val readings = Readings.parse(sequenceOf("星\tㄇㄚ\t1", "河\tㄇㄚ\t2", "雲\tㄇㄚ\t2", "海\tㄇㄚ\t2"))
    val config = EngineConfig(pageSize = 2)
    val left = LiuEngine(before, readings, config)
    val right = LiuEngine(after, readings, config)
    var events = 0
    for ((scenario, script) in scripts.withIndex()) {
        left.reset()
        right.reset()
        for ((step, c) in script.withIndex()) {
            val event = when (c) {
                ' ' -> ImeEvent.Space
                '>' -> ImeEvent.PageDown
                '<' -> ImeEvent.PageUp
                '!' -> ImeEvent.Select(2)
                '#' -> ImeEvent.Enter
                '~' -> ImeEvent.Backspace
                '@' -> ImeEvent.HomophoneKey
                '|' -> EngineEvent.ToggleEnglish
                '%' -> ImeEvent.Escape
                '^' -> EngineEvent.EnterSymbols
                else -> ImeEvent.Key(c)
            }
            check(snapshot(left, event) == snapshot(right, event)) { "event mismatch $scenario/$step" }
            events++
        }
        if (left.mode == InputMode.ENGLISH) {
            check(snapshot(left, EngineEvent.ToggleEnglish) == snapshot(right, EngineEvent.ToggleEnglish))
            events++
        }
    }
    return events
}

private fun checkPhrases(entries: List<TableEntry>, native: NativeTable) {
    val first = entries.first()
    val phrases = listOf(
        UserPhrase("x", "自訂"), UserPhrase(first.code, first.text), UserPhrase("x", "自訂"),
        UserPhrase("x", "𠮷"), UserPhrase("x123456", "長碼"), UserPhrase("x", "優先"),
        UserPhrase("x3", "優先"), UserPhrase("a", first.text), UserPhrase("q", "𠮷")
    )
    val old = CompiledTable.build(UserPhrases.merge(entries, phrases))
    check(native.withUserPhrases(emptyList()) === native)
    val new = native.withUserPhrases(phrases)
    check(old.alphabet == new.alphabet && old.maxCodeLength == new.maxCodeLength)
    for (code in phrases.map { it.code } + listOf("", "x1", "x9", "xv", "xx")) {
        check(old.candidates(code) == new.candidates(code))
        check(old.hasPrefix(code) == new.hasPrefix(code))
        check(old.isCode(code) == new.isCode(code))
        check(old.nextChars(code) == new.nextChars(code))
    }
    for (text in phrases.map { it.text } + listOf("星", "佳", "不存在")) {
        check(old.codesOf(text) == new.codesOf(text))
        check(old.readingRank(text) == new.readingRank(text))
    }
    for (pattern in listOf("*", "x*", "*x*", "*1*", "x*6", "a*", "q*", "*z", "x**"))
        for (limit in listOf(1, 2, 6, 200))
            check(old.wildcard(pattern, limit) == new.wildcard(pattern, limit))
    replay(old, new, listOf("x ", "x1", "x123456 ", "x** ", "x> ", "a ", "q "))
}

fun main(args: Array<String>) {
    val scripts = listOf(
        "x ", "xv ", "xra ", "xx ", "x1", "x> ", "x>< ", "x>!", "x#", "xra~ ",
        "x*z ", "*z ", "x** ", "zzzz ", "zzzzz ", "x@", "@x  ", "@@a8  ", "x@0",
        "x|x|x ", "X", "xa%", "x0", "z' ", "xaz^ ", "az ", ". ", "'[.] ",
    )
    val input = File(args[0]).readLines().drop(1).map { it.split('\t') }.groupBy { it[0] }
    var keys = 0
    var typed = 0
    var events = 0
    var reverse = 0
    var absent = 0
    var prefixes = 0
    NativeIndex(File(args[1]).readBytes()).use { index ->
        for (language in Language.entries) {
            val entries = input.getValue(language.name).map { TableEntry(it[1], it[2], it[3].toLong()) }
            val table = CompiledTable.build(entries)
            val native = NativeTable(index, language.ordinal)
            if (language == Language.TRADITIONAL) checkPhrases(entries, native)
            check(table.alphabet == native.alphabet && table.maxCodeLength == native.maxCodeLength)
            val allPrefixes = mutableSetOf("", "#", "xxxxx", "字")
            val codes = entries.map { it.code }.distinct()
            for (code in codes) {
                check(table.candidates(code) == native.candidates(code))
                for (i in 1..code.length) allPrefixes.add(code.take(i))
                for (suffix in "vrsfwlcb") allPrefixes.add(code + suffix)
                keys++
            }
            for (prefix in allPrefixes) {
                check(table.isCode(prefix) == native.isCode(prefix))
                check(table.hasPrefix(prefix) == native.hasPrefix(prefix))
                check(table.nextChars(prefix) == native.nextChars(prefix))
                prefixes++
            }
            for (text in entries.map { it.text }.distinct()) {
                check(table.codesOf(text) == native.codesOf(text))
                check(table.readingRank(text) == native.readingRank(text))
                reverse++
            }
            for (text in listOf("", "河海", "🌊")) {
                check(table.codesOf(text).isEmpty() && native.codesOf(text).isEmpty())
                check(table.readingRank(text) == null && native.readingRank(text) == null)
                absent++
            }
            for (pattern in listOf("*", "x*", "*z", "*a*", "x**", "?*", "z*", "*x*", ".*", "**a", "xxxx*")) {
                for (limit in listOf(1, 3, 200)) {
                    check(table.wildcard(pattern, limit) == native.wildcard(pattern, limit))
                    check(table.wildcard(pattern.replace('*', '%'), limit, '%') ==
                        native.wildcard(pattern.replace('*', '%'), limit, '%'))
                }
            }
            events += replay(table, native, scripts)
            typed += replay(table, native, codes.map { "$it " })
        }
    }
    File(args[2]).writeText("""{"keys":$keys,"reverse":$reverse,"absent":$absent,"prefixes":$prefixes,"events":$events,"typed":$typed}""")
}
