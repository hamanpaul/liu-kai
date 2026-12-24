package com.hamanpaul.liukai.core.doctor

import java.io.ByteArrayOutputStream

/** 一行記錄在 [DoctorLines.bytes] 的位置（含換行），以及保留與匯出用來篩選的欄位。 */
internal class DoctorLine(
    val start: Int,
    val end: Int,
    val epoch: Long,
    val wallUtcMs: Long,
    val operationId: Long,
)

/**
 * 一段 JSONL 中第一個壞行之前的所有記錄。
 * [bytes] 一律是編碼器的標準寫法，保留的行可以直接複製位元組，不必解碼再編回同樣的內容。
 */
internal class DoctorLines private constructor(
    val bytes: ByteArray,
    val lines: List<DoctorLine>,
    val failure: DoctorEventFailure? = null,
    /** 解碼失敗或結尾缺換行；這種段不能再接續寫入。 */
    val damaged: Boolean = false,
) {
    fun event(line: DoctorLine): DoctorEventRecord =
        DoctorEventCodec.decodeJsonl(String(bytes, line.start, line.end - line.start)).events.single().event

    fun copy(lines: List<DoctorLine>): ByteArray {
        val output = ByteArrayOutputStream(bytes.size)
        for (line in lines) output.write(bytes, line.start, line.end - line.start)
        return output.toByteArray()
    }

    companion object {
        /** 壞編碼以 I/O 失敗丟出，不可換成替代字元後繼續。 */
        fun read(raw: ByteArray): DoctorLines {
            DoctorLineScanner(raw).scan()?.let { return DoctorLines(raw, it) }
            // 不是標準寫法的行可能仍然合法，也可能是壞資料；由解碼器決定，再編回標準寫法。
            val text = raw.decodeToString(throwOnInvalidSequence = true)
            val decoded = DoctorEventCodec.decodeJsonl(text)
            val canonical = ByteArrayOutputStream(raw.size)
            val lines = decoded.events.map { (build, event) ->
                val start = canonical.size()
                val encoded = DoctorEventCodec.encodeLine(build, event) as DoctorEventEncode.Accepted
                canonical.write("${encoded.line}\n".toByteArray())
                DoctorLine(start, canonical.size(), event.epoch, event.wallUtcMs, event.operationId)
            }
            val damaged = decoded.failure != null || !text.endsWith('\n')
            return DoctorLines(canonical.toByteArray(), lines, decoded.failure, damaged)
        }
    }
}

/**
 * 只接受與 [DoctorEventCodec.encodeLine] 逐位元組相同的行，不建立字串或事件物件。
 * 寧可拒絕也不可誤收：拒絕只是改走較慢的解碼器。
 */
private class DoctorLineScanner(private val bytes: ByteArray) {
    private var at = 0
    private var value = 0L
    private val values = LongArray(FIELDS.size)
    private var build: ByteArray? = null

    /** 有任何一行不是標準寫法時為 null。 */
    fun scan(): List<DoctorLine>? {
        val lines = ArrayList<DoctorLine>(bytes.size / TYPICAL_LINE_BYTES + 1)
        while (at < bytes.size) {
            val start = at
            if (!line()) return null
            lines += DoctorLine(start, at, values[EPOCH], values[WALL], values[OPERATION])
        }
        return lines
    }

    private fun line(): Boolean {
        if (!build()) return false
        var present = 0
        for (index in FIELDS.indices) {
            val field = FIELDS[index]
            value = 0L
            if (take(field.prefix)) {
                if (!(if (field.flag) flag() else number(field))) return false
                present = present or (1 shl index)
            } else if (index < REQUIRED) {
                return false
            }
            values[index] = value
        }
        return take(LINE_END) && valid(present shr REQUIRED)
    }

    /** 欄位彼此的限制與 [DoctorEventCodec] 的驗證相同；[optional] 依序是各選填欄位是否存在。 */
    private fun valid(optional: Int): Boolean {
        val phase = RESTRICTED_PHASES[values[EVENT].toInt()]
        val touch = if (values[EVENT] == TOUCH) TOUCH_FIELDS else 0
        if (phase == UNKNOWN_EVENT || optional and TOUCH_FIELDS != touch) return false
        return values[SCOPE] == ORDINARY ||
            values[PHASE] == phase && values[SOURCE] + values[OPERATION] == 0L && optional and COUNT_FIELDS == 0
    }

    /** 同一版本的每一行開頭都相同，驗證過一次就只比對位元組。 */
    private fun build(): Boolean {
        if (build?.let(::take) == true) return true
        val start = at
        if (!take(LINE_START)) return false
        val version = text()
        if (!take(SOURCE_COMMIT)) return false
        val valid = DoctorEventCodec.validBuild(DoctorBuildMetadata(version, text())) && take(QUOTE)
        if (valid) build = bytes.copyOfRange(start, at)
        return valid
    }

    private fun text(): String {
        val start = at
        while (at < bytes.size && bytes[at] != QUOTE[0]) at += 1
        return String(bytes, start, at - start)
    }

    private fun flag(): Boolean {
        if (!take(TRUE)) return take(FALSE)
        value = 1L
        return true
    }

    private fun number(field: Field): Boolean {
        val negative = field.min < 0L && peek() == '-'.code
        if (negative) at += 1
        val start = at
        while (true) {
            val digit = peek() - '0'.code
            if (digit !in 0..9) break
            value = value * 10 + digit
            at += 1
        }
        // 十九位數溢位時一定變成負數；更長的不用看數值。
        val canonical = when (at - start) {
            1 -> !negative || value != 0L
            in 2..19 -> bytes[start] != '0'.code.toByte() && value > 0L
            else -> false
        }
        if (negative) value = -value
        return canonical && value >= field.min && value <= field.max
    }

    private fun peek(): Int = if (at < bytes.size) bytes[at].toInt() else -1

    private fun take(expected: ByteArray): Boolean {
        if (expected.size > bytes.size - at) return false
        for (index in expected.indices) if (bytes[at + index] != expected[index]) return false
        at += expected.size
        return true
    }

    private class Field(
        name: String,
        val max: Long = Long.MAX_VALUE,
        val min: Long = 0L,
        val flag: Boolean = false,
    ) {
        val prefix = ",\"$name\":".toByteArray()
    }

    private companion object {
        const val TYPICAL_LINE_BYTES = 400
        val LINE_START = "{\"schemaVersion\":${DoctorEventCodec.SCHEMA_VERSION},\"version\":\"".toByteArray()
        val SOURCE_COMMIT = "\",\"sourceCommit\":\"".toByteArray()
        val QUOTE = "\"".toByteArray()
        val LINE_END = "}\n".toByteArray()
        val TRUE = "true".toByteArray()
        val FALSE = "false".toByteArray()

        /** 依編碼器的輸出順序；最後六個是選填欄位。 */
        val FIELDS = arrayOf(
            Field("producerId", min = 1L), Field("sessionId", min = 1L), Field("epoch"), Field("operationId"),
            Field("sequence"), Field("monotonicNs"), Field("wallUtcMs"),
            Field("timezoneOffsetMinutes", min = -12L * 60, max = 14L * 60),
            Field("eventCode", max = DoctorEventCode.entries.last().wireValue.toLong()),
            Field("callbackSource", max = DoctorCallbackSource.entries.size - 1L),
            Field("scope", max = DoctorInputScope.entries.size - 1L),
            Field("mode", max = DoctorEventMode.entries.size - 1L),
            Field("phase", max = DoctorEventPhase.entries.size - 1L),
            Field("focus", flag = true), Field("handled", flag = true),
            Field("resultCode", max = DoctorResultCode.entries.size - 1L), Field("durationUs"),
            Field("gestureToken"), Field("pointerCount", max = Int.MAX_VALUE.toLong()), Field("pressed", flag = true),
            Field("dropCount"), Field("gapFromSequence"),
            Field("platformResultCode", max = Int.MAX_VALUE.toLong(), min = Int.MIN_VALUE.toLong()),
        )
        const val EPOCH = 2
        const val OPERATION = 3
        const val WALL = 6
        const val EVENT = 8
        const val SOURCE = 9
        const val SCOPE = 10
        const val PHASE = 12
        const val REQUIRED = 17
        const val TOUCH_FIELDS = 0b000111
        const val COUNT_FIELDS = 0b011000

        const val UNKNOWN_EVENT = -1L
        const val NEVER_RESTRICTED = -2L
        val TOUCH = DoctorEventCode.TOUCH.wireValue.toLong()
        val ORDINARY = DoctorInputScope.ORDINARY.ordinal.toLong()

        /** 依事件代碼：非一般輸入欄只准配這個階段。 */
        val RESTRICTED_PHASES = LongArray(FIELDS[EVENT].max.toInt() + 1) { UNKNOWN_EVENT }.also { phases ->
            for (code in DoctorEventCode.entries) {
                val phase = DoctorEventCodec.restrictedPhases[code]
                phases[code.wireValue] = if (phase == null) NEVER_RESTRICTED else phase.ordinal.toLong()
            }
        }
    }
}
