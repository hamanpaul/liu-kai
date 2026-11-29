package com.hamanpaul.liukai.core.analysis

import com.hamanpaul.liukai.core.engine.Language
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class AnalysisCodecTest {
    @Test
    fun `default control is disabled unconsented generation one with zero loss counters`() {
        assertEquals(AnalysisControl(false, 0, 1L, 0L, 0L, 0L), AnalysisSnapshot().control)
        assertEquals(AnalysisControl(), AnalysisRecords().snapshot().control)
    }

    @Test
    fun `records preserve restored control through aggregation and metadata edits`() {
        val initial = goldenSnapshot()
        val records = AnalysisRecords(initial)
        records.confirmPair(initial.pairs.first().key, 100L)
        records.observe(initial.observations.first().key, 110L)
        records.editCategory(initial.pairs.first().key, PairCategory.CANDIDATE_SELECTION)

        assertEquals(3L, records.snapshot().pairs.first().count)
        assertEquals(4L, records.snapshot().observations.first().count)
        assertEquals(initial.control, records.snapshot().control, "aggregation must not reset durable control metadata")
    }

    @Test
    fun `disabled control is metadata rather than an implicit consent gate in pure aggregation`() {
        val control = AnalysisControl(false, 1, 9L, 8L, 7L, 6L)
        val records = AnalysisRecords(AnalysisSnapshot(control = control))
        records.confirmPair(pair().key, 10L)
        records.observe(observation().key, 20L)

        assertEquals(1L, records.snapshot().pairs.single().count)
        assertEquals(1L, records.snapshot().observations.single().count)
        assertEquals(control, records.snapshot().control)
    }

    @Test
    fun `control capture and earlier snapshot survive caller collection changes and later edits`() {
        val pair = pair()
        val pairs = mutableListOf(pair)
        val control = AnalysisControl(true, 1, 42L, 3L, 4L, 5L)
        val records = AnalysisRecords(AnalysisSnapshot(pairs = pairs, control = control))
        val captured = records.snapshot()
        pairs.clear()
        records.editCategory(pair.key, PairCategory.TYPO)

        assertEquals(control, captured.control)
        assertEquals(listOf(pair), captured.pairs)
        assertEquals(control, records.snapshot().control)
        assertEquals(PairCategory.TYPO, records.snapshot().pairs.single().category)
    }

    @Test
    fun `initial control rejects unsupported consent invalid generation and negative counters`() {
        invalidControls().forEach { control ->
            assertFailsWith<IllegalArgumentException> { AnalysisRecords(AnalysisSnapshot(control = control)) }
        }
    }

    @Test
    fun `synthetic golden encodes to exact UTF8 bytes with tabs LF and final LF`() {
        assertContentEquals(goldenBytes(), AnalysisCodec.encode(goldenSnapshot()))
    }

    @Test
    fun `synthetic golden decodes every control record enum typed null and event boundary`() {
        assertEquals(goldenSnapshot(), AnalysisCodec.decode(goldenBytes()))
    }

    @Test
    fun `empty snapshot encodes two required rows rather than zero bytes`() {
        assertContentEquals(document().toByteArray(Charsets.UTF_8), AnalysisCodec.encode(AnalysisSnapshot()))
    }

    @Test
    fun `empty disabled or enabled snapshots round trip their nondefault control`() {
        for (control in listOf(AnalysisControl(false, 1, 2L, 3L, 4L, 5L), AnalysisControl(true, 1, 6L))) {
            val expected = AnalysisSnapshot(control = control)
            val decoded = AnalysisCodec.decode(rawBytes(expected))
            assertEquals(expected, decoded)
            assertContentEquals(rawBytes(expected), AnalysisCodec.encode(decoded))
        }
    }

    @Test
    fun `all fixed enums raw codes and each typed unavailable reason round trip independently`() {
        val noMatch = setOf(ObservationReason.NO_MATCH_AT_CONFIRMATION, ObservationReason.ZHUYIN_NO_MATCH)
        val observations = ObservationReason.entries.flatMap { reason ->
            val kinds = when (reason) {
                ObservationReason.UNKNOWN -> ObservationKind.entries
                in noMatch -> listOf(ObservationKind.NO_MATCH)
                else -> listOf(ObservationKind.REJECTED)
            }
            kinds.flatMap { kind ->
                CodeKind.entries.flatMap { codeKind ->
                    Language.entries.map { language ->
                        ObservationKey(kind, reason, codeKind, language, " Aé𠀀 ", null)
                    }
                }
            }
        }.map { EngineObservation(it, 1L, 0L, 1L) } + CodeUnavailableReason.entries.map {
            observation().copy(key = observation().key.copy(codeSnapshot = null, unavailableReason = it))
        }
        val pairs = PairCategory.entries.map { pair().copy(key = PairKey("誤${it.name}", "正"), category = it) }
        val snapshot = AnalysisSnapshot(pairs, observations, AnalysisControl(true, 1, 10L))
        assertSameRecords(snapshot, AnalysisCodec.decode(AnalysisCodec.encode(snapshot)))
    }

    @Test
    fun `codec preserves spaces case width NFC NFD traditional simplified and supplementary text`() {
        val texts = listOf(" a ", "a", "A", "Ａ", "é", "e\u0301", "國", "国", "𠀀".repeat(64))
        val snapshot = AnalysisSnapshot(
            pairs = texts.map { pair().copy(key = PairKey(it, "合成正字")) },
            observations = texts.map { observation().copy(key = observation().key.copy(codeSnapshot = it)) },
        )
        val decoded = AnalysisCodec.decode(AnalysisCodec.encode(snapshot))
        assertSameRecords(snapshot, decoded)
        assertEquals(texts.toSet(), decoded.pairs.map { it.key.wrong }.toSet())
        assertEquals(texts.toSet(), decoded.observations.map { it.key.codeSnapshot }.toSet())
    }

    @Test
    fun `canonical order is PAIR then OBS and complete key uses UTF16 ordinal enum names and empty null fields`() {
        val pairs = listOf("𠀀", "\uE000", "a", "A").map { pair().copy(key = PairKey(it, "z")) } +
            pair().copy(key = PairKey("A", "a"))
        val base = observation()
        val observations = listOf(
            base,
            base.copy(key = base.key.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.TOO_LONG)),
            base.copy(key = base.key.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.EMPTY)),
            base.copy(key = base.key.copy(language = Language.JAPANESE)),
            base.copy(key = base.key.copy(codeKind = CodeKind.HOMOPHONE)),
            base.copy(key = base.key.copy(reason = ObservationReason.INVALID_CODE_KEY)),
            base.copy(key = base.key.copy(kind = ObservationKind.NO_MATCH)),
        )
        val expectedRows = listOf(
            pairRow(pair().copy(key = PairKey("A", "a"))),
            pairRow(pair().copy(key = PairKey("A", "z"))),
            pairRow(pair().copy(key = PairKey("a", "z"))),
            pairRow(pair().copy(key = PairKey("𠀀", "z"))),
            pairRow(pair().copy(key = PairKey("\uE000", "z"))),
            observationRow(observations[6]), observationRow(observations[5]),
            observationRow(observations[4]), observationRow(observations[3]),
            observationRow(observations[2]), observationRow(observations[1]), observationRow(observations[0]),
        )
        val snapshot = AnalysisSnapshot(pairs.reversed(), observations.reversed())
        assertContentEquals(document(*expectedRows.toTypedArray()).toByteArray(Charsets.UTF_8), AnalysisCodec.encode(snapshot))
    }

    @Test
    fun `key field prefixes and trailing spaces sort before metadata without trimming`() {
        val a = pair().copy(key = PairKey("A", "z"), category = PairCategory.TYPO, count = Long.MAX_VALUE)
        val aSpace = pair().copy(key = PairKey("A ", "a"), category = PairCategory.MISSED_INPUT)
        val b = pair().copy(key = PairKey("B", "Q"), category = PairCategory.MISSED_INPUT)
        val bSpace = pair().copy(key = PairKey("B", "Q "), category = PairCategory.TYPO, count = Long.MAX_VALUE)
        val codeA = observation().copy(key = observation().key.copy(codeSnapshot = "A"), count = Long.MAX_VALUE)
        val codeASpace = observation().copy(key = observation().key.copy(codeSnapshot = "A "))
        val empty = observation().copy(key = observation().key.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.EMPTY))
        val tooLong = observation().copy(key = observation().key.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.TOO_LONG))
        val input = AnalysisSnapshot(listOf(bSpace, aSpace, b, a), listOf(codeASpace, tooLong, codeA, empty))
        val expectedRows = listOf(pairRow(a), pairRow(aSpace), pairRow(b), pairRow(bSpace),
            observationRow(empty), observationRow(tooLong), observationRow(codeA), observationRow(codeASpace))

        assertContentEquals(document(*expectedRows.toTypedArray()).toByteArray(Charsets.UTF_8), AnalysisCodec.encode(input))
    }

    @Test
    fun `decoder accepts interleaved unsorted data rows and reencoding is canonical`() {
        val rows = goldenBytes().toString(Charsets.UTF_8).trimEnd('\n').split('\n')
        val reordered = listOf(rows[0], rows[1], rows[7], rows[3], rows[5], rows[2], rows[6], rows[4]).joinToString("\n", postfix = "\n")
        val decoded = AnalysisCodec.decode(reordered.toByteArray(Charsets.UTF_8))
        assertSameRecords(goldenSnapshot(), decoded)
        assertContentEquals(goldenBytes(), AnalysisCodec.encode(decoded))
    }

    @Test
    fun `encoding is repeatable does not reorder source lists and returns independent bytes`() {
        val canonical = goldenSnapshot()
        val source = canonical.copy(pairs = canonical.pairs.reversed(), observations = canonical.observations.reversed())
        val before = source.copy(pairs = source.pairs.toList(), observations = source.observations.toList())
        val first = AnalysisCodec.encode(source)
        assertContentEquals(goldenBytes(), first)
        first.fill(0)
        assertContentEquals(goldenBytes(), AnalysisCodec.encode(source))
        assertEquals(before, source)
    }

    @Test
    fun `positive counts and nonnegative times counters and generation preserve Long boundaries`() {
        val snapshot = AnalysisSnapshot(
            listOf(pair().copy(count = Long.MAX_VALUE, firstSeenUtcMs = 0L, lastSeenUtcMs = Long.MAX_VALUE)),
            listOf(observation().copy(count = Long.MAX_VALUE, firstSeenUtcMs = 0L, lastSeenUtcMs = Long.MAX_VALUE)),
            AnalysisControl(false, 1, Long.MAX_VALUE, Long.MAX_VALUE, Long.MAX_VALUE, Long.MAX_VALUE),
        )
        assertEquals(snapshot, AnalysisCodec.decode(AnalysisCodec.encode(snapshot)))
    }

    @Test
    fun `zero byte input is not a valid empty snapshot`() {
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.decode(byteArrayOf()) }
    }

    @Test
    fun `decoder rejects malformed UTF8 without replacement characters`() {
        val prefix = (HEADER + DEFAULT_CONTROL + "\nPAIR\t").toByteArray(Charsets.UTF_8)
        val suffix = "\t正\tUNKNOWN\t1\t0\t0\n".toByteArray(Charsets.UTF_8)
        for (bad in listOf(byteArrayOf(0x80.toByte()), byteArrayOf(0xC0.toByte(), 0xAF.toByte()),
            byteArrayOf(0xED.toByte(), 0xA0.toByte(), 0x80.toByte()),
            byteArrayOf(0xF4.toByte(), 0x90.toByte(), 0x80.toByte(), 0x80.toByte()),
            byteArrayOf(0xE2.toByte(), 0x82.toByte()))) {
            assertFailsWith<IllegalArgumentException> { AnalysisCodec.decode(prefix + bad + suffix) }
        }
    }

    @Test
    fun `magic version and header field count are exact and BOM is rejected`() {
        for (header in listOf("LIUKAI_ANALYSIS\t0\n", "LIUKAI_ANALYSIS\t2\n", "LIUKAI_ANALYSIS\t01\n",
            "liukai_analysis\t1\n", "LIUKAI_ANALYSIS 1\n", "LIUKAI_ANALYSIS\t1\textra\n", "\uFEFF$HEADER")) {
            rejectText(header + DEFAULT_CONTROL + "\n")
        }
    }

    @Test
    fun `header and control are required once in their first two positions`() {
        val pair = pairRow(pair())
        for (text in listOf("", HEADER, DEFAULT_CONTROL + "\n", HEADER + pair + "\n" + DEFAULT_CONTROL + "\n",
            document() + DEFAULT_CONTROL + "\n", document() + HEADER, HEADER + HEADER + DEFAULT_CONTROL + "\n")) {
            rejectText(text)
        }
    }

    @Test
    fun `each control pair and observation row has its fixed number of fields including empty fields`() {
        for (row in listOf(DEFAULT_CONTROL, pairRow(pair()), observationRow(observation()))) {
            val fields = row.split('\t')
            for (bad in listOf(fields.dropLast(1).joinToString("\t"), row + "\textra")) {
                if (fields.first() == "CONTROL") rejectText(HEADER + bad + "\n") else rejectText(document(bad))
            }
        }
    }

    @Test
    fun `blank lines unknown row tags and trailing content are not ignored`() {
        for (row in listOf("", " ", "# comment", "UNKNOWN\tdata", "pair\tw\tc\tUNKNOWN\t1\t0\t0")) {
            rejectText(document() + row + "\n")
        }
    }

    @Test
    fun `only LF terminated rows are accepted without CRLF or missing final LF`() {
        val valid = document(pairRow(pair()))
        for (bad in listOf(valid.dropLast(1), valid.replace("\n", "\r\n"), valid.replaceFirst("\n", "\r"))) rejectText(bad)
    }

    @Test
    fun `enabled is exactly zero or one and enabled requires current consent`() {
        for (value in listOf("", "true", "false", "2", "01", "+1", " 1")) {
            rejectText(document(control = replaceField(DEFAULT_CONTROL, 1, value)))
        }
        rejectText(document(control = "CONTROL\t1\t0\t1\t0\t0\t0"))
        for (consent in listOf("2", "2147483648")) rejectText(document(control = replaceField(DEFAULT_CONTROL, 2, consent)))
    }

    @Test
    fun `control numeric fields reject noncanonical decimals rather than silently normalizing`() {
        for (index in 2..6) for (bad in noncanonicalNumbers()) {
            rejectText(document(control = replaceField(DEFAULT_CONTROL, index, bad)))
        }
    }

    @Test
    fun `record count and time numeric fields reject noncanonical decimals`() {
        for (row in listOf(pairRow(pair()), observationRow(observation()))) {
            val firstNumeric = if (row.startsWith("PAIR\t")) 4 else 7
            for (index in firstNumeric..firstNumeric + 2) for (bad in noncanonicalNumbers()) {
                rejectText(document(replaceField(row, index, bad)))
            }
        }
    }

    @Test
    fun `Long overflow is rejected in every Long field instead of wrapping or truncating`() {
        val overflow = "9223372036854775808"
        for (index in 3..6) rejectText(document(control = replaceField(DEFAULT_CONTROL, index, overflow)))
        for (row in listOf(pairRow(pair()), observationRow(observation()))) {
            val firstNumeric = if (row.startsWith("PAIR\t")) 4 else 7
            for (index in firstNumeric..firstNumeric + 2) rejectText(document(replaceField(row, index, overflow)))
        }
    }

    @Test
    fun `encoder validates control instead of serializing invalid public DTO values`() {
        invalidControls().forEach { control ->
            assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(control = control)) }
        }
        rejectText(document(control = replaceField(DEFAULT_CONTROL, 3, "0")))
    }

    @Test
    fun `unknown or incorrectly cased enum names fail the whole document`() {
        rejectText(document(replaceField(pairRow(pair()), 3, "unknown")))
        for (index in 1..4) rejectText(document(replaceField(observationRow(observation()), index, "UNRECOGNIZED")))
        val unavailable = observation().copy(key = observation().key.copy(codeSnapshot = null, unavailableReason = CodeUnavailableReason.EMPTY))
        rejectText(document(replaceField(observationRow(unavailable), 6, "empty")))
    }

    @Test
    fun `nullable code and unavailable reason require exactly one nonempty typed field`() {
        val row = observationRow(observation())
        rejectText(document(replaceField(row, 5, "")))
        rejectText(document(replaceField(row, 6, "EMPTY")))
        val key = observation().key
        for (bad in listOf(key.copy(codeSnapshot = null), key.copy(unavailableReason = CodeUnavailableReason.EMPTY))) {
            assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(observations = listOf(observation().copy(key = bad)))) }
        }
    }

    @Test
    fun `kind and reason compatibility is checked by both encoder and decoder`() {
        val noMatchReasons = setOf(ObservationReason.NO_MATCH_AT_CONFIRMATION, ObservationReason.ZHUYIN_NO_MATCH)
        for (reason in ObservationReason.entries.filter { it != ObservationReason.UNKNOWN }) {
            val wrongKind = if (reason in noMatchReasons) ObservationKind.REJECTED else ObservationKind.NO_MATCH
            val bad = observation().copy(key = observation().key.copy(kind = wrongKind, reason = reason))
            rejectText(document(observationRow(bad)))
            assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(observations = listOf(bad))) }
        }
    }

    @Test
    fun `decoder validates exact text identity blanks controls and code point caps`() {
        val pair = pairRow(pair())
        val observation = observationRow(observation())
        for (bad in listOf("", " ", "\u00a0", "A\u0000B", "A\u007fB", "A\u0085B", "𠀀".repeat(65), "x".repeat(65))) {
            rejectText(document(replaceField(pair, 1, bad)))
            rejectText(document(replaceField(pair, 2, bad)))
            if (bad.isNotEmpty()) rejectText(document(replaceField(observation, 5, bad)))
        }
        rejectText(document(replaceField(pair, 2, pair().key.wrong)))
    }

    @Test
    fun `encoder rejects malformed surrogate control blank identical and oversized public text`() {
        for (bad in listOf("", " ", "\uD800", "\uDC00", "A\tB", "A\nB", "𠀀".repeat(65))) {
            for (key in listOf(PairKey(bad, "正"), PairKey("誤", bad))) {
                assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(pairs = listOf(pair().copy(key = key)))) }
            }
            assertFailsWith<IllegalArgumentException> {
                AnalysisCodec.encode(AnalysisSnapshot(observations = listOf(observation().copy(key = observation().key.copy(codeSnapshot = bad)))))
            }
        }
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(pairs = listOf(pair().copy(key = PairKey("同", "同"))))) }
    }

    @Test
    fun `nonpositive counts and negative or reversed event times are rejected for both row types`() {
        for (row in listOf(pairRow(pair()), observationRow(observation()))) {
            val firstNumeric = if (row.startsWith("PAIR\t")) 4 else 7
            rejectText(document(replaceField(row, firstNumeric, "0")))
            rejectText(document(replaceField(row, firstNumeric + 1, "-1")))
            rejectText(document(replaceField(row, firstNumeric + 2, "-1")))
            rejectText(document(replaceField(replaceField(row, firstNumeric + 1, "20"), firstNumeric + 2, "10")))
        }
        for (bad in listOf(pair().copy(count = 0L), pair().copy(firstSeenUtcMs = -1L), pair().copy(lastSeenUtcMs = 0L))) {
            assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(pairs = listOf(bad))) }
        }
        for (bad in listOf(observation().copy(count = 0L), observation().copy(firstSeenUtcMs = -1L), observation().copy(lastSeenUtcMs = 0L))) {
            assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(observations = listOf(bad))) }
        }
    }

    @Test
    fun `duplicate pair keys reject despite different metadata in encoded or decoded input`() {
        val first = pair()
        val second = first.copy(count = 4L, category = PairCategory.TYPO)
        rejectText(document(pairRow(first), pairRow(second)))
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(pairs = listOf(first, second))) }
    }

    @Test
    fun `duplicate complete observation keys reject rather than combining restored counts`() {
        val first = observation()
        val second = first.copy(count = 4L)
        rejectText(document(observationRow(first), observationRow(second)))
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(observations = listOf(first, second))) }
    }

    @Test
    fun `valid early rows do not turn a malformed later row into a partial success`() {
        rejectText(document(pairRow(pair()), observationRow(observation()), "PAIR\tSYNTHETIC_SECRET\t正\tUNKNOWN\t0\t0\t0"))
    }

    @Test
    fun `combined 2048 short pair and observation keys fit and round trip`() {
        val snapshot = shortSnapshot()
        assertEquals(2048, snapshot.pairs.size + snapshot.observations.size)
        val encoded = AnalysisCodec.encode(snapshot)
        assertTrue(encoded.isNotEmpty())
        assertTrue(encoded.size < MAX_BYTES)
        assertSameRecords(snapshot, AnalysisCodec.decode(encoded))
    }

    @Test
    fun `encoder rejects 2049 total keys even when each section separately fits`() {
        val initial = shortSnapshot()
        val snapshot = initial.copy(observations = initial.observations + observation().copy(key = observation().key.copy(codeSnapshot = "extra")))
        assertEquals(2049, snapshot.pairs.size + snapshot.observations.size)
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(snapshot) }
    }

    @Test
    fun `decoder rejects 2049 total keys without publishing a truncated snapshot`() {
        val initial = shortSnapshot()
        val snapshot = initial.copy(pairs = initial.pairs + pair().copy(key = PairKey("extra", "right")))
        assertTrue(rawBytes(snapshot).size < MAX_BYTES)
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.decode(rawBytes(snapshot)) }
    }

    @Test
    fun `exact one MiB UTF8 boundary is accepted with valid 64 code point texts`() {
        val snapshot = byteSizedSnapshot(MAX_BYTES)
        val expected = rawBytes(snapshot)
        assertEquals(MAX_BYTES, expected.size)
        assertContentEquals(expected, AnalysisCodec.encode(snapshot))
        assertEquals(snapshot, AnalysisCodec.decode(expected))
    }

    @Test
    fun `encoder rejects one byte over MiB even though every key and text remains within its cap`() {
        val snapshot = byteSizedSnapshot(MAX_BYTES + 1)
        assertEquals(2048, snapshot.pairs.size)
        assertTrue(snapshot.pairs.all { it.key.wrong.codePointCount(0, it.key.wrong.length) == 64 && it.key.correct.codePointCount(0, it.key.correct.length) == 64 })
        assertEquals(MAX_BYTES + 1, rawBytes(snapshot).size)
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(snapshot) }
    }

    @Test
    fun `decoder rejects one byte over MiB instead of using character count as byte limit`() {
        val bytes = rawBytes(byteSizedSnapshot(MAX_BYTES + 1))
        assertTrue(bytes.toString(Charsets.UTF_8).length < MAX_BYTES)
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.decode(bytes) }
    }

    @Test
    fun `format errors never include raw text codes or untrusted field values in their messages`() {
        val secret = "SYNTHETIC_SECRET"
        val badDocuments = listOf(
            document("PAIR\t$secret\t正\tUNKNOWN\t0\t0\t0"),
            document("OBS\tREJECTED\tUNKNOWN\tLIU\t$secret\tab\t\t1\t0\t0"),
            document(control = replaceField(DEFAULT_CONTROL, 3, secret)),
        )
        for (text in badDocuments) {
            val failure = assertFailsWith<IllegalArgumentException> { AnalysisCodec.decode(text.toByteArray(Charsets.UTF_8)) }
            assertFalse(failure.message.orEmpty().contains(secret))
        }
        val invalid = pair().copy(key = PairKey(secret, secret))
        val failure = assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(AnalysisSnapshot(pairs = listOf(invalid))) }
        assertFalse(failure.message.orEmpty().contains(secret))
    }

    private fun goldenBytes(): ByteArray = requireNotNull(javaClass.getResourceAsStream("/analysis/synthetic-v1.tsv")).use { it.readBytes() }

    private fun goldenSnapshot() = AnalysisSnapshot(
        pairs = listOf(
            ConfirmedPair(PairKey(" e\u0301 ", " é "), PairCategory.TYPO, 2L, 10L, 20L),
            ConfirmedPair(PairKey("𠀀", "𠀁"), PairCategory.MISSED_INPUT, Long.MAX_VALUE, 0L, Long.MAX_VALUE),
        ),
        observations = listOf(
            EngineObservation(ObservationKey(ObservationKind.NO_MATCH, ObservationReason.NO_MATCH_AT_CONFIRMATION,
                CodeKind.HOMOPHONE, Language.JAPANESE, "=ab", null), 3L, 30L, 40L),
            EngineObservation(ObservationKey(ObservationKind.NO_MATCH, ObservationReason.ZHUYIN_NO_MATCH,
                CodeKind.ZHUYIN, Language.TRADITIONAL, "ㄓㄨ", null), 1L, 50L, 50L),
            EngineObservation(ObservationKey(ObservationKind.REJECTED, ObservationReason.INVALID_CODE_KEY,
                CodeKind.LIU, Language.SIMPLIFIED, null, CodeUnavailableReason.INVALID_TEXT), 4L, 60L, 70L),
            EngineObservation(ObservationKey(ObservationKind.REJECTED, ObservationReason.UNKNOWN,
                CodeKind.WILDCARD, Language.TW_SIMPLIFIED, " A* ", null), 5L, 80L, 90L),
        ),
        control = AnalysisControl(true, 1, 7L, 2L, 3L, 4L),
    )

    private fun pair() = ConfirmedPair(PairKey("誤", "正"), PairCategory.UNKNOWN, 1L, 10L, 20L)

    private fun observation() = EngineObservation(
        ObservationKey(ObservationKind.REJECTED, ObservationReason.UNKNOWN, CodeKind.LIU, Language.TRADITIONAL, "ab", null),
        1L, 10L, 20L,
    )

    private fun invalidControls() = listOf(
        AnalysisControl(true, 0), AnalysisControl(false, -1), AnalysisControl(false, 2),
        AnalysisControl(generation = 0L), AnalysisControl(generation = -1L),
        AnalysisControl(dropped = -1L), AnalysisControl(pruned = -1L), AnalysisControl(clockRollback = -1L),
    )

    private fun noncanonicalNumbers() = listOf("", "00", "01", "+1", "-1", " 1", "1 ", "1.0", "1e1", "١")

    private fun document(vararg rows: String, control: String = DEFAULT_CONTROL): String =
        HEADER + control + "\n" + rows.joinToString(separator = "") { "$it\n" }

    private fun replaceField(row: String, index: Int, value: String): String =
        row.split('\t').toMutableList().also { it[index] = value }.joinToString("\t")

    private fun rejectText(text: String) {
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.decode(text.toByteArray(Charsets.UTF_8)) }
    }

    private fun pairRow(pair: ConfirmedPair): String = listOf("PAIR", pair.key.wrong, pair.key.correct, pair.category.name,
        pair.count.toString(), pair.firstSeenUtcMs.toString(), pair.lastSeenUtcMs.toString()).joinToString("\t")

    private fun observationRow(observation: EngineObservation): String = with(observation) {
        listOf("OBS", key.kind.name, key.reason.name, key.codeKind.name, key.language.name,
            key.codeSnapshot.orEmpty(), key.unavailableReason?.name.orEmpty(), count.toString(),
            firstSeenUtcMs.toString(), lastSeenUtcMs.toString()).joinToString("\t")
    }

    private fun rawBytes(snapshot: AnalysisSnapshot): ByteArray = with(snapshot.control) {
        document(*(snapshot.pairs.map(::pairRow) + snapshot.observations.map(::observationRow)).toTypedArray(),
            control = listOf("CONTROL", if (enabled) "1" else "0", consentVersion.toString(), generation.toString(),
                dropped.toString(), pruned.toString(), clockRollback.toString()).joinToString("\t")).toByteArray(Charsets.UTF_8)
    }

    private fun assertSameRecords(expected: AnalysisSnapshot, actual: AnalysisSnapshot) {
        assertEquals(expected.control, actual.control)
        assertEquals(expected.pairs.size, actual.pairs.size)
        assertEquals(expected.observations.size, actual.observations.size)
        assertEquals(expected.pairs.associateBy { it.key }, actual.pairs.associateBy { it.key })
        assertEquals(expected.observations.associateBy { it.key }, actual.observations.associateBy { it.key })
    }

    private fun shortSnapshot() = AnalysisSnapshot(
        pairs = (0 until 1024).map { pair().copy(key = PairKey("w$it", "right")) },
        observations = (0 until 1024).map { observation().copy(key = observation().key.copy(codeSnapshot = "c$it")) },
    )

    // 只用合法 64 code point 文字調整 UTF-8 大小，獨立鎖住整份 bytes 的含端點界線。
    private fun byteSizedSnapshot(targetBytes: Int): AnalysisSnapshot {
        val base = AnalysisSnapshot(pairs = (0 until 2048).map {
            pair().copy(key = PairKey(it.toString().padStart(4, '0') + "a".repeat(60), "b".repeat(64)),
                count = Long.MAX_VALUE, firstSeenUtcMs = 0L, lastSeenUtcMs = Long.MAX_VALUE)
        })
        var remaining = targetBytes - rawBytes(base).size
        require(remaining >= 0)
        fun expand(text: String, protectedPrefix: Int): String = buildString {
            text.forEachIndexed { index, char ->
                when {
                    index < protectedPrefix || remaining == 0 -> append(char)
                    remaining >= 3 -> { append("𠀀"); remaining -= 3 }
                    remaining == 2 -> { append("中"); remaining = 0 }
                    else -> { append("¢"); remaining = 0 }
                }
            }
        }
        val result = base.copy(pairs = base.pairs.map { it.copy(key = PairKey(expand(it.key.wrong, 4), expand(it.key.correct, 0))) })
        check(remaining == 0)
        return result
    }

    private companion object {
        const val HEADER = "LIUKAI_ANALYSIS\t1\n"
        const val DEFAULT_CONTROL = "CONTROL\t0\t0\t1\t0\t0\t0"
        const val MAX_BYTES = 1024 * 1024
    }
}
