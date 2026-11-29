package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import java.util.Collections

internal const val ANALYSIS_MAX_KEYS = 2048
internal const val ANALYSIS_MAX_WORKING_KEYS = ANALYSIS_MAX_KEYS + 16
internal const val ANALYSIS_MAX_BYTES = 1024 * 1024
private const val ANALYSIS_TTL_MS = 30L * 24L * 60L * 60L * 1000L

enum class PairCategory { UNKNOWN, TYPO, CANDIDATE_SELECTION, MISSED_INPUT }

data class PairKey(val wrong: String, val correct: String)

data class ConfirmedPair(
    val key: PairKey,
    val category: PairCategory,
    val count: Long,
    val firstSeenUtcMs: Long,
    val lastSeenUtcMs: Long,
)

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
    val key: ObservationKey,
    val count: Long,
    val firstSeenUtcMs: Long,
    val lastSeenUtcMs: Long,
)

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
    private val pairs = LinkedHashMap<PairKey, ConfirmedPair>()
    private val observations = LinkedHashMap<ObservationKey, EngineObservation>()
    private var control = initial.control

    init {
        require(initial.pairs.size.toLong() + initial.observations.size.toLong() <= ANALYSIS_MAX_WORKING_KEYS) {
            "analysis working key limit exceeded"
        }
        validateControl(control)
        val capturedPairs = initial.pairs.toList()
        val capturedObservations = initial.observations.toList()
        val pairKeys = HashSet<PairKey>()
        val observationKeys = HashSet<ObservationKey>()
        capturedPairs.forEach {
            validatePairKey(it.key)
            validateRecord(it.count, it.firstSeenUtcMs, it.lastSeenUtcMs)
            require(pairKeys.add(it.key)) { "duplicate pair key" }
        }
        capturedObservations.forEach {
            validateObservationKey(it.key)
            validateRecord(it.count, it.firstSeenUtcMs, it.lastSeenUtcMs)
            require(observationKeys.add(it.key)) { "duplicate observation key" }
        }
        capturedPairs.forEach { pairs[it.key] = it }
        capturedObservations.forEach { observations[it.key] = it }
    }

    fun confirmPair(key: PairKey, eventUtcMs: Long) {
        validatePairKey(key)
        require(eventUtcMs >= 0L) { "event time must be nonnegative" }
        val previous = pairs[key]
        pairs[key] = if (previous == null) {
            checkNewKeyCapacity()
            ConfirmedPair(key, PairCategory.UNKNOWN, 1L, eventUtcMs, eventUtcMs)
        } else {
            if (eventUtcMs < previous.lastSeenUtcMs) control = control.copy(clockRollback = increment(control.clockRollback))
            previous.copy(count = increment(previous.count), lastSeenUtcMs = maxOf(previous.lastSeenUtcMs, eventUtcMs))
        }
    }

    fun editCategory(key: PairKey, category: PairCategory): Boolean {
        validatePairKey(key)
        val previous = pairs[key] ?: return false
        pairs[key] = previous.copy(category = category)
        return true
    }

    fun observe(key: ObservationKey, eventUtcMs: Long) {
        validateObservationKey(key)
        require(eventUtcMs >= 0L) { "event time must be nonnegative" }
        val previous = observations[key]
        observations[key] = if (previous == null) {
            checkNewKeyCapacity()
            EngineObservation(key, 1L, eventUtcMs, eventUtcMs)
        } else {
            if (eventUtcMs < previous.lastSeenUtcMs) control = control.copy(clockRollback = increment(control.clockRollback))
            previous.copy(count = increment(previous.count), lastSeenUtcMs = maxOf(previous.lastSeenUtcMs, eventUtcMs))
        }
    }

    /** 每批與人工命令保存前呼叫；只準備 RAM 快照，不代表任何 I/O 已保存。 */
    fun boundedSnapshot(nowUtcMs: Long): AnalysisSnapshot {
        require(nowUtcMs >= 0L) { "maintenance time must be nonnegative" }
        val pairRows = pairs.values.map { SizedRow.PairRow(it) }
        val observationRows = observations.values.map { SizedRow.ObservationRow(it) }
        val rows = ArrayList<SizedRow>(pairRows.size + observationRows.size).apply {
            addAll(pairRows)
            addAll(observationRows)
        }
        var remainingKeys = rows.size
        var bodyBytes = rows.sumOf { it.bytes.toLong() }
        var headerBytes = AnalysisCodec.header(control).toByteArray(Charsets.UTF_8).size
        val victims = rows.sortedWith(compareBy<SizedRow>({ it.lastSeenUtcMs }, { it.text }))
        for (row in victims) {
            val age = if (nowUtcMs >= row.lastSeenUtcMs) nowUtcMs - row.lastSeenUtcMs else 0L
            if (age < ANALYSIS_TTL_MS && remainingKeys <= ANALYSIS_MAX_KEYS && bodyBytes + headerBytes <= ANALYSIS_MAX_BYTES) break
            when (row) {
                is SizedRow.PairRow -> pairs.remove(row.pair.key)
                is SizedRow.ObservationRow -> observations.remove(row.observation.key)
            }
            remainingKeys--
            bodyBytes -= row.bytes
            control = control.copy(pruned = increment(control.pruned))
            headerBytes = AnalysisCodec.header(control).toByteArray(Charsets.UTF_8).size
        }
        val rankOrder = compareByDescending<SizedRow> { it.count }.thenByDescending { it.lastSeenUtcMs }.thenBy { it.text }
        return AnalysisSnapshot(
            Collections.unmodifiableList(pairRows.filter { pairs.containsKey(it.pair.key) }.sortedWith(rankOrder).map { it.pair }),
            Collections.unmodifiableList(observationRows.filter { observations.containsKey(it.observation.key) }.sortedWith(rankOrder).map { it.observation }),
            control,
        )
    }

    fun noteDropped(count: Long = 1L) {
        require(count >= 0L) { "dropped count must be nonnegative" }
        if (count == 0L) return
        control = control.copy(dropped = addSaturated(control.dropped, count))
    }

    fun deletePair(key: PairKey): Boolean {
        validatePairKey(key)
        return pairs.remove(key) != null
    }

    fun deleteObservation(key: ObservationKey): Boolean {
        validateObservationKey(key)
        return observations.remove(key) != null
    }

    fun clearAndDisable(): ClearResult {
        val atGenerationLimit = control.generation == Long.MAX_VALUE
        val generation = if (atGenerationLimit) Long.MAX_VALUE else control.generation + 1L
        pairs.clear()
        observations.clear()
        control = AnalysisControl(generation = generation)
        return if (atGenerationLimit) ClearResult.CLEARED_AT_GENERATION_LIMIT else ClearResult.CLEARED
    }

    fun snapshot(): AnalysisSnapshot = AnalysisSnapshot(
        pairs = Collections.unmodifiableList(pairs.values.toList()),
        observations = Collections.unmodifiableList(observations.values.toList()),
        control = control,
    )

    private fun increment(value: Long): Long = addSaturated(value, 1L)

    private fun addSaturated(value: Long, delta: Long): Long = if (delta > Long.MAX_VALUE - value) Long.MAX_VALUE else value + delta

    private fun checkNewKeyCapacity() {
        check(pairs.size.toLong() + observations.size.toLong() < ANALYSIS_MAX_WORKING_KEYS) {
            "analysis working key limit exceeded"
        }
    }

    private sealed class SizedRow(val text: String, val count: Long, val lastSeenUtcMs: Long) {
        val bytes: Int = text.toByteArray(Charsets.UTF_8).size

        class PairRow(val pair: ConfirmedPair) : SizedRow(AnalysisCodec.pairRow(pair), pair.count, pair.lastSeenUtcMs)

        class ObservationRow(val observation: EngineObservation) :
            SizedRow(AnalysisCodec.observationRow(observation), observation.count, observation.lastSeenUtcMs)
    }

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
        val compatible = when (key.reason) {
            ObservationReason.UNKNOWN -> true
            ObservationReason.NO_MATCH_AT_CONFIRMATION, ObservationReason.ZHUYIN_NO_MATCH -> key.kind == ObservationKind.NO_MATCH
            ObservationReason.SHIFT_UPPERCASE, ObservationReason.UNEXPECTED_CANDIDATE_KEY,
            ObservationReason.INVALID_CODE_KEY, ObservationReason.MAX_CODE_LENGTH,
            ObservationReason.INVALID_CANDIDATE_DIGIT, ObservationReason.INVALID_ZHUYIN_KEY -> key.kind == ObservationKind.REJECTED
        }
        require(compatible) { "observation kind and reason are incompatible" }
    }

    private fun validateRecord(count: Long, firstSeenUtcMs: Long, lastSeenUtcMs: Long) {
        require(count > 0L) { "record count must be positive" }
        require(firstSeenUtcMs >= 0L && lastSeenUtcMs >= firstSeenUtcMs) {
            "record times must be nonnegative and ordered"
        }
    }

    private fun validateText(text: String) {
        require(analysisTextProblem(text) == null) {
            "analysis text must be safe nonblank Unicode within 64 code points"
        }
    }
}
