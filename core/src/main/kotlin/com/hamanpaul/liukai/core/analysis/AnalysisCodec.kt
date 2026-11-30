package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import java.nio.ByteBuffer
import java.nio.charset.CharacterCodingException
import java.nio.charset.CodingErrorAction

object AnalysisCodec {
    private const val HEADER = "LIUKAI_ANALYSIS\t1"
    private val decimal = Regex("0|[1-9][0-9]*")

    fun encode(snapshot: AnalysisSnapshot): ByteArray {
        require(snapshot.pairs.size.toLong() + snapshot.observations.size.toLong() <= ANALYSIS_MAX_KEYS) {
            "analysis key limit exceeded"
        }
        val captured = AnalysisRecords(snapshot).snapshot()
        val text = buildString {
            append(header(captured.control))
            // Validated unique keys precede metadata, and TAB sorts before every allowed text unit.
            // Sort each section's serialized rows so field layout and canonical order share one definition.
            captured.pairs.map(::pairRow).sorted().forEach { append(it) }
            captured.observations.map(::observationRow).sorted().forEach { append(it) }
        }
        val bytes = text.toByteArray(Charsets.UTF_8)
        require(bytes.size <= ANALYSIS_MAX_BYTES) { "analysis byte limit exceeded" }
        return bytes
    }

    internal fun header(control: AnalysisControl): String = with(control) {
        HEADER + "\n" + listOf("CONTROL", if (enabled) "1" else "0", consentVersion.toString(), generation.toString(),
            dropped.toString(), pruned.toString(), clockRollback.toString()).joinToString("\t", postfix = "\n")
    }

    internal fun pairRow(pair: ConfirmedPair): String = with(pair) {
        listOf("PAIR", key.wrong, key.correct, category.name, count.toString(), firstSeenUtcMs.toString(),
            lastSeenUtcMs.toString()).joinToString("\t", postfix = "\n")
    }

    internal fun observationRow(observation: EngineObservation): String = with(observation) {
        listOf("OBS", key.kind.name, key.reason.name, key.codeKind.name, key.language.name, key.codeSnapshot.orEmpty(),
            key.unavailableReason?.name.orEmpty(), count.toString(), firstSeenUtcMs.toString(), lastSeenUtcMs.toString())
            .joinToString("\t", postfix = "\n")
    }

    fun decode(bytes: ByteArray): AnalysisSnapshot {
        require(bytes.isNotEmpty() && bytes.size <= ANALYSIS_MAX_BYTES) { "invalid analysis byte count" }
        val text = try {
            Charsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(bytes)).toString()
        } catch (_: CharacterCodingException) {
            throw IllegalArgumentException("invalid analysis UTF-8")
        }
        require(text.endsWith('\n') && '\r' !in text) { "invalid analysis line ending" }
        val rows = text.dropLast(1).split('\n', limit = ANALYSIS_MAX_KEYS + 3)
        require(rows.size in 2..ANALYSIS_MAX_KEYS + 2) { "invalid analysis row count" }
        require(rows[0] == HEADER) { "invalid analysis header" }
        val controlFields = rows[1].split('\t', limit = 8)
        require(controlFields.size == 7 && controlFields[0] == "CONTROL") { "invalid analysis control row" }
        val enabled = when (controlFields[1]) {
            "0" -> false
            "1" -> true
            else -> throw IllegalArgumentException("invalid analysis boolean")
        }
        val consentVersion = number(controlFields[2])
        require(consentVersion <= 1L) { "invalid analysis consent metadata" }
        val control = AnalysisControl(enabled, consentVersion.toInt(), number(controlFields[3]),
            number(controlFields[4]), number(controlFields[5]), number(controlFields[6]))
        val pairs = ArrayList<ConfirmedPair>()
        val observations = ArrayList<EngineObservation>()
        rows.drop(2).forEach { row ->
            val fields = row.split('\t', limit = 11)
            when (fields[0]) {
                "PAIR" -> {
                    require(fields.size == 7) { "invalid analysis pair row" }
                    pairs.add(ConfirmedPair(PairKey(fields[1], fields[2]), enumValue(PairCategory.entries, fields[3]),
                        number(fields[4]), number(fields[5]), number(fields[6])))
                }
                "OBS" -> {
                    require(fields.size == 10) { "invalid analysis observation row" }
                    val key = ObservationKey(enumValue(ObservationKind.entries, fields[1]),
                        enumValue(ObservationReason.entries, fields[2]), enumValue(CodeKind.entries, fields[3]),
                        enumValue(Language.entries, fields[4]), fields[5].ifEmpty { null },
                        fields[6].takeIf { it.isNotEmpty() }?.let { enumValue(CodeUnavailableReason.entries, it) })
                    observations.add(EngineObservation(key, number(fields[7]), number(fields[8]), number(fields[9])))
                }
                else -> throw IllegalArgumentException("invalid analysis row tag")
            }
        }
        return AnalysisRecords(AnalysisSnapshot(pairs, observations, control)).snapshot()
    }

    private fun number(value: String): Long {
        require(decimal.matches(value)) { "invalid analysis number" }
        return value.toLongOrNull() ?: throw IllegalArgumentException("invalid analysis number")
    }

    private fun <T : Enum<T>> enumValue(values: List<T>, value: String): T =
        values.firstOrNull { it.name == value } ?: throw IllegalArgumentException("invalid analysis enum")
}
