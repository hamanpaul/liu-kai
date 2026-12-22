package com.hamanpaul.liukai.core.analysis

import java.nio.ByteBuffer
import java.nio.charset.CharacterCodingException

object AnalysisCodec {
    private const val HEADER = "LIUKAI_ANALYSIS\t1"

    fun encode(snapshot: AnalysisSnapshot): ByteArray {
        require(snapshot.pairs.size.toLong() + snapshot.observations.size <= ANALYSIS_MAX_KEYS) {
            "analysis key limit exceeded"
        }
        val captured = AnalysisRecords(snapshot).snapshot()
        // Validated unique keys precede metadata, and TAB sorts before every allowed text unit.
        // Sort each section's serialized rows so field layout and canonical order share one definition.
        val rows = captured.pairs.map(::pairRow).sorted() + captured.observations.map(::observationRow).sorted()
        val bytes = rows.joinToString("", header(captured.control)).toByteArray()
        require(bytes.size <= ANALYSIS_MAX_BYTES) { "analysis byte limit exceeded" }
        return bytes
    }

    /** 沒有值的欄位寫成空字串；列舉寫名稱。 */
    private fun row(vararg fields: Any?): String =
        fields.joinToString("\t", postfix = "\n") { it?.toString().orEmpty() }

    internal fun header(control: AnalysisControl): String = with(control) {
        HEADER + "\n" +
            row("CONTROL", if (enabled) 1 else 0, consentVersion, generation, dropped, pruned, clockRollback)
    }

    internal fun pairRow(pair: ConfirmedPair): String = with(pair) {
        row("PAIR", key.wrong, key.correct, category, count, firstSeenUtcMs, lastSeenUtcMs)
    }

    internal fun observationRow(observation: EngineObservation): String = with(observation) {
        with(key) {
            row(
                "OBS", kind, reason, codeKind, language, codeSnapshot, unavailableReason,
                count, firstSeenUtcMs, lastSeenUtcMs,
            )
        }
    }

    fun decode(bytes: ByteArray): AnalysisSnapshot {
        require(bytes.isNotEmpty() && bytes.size <= ANALYSIS_MAX_BYTES) { "invalid analysis byte count" }
        val text = try {
            Charsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(bytes)).toString()
        } catch (_: CharacterCodingException) {
            throw IllegalArgumentException("invalid analysis UTF-8")
        }
        require(text.endsWith('\n') && '\r' !in text) { "invalid analysis line ending" }
        val rows = text.dropLast(1).split('\n', limit = ANALYSIS_MAX_KEYS + 3)
        require(rows.size in 2..ANALYSIS_MAX_KEYS + 2) { "invalid analysis row count" }
        require(rows[0] == HEADER) { "invalid analysis header" }
        val control = Fields(rows[1]).run {
            require(tag == "CONTROL") { "invalid analysis control row" }
            val enabled = number()
            val consentVersion = number()
            require(enabled <= 1L && consentVersion <= 1L) { "invalid analysis consent metadata" }
            AnalysisControl(enabled == 1L, consentVersion.toInt(), number(), number(), number(), number())
                .also { end() }
        }
        val pairs = ArrayList<ConfirmedPair>()
        val observations = ArrayList<EngineObservation>()
        rows.drop(2).forEach { row ->
            with(Fields(row)) {
                when (tag) {
                    "PAIR" -> pairs += ConfirmedPair(PairKey(text(), text()), enum(), number(), number(), number())
                    "OBS" -> {
                        val key = ObservationKey(
                            enum(), enum(), enum(), enum(), text().ifEmpty { null },
                            text().ifEmpty { null }?.let { enum<CodeUnavailableReason>(it) },
                        )
                        observations += EngineObservation(key, number(), number(), number())
                    }
                    else -> throw IllegalArgumentException("invalid analysis row tag")
                }
                end()
            }
        }
        return AnalysisRecords(AnalysisSnapshot(pairs, observations, control)).snapshot()
    }

    /** 依序讀一列的欄位；欄數不符或格式不對時拒絕，錯誤訊息不含內容。 */
    private class Fields(row: String) {
        private val values = row.split('\t', limit = 11).iterator()
        val tag = text()

        fun text(): String {
            require(values.hasNext()) { "invalid analysis field count" }
            return values.next()
        }

        fun end() = require(!values.hasNext()) { "invalid analysis field count" }

        /** 只接受標準寫法的非負整數（沒有正負號或前導 0）。 */
        fun number(): Long {
            val value = text()
            val number = value.toLongOrNull()
            require(number != null && number >= 0L && number.toString() == value) { "invalid analysis number" }
            return number
        }

        inline fun <reified T : Enum<T>> enum(name: String = text()): T =
            requireNotNull(enumValues<T>().firstOrNull { it.name == name }) { "invalid analysis enum" }
    }
}
