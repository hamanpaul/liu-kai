package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.CompiledTable
import kotlin.math.abs

private const val BOTH = "%1\$s → %2\$s"

/** 錯字配對的推測原因，越前面越優先採用；[detail] 的兩個參數是實際與應為的按鍵、文字或讀音。 */
enum class PairReason(val category: PairCategory, internal val detail: String) {
    SAME(PairCategory.CANDIDATE_SELECTION, "兩字同碼 %2\$s"),
    SWAP(PairCategory.TYPO, "按鍵順序相反：$BOTH"),
    SPACE_EARLY(PairCategory.TYPO, "空白鍵按太早：$BOTH"),
    SPACE_LATE(PairCategory.TYPO, "空白鍵按太晚：$BOTH"),
    OMIT(PairCategory.MISSED_INPUT, "少按一鍵：$BOTH"),
    DUP(PairCategory.TYPO, "重複按鍵：$BOTH"),
    EXTRA(PairCategory.TYPO, "多按一鍵：$BOTH"),
    HOMOPHONE(PairCategory.TYPO, "同音：%2\$s"),
    ADJ(PairCategory.TYPO, "按到鄰鍵：$BOTH"),
    SUB(PairCategory.TYPO, "按錯一鍵：$BOTH"),
    NEAR_HOMOPHONE(PairCategory.TYPO, "音近：%2\$s"),
    EXTRA_SPACE(PairCategory.TYPO, "多按空白鍵：$BOTH"),
    NO_SPACE(PairCategory.MISSED_INPUT, "少按空白鍵：$BOTH"),
    MISSING_CHAR(PairCategory.MISSED_INPUT, "少了「%2\$s」"),
    EXTRA_CHAR(PairCategory.TYPO, "多了「%1\$s」"),
    CHAR_ORDER(PairCategory.TYPO, "文字順序相反"),
}

data class PairHint(val reason: PairReason, val actual: String, val expected: String)

/** 可能想輸入的字與它的字碼；兩碼之間漏按空白鍵時，字碼以空白相連。 */
data class CodeHint(val text: String, val code: String)

/** 是否值得推測：還沒分類的配對，以及查得到字表的繁中無匹配或超出最長碼。 */
val AnalysisRecord<*>.hintable: Boolean
    get() = when (this) {
        is ConfirmedPair -> category == PairCategory.UNKNOWN
        is EngineObservation -> key.codeSnapshot != null && key.language == Language.TRADITIONAL &&
            key.codeKind in HINTED_KINDS && key.reason in HINTED_REASONS
    }

private val HINTED_KINDS = setOf(CodeKind.LIU, CodeKind.HOMOPHONE)
private val HINTED_REASONS = setOf(ObservationReason.NO_MATCH_AT_CONFIRMATION, ObservationReason.MAX_CODE_LENGTH)

/**
 * 「輸入分析」頁的推測：只讀已存的紀錄與目前字表，不是確認過的事實，所以不儲存也不改動紀錄。
 * Windows 版有同一套規則；成本、順序與上限改動時兩邊要一起改，並重新產生 shared/testdata/analysis/hints-v1.tsv。
 */
class AnalysisHints(private val table: CompiledTable, private val readings: Readings) {
    private val keys = table.alphabet.sorted().map(Char::toString)

    /** [hintable] 紀錄的推測文字，推測不出來時為 null；[escape] 處理其中的文字與字碼。 */
    fun describe(record: AnalysisRecord<*>, escape: (String) -> String): String? = when (record) {
        is ConfirmedPair -> explain(record.key.wrong, record.key.correct)?.let {
            "推測：${it.reason.category.label}（${it.reason.detail.format(escape(it.actual), escape(it.expected))}）"
        }
        is EngineObservation ->
            suggest(record.key.codeSnapshot!!, record.key.reason == ObservationReason.MAX_CODE_LENGTH)
                .takeIf { it.isNotEmpty() }
                ?.joinToString("、", "推測想打：") { "${escape(it.text)}（${escape(it.code)}）" }
    }

    /** 由兩邊不同的部分推測打錯的原因；字碼相差一個按鍵動作優先於同音。 */
    fun explain(wrong: String, correct: String): PairHint? {
        val (actual, expected) = differing(characters(wrong), characters(correct))
        fun whole(reason: PairReason) = PairHint(reason, actual.joinToString(""), expected.joinToString(""))
        return when {
            actual.isEmpty() -> if (expected.isEmpty()) null else whole(PairReason.MISSING_CHAR)
            expected.isEmpty() -> whole(PairReason.EXTRA_CHAR)
            maxOf(actual.size, expected.size) > MAX_COMPARED -> null
            else -> reasons(actual, expected).minWithOrNull(PREFERRED)
                ?: whole(PairReason.CHAR_ORDER).takeIf { actual.sorted() == expected.sorted() }
        }
    }

    private fun reasons(actual: List<String>, expected: List<String>): List<PairHint> = buildList {
        val intended = keystrokes(expected)
        for (typed in keystrokes(actual)) for (right in intended) {
            keyReason(typed, right)?.let { add(PairHint(it, typed.dropLast(1), right.dropLast(1))) }
        }
        if (actual.size == expected.size) {
            sharedReading(actual, expected) { it }?.let { add(PairHint(PairReason.HOMOPHONE, "", it)) }
            sharedReading(actual, expected) { it.trimEnd('ˊ', 'ˇ', 'ˋ', '˙').trimStart('˙') }
                ?.let { add(PairHint(PairReason.NEAR_HOMOPHONE, "", it)) }
        }
    }

    /** 打出 [text] 的所有按法，每字以空白鍵上屏；有字查不到字碼時沒有按法。 */
    private fun keystrokes(text: List<String>): List<String> =
        text.map(table::codesOf).fold(listOf("")) { typed, codes ->
            typed.flatMap { head -> codes.map { "$head$it " } }
        }

    /** 兩種按法相差一個動作時的原因。 */
    private fun keyReason(typed: String, right: String): PairReason? {
        if (typed == right) return PairReason.SAME
        val (actual, expected) = differing(characters(typed), characters(right))
        val pressed = actual.joinToString("")
        val missed = expected.joinToString("")
        return when {
            actual.size == 2 && actual == expected.reversed() -> when (" ") {
                actual[0] -> PairReason.SPACE_EARLY
                actual[1] -> PairReason.SPACE_LATE
                else -> PairReason.SWAP
            }
            actual.size + expected.size == 1 -> when {
                missed == " " -> PairReason.NO_SPACE
                pressed == " " -> PairReason.EXTRA_SPACE
                pressed.isEmpty() -> PairReason.OMIT
                pressed + pressed in typed -> PairReason.DUP
                else -> PairReason.EXTRA
            }
            // 三鍵以下換一鍵常是碰巧，不當成原因
            actual.size != 1 || expected.size != 1 || " " in pressed + missed ||
                minOf(typed.length, right.length) < MIN_REPLACED -> null
            adjacent(pressed, missed) -> PairReason.ADJ
            else -> PairReason.SUB
        }
    }

    /** 每個不同的字都有以 [form] 比較相同的讀音時，回傳正確文字的那些讀音。 */
    private fun sharedReading(actual: List<String>, expected: List<String>, form: (String) -> String): String? =
        actual.zip(expected).filter { (typed, right) -> typed != right }.map { (typed, right) ->
            val heard = readings.of(typed).map(form)
            readings.of(right).firstOrNull { form(it) in heard } ?: return null
        }.joinToString(" ")

    /** 查不到的 [code] 可能想輸入的字，最可能的在前；[overflow] 表示碼已滿、下一鍵被拒絕，[code] 只是保留下來的前半。 */
    fun suggest(code: String, overflow: Boolean): List<CodeHint> {
        val typed = code.map { if (it in 'A'..'Z') it + 32 else it }.joinToString("").trimStart('\'')
        val pressed = characters(typed)
        val count = pressed.size
        if (count == 0 || count > 2 * table.maxCodeLength || !overflow && table.isCode(typed)) return emptyList()
        val heads = (0..count).map { pressed.subList(0, it).joinToString("") }
        val tails = (0..count).map { pressed.subList(it, count).joinToString("") }
        val guesses = ArrayList<Guess>()
        fun addAll(code: String, cost: Int) = table.candidates(code).forEachIndexed { place, text ->
            guesses += Guess(text, code, cost + PLACE * place + rarity(text))
        }
        fun edited(code: String, cost: Int) { if (code != typed) addAll(code, cost) }

        for ((i, key) in pressed.withIndex()) {
            val neighbours = listOfNotNull(pressed.getOrNull(i - 1), pressed.getOrNull(i + 1))
            if (i > 0) edited(heads[i - 1] + key + pressed[i - 1] + tails[i + 1], SWAPPED)
            edited(heads[i] + tails[i + 1], when {
                key in neighbours -> DOUBLED
                i == 0 || i == count - 1 -> SPACE_MISTIMED
                neighbours.any { adjacent(key, it) } -> BRUSHED
                else -> ADDED
            })
            for (other in keys) {
                val near = adjacent(key, other)
                // 單鍵換成任意鍵沒有意義
                if (near || count > 1) edited(heads[i] + other + tails[i + 1], if (near) NEIGHBOUR else REPLACED)
            }
        }
        for ((i, head) in heads.withIndex()) {
            val around = pressed.subList(maxOf(0, i - 1), minOf(count, i + 1))
            for (key in keys) edited(head + key + tails[i], if (key in around) REPEAT_MISSED else MISSED)
        }
        for (i in 1 until count) {
            val first = table.candidates(heads[i]).firstOrNull() ?: continue
            val second = table.candidates(tails[i]).firstOrNull() ?: continue
            guesses += Guess(first + second, "${heads[i]} ${tails[i]}", SPACE_MISSED + rarity(first) + rarity(second))
        }
        if (overflow) {
            addAll(typed, DOUBLED)
            for (key in keys) addAll(tails[1] + key, BRUSHED)
            for (i in 1 until count) {
                if (table.hasPrefix(tails[i])) addAll(heads[i], SPACE_MISSED + DOUBLED * (count - 1 - i))
            }
        }
        return guesses.sortedWith(LIKELIEST).distinctBy { it.text }.take(LIMIT).map { CodeHint(it.text, it.code) }
    }

    /** 越不常用的字成本越高。 */
    private fun rarity(text: String): Int {
        val grade = readings.gradeOf(text)
        return if (grade == Long.MAX_VALUE) UNGRADED else GRADE * (grade - 1).toInt()
    }

    private class Guess(val text: String, val code: String, val cost: Int)

    private companion object {
        /** 相異的部分超過三個字時多半是整段改寫。 */
        const val MAX_COMPARED = 3
        const val MIN_REPLACED = 4
        const val LIMIT = 5

        // 各種按錯方式與字的常用度的成本，以真實錯字校準
        const val SWAPPED = 0
        const val DOUBLED = 30
        const val REPEAT_MISSED = 40
        const val SPACE_MISTIMED = 50
        const val SPACE_MISSED = 60
        const val BRUSHED = 70
        const val NEIGHBOUR = 120
        const val ADDED = 160
        const val MISSED = 180
        const val REPLACED = 260
        const val GRADE = 45
        const val UNGRADED = 320
        const val PLACE = 35

        val PREFERRED = compareBy<PairHint>(
            { it.reason }, { it.actual.length + it.expected.length }, { it.actual }, { it.expected },
        )
        val LIKELIEST = compareBy<Guess>({ it.cost }, { it.code.length }, { it.code }, { it.text })

        val SHIFTS = listOf(0, 1, 3)

        /** 按鍵的列與橫向位置（以四分之一鍵寬計，下面兩列依序向右錯開）。 */
        val POSITIONS = buildMap {
            for ((row, keys) in listOf("qwertyuiop", "asdfghjkl;", "zxcvbnm,./").withIndex()) {
                for ((column, key) in keys.withIndex()) put(key.toString(), row to 4 * column + SHIFTS[row])
            }
        }

        fun adjacent(a: String, b: String): Boolean {
            val (row, x) = POSITIONS[a] ?: return false
            val (otherRow, otherX) = POSITIONS[b] ?: return false
            return a != b && abs(row - otherRow) <= 1 && abs(x - otherX) <= 5
        }

        /** 以 Unicode 碼點切開，不拆散代理字元對。 */
        fun characters(text: String): List<String> = text.codePoints().toArray().map { String(Character.toChars(it)) }

        /** 去掉共同的開頭與結尾。 */
        fun differing(a: List<String>, b: List<String>): Pair<List<String>, List<String>> {
            val shared = minOf(a.size, b.size)
            val head = (0 until shared).firstOrNull { a[it] != b[it] } ?: shared
            val rest = shared - head
            val tail = (0 until rest).firstOrNull { a[a.size - 1 - it] != b[b.size - 1 - it] } ?: rest
            return a.subList(head, a.size - tail) to b.subList(head, b.size - tail)
        }
    }
}
