package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import java.util.Collections

internal const val ANALYSIS_MAX_KEYS = 2048
internal const val ANALYSIS_MAX_WORKING_KEYS = ANALYSIS_MAX_KEYS + 16
internal const val ANALYSIS_MAX_BYTES = 1024 * 1024
private const val ANALYSIS_TTL_MS = 30L * 24L * 60L * 60L * 1000L

enum class PairCategory { UNKNOWN, TYPO, CANDIDATE_SELECTION, MISSED_INPUT }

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

enum class ObservationKind { REJECTED, NO_MATCH }

enum class ObservationReason {
    UNKNOWN, SHIFT_UPPERCASE, UNEXPECTED_CANDIDATE_KEY, INVALID_CODE_KEY,
    MAX_CODE_LENGTH, INVALID_CANDIDATE_DIGIT, INVALID_ZHUYIN_KEY,
    NO_MATCH_AT_CONFIRMATION, ZHUYIN_NO_MATCH,
}

enum class CodeKind { LIU, WILDCARD, HOMOPHONE, ZHUYIN }

enum class CodeUnavailableReason { EMPTY, TOO_LONG, INVALID_TEXT }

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
    private var control = initial.control
    private val pairs = Section(AnalysisCodec::pairRow, ::validatePairKey)
    private val observations = Section(AnalysisCodec::observationRow, ::validateObservationKey)

    init {
        require(initial.pairs.size.toLong() + initial.observations.size <= ANALYSIS_MAX_WORKING_KEYS) {
            KEY_LIMIT_ERROR
        }
        validateControl(control)
        pairs.load(initial.pairs)
        observations.load(initial.observations)
    }

    fun confirmPair(key: PairKey, eventUtcMs: Long) {
        val old = pairs.find(key)
        val lastSeen = accept(old, eventUtcMs)
        pairs.records[key] = old?.copy(count = old.count.plusSaturated(1L), lastSeenUtcMs = lastSeen)
            ?: ConfirmedPair(key, PairCategory.UNKNOWN, 1L, lastSeen, lastSeen)
    }

    fun observe(key: ObservationKey, eventUtcMs: Long) {
        val old = observations.find(key)
        val lastSeen = accept(old, eventUtcMs)
        observations.records[key] = old?.copy(count = old.count.plusSaturated(1L), lastSeenUtcMs = lastSeen)
            ?: EngineObservation(key, 1L, lastSeen, lastSeen)
    }

    /** 檢查事件時間與新 key 的容量並記下時鐘倒退；回傳這筆紀錄新的最後時間（不倒退）。 */
    private fun accept(old: AnalysisRecord<*>?, eventUtcMs: Long): Long {
        require(eventUtcMs >= 0L) { "event time must be nonnegative" }
        if (old == null) {
            check(pairs.records.size + observations.records.size < ANALYSIS_MAX_WORKING_KEYS) { KEY_LIMIT_ERROR }
            return eventUtcMs
        }
        if (eventUtcMs < old.lastSeenUtcMs) {
            control = control.copy(clockRollback = control.clockRollback.plusSaturated(1L))
        }
        return maxOf(old.lastSeenUtcMs, eventUtcMs)
    }

    fun editCategory(key: PairKey, category: PairCategory): Boolean {
        val old = pairs.find(key) ?: return false
        pairs.records[key] = old.copy(category = category)
        return true
    }

    /** 每批與人工命令保存前呼叫；只準備 RAM 快照，不代表任何 I/O 已保存。 */
    fun boundedSnapshot(nowUtcMs: Long): AnalysisSnapshot {
        require(nowUtcMs >= 0L) { "maintenance time must be nonnegative" }
        val pairRows = pairs.rows()
        val observationRows = observations.rows()
        val rows = pairRows + observationRows
        var remainingKeys = rows.size
        var bodyBytes = rows.sumOf { it.bytes.toLong() }
        for (row in rows.sortedWith(compareBy({ it.record.lastSeenUtcMs }, { it.text }))) {
            // 兩個時間都不是負數；時鐘倒退時差值為負，視為剛發生
            if (nowUtcMs - row.record.lastSeenUtcMs < ANALYSIS_TTL_MS && remainingKeys <= ANALYSIS_MAX_KEYS &&
                bodyBytes + utf8Size(AnalysisCodec.header(control)) <= ANALYSIS_MAX_BYTES
            ) {
                break
            }
            row.prune()
            remainingKeys--
            bodyBytes -= row.bytes
            control = control.copy(pruned = control.pruned.plusSaturated(1L))
        }
        return AnalysisSnapshot(ranked(pairRows), ranked(observationRows), control)
    }

    private fun <R : AnalysisRecord<*>> ranked(rows: List<Row<R>>): List<R> = Collections.unmodifiableList(
        rows.filter { it.kept }
            .sortedWith(compareBy({ -it.record.count }, { -it.record.lastSeenUtcMs }, { it.text }))
            .map { it.record },
    )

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

    /** 一種紀錄：存檔列的格式、key 的檢查，與依加入順序保存的內容。 */
    private class Section<K, R : AnalysisRecord<K>>(val row: (R) -> String, val validateKey: (K) -> Unit) {
        val records = LinkedHashMap<K, R>()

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

        fun rows(): List<Row<R>> = records.values.map { Row(it, row(it)) { records.remove(it.key) } }

        fun snapshot(): List<R> = Collections.unmodifiableList(records.values.toList())
    }

    /** 整理時的一筆紀錄與它的存檔內容；[remove] 從原區段移除。 */
    private class Row<out R : AnalysisRecord<*>>(val record: R, val text: String, private val remove: () -> Unit) {
        val bytes = utf8Size(text)
        var kept = true
            private set

        fun prune() {
            kept = false
            remove()
        }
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
    val noMatchReason = key.reason == ObservationReason.NO_MATCH_AT_CONFIRMATION ||
        key.reason == ObservationReason.ZHUYIN_NO_MATCH
    require(key.reason == ObservationReason.UNKNOWN || noMatchReason == (key.kind == ObservationKind.NO_MATCH)) {
        "observation kind and reason are incompatible"
    }
}

private fun validateText(text: String) {
    require(analysisTextProblem(text) == null) {
        "analysis text must be safe nonblank Unicode within 64 code points"
    }
}
