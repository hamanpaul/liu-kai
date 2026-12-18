package com.hamanpaul.liukai.core.engine

import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.analysisTextProblem
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.reading.ZhuyinKeyboard
import com.hamanpaul.liukai.core.table.CompiledTable

enum class InputMode { CHINESE, ENGLISH }

/** Transient UI phase for the two-step homophone→Zhuyin entry. */
enum class ZhuyinStage { INACTIVE, ENTRY, COMPOSING, CANDIDATES }

private const val CONFIRMING_ZHUYIN_TONES = "346"

/** 同音查碼：從同音字清單上屏的字與它的字碼（短碼在前）。 */
data class CodeHint(val text: String, val codes: List<String>)

/** 候選項；annotation 為附註（萬用字元顯示字碼、同音顯示注音）。 */
data class Candidate(val text: String, val annotation: String? = null)

sealed interface EngineEvent {
    data object ToggleEnglish : EngineEvent
    /** 進入標點頁或選取常用標點，取消組字並暫時使用英文直出。 */
    data object EnterSymbols : EngineEvent
}

/** 輸入事件（切換模式以外的事件）；只在中文模式且有字表時由引擎處理。 */
sealed interface ImeEvent : EngineEvent {
    /** 可見字元鍵（實體鍵盤或軟鍵盤）。 */
    data class Key(val char: Char) : ImeEvent
    data object Space : ImeEvent
    data object Backspace : ImeEvent
    data object Enter : ImeEvent
    data object Escape : ImeEvent
    data object PageDown : ImeEvent
    data object PageUp : ImeEvent
    /** 觸控點選候選（絕對索引）。 */
    data class Select(val index: Int) : ImeEvent
    /** 螢幕鍵盤的「同音」鍵：沒有組字時開始同音查詢（先打字碼、選字，再列同音字）；組字中與反引號相同。 */
    data object HomophoneKey : ImeEvent
}

/** 處理結果：commit 為要上屏的文字；consumed=false 表示這個按鍵要交給 App 處理。 */
data class EngineResult(val consumed: Boolean, val commit: String? = null) {
    companion object {
        val CONSUMED = EngineResult(true)
        val PASS = EngineResult(false)
    }
}

data class EngineConfig(
    val pageSize: Int = 10,
    val wildcardLimit: Int = 200,
    val vrsf: Map<Char, Int> = mapOf('v' to 1, 'r' to 2, 's' to 3, 'f' to 4),
    /** 萬用字元：比對零到多個字根。 */
    val wildcard: Char = '*',
    val homophoneKey: Char = '`',
    val pageDownKeys: Set<Char> = setOf('='),
    val pageUpKeys: Set<Char> = setOf('-'),
)

/**
 * 嘸蝦米輸入引擎（純狀態機，不依賴 Android）。行為規格見 docs/plan.md 第 6 節。
 */
class LiuEngine(
    private var table: CompiledTable?,
    private var readings: Readings = Readings.EMPTY,
    val config: EngineConfig = EngineConfig(),
) {
    /** Null keeps the normal engine path free of performance clock/sink calls. */
    var timing: EngineTiming? = null

    /** 只接收引擎拒絕／明確查詢無匹配的內容事實；null 為預設關閉。 */
    var analysisObserver: ((ObservationKey) -> Unit)? = null

    var mode: InputMode = InputMode.CHINESE
        private set
    var composing: String = ""
        private set
    var candidates: List<Candidate> = emptyList()
        private set
    var pageStart: Int = 0
        private set
    /** 同音模式下被查詢的字；null 表示一般模式。 */
    var homophoneOf: String? = null
        private set
    /** 上一個事件是組字失敗（組字已清除、不出字，畫面以紅框提示）；下一個事件或重置時清除。 */
    var failed: Boolean = false
        private set
    /** 上一個事件從同音字清單上屏時，該字的字碼（官方「同音查碼」）；下一個事件清除。 */
    var codeHint: CodeHint? = null
        private set
    /** 語言模式；只能選有字表的模式（見 [languages]）。 */
    var language: Language = Language.TRADITIONAL
        private set
    /** 繁中以外的語言模式字表。 */
    private var others: Map<Language, CompiledTable> = emptyMap()

    /** 可選的語言模式：有繁中字表時為繁中加上其他有字表的模式；沒有字表時為空。 */
    val languages: List<Language>
        get() = if (table == null) emptyList() else Language.entries.filter { it == Language.TRADITIONAL || it in others }
    /** 同音鍵前置查詢中：打的字碼用來找要查同音的字，選字後列出該字的同音字。 */
    private var homophonePrefix = false
    private var zhuyinInput = false
    private var zhuyinLookup = false
    private var zhuyinKeys = ""

    /** UI stage; ENTRY marks the empty homophone prefix's second-step Zhuyin affordance. */
    val zhuyinStage: ZhuyinStage
        get() = when {
            zhuyinLookup -> ZhuyinStage.CANDIDATES
            zhuyinInput -> ZhuyinStage.COMPOSING
            homophonePrefix && composing.isEmpty() -> ZhuyinStage.ENTRY
            else -> ZhuyinStage.INACTIVE
        }

    /** Current composed reading glyphs, retained while its direct-reading candidates are shown. */
    val zhuyinText: String get() = if (zhuyinInput || zhuyinLookup) ZhuyinKeyboard.display(zhuyinKeys) else ""

    /**
     * 智慧鍵盤：組字中可以接的下一個字根，加上可選字的 VRSF 鍵（組字是完整字碼且候選數夠）；
     * 沒有組字、同音字清單或含萬用字元時為 null（不限制）。
     */
    val nextKeys: Set<Char>?
        get() {
            if (!isComposing || homophoneOf != null || zhuyinInput || zhuyinLookup || hasWildcard()) return null
            val table = currentTable()!!
            val next = timed(EngineTimingPhase.LOOKUP) { table.nextChars(composing) }.toMutableSet()
            if (timed(EngineTimingPhase.LOOKUP) { table.isCode(composing) }) {
                for ((key, index) in config.vrsf) if (index < candidates.size) next += key
            }
            return next
        }

    /** 同音模式下組字仍保留原字碼；同音鍵前置查詢剛開始時還沒有字碼。 */
    val isComposing: Boolean get() = composing.isNotEmpty() || homophonePrefix || zhuyinInput || zhuyinLookup

    /**
     * 欄位內顯示的組字：前置查詢時字碼前加「'」（與官方相同）；前置查詢選字後列出同音字時不顯示組字，
     * 一般的同音模式仍顯示原字碼。
     */
    val displayComposing: String
        get() = when {
            zhuyinLookup -> ""
            zhuyinInput -> zhuyinText
            !homophonePrefix -> composing
            homophoneOf != null -> ""
            else -> "'$composing"
        }

    /**
     * table 為繁中字表（匯入時已併入日文區段的假名字碼），others 為其他語言模式的字表。
     * 重新載入時保留語言模式；新字表沒有該模式時回到繁中。
     */
    fun setTables(table: CompiledTable?, readings: Readings, others: Map<Language, CompiledTable> = emptyMap()) {
        this.table = table
        this.readings = readings
        this.others = others
        if (language !in languages) language = Language.TRADITIONAL
        reset()
    }

    /** 切換語言模式並清除組字；沒有該模式的字表時不切換，回傳 false。 */
    fun selectLanguage(lang: Language): Boolean {
        if (lang !in languages) return false
        language = lang
        reset()
        return true
    }

    /** 目前語言模式的字表（繁中以外的模式一定有字表，見 [selectLanguage]）。 */
    private fun currentTable(): CompiledTable? = if (language == Language.TRADITIONAL) table else others.getValue(language)

    fun reset() {
        composing = ""
        candidates = emptyList()
        pageStart = 0
        homophoneOf = null
        homophonePrefix = false
        zhuyinInput = false
        zhuyinLookup = false
        zhuyinKeys = ""
        failed = false
    }

    fun handle(event: EngineEvent): EngineResult = timed(EngineTimingPhase.ENGINE_HANDLE, { failed }) {
        failed = false
        codeHint = null
        when (event) {
            EngineEvent.ToggleEnglish -> toggleEnglish()
            EngineEvent.EnterSymbols -> switchMode(InputMode.ENGLISH)
            is ImeEvent -> {
                val table = currentTable()
                if (mode == InputMode.ENGLISH || table == null) EngineResult.PASS else handleIme(event, table)
            }
        }
    }

    private inline fun <T> timed(
        phase: EngineTimingPhase,
        failed: () -> Boolean = { false },
        action: () -> T,
    ): T {
        val active = timing ?: return action()
        return active.measure(phase, failed, action)
    }

    private fun toggleEnglish(): EngineResult {
        if (mode == InputMode.ENGLISH) return switchMode(InputMode.CHINESE)
        val raw = composing.takeIf { it.isNotEmpty() && language != Language.JAPANESE && codeKind == CodeKind.LIU }
        return switchMode(InputMode.ENGLISH, raw)
    }

    private fun switchMode(target: InputMode, commit: String? = null): EngineResult {
        reset()
        mode = target
        return if (commit == null) EngineResult.CONSUMED else EngineResult(true, commit)
    }

    private fun handleIme(event: ImeEvent, table: CompiledTable): EngineResult = when (event) {
        is ImeEvent.Key -> onKey(event.char, table)
        ImeEvent.Space -> onSpace(table)
        ImeEvent.Backspace -> onBackspace(table)
        ImeEvent.Enter -> onEnter()
        ImeEvent.Escape -> if (isComposing) { reset(); EngineResult.CONSUMED } else EngineResult.PASS
        ImeEvent.PageDown -> page(+1)
        ImeEvent.PageUp -> page(-1)
        is ImeEvent.Select -> select(event.index, table)
        ImeEvent.HomophoneKey -> onHomophoneKey(table)
    }

    private fun onHomophoneKey(table: CompiledTable): EngineResult = when {
        zhuyinInput || zhuyinLookup -> EngineResult.CONSUMED
        homophoneOf != null -> EngineResult.CONSUMED
        composing.isNotEmpty() -> homophone(pageStart, table)
        homophonePrefix -> {
            homophonePrefix = false
            zhuyinInput = true
            zhuyinKeys = ""
            candidates = emptyList()
            pageStart = 0
            EngineResult.CONSUMED
        }
        else -> {
            homophonePrefix = true
            EngineResult.CONSUMED
        }
    }

    private fun isAsciiDigit(c: Char) = c in '0'..'9'

    private fun onKey(c: Char, table: CompiledTable): EngineResult {
        val lower = c.lowercaseChar()

        if (zhuyinInput) return onZhuyinKey(lower, table)

        // Shift＋字母：沒有組字時直接輸出大寫英文；組字中為組字失敗。
        if (c.isLetter() && c.isUpperCase()) {
            return if (isComposing) fail(ObservationReason.SHIFT_UPPERCASE) else EngineResult.PASS
        }

        if (homophoneOf != null || zhuyinLookup) {
            return when {
                isAsciiDigit(c) -> selectDigit(c, table)
                c in config.pageDownKeys -> page(+1)
                c in config.pageUpKeys -> page(-1)
                else -> fail(ObservationReason.UNEXPECTED_CANDIDATE_KEY)
            }
        }

        if (isComposing) {
            // 自訂字詞的拆碼可含數字：接得上字碼時當字根，否則為選字
            if (isAsciiDigit(c) && !timed(EngineTimingPhase.LOOKUP) { table.hasPrefix(composing + c) }) return selectDigit(c, table)
            if (c == config.homophoneKey) return homophone(pageStart, table)
            val vrsfIndex = config.vrsf[lower]
            // 含萬用字元的組字不可能是合法字碼，isCode 已排除，不必另外判斷
            if (vrsfIndex != null) {
                val extended = composing + lower
                if (!timed(EngineTimingPhase.LOOKUP) { table.hasPrefix(extended) } &&
                    timed(EngineTimingPhase.LOOKUP) { table.isCode(composing) } && vrsfIndex < candidates.size
                ) {
                    return commitAt(vrsfIndex, table)
                }
            }
            if (lower !in table.alphabet && c != config.wildcard) {
                if (c in config.pageDownKeys) return page(+1)
                if (c in config.pageUpKeys) return page(-1)
                return fail(ObservationReason.INVALID_CODE_KEY)
            }
        } else if ((lower !in table.alphabet && c != config.wildcard) || isAsciiDigit(c)) {
            // 沒有組字時數字交給 App（自訂拆碼的第一碼不會是數字）
            return EngineResult.PASS
        }

        // 打滿最長碼後再打字根：組字失敗（不自動上屏）
        if (!hasWildcard() && c != config.wildcard && composing.length >= table.maxCodeLength) {
            return fail(ObservationReason.MAX_CODE_LENGTH)
        }
        composing += if (c == config.wildcard) c else lower
        refreshCandidates(table)
        return EngineResult.CONSUMED
    }

    private fun hasWildcard() = config.wildcard in composing

    private fun onSpace(table: CompiledTable): EngineResult {
        if (zhuyinInput) return lookupZhuyin(table)
        if (!isComposing) return EngineResult.PASS
        if (candidates.isEmpty()) {
            if (analysisObserver != null && composing.isNotEmpty()) {
                observe(ObservationKind.NO_MATCH, ObservationReason.NO_MATCH_AT_CONFIRMATION)
            }
            // 空碼：清除組字，直接出空白
            reset()
            return EngineResult(true, " ")
        }
        return commitAt(pageStart, table)
    }

    private fun onBackspace(table: CompiledTable): EngineResult {
        if (zhuyinLookup) {
            zhuyinLookup = false
            zhuyinInput = true
            candidates = emptyList()
            pageStart = 0
            return EngineResult.CONSUMED
        }
        if (zhuyinInput) {
            if (zhuyinKeys.isEmpty()) {
                reset()
            } else {
                zhuyinKeys = zhuyinKeys.dropLast(1)
                candidates = emptyList()
                pageStart = 0
            }
            return EngineResult.CONSUMED
        }
        if (homophoneOf != null) {
            homophoneOf = null
            refreshCandidates(table)
            return EngineResult.CONSUMED
        }
        if (composing.isEmpty()) {
            if (!homophonePrefix) return EngineResult.PASS
            // 前置查詢還沒打字碼：離開查詢
            reset()
            return EngineResult.CONSUMED
        }
        composing = composing.dropLast(1)
        refreshCandidates(table)
        return EngineResult.CONSUMED
    }

    private fun onEnter(): EngineResult {
        if (!isComposing) return EngineResult.PASS
        if (zhuyinInput || zhuyinLookup) {
            reset()
            return EngineResult(true)
        }
        val raw = composing
        reset()
        return EngineResult(true, raw.ifEmpty { null })
    }

    private fun page(direction: Int): EngineResult {
        if (!isComposing) return EngineResult.PASS
        val next = pageStart + direction * config.pageSize
        if (next in candidates.indices) pageStart = next
        return EngineResult.CONSUMED
    }

    /** 數字鍵 0–9 選目前頁第 1–10 個候選：0 為預設字（即空白上屏的字），1–9 依序為其後候選；超出候選數為組字失敗。 */
    private fun selectDigit(c: Char, table: CompiledTable): EngineResult {
        val offset = c - '0'
        val index = pageStart + offset
        return if (offset < config.pageSize && index < candidates.size) commitAt(index, table) else fail(ObservationReason.INVALID_CANDIDATE_DIGIT)
    }

    private fun select(index: Int, table: CompiledTable): EngineResult =
        if (index in candidates.indices) commitAt(index, table) else EngineResult.CONSUMED

    /** 上屏第 index 個候選；同音鍵前置查詢中選的是要查同音的字，改列出同音字。 */
    private fun commitAt(index: Int, table: CompiledTable): EngineResult {
        if (homophonePrefix && homophoneOf == null) return homophone(index, table)
        val text = candidates[index].text
        val fromHomophones = homophoneOf != null || zhuyinLookup
        reset()
        // codesOf 已依碼長、字碼排序（短碼在前）
        if (fromHomophones) codeHint = CodeHint(text, timed(EngineTimingPhase.LOOKUP) { table.codesOf(text) })
        return EngineResult(true, text)
    }

    /** 組字失敗：清除組字、不出字，按鍵也不交給 App；畫面依 failed 提示。 */
    private fun fail(reason: ObservationReason): EngineResult {
        observe(ObservationKind.REJECTED, reason)
        reset()
        failed = true
        return EngineResult.CONSUMED
    }

    private val codeKind: CodeKind
        get() = when {
            zhuyinInput || zhuyinLookup -> CodeKind.ZHUYIN
            homophonePrefix || homophoneOf != null -> CodeKind.HOMOPHONE
            hasWildcard() -> CodeKind.WILDCARD
            else -> CodeKind.LIU
        }

    /** 僅由既有拒絕／無匹配分支呼叫；關閉時不讀原碼、不做驗證或配置 DTO。 */
    private fun observe(kind: ObservationKind, reason: ObservationReason) {
        val observer = analysisObserver ?: return
        try {
            val raw = if (zhuyinInput || zhuyinLookup) zhuyinKeys else composing
            val problem = analysisTextProblem(raw)
            observer(ObservationKey(kind, reason, codeKind, language, if (problem == null) raw else null, problem))
        } catch (_: Throwable) {
            analysisObserver = null
        }
    }

    private fun homophone(index: Int, table: CompiledTable): EngineResult {
        val target = candidates.getOrNull(index)?.text ?: return EngineResult.CONSUMED
        return timed(EngineTimingPhase.CANDIDATE_BUILD) {
            val ch = target.substring(0, target.offsetByCodePoints(0, 1))
            val own = timed(EngineTimingPhase.LOOKUP) { readings.of(ch) }
            val list = ArrayList<Candidate>()
            list += Candidate(ch, own.joinToString("／").ifEmpty { "無讀音資料" })
            for (h in timed(EngineTimingPhase.LOOKUP) { readings.homophones(ch, table) }) {
                if (h != ch) list += Candidate(h, timed(EngineTimingPhase.LOOKUP) { readings.of(h) }.firstOrNull())
            }
            homophoneOf = ch
            candidates = list
            pageStart = 0
            EngineResult.CONSUMED
        }
    }

    private fun onZhuyinKey(key: Char, table: CompiledTable): EngineResult {
        if (!ZhuyinKeyboard.isSymbol(key) && !ZhuyinKeyboard.isTone(key)) return fail(ObservationReason.INVALID_ZHUYIN_KEY)
        val next = ZhuyinKeyboard.appendCanonical(zhuyinKeys, key)
        val confirmsReading = ZhuyinKeyboard.isTone(key) && key != '7'
        if (next == zhuyinKeys) return if (confirmsReading) lookupZhuyin(table) else EngineResult.CONSUMED
        zhuyinKeys = next
        candidates = emptyList()
        pageStart = 0
        val hasConfirmingTone = zhuyinKeys.last() in CONFIRMING_ZHUYIN_TONES
        return if (hasConfirmingTone) lookupZhuyin(table) else EngineResult.CONSUMED
    }

    /** Confirm the current reading. A first-tone Space or neutral-tone Space only lists candidates. */
    private fun lookupZhuyin(table: CompiledTable): EngineResult {
        val reading = ZhuyinKeyboard.reading(zhuyinKeys) ?: return EngineResult.CONSUMED
        val matches = timed(EngineTimingPhase.LOOKUP) { readings.homophonesByReading(reading, table) }
        if (matches.isEmpty()) {
            observe(ObservationKind.NO_MATCH, ObservationReason.ZHUYIN_NO_MATCH)
            return EngineResult.CONSUMED
        }

        zhuyinInput = false
        zhuyinLookup = true
        candidates = timed(EngineTimingPhase.CANDIDATE_BUILD) {
            matches.map { Candidate(it, timed(EngineTimingPhase.LOOKUP) { readings.of(it) }.firstOrNull()) }
        }
        pageStart = 0
        return EngineResult.CONSUMED
    }

    private fun refreshCandidates(table: CompiledTable): Unit = timed(EngineTimingPhase.CANDIDATE_BUILD) {
        pageStart = 0
        if (composing.isEmpty()) {
            candidates = emptyList()
            return@timed
        }
        candidates = if (hasWildcard()) {
            timed(EngineTimingPhase.LOOKUP) { table.wildcard(composing, config.wildcardLimit, config.wildcard) }
                .map { (text, code) -> Candidate(text, code) }
        } else {
            // 假名字碼（羅馬拼音＋, 為平假名、＋. 為片假名）已於匯入時併入，候選順序照字表。
            timed(EngineTimingPhase.LOOKUP) { table.candidates(composing) }.map { Candidate(it) }
        }
    }
}
