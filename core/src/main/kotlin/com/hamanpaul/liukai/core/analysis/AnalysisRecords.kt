package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import java.util.Collections

internal const val ANALYSIS_MAX_KEYS = 2048
internal const val ANALYSIS_MAX_WORKING_KEYS = ANALYSIS_MAX_KEYS + 16
internal const val ANALYSIS_MAX_BYTES = 1024 * 1024
/** 一列除了使用者文字與字碼以外的位元組數上限，檔頭也不超過。 */
internal const val ANALYSIS_ROW_OVERHEAD = 160
private const val ANALYSIS_TTL_MS = 30L * 24L * 60L * 60L * 1000L

// 存檔與匯出只用列舉名稱；label 是輸入分析頁顯示的文字。

enum class PairCategory(val label: String) {
    UNKNOWN("未分類"), TYPO("錯字"), CANDIDATE_SELECTION("選錯候選"), MISSED_INPUT("漏打"),
}

/** 兩種紀錄共有的精確 key、次數與首末時間。 */
sealed interface AnalysisRecord<K> {
    val key: K
    val count: Long
    val firstSeenUtcMs: Long
    val lastSeenUtcMs: Long
}

data class PairKey(val wrong: String, val correct: String)

data class ConfirmedPair(
    override val key: PairKey,
    val category: PairCategory,
    override val count: Long,
    override val firstSeenUtcMs: Long,
    override val lastSeenUtcMs: Long,
) : AnalysisRecord<PairKey>

enum class ObservationKind(val label: String) { REJECTED("引擎拒絕"), NO_MATCH("查無匹配") }

/** 觀察的原因；[kind] 是會產生這個原因的觀察種類，null 為不限。 */
enum class ObservationReason(val label: String, val kind: ObservationKind? = ObservationKind.REJECTED) {
    UNKNOWN("未辨識原因", null),
    SHIFT_UPPERCASE("Shift 大寫字元"),
    UNEXPECTED_CANDIDATE_KEY("不適用的候選鍵"),
    INVALID_CODE_KEY("無效字根鍵"),
    MAX_CODE_LENGTH("超出最長碼"),
    INVALID_CANDIDATE_DIGIT("無效候選數字"),
    INVALID_ZHUYIN_KEY("無效注音鍵"),
    NO_MATCH_AT_CONFIRMATION("確認時無匹配", ObservationKind.NO_MATCH),
    ZHUYIN_NO_MATCH("注音查無匹配", ObservationKind.NO_MATCH),
}

enum class CodeKind(val label: String) { LIU("嘸蝦米"), WILDCARD("萬用字元"), HOMOPHONE("同音"), ZHUYIN("注音") }

enum class CodeUnavailableReason(val label: String) { EMPTY("空碼"), TOO_LONG("過長"), INVALID_TEXT("字元不可用") }

data class ObservationKey(
    val kind: ObservationKind,
    val reason: ObservationReason,
    val codeKind: CodeKind,
    val language: Language,
    val codeSnapshot: String?,
    val unavailableReason: CodeUnavailableReason?,
)

data class EngineObservation(
    override val key: ObservationKey,
    override val count: Long,
    override val firstSeenUtcMs: Long,
    override val lastSeenUtcMs: Long,
) : AnalysisRecord<ObservationKey>

data class AnalysisControl(
    val enabled: Boolean = false,
    val consentVersion: Int = 0,
    val generation: Long = 1L,
    val dropped: Long = 0L,
    val pruned: Long = 0L,
    val clockRollback: Long = 0L,
)

data class AnalysisSnapshot(
    val pairs: List<ConfirmedPair> = emptyList(),
    val observations: List<EngineObservation> = emptyList(),
    val control: AnalysisControl = AnalysisControl(),
)

enum class ClearResult { CLEARED, CLEARED_AT_GENERATION_LIMIT }

/** 依精確 key 彙整事件；每次快照各自封存集合，不共用可變狀態。 */
class AnalysisRecords(initial: AnalysisSnapshot = AnalysisSnapshot()) {
    var control = initial.control
        private set
    private val pairs = Section(AnalysisCodec::pairRow, ::validatePairKey) { it.wrong.length + it.correct.length }
    private val observations =
        Section(AnalysisCodec::observationRow, ::validateObservationKey) { it.codeSnapshot.orEmpty().length }

    init {
        require(initial.pairs.size.toLong() + initial.observations.size <= ANALYSIS_MAX_WORKING_KEYS) {
            KEY_LIMIT_ERROR
        }
        validateControl(control)
        pairs.load(initial.pairs)
        observations.load(initial.observations)
    }

    fun confirmPair(key: PairKey, eventUtcMs: Long) =
        record(pairs, key, eventUtcMs) { old, count, firstSeen, lastSeen ->
            ConfirmedPair(key, old?.category ?: PairCategory.UNKNOWN, count, firstSeen, lastSeen)
        }

    fun observe(key: ObservationKey, eventUtcMs: Long) =
        record(observations, key, eventUtcMs) { _, count, firstSeen, lastSeen ->
            EngineObservation(key, count, firstSeen, lastSeen)
        }

    /** 把一次事件併入 [section]：新 key 受容量限制；時鐘倒退時只記下來，最後時間不跟著倒退。 */
    private fun <K, R : AnalysisRecord<K>> record(
        section: Section<K, R>, key: K, eventUtcMs: Long, updated: (R?, Long, Long, Long) -> R,
    ) {
        val old = section.find(key)
        require(eventUtcMs >= 0L) { "event time must be nonnegative" }
        section.records[key] = if (old == null) {
            check(pairs.records.size + observations.records.size < ANALYSIS_MAX_WORKING_KEYS) { KEY_LIMIT_ERROR }
            updated(null, 1L, eventUtcMs, eventUtcMs)
        } else {
            if (eventUtcMs < old.lastSeenUtcMs) {
                control = control.copy(clockRollback = control.clockRollback.plusSaturated(1L))
            }
            updated(old, old.count.plusSaturated(1L), old.firstSeenUtcMs, maxOf(old.lastSeenUtcMs, eventUtcMs))
        }
    }

    fun editCategory(key: PairKey, category: PairCategory): Boolean {
        val old = pairs.find(key) ?: return false
        pairs.records[key] = old.copy(category = category)
        return true
    }

    /** 每批與人工命令保存前呼叫；只準備 RAM 快照，不代表任何 I/O 已保存。 */
    fun boundedSnapshot(nowUtcMs: Long): AnalysisSnapshot {
        prune(nowUtcMs)
        return ranked()
    }

    /** 移除過期與超過上限的紀錄，最舊的先移除。 */
    fun prune(nowUtcMs: Long) {
        require(nowUtcMs >= 0L) { "maintenance time must be nonnegative" }
        // 絕大多數時候沒有要移除的，先以不必序列化的估計判斷
        if (pairs.records.size + observations.records.size <= ANALYSIS_MAX_KEYS &&
            pairs.maxBytes() + observations.maxBytes() + ANALYSIS_ROW_OVERHEAD <= ANALYSIS_MAX_BYTES &&
            pairs.isFresh(nowUtcMs) && observations.isFresh(nowUtcMs)
        ) {
            return
        }
        val rows = pairs.rows() + observations.rows()
        var remainingKeys = rows.size
        var bodyBytes = rows.sumOf { it.bytes.toLong() }
        for (row in rows.sortedWith(compareBy({ it.lastSeenUtcMs }, { it.text }))) {
            // 兩個時間都不是負數；時鐘倒退時差值為負，視為剛發生
            if (nowUtcMs - row.lastSeenUtcMs < ANALYSIS_TTL_MS && remainingKeys <= ANALYSIS_MAX_KEYS &&
                bodyBytes + utf8Size(AnalysisCodec.header(control)) <= ANALYSIS_MAX_BYTES
            ) {
                break
            }
            row.remove()
            remainingKeys--
            bodyBytes -= row.bytes
            control = control.copy(pruned = control.pruned.plusSaturated(1L))
        }
    }

    /** 依頁面排行順序的快照；不整理過期或超過上限的紀錄。 */
    fun ranked(): AnalysisSnapshot = AnalysisSnapshot(pairs.ranked(), observations.ranked(), control)

    fun noteDropped(count: Long = 1L) {
        require(count >= 0L) { "dropped count must be nonnegative" }
        control = control.copy(dropped = control.dropped.plusSaturated(count))
    }

    fun deletePair(key: PairKey): Boolean = pairs.delete(key)

    fun deleteObservation(key: ObservationKey): Boolean = observations.delete(key)

    fun clearAndDisable(): ClearResult {
        val atGenerationLimit = control.generation == Long.MAX_VALUE
        pairs.records.clear()
        observations.records.clear()
        control = AnalysisControl(generation = control.generation.plusSaturated(1L))
        return if (atGenerationLimit) ClearResult.CLEARED_AT_GENERATION_LIMIT else ClearResult.CLEARED
    }

    fun snapshot(): AnalysisSnapshot = AnalysisSnapshot(pairs.snapshot(), observations.snapshot(), control)

    /** 一種紀錄：存檔列的格式、key 的檢查與文字長度，與依加入順序保存的內容。 */
    private class Section<K, R : AnalysisRecord<K>>(
        val row: (R) -> String, val validateKey: (K) -> Unit, val textLength: (K) -> Int,
    ) {
        val records = LinkedHashMap<K, R>()

        /** 存檔大小的上限估計；UTF-16 的一個單位最多是 3 個 UTF-8 位元組。 */
        fun maxBytes(): Int = records.keys.sumOf { ANALYSIS_ROW_OVERHEAD + 3 * textLength(it) }

        fun isFresh(nowUtcMs: Long): Boolean = records.values.all { nowUtcMs - it.lastSeenUtcMs < ANALYSIS_TTL_MS }

        fun load(initial: List<R>) = initial.forEach {
            require(find(it.key) == null) { "duplicate key" }
            require(it.count > 0L) { "record count must be positive" }
            require(it.firstSeenUtcMs in 0L..it.lastSeenUtcMs) { "record times must be nonnegative and ordered" }
            records[it.key] = it
        }

        fun find(key: K): R? {
            validateKey(key)
            return records[key]
        }

        fun delete(key: K): Boolean {
            validateKey(key)
            return records.remove(key) != null
        }

        fun rows(): List<Row> = records.values.map { Row(it.lastSeenUtcMs, row(it)) { records.remove(it.key) } }

        fun snapshot(): List<R> = Collections.unmodifiableList(records.values.toList())

        /** 次數多的在前，其次是最近發生的，再依存檔內容。 */
        fun ranked(): List<R> = Collections.unmodifiableList(
            records.values.sortedWith(compareBy({ -it.count }, { -it.lastSeenUtcMs }, row)),
        )
    }

    /** 整理時的一筆紀錄：最後時間與存檔內容；[remove] 從原區段移除。 */
    private class Row(val lastSeenUtcMs: Long, val text: String, val remove: () -> Unit) {
        val bytes = utf8Size(text)
    }
}

private const val KEY_LIMIT_ERROR = "analysis working key limit exceeded"

private fun utf8Size(text: String) = text.toByteArray().size

private fun Long.plusSaturated(delta: Long): Long = if (delta > Long.MAX_VALUE - this) Long.MAX_VALUE else this + delta

private fun validateControl(control: AnalysisControl) {
    require(control.consentVersion in 0..1 && (!control.enabled || control.consentVersion == 1)) {
        "invalid analysis consent metadata"
    }
    require(control.generation > 0L) { "analysis generation must be positive" }
    require(control.dropped >= 0L && control.pruned >= 0L && control.clockRollback >= 0L) {
        "analysis counters must be nonnegative"
    }
}

private fun validatePairKey(key: PairKey) {
    validateText(key.wrong)
    validateText(key.correct)
    require(key.wrong != key.correct) { "pair texts must differ" }
}

private fun validateObservationKey(key: ObservationKey) {
    require((key.codeSnapshot != null) != (key.unavailableReason != null)) {
        "observation requires exactly one code or unavailable reason"
    }
    key.codeSnapshot?.let(::validateText)
    require((key.reason.kind ?: key.kind) == key.kind) { "observation kind and reason are incompatible" }
}

private fun validateText(text: String) {
    require(analysisTextProblem(text) == null) {
        "analysis text must be safe nonblank Unicode within 64 code points"
    }
}
