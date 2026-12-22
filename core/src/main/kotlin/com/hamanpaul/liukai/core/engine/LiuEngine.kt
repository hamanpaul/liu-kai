package com.hamanpaul.liukai.core.engine

import com.hamanpaul.liukai.core.analysis.*
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.reading.ZhuyinKeyboard
import com.hamanpaul.liukai.core.table.CompiledTable

enum class InputMode { CHINESE, ENGLISH }

/** Transient UI phase for the two-step homophone→Zhuyin entry. */
enum class ZhuyinStage { INACTIVE, ENTRY, COMPOSING, CANDIDATES }

/** 按下就確認讀音的聲調鍵；輕聲（7）仍可再改，要按空白才查。 */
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

    var mode = InputMode.CHINESE
        private set
    var composing = ""
        private set
    var candidates = emptyList<Candidate>()
        private set
    var pageStart = 0
        private set
    /** 同音模式下被查詢的字；null 表示一般模式。 */
    var homophoneOf: String? = null
        private set
    /** 上一個事件是組字失敗（組字已清除、不出字，畫面以紅框提示）；下一個事件或重置時清除。 */
    var failed = false
        private set
    /** 上一個事件從同音字清單上屏時，該字的字碼（官方「同音查碼」）；下一個事件清除。 */
    var codeHint: CodeHint? = null
        private set
    /** 語言模式；只能選有字表的模式（見 [languages]）。 */
    var language = Language.TRADITIONAL
        private set
    /** 繁中以外的語言模式字表。 */
    private var others = emptyMap<Language, CompiledTable>()

    /** 可選的語言模式：有繁中字表時為繁中加上其他有字表的模式；沒有字表時為空。 */
    val languages: List<Language>
        get() = if (table == null) emptyList() else Language.entries.filter { it == Language.TRADITIONAL || it in others }
    /** 同音鍵前置查詢中：打的字碼用來找要查同音的字，選字後列出該字的同音字。 */
    private var homophonePrefix = false
    /** 直接打注音的階段（這時沒有字碼組字）；ENTRY 由前置查詢推導，只出現在 [zhuyinStage]。 */
    private var zhuyin = ZhuyinStage.INACTIVE
    private var zhuyinKeys = ""

    /** UI stage; ENTRY marks the empty homophone prefix's second-step Zhuyin affordance. */
    val zhuyinStage: ZhuyinStage get() = if (homophonePrefix && composing.isEmpty()) ZhuyinStage.ENTRY else zhuyin

    /** Current composed reading glyphs, retained while its direct-reading candidates are shown. */
    val zhuyinText: String get() = ZhuyinKeyboard.display(zhuyinKeys)

    /**
     * 智慧鍵盤：組字中可以接的下一個字根，加上可選字的 VRSF 鍵（組字是完整字碼且候選數夠）；
     * 沒有組字、同音字清單或含萬用字元時為 null（不限制）。
     */
    val nextKeys: Set<Char>?
        get() {
            if (!isComposing || codeKind == CodeKind.ZHUYIN || homophoneOf != null) return null
            if (config.wildcard in composing) return null
            val table = currentTable()!!
            val next = lookup { table.nextChars(composing) }.toMutableSet()
            if (lookup { table.isCode(composing) }) {
                for ((key, index) in config.vrsf) if (index < candidates.size) next += key
            }
            return next
        }

    /** 同音模式下組字仍保留原字碼；同音鍵前置查詢剛開始時還沒有字碼。 */
    val isComposing: Boolean get() = composing.isNotEmpty() || homophonePrefix || zhuyin != ZhuyinStage.INACTIVE

    /**
     * 欄位內顯示的組字：前置查詢時字碼前加「'」（與官方相同）；前置查詢選字後列出同音字時不顯示組字，
     * 一般的同音模式仍顯示原字碼。
     */
    val displayComposing: String
        get() = when {
            zhuyin == ZhuyinStage.COMPOSING -> zhuyinText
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
        show(emptyList())
        homophoneOf = null
        homophonePrefix = false
        zhuyin = ZhuyinStage.INACTIVE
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

    private inline fun <T> timed(phase: EngineTimingPhase, failed: () -> Boolean = { false }, action: () -> T): T {
        val active = timing ?: return action()
        return active.measure(phase, failed, action)
    }

    private inline fun <T> lookup(query: () -> T): T = timed(EngineTimingPhase.LOOKUP, action = query)

    private fun toggleEnglish(): EngineResult {
        if (mode == InputMode.ENGLISH) return switchMode(InputMode.CHINESE)
        val raw = composing.takeIf { it.isNotEmpty() && language != Language.JAPANESE && codeKind == CodeKind.LIU }
        return switchMode(InputMode.ENGLISH, raw)
    }

    private fun switchMode(target: InputMode, commit: String? = null): EngineResult {
        reset()
        mode = target
        return EngineResult(true, commit)
    }

    private fun handleIme(event: ImeEvent, table: CompiledTable): EngineResult = when (event) {
        is ImeEvent.Key -> onKey(event.char, table)
        ImeEvent.Space -> onSpace(table)
        ImeEvent.Backspace -> onBackspace(table)
        ImeEvent.Enter -> finish(composing.ifEmpty { null })
        ImeEvent.Escape -> finish(null)
        ImeEvent.PageDown -> page(+1)
        ImeEvent.PageUp -> page(-1)
        is ImeEvent.Select ->
            if (event.index in candidates.indices) commitAt(event.index, table) else EngineResult.CONSUMED
        ImeEvent.HomophoneKey -> onHomophoneKey(table)
    }

    /** 結束組字並上屏 [commit]；沒有組字時按鍵交給 App。 */
    private fun finish(commit: String?): EngineResult {
        if (!isComposing) return EngineResult.PASS
        reset()
        return EngineResult(true, commit)
    }

    /** 換上新的候選清單，回到第一頁。 */
    private fun show(list: List<Candidate>): EngineResult {
        candidates = list
        pageStart = 0
        return EngineResult.CONSUMED
    }

    private fun onHomophoneKey(table: CompiledTable): EngineResult {
        if (codeKind == CodeKind.ZHUYIN || homophoneOf != null) return EngineResult.CONSUMED
        if (composing.isNotEmpty()) return homophone(pageStart, table)
        // 第一次進入同音前置查詢，再按一次改為直接打注音
        if (homophonePrefix) zhuyin = ZhuyinStage.COMPOSING
        homophonePrefix = !homophonePrefix
        return EngineResult.CONSUMED
    }

    private fun onKey(c: Char, table: CompiledTable): EngineResult {
        val lower = c.lowercaseChar()
        if (zhuyin == ZhuyinStage.COMPOSING) return onZhuyinKey(lower, table)

        // Shift＋字母：沒有組字時直接輸出大寫英文；組字中為組字失敗。
        if (c.isLetter() && c.isUpperCase()) {
            return if (isComposing) fail(ObservationReason.SHIFT_UPPERCASE) else EngineResult.PASS
        }

        val digit = c in '0'..'9'
        if (homophoneOf != null || zhuyin == ZhuyinStage.CANDIDATES) {
            return if (digit) selectDigit(c, table) else pageKey(c) ?: fail(ObservationReason.UNEXPECTED_CANDIDATE_KEY)
        }

        val isRoot = lower in table.alphabet || c == config.wildcard
        // 沒有組字時數字交給 App（自訂拆碼的第一碼不會是數字）
        if (!isComposing && (!isRoot || digit)) return EngineResult.PASS
        val extended = composing + lower
        if (isComposing) {
            // 自訂字詞的拆碼可含數字：接得上字碼時當字根，否則為選字
            if (digit && !lookup { table.hasPrefix(extended) }) return selectDigit(c, table)
            if (c == config.homophoneKey) return homophone(pageStart, table)
            val vrsfIndex = config.vrsf[lower]
            // 含萬用字元的組字不可能是合法字碼，isCode 已排除，不必另外判斷
            if (vrsfIndex != null && !lookup { table.hasPrefix(extended) } &&
                lookup { table.isCode(composing) } && vrsfIndex < candidates.size
            ) {
                return commitAt(vrsfIndex, table)
            }
            if (!isRoot) return pageKey(c) ?: fail(ObservationReason.INVALID_CODE_KEY)
        }

        // 打滿最長碼後再打字根：組字失敗（不自動上屏）
        if (config.wildcard !in extended && composing.length >= table.maxCodeLength) {
            return fail(ObservationReason.MAX_CODE_LENGTH)
        }
        composing = extended
        return refreshCandidates(table)
    }

    private fun onSpace(table: CompiledTable): EngineResult {
        if (zhuyin == ZhuyinStage.COMPOSING) return lookupZhuyin(table)
        if (candidates.isNotEmpty()) return commitAt(pageStart, table)
        if (composing.isNotEmpty()) observe(ObservationKind.NO_MATCH, ObservationReason.NO_MATCH_AT_CONFIRMATION)
        // 空碼：清除組字，直接出空白
        return finish(" ")
    }

    private fun onBackspace(table: CompiledTable): EngineResult {
        when {
            zhuyin == ZhuyinStage.CANDIDATES -> zhuyin = ZhuyinStage.COMPOSING
            zhuyinKeys.isNotEmpty() -> zhuyinKeys = zhuyinKeys.dropLast(1)
            homophoneOf != null -> {
                homophoneOf = null
                return refreshCandidates(table)
            }
            composing.isNotEmpty() -> {
                composing = composing.dropLast(1)
                return refreshCandidates(table)
            }
            // 前置查詢或注音還沒打任何鍵：離開查詢
            else -> return finish(null)
        }
        return show(emptyList())
    }

    private fun page(direction: Int): EngineResult {
        if (!isComposing) return EngineResult.PASS
        val next = pageStart + direction * config.pageSize
        if (next in candidates.indices) pageStart = next
        return EngineResult.CONSUMED
    }

    /** 不是翻頁鍵時回傳 null。 */
    private fun pageKey(c: Char): EngineResult? = when (c) {
        in config.pageDownKeys -> page(+1)
        in config.pageUpKeys -> page(-1)
        else -> null
    }

    /** 數字鍵 0–9 選目前頁第 1–10 個候選：0 為預設字（即空白上屏的字），1–9 依序為其後候選；超出候選數為組字失敗。 */
    private fun selectDigit(c: Char, table: CompiledTable): EngineResult {
        val offset = c - '0'
        val index = pageStart + offset
        if (offset < config.pageSize && index < candidates.size) return commitAt(index, table)
        return fail(ObservationReason.INVALID_CANDIDATE_DIGIT)
    }

    /** 上屏第 index 個候選；同音鍵前置查詢中選的是要查同音的字，改列出同音字。 */
    private fun commitAt(index: Int, table: CompiledTable): EngineResult {
        if (homophonePrefix && homophoneOf == null) return homophone(index, table)
        val text = candidates[index].text
        val fromHomophones = homophoneOf != null || zhuyin == ZhuyinStage.CANDIDATES
        reset()
        // codesOf 已依碼長、字碼排序（短碼在前）
        if (fromHomophones) codeHint = CodeHint(text, lookup { table.codesOf(text) })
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
            zhuyin != ZhuyinStage.INACTIVE -> CodeKind.ZHUYIN
            homophonePrefix || homophoneOf != null -> CodeKind.HOMOPHONE
            config.wildcard in composing -> CodeKind.WILDCARD
            else -> CodeKind.LIU
        }

    /** 僅由既有拒絕／無匹配分支呼叫；關閉時不讀原碼、不做驗證或配置 DTO。 */
    private fun observe(kind: ObservationKind, reason: ObservationReason) {
        val observer = analysisObserver ?: return
        try {
            val raw = composing.ifEmpty { zhuyinKeys }
            val problem = analysisTextProblem(raw)
            observer(ObservationKey(kind, reason, codeKind, language, raw.takeIf { problem == null }, problem))
        } catch (_: Throwable) {
            analysisObserver = null
        }
    }

    private fun homophone(index: Int, table: CompiledTable): EngineResult {
        val target = candidates.getOrNull(index)?.text ?: return EngineResult.CONSUMED
        return timed(EngineTimingPhase.CANDIDATE_BUILD) {
            val ch = target.substring(0, target.offsetByCodePoints(0, 1))
            val own = lookup { readings.of(ch) }.joinToString("／").ifEmpty { "無讀音資料" }
            val sameReading = withReading(lookup { readings.homophones(ch, table) } - ch)
            homophoneOf = ch
            show(listOf(Candidate(ch, own)) + sameReading)
        }
    }

    private fun withReading(texts: List<String>) = texts.map { Candidate(it, lookup { readings.of(it) }.firstOrNull()) }

    private fun onZhuyinKey(key: Char, table: CompiledTable): EngineResult {
        if (!ZhuyinKeyboard.isSymbol(key) && !ZhuyinKeyboard.isTone(key)) return fail(ObservationReason.INVALID_ZHUYIN_KEY)
        val next = ZhuyinKeyboard.appendCanonical(zhuyinKeys, key)
        // 重複按同一個符號不改變讀音，不重查；重複按聲調則視為再確認一次
        if (next == zhuyinKeys && key !in CONFIRMING_ZHUYIN_TONES) return EngineResult.CONSUMED
        zhuyinKeys = next
        show(emptyList())
        return if (next.last() in CONFIRMING_ZHUYIN_TONES) lookupZhuyin(table) else EngineResult.CONSUMED
    }

    /** Confirm the current reading. A first-tone Space or neutral-tone Space only lists candidates. */
    private fun lookupZhuyin(table: CompiledTable): EngineResult {
        val reading = ZhuyinKeyboard.reading(zhuyinKeys) ?: return EngineResult.CONSUMED
        val matches = lookup { readings.homophonesByReading(reading, table) }
        if (matches.isEmpty()) {
            observe(ObservationKind.NO_MATCH, ObservationReason.ZHUYIN_NO_MATCH)
            return EngineResult.CONSUMED
        }
        zhuyin = ZhuyinStage.CANDIDATES
        return timed(EngineTimingPhase.CANDIDATE_BUILD) { show(withReading(matches)) }
    }

    private fun refreshCandidates(table: CompiledTable): EngineResult = timed(EngineTimingPhase.CANDIDATE_BUILD) {
        show(
            when {
                composing.isEmpty() -> emptyList()
                config.wildcard in composing ->
                    lookup { table.wildcard(composing, config.wildcardLimit, config.wildcard) }
                        .map { (text, code) -> Candidate(text, code) }
                // 假名字碼（羅馬拼音＋, 為平假名、＋. 為片假名）已於匯入時併入，候選順序照字表。
                else -> lookup { table.candidates(composing) }.map { Candidate(it) }
            },
        )
    }
}
