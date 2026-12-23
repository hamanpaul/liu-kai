package com.hamanpaul.liukai.core.doctor

import java.nio.charset.CharacterCodingException
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertSame

/** 快速掃描只是解碼器的捷徑：任何輸入都必須得到與「解碼再編碼」相同的結果。 */
class DoctorLinesTest {
    private val touch = DoctorEventRecord(
        producerId = 42, sessionId = 7, epoch = 3, operationId = 1_001, sequence = 12, monotonicNs = 9_000_000_123,
        wallUtcMs = 1_764_057_600_000, timezoneOffsetMinutes = 480, DoctorEventCode.TOUCH,
        DoctorCallbackSource.KEY_ACTION, DoctorInputScope.ORDINARY, DoctorEventMode.LIU, DoctorEventPhase.TOUCH,
        focus = true, handled = false, DoctorResultCode.OK, durationUs = 15, gestureToken = 501, pointerCount = 1,
        pressed = true, dropCount = 2, gapFromSequence = 11, platformResultCode = -5,
    )
    private val commit = touch.copy(eventCode = DoctorEventCode.EDIT_APPLIED, phase = DoctorEventPhase.COMMIT,
        gestureToken = null, pointerCount = null, pressed = null, dropCount = null, gapFromSequence = null)
    private val focus = commit.copy(operationId = 0, eventCode = DoctorEventCode.FOCUS,
        scope = DoctorInputScope.SENSITIVE, callbackSource = DoctorCallbackSource.NONE,
        phase = DoctorEventPhase.LIFECYCLE, platformResultCode = null)
    private val samples = listOf(touch, commit, focus).map(::line)

    @Test fun `every valid event is recognized without the decoder`() {
        val events = DoctorEventCode.entries.flatMap { code ->
            DoctorInputScope.entries.flatMap { scope ->
                DoctorEventPhase.entries.flatMap { phase ->
                    listOf(touch, commit, focus).map { it.copy(eventCode = code, scope = scope, phase = phase) }
                }
            }
        } + touch.copy(timezoneOffsetMinutes = -720, platformResultCode = Int.MIN_VALUE, wallUtcMs = Long.MAX_VALUE) +
            touch.copy(timezoneOffsetMinutes = 0, pointerCount = Int.MAX_VALUE, epoch = 0, durationUs = 0)
        val lines = events.mapNotNull {
            DoctorEventCodec.encodeLine(DOCTOR_TEST_BUILD, it) as? DoctorEventEncode.Accepted
        }
        val raw = lines.joinToString("") { "${it.line}\n" }.toByteArray()
        assertSame(raw, DoctorLines.read(raw).bytes)
        verify(raw)
        val other = DoctorBuildMetadata("0.1.0-rc.1", "0123abc")
        val mixed = (line(touch) + line(touch, other) + line(focus, other) + line(focus)).toByteArray()
        assertSame(mixed, DoctorLines.read(mixed).bytes)
        verify(mixed)
        assertEquals(emptyList(), DoctorLines.read(ByteArray(0)).lines)
    }

    @Test fun `every field value agrees with the decoder`() {
        val tokens = listOf("0", "-0", "00", "01", "-1", "1", "4", "9", "14", "64", "65", "66", "-720", "-721", "840",
            "841", "2147483647", "2147483648", "-2147483648", "-2147483649", "9223372036854775807",
            "9223372036854775808", "9999999999999999999", "18446744073709551617", "true", "false", "tru", "null",
            "1.0", "1e3", "\"1\"", "", " 1", "1 ", "-", "+1", "\"0.1.0\"", "\"-x\"", "\"abcdef1\"", "\"abcdef\"")
        for (sample in samples) {
            for (field in Regex("\"\\w+\":([^,}]+)").findAll(sample)) {
                val range = field.groups[1]!!.range
                for (token in tokens) verify(sample.replaceRange(range, token).toByteArray())
                verify(sample.replaceFirst(field.value, field.value.replace("\":", "s\":")).toByteArray())
                verify(sample.replaceFirst(field.value + ",", "").toByteArray())
                verify(sample.replaceFirst(field.value, "${field.value},${field.value}").toByteArray())
            }
            for (field in listOf(
                "gestureToken", "pointerCount", "pressed", "dropCount", "gapFromSequence", "platformResultCode",
            )) {
                for (value in listOf("1", "true")) verify(sample.replace("}", ",\"$field\":$value}").toByteArray())
            }
        }
    }

    @Test fun `every damaged byte agrees with the decoder`() {
        for (sample in samples) {
            val raw = sample.toByteArray()
            for (at in raw.indices) {
                verify(raw.copyOf(at))
                verify(raw.copyOf(at) + raw.copyOfRange(at + 1, raw.size))
                for (byte in "0-\"}\n\r \\x".toByteArray() + byteArrayOf(0, 0x7f, -1)) {
                    verify(raw.copyOf(at) + byte + raw.copyOfRange(at, raw.size))
                    verify(raw.clone().also { it[at] = byte })
                    // 第二行的開頭會和已驗證過的 build 比對，走的是另一條路。
                    verify(raw + raw.clone().also { it[at] = byte })
                }
            }
        }
    }

    private fun line(event: DoctorEventRecord, build: DoctorBuildMetadata = DOCTOR_TEST_BUILD): String =
        (DoctorEventCodec.encodeLine(build, event) as DoctorEventEncode.Accepted).line + "\n"

    private fun verify(raw: ByteArray) {
        val text = try {
            raw.decodeToString(throwOnInvalidSequence = true)
        } catch (failure: CharacterCodingException) {
            assertFailsWith<CharacterCodingException> { DoctorLines.read(raw) }
            return
        }
        val expected = DoctorEventCodec.decodeJsonl(text)
        val actual = DoctorLines.read(raw)
        val canonical = expected.events.joinToString("") { line(it.event, it.build) }
        assertContentEquals(canonical.toByteArray(), actual.bytes, text)
        assertEquals(expected.events.map { it.event }, actual.lines.map(actual::event), text)
        assertEquals(expected.events.map { Triple(it.event.epoch, it.event.wallUtcMs, it.event.operationId) },
            actual.lines.map { Triple(it.epoch, it.wallUtcMs, it.operationId) }, text)
        assertEquals(expected.failure, actual.failure, text)
        assertEquals(expected.failure != null || text.isNotEmpty() && !text.endsWith('\n'), actual.damaged, text)
    }
}
