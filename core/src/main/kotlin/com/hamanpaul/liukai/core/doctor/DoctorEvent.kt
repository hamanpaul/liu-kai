package com.hamanpaul.liukai.core.doctor

import com.hamanpaul.liukai.core.doctor.DoctorEventFailure.*
import kotlin.enums.enumEntries

data class DoctorBuildMetadata(val version: String, val sourceCommit: String)

enum class DoctorEventCode(val wireValue: Int) {
    CREATED(1),
    ACTIVATE_BEGIN(2),
    ACTIVATE_END(3),
    KEY_SINK_ADVICE(4),
    FOCUS(5),
    TEST_DOWN(6),
    KEY_DOWN(7),
    EDIT_REQUEST(8),
    EDIT_APPLIED(9),
    DEACTIVATE(10),
    EXTENDED_INTERFACE_QUERY(11),
    SHIFT_TEST_UP(12),
    SHIFT_UP(13),
    TOUCH(64),
    HEALTH(65),
}

// 以下列舉的序號就是磁碟格式的數值，不可調換順序。
enum class DoctorCallbackSource { NONE, DISPATCH, SLOT_FORWARD, KEY_ACTION }

enum class DoctorEventMode { NONE, LIU, ENGLISH }

enum class DoctorEventPhase { NONE, TOUCH, COMPOSITION, CANDIDATE, COMMIT, HEALTH, LIFECYCLE }

enum class DoctorResultCode { NONE, OK, REJECTED, UNAVAILABLE, FAILED }

enum class DoctorEventFailure {
    UNKNOWN_FIELD,
    INVALID_TYPE,
    INVALID_JSON,
    INVALID_VALUE,
    UNSUPPORTED_SCHEMA,
    INVALID_BUILD_METADATA,
    INVALID_ENUM,
    TORN_LINE,
    RESTRICTED_INPUT_EVENT,
    RESTRICTED_CORRELATION,
    RESTRICTED_COUNT_FIELD,
}

data class DoctorEventRecord(
    val producerId: Long,
    val sessionId: Long,
    val epoch: Long,
    val operationId: Long,
    val sequence: Long,
    val monotonicNs: Long,
    val wallUtcMs: Long,
    val timezoneOffsetMinutes: Int,
    val eventCode: DoctorEventCode,
    val callbackSource: DoctorCallbackSource,
    val scope: DoctorInputScope,
    val mode: DoctorEventMode,
    val phase: DoctorEventPhase,
    val focus: Boolean,
    val handled: Boolean,
    val resultCode: DoctorResultCode,
    val durationUs: Long,
    val gestureToken: Long? = null,
    val pointerCount: Int? = null,
    val pressed: Boolean? = null,
    val dropCount: Long? = null,
    val gapFromSequence: Long? = null,
    val platformResultCode: Int? = null,
)

sealed interface DoctorEventEncode {
    data class Accepted(val line: String) : DoctorEventEncode
    data class Rejected(val reason: DoctorEventFailure) : DoctorEventEncode
}

data class DoctorEventEnvelope(val build: DoctorBuildMetadata, val event: DoctorEventRecord)

data class DoctorJsonlDecode(
    val events: List<DoctorEventEnvelope>,
    val failure: DoctorEventFailure?,
    val failureLine: Int?,
)

object DoctorEventCodec {
    const val SCHEMA_VERSION = 1

    private val buildVersionPattern = Regex("[0-9A-Za-z][0-9A-Za-z.+_-]{0,127}")
    private val sourceCommitPattern = Regex("[0-9a-fA-F]{7,40}")
    @Volatile private var validBuild: DoctorBuildMetadata? = null
    private val requiredFields = setOf(
        "schemaVersion", "version", "sourceCommit", "producerId", "sessionId", "epoch", "operationId", "sequence",
        "monotonicNs", "wallUtcMs", "timezoneOffsetMinutes", "eventCode", "callbackSource", "scope", "mode", "phase",
        "focus", "handled", "resultCode", "durationUs",
    )
    private val allowedFields = requiredFields +
        setOf("gestureToken", "pointerCount", "pressed", "dropCount", "gapFromSequence", "platformResultCode")

    /** 非一般輸入欄只准記錄生命週期與健康事件，各自只能配這個階段。 */
    internal val restrictedPhases = mapOf(
        DoctorEventCode.CREATED to DoctorEventPhase.LIFECYCLE,
        DoctorEventCode.ACTIVATE_BEGIN to DoctorEventPhase.LIFECYCLE,
        DoctorEventCode.ACTIVATE_END to DoctorEventPhase.LIFECYCLE,
        DoctorEventCode.FOCUS to DoctorEventPhase.LIFECYCLE,
        DoctorEventCode.DEACTIVATE to DoctorEventPhase.LIFECYCLE,
        DoctorEventCode.HEALTH to DoctorEventPhase.HEALTH,
    )

    fun encodeLine(build: DoctorBuildMetadata, event: DoctorEventRecord): DoctorEventEncode {
        val failure = if (validBuild(build)) validateEvent(event) else INVALID_BUILD_METADATA
        if (failure != null) return DoctorEventEncode.Rejected(failure)
        val line = with(event) {
            val optional = listOf(
                "gestureToken" to gestureToken,
                "pointerCount" to pointerCount,
                "pressed" to pressed,
                "dropCount" to dropCount,
                "gapFromSequence" to gapFromSequence,
                "platformResultCode" to platformResultCode,
            ).filter { it.second != null }
            """{"schemaVersion":$SCHEMA_VERSION,"version":"${build.version}",""" +
                """"sourceCommit":"${build.sourceCommit}","producerId":$producerId,"sessionId":$sessionId,""" +
                """"epoch":$epoch,"operationId":$operationId,"sequence":$sequence,"monotonicNs":$monotonicNs,""" +
                """"wallUtcMs":$wallUtcMs,"timezoneOffsetMinutes":$timezoneOffsetMinutes,""" +
                """"eventCode":${eventCode.wireValue},"callbackSource":${callbackSource.ordinal},""" +
                """"scope":${scope.ordinal},"mode":${mode.ordinal},"phase":${phase.ordinal},"focus":$focus,""" +
                """"handled":$handled,"resultCode":${resultCode.ordinal},"durationUs":$durationUs""" +
                optional.joinToString("", postfix = "}") { (name, value) -> ",\"$name\":$value" }
        }
        return DoctorEventEncode.Accepted(line)
    }

    fun decodeJsonl(text: String): DoctorJsonlDecode {
        val events = mutableListOf<DoctorEventEnvelope>()
        var start = 0
        while (start < text.length) {
            val newline = text.indexOf('\n', start)
            val end = if (newline >= 0) newline else text.length
            val line = text.substring(start, end).removeSuffix("\r")
            start = end + 1
            try {
                events += decodeLine(line)
            } catch (failure: DoctorJsonParseFailure) {
                val torn = start >= text.length && !line.trimEnd().endsWith('}')
                val reason = if (torn) TORN_LINE else failure.reason
                return DoctorJsonlDecode(events, reason, events.size + 1)
            }
        }
        return DoctorJsonlDecode(events, null, null)
    }

    private fun decodeLine(text: String): DoctorEventEnvelope = with(DoctorJsonParser(text).parseObject()) {
        if (!allowedFields.containsAll(keys)) reject(UNKNOWN_FIELD)
        if (!keys.containsAll(requiredFields)) reject(INVALID_TYPE)
        if (int("schemaVersion") != SCHEMA_VERSION) reject(UNSUPPORTED_SCHEMA)
        val build = DoctorBuildMetadata(required("version"), required("sourceCommit"))
        if (!validBuild(build)) reject(INVALID_BUILD_METADATA)
        val event = DoctorEventRecord(
            required("producerId"),
            required("sessionId"),
            required("epoch"),
            required("operationId"),
            required("sequence"),
            required("monotonicNs"),
            required("wallUtcMs"),
            int("timezoneOffsetMinutes"),
            int("eventCode").let { code -> DoctorEventCode.entries.find { it.wireValue == code } }
                ?: reject(INVALID_ENUM),
            ordinal("callbackSource"),
            ordinal("scope"),
            ordinal("mode"),
            ordinal("phase"),
            required("focus"),
            required("handled"),
            ordinal("resultCode"),
            required("durationUs"),
            optional("gestureToken"),
            optional<Long>("pointerCount")?.let(::narrow),
            optional("pressed"),
            optional("dropCount"),
            optional("gapFromSequence"),
            optional<Long>("platformResultCode")?.let(::narrow),
        )
        validateEvent(event)?.let(::reject)
        DoctorEventEnvelope(build, event)
    }

    private fun validateEvent(event: DoctorEventRecord): DoctorEventFailure? = with(event) {
        val restricted = scope != DoctorInputScope.ORDINARY
        val touchFields = listOfNotNull(gestureToken, pointerCount, pressed).size
        val nonNegative = listOfNotNull(epoch, operationId, sequence, monotonicNs, wallUtcMs, durationUs,
            gestureToken, pointerCount?.toLong(), dropCount, gapFromSequence)
        when {
            restricted && (callbackSource != DoctorCallbackSource.NONE || phase != restrictedPhases[eventCode] ||
                touchFields != 0) -> RESTRICTED_INPUT_EVENT
            restricted && operationId != 0L -> RESTRICTED_CORRELATION
            restricted && (dropCount != null || gapFromSequence != null) -> RESTRICTED_COUNT_FIELD
            minOf(producerId, sessionId) <= 0L || timezoneOffsetMinutes !in -12 * 60..14 * 60 ||
                nonNegative.any { it < 0L } -> INVALID_VALUE
            touchFields != if (eventCode == DoctorEventCode.TOUCH) 3 else 0 -> INVALID_TYPE
            else -> null
        }
    }

    /** 同一個程序裡的事件都來自同一個版本；通過過一次就不必每筆再比對。 */
    internal fun validBuild(build: DoctorBuildMetadata): Boolean {
        if (build == validBuild) return true
        val valid = build.version.matches(buildVersionPattern) && build.sourceCommit.matches(sourceCommitPattern)
        if (valid) validBuild = build
        return valid
    }
}

/** 只接受單層物件；值只有 String、Long 與 Boolean。 */
internal class DoctorJsonParser(private val input: String) {
    private var offset = 0

    fun parseObject(): Map<String, Any> {
        val result = linkedMapOf<String, Any>()
        expect('{')
        if (!take('}')) {
            do {
                val key = parseString()
                expect(':')
                if (result.put(key, parseValue()) != null) reject()
            } while (take(','))
            expect('}')
        }
        skipWhitespace()
        if (offset != input.length) reject()
        return result
    }

    private fun parseValue(): Any {
        skipWhitespace()
        val start = offset
        if (input.getOrNull(start) == '"') return parseString()
        while (offset < input.length && input[offset] !in ",}" && !input[offset].isWhitespace()) offset += 1
        val text = input.substring(start, offset)
        val digits = text.removePrefix("-")
        val first = digits.firstOrNull() ?: input.getOrNull(offset)
        return when {
            text == "true" || text == "false" -> text.toBoolean()
            first == null || input[start] in "tf" -> reject()
            // toLongOrNull 會接受 JSON 不允許的正號與前導零，先擋掉。
            digits == "0" || first in '1'..'9' -> text.toLongOrNull() ?: reject(INVALID_TYPE)
            else -> reject(INVALID_TYPE)
        }
    }

    private fun parseString(): String {
        expect('"')
        val value = StringBuilder()
        while (true) {
            val char = next()
            when {
                char == '"' -> return value.toString()
                char == '\\' -> value.append(escaped())
                char < ' ' -> reject()
                else -> value.append(char)
            }
        }
    }

    private fun escaped(): Char =
        when (val code = next()) {
            '"', '\\', '/' -> code
            'b' -> '\b'
            'f' -> '\u000C'
            'n' -> '\n'
            'r' -> '\r'
            't' -> '\t'
            'u' -> (1..4).fold(0) { value, _ -> value * 16 + (next().digitToIntOrNull(16) ?: reject()) }.toChar()
            else -> reject()
        }

    private fun next(): Char {
        if (offset >= input.length) reject()
        return input[offset++]
    }

    private fun expect(expected: Char) {
        if (!take(expected)) reject()
    }

    private fun take(expected: Char): Boolean {
        skipWhitespace()
        val found = input.getOrNull(offset) == expected
        if (found) offset += 1
        return found
    }

    private fun skipWhitespace() {
        while (offset < input.length && input[offset].isWhitespace()) offset += 1
    }
}

internal class DoctorJsonParseFailure(val reason: DoctorEventFailure) : RuntimeException()

private inline fun reject(reason: DoctorEventFailure = INVALID_JSON): Nothing =
    throw DoctorJsonParseFailure(reason)

private inline fun <reified T> Map<String, Any>.required(name: String): T =
    get(name) as? T ?: reject(INVALID_TYPE)

private inline fun <reified T> Map<String, Any>.optional(name: String): T? =
    if (name in this) required<T>(name) else null

private fun Map<String, Any>.int(name: String): Int = narrow(required(name))

private inline fun <reified E : Enum<E>> Map<String, Any>.ordinal(name: String): E =
    enumEntries<E>().getOrNull(int(name)) ?: reject(INVALID_ENUM)

private fun narrow(value: Long): Int {
    if (value != value.toInt().toLong()) reject(INVALID_TYPE)
    return value.toInt()
}
