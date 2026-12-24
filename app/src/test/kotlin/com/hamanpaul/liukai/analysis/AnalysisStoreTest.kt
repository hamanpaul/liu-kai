package com.hamanpaul.liukai.analysis

import com.hamanpaul.liukai.analysis.AnalysisStore.Failure
import com.hamanpaul.liukai.analysis.AnalysisStore.StoreException
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ConfirmedPair
import com.hamanpaul.liukai.core.analysis.EngineObservation
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.engine.Language
import java.io.File
import java.nio.file.Files
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNotSame
import kotlin.test.assertNull
import kotlin.test.assertTrue
import org.junit.Rule
import org.junit.rules.TemporaryFolder

class AnalysisStoreTest {
    @get:Rule val temporary = TemporaryFolder()

    @Test
    fun `fresh load leaves a missing directory missing`() {
        val directory = File(temporary.newFolder(), "not-created/analysis")
        val store = AnalysisStore(directory)

        assertNull(store.load())
        assertNull(store.load())
        assertFalse(directory.exists())
        assertFalse(directory.parentFile.exists())
    }

    @Test
    fun `fresh load leaves unrelated files in an existing directory alone`() {
        val directory = temporary.newFolder()
        val foreign = File(directory, "foreign.txt").apply { writeText(FOREIGN) }

        assertNull(AnalysisStore(directory).load())

        assertEquals(setOf(foreign.name), names(directory))
        assertEquals(FOREIGN, foreign.readText())
    }

    @Test
    fun `save acknowledges real canonical UTF8 content and control in one file across restart`() {
        val directory = File(temporary.newFolder(), "analysis")
        val expected = snapshot()

        AnalysisStore(directory).save(expected)

        assertTrue(File(directory, FINAL).isFile, "save must create the persisted snapshot before returning")
        assertContentEquals(AnalysisCodec.encode(expected), File(directory, FINAL).readBytes())
        assertEquals(setOf(FINAL), names(directory))
        assertEquals(expected, assertNotNull(AnalysisStore(directory).load()))
    }

    @Test
    fun `persisted empty disabled snapshot is distinct from a fresh missing store`() {
        val directory = temporary.newFolder()
        val expected = AnalysisSnapshot(control = AnalysisControl(generation = 8L))
        seed(directory, expected)

        assertEquals(expected, assertNotNull(AnalysisStore(directory).load()))
        assertEquals(setOf(FINAL), names(directory))
    }

    @Test
    fun `each load independently decodes the current file without reusing an earlier result`() {
        val directory = temporary.newFolder()
        val initial = snapshot()
        seed(directory, initial)
        val store = AnalysisStore(directory)
        val first = assertNotNull(store.load())
        val next = initial.copy(control = initial.control.copy(enabled = false, dropped = 9L))
        seed(directory, next)

        assertEquals(next, assertNotNull(store.load()))
        assertEquals(initial, first)
        File(directory, FINAL).delete().also { assertTrue(it) }
        assertNull(store.load())
    }

    @Test
    fun `loaded collections are immutable and independently owned by each result`() {
        val directory = temporary.newFolder()
        val expected = snapshot()
        seed(directory, expected)
        val store = AnalysisStore(directory)
        val first = assertNotNull(store.load())
        val second = assertNotNull(store.load())

        assertNotSame(first.pairs, second.pairs)
        assertNotSame(first.observations, second.observations)
        assertFailsWith<UnsupportedOperationException> { (first.pairs as MutableList<ConfirmedPair>).clear() }
        assertFailsWith<UnsupportedOperationException> { (first.observations as MutableList<EngineObservation>).clear() }
        assertEquals(expected, first)
        assertEquals(expected, second)
        assertContentEquals(AnalysisCodec.encode(expected), File(directory, FINAL).readBytes())
    }

    @Test
    fun `mutating caller lists after save cannot change persisted or subsequently loaded data`() {
        val directory = temporary.newFolder()
        val source = snapshot()
        val pairs = source.pairs.toMutableList()
        val observations = source.observations.toMutableList()
        val input = source.copy(pairs = pairs, observations = observations)
        val expectedBytes = AnalysisCodec.encode(input)
        val store = AnalysisStore(directory)

        store.save(input)
        pairs.clear()
        observations.clear()

        assertTrue(File(directory, FINAL).isFile)
        assertContentEquals(expectedBytes, File(directory, FINAL).readBytes())
        assertEquals(source, assertNotNull(store.load()))
        assertEquals(source, assertNotNull(AnalysisStore(directory).load()))
    }

    @Test
    fun `repeated save replaces instead of appending or retaining old records`() {
        val directory = temporary.newFolder()
        val store = AnalysisStore(directory)
        store.save(snapshot())
        val next = snapshot().copy(pairs = emptyList(), control = AnalysisControl(generation = 9L))

        store.save(next)

        assertTrue(File(directory, FINAL).isFile)
        assertContentEquals(AnalysisCodec.encode(next), File(directory, FINAL).readBytes())
        assertEquals(next, assertNotNull(AnalysisStore(directory).load()))
        assertEquals(setOf(FINAL), names(directory))
    }

    @Test
    fun `invalid snapshots fail visibly without replacing valid content or touching foreign files`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        val foreign = File(directory, "foreign.txt").apply { writeText(FOREIGN) }
        val valid = snapshot()
        val invalid = listOf(
            valid.copy(control = valid.control.copy(consentVersion = 0)),
            valid.copy(pairs = listOf(valid.pairs.single().copy(count = 0L))),
            valid.copy(pairs = valid.pairs + valid.pairs.single().copy(category = PairCategory.MISSED_INPUT)),
            valid.copy(pairs = listOf(valid.pairs.single().copy(key = PairKey(SECRET, SECRET)))),
        )

        for (input in invalid) {
            expectFailure(Failure.INVALID_SNAPSHOT) { AnalysisStore(directory).save(input) }
            assertContentEquals(before, File(directory, FINAL).readBytes())
            assertEquals(FOREIGN, foreign.readText())
            assertEquals(setOf(FINAL, foreign.name), names(directory))
        }
    }

    @Test
    fun `invalid save does not create a previously missing directory`() {
        val directory = File(temporary.newFolder(), "missing/analysis")

        expectFailure(Failure.INVALID_SNAPSHOT) {
            AnalysisStore(directory).save(AnalysisSnapshot(control = AnalysisControl(enabled = true)))
        }

        assertFalse(directory.exists())
        assertFalse(directory.parentFile.exists())
    }

    @Test
    fun `invalid recovery request leaves existing pending and temporary bytes unchanged`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        val temporaryFile = File(directory, TEMP).apply { writeText("unfinished $SECRET") }
        val pendingFile = File(directory, PENDING).apply { writeText("pending") }
        val temporaryBefore = temporaryFile.readBytes()
        val pendingBefore = pendingFile.readBytes()

        expectFailure(Failure.INVALID_SNAPSHOT) {
            AnalysisStore(directory).save(AnalysisSnapshot(control = AnalysisControl(generation = 0L)))
        }

        assertContentEquals(before, File(directory, FINAL).readBytes())
        assertContentEquals(temporaryBefore, temporaryFile.readBytes())
        assertContentEquals(pendingBefore, pendingFile.readBytes())
        assertEquals(setOf(FINAL, TEMP, PENDING), names(directory))
    }

    @Test
    fun `save independently rejects 2049 keys without pruning or replacing the old snapshot`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        val oversized = AnalysisSnapshot(pairs = (0 until 2049).map(::shortPair))

        expectFailure(Failure.INVALID_SNAPSHOT) { AnalysisStore(directory).save(oversized) }

        assertContentEquals(before, File(directory, FINAL).readBytes())
        assertEquals(setOf(FINAL), names(directory))
    }

    @Test
    fun `save accepts the full 2048 key limit without adding a lower storage cap`() {
        val directory = temporary.newFolder()
        val expected = AnalysisSnapshot(pairs = (0 until 2048).map(::shortPair))

        AnalysisStore(directory).save(expected)

        assertTrue(File(directory, FINAL).isFile)
        assertContentEquals(AnalysisCodec.encode(expected), File(directory, FINAL).readBytes())
        assertEquals(expected, assertNotNull(AnalysisStore(directory).load()))
    }

    @Test
    fun `save independently rejects over one MiB of valid individual text and key values`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        val oversized = AnalysisSnapshot(pairs = (0 until 2048).map {
            ConfirmedPair(PairKey(it.toString().padStart(4, '0') + "𠀀".repeat(60), "𠀁".repeat(64)),
                PairCategory.UNKNOWN, 1L, 0L, 0L)
        })
        assertFailsWith<IllegalArgumentException> { AnalysisCodec.encode(oversized) }

        expectFailure(Failure.INVALID_SNAPSHOT) { AnalysisStore(directory).save(oversized) }

        assertContentEquals(before, File(directory, FINAL).readBytes())
        assertEquals(setOf(FINAL), names(directory))
    }

    @Test
    fun `zero schema duplicate and late malformed rows fail as a whole without leaking raw values`() {
        val validText = AnalysisCodec.encode(snapshot()).toString(Charsets.UTF_8)
        val pairRow = validText.lineSequence().first { it.startsWith("PAIR\t") }
        val invalidDocuments = listOf(
            byteArrayOf(),
            validText.replace("LIUKAI_ANALYSIS\t1", "LIUKAI_ANALYSIS\t2").toByteArray(Charsets.UTF_8),
            (validText + pairRow + "\n").toByteArray(Charsets.UTF_8),
            (validText + "PAIR\t$SECRET\tcorrect\tUNKNOWN\t0\t0\t0\n").toByteArray(Charsets.UTF_8),
        )

        for (bytes in invalidDocuments) {
            val directory = temporary.newFolder()
            val final = File(directory, FINAL).apply { writeBytes(bytes) }
            expectFailure(Failure.INVALID_CONTENT) { AnalysisStore(directory).load() }
            assertContentEquals(bytes, final.readBytes())
            assertEquals(setOf(FINAL), names(directory))
        }
    }

    @Test
    fun `malformed UTF8 is a visible load failure rather than replacement text or partial records`() {
        val directory = temporary.newFolder()
        val bytes = AnalysisCodec.encode(snapshot()) + byteArrayOf(0x80.toByte(), 0x0a)
        File(directory, FINAL).writeBytes(bytes)

        expectFailure(Failure.INVALID_CONTENT) { AnalysisStore(directory).load() }

        assertContentEquals(bytes, File(directory, FINAL).readBytes())
        assertEquals(setOf(FINAL), names(directory))
    }

    @Test
    fun `raw file over one MiB is rejected without acknowledging an empty snapshot`() {
        val directory = temporary.newFolder()
        val bytes = ByteArray(MAX_BYTES + 1) { 'x'.code.toByte() }
        File(directory, FINAL).writeBytes(bytes)

        expectFailure(Failure.INVALID_CONTENT) { AnalysisStore(directory).load() }

        assertContentEquals(bytes, File(directory, FINAL).readBytes())
        assertEquals(setOf(FINAL), names(directory))
    }

    @Test
    fun `load independently rejects 2049 otherwise valid short rows without partial success`() {
        val directory = temporary.newFolder()
        val header = AnalysisCodec.encode(AnalysisSnapshot()).toString(Charsets.UTF_8)
        val text = buildString {
            append(header)
            repeat(2049) { append("PAIR\tw${it.toString().padStart(4, '0')}\tcorrect\tUNKNOWN\t1\t0\t0\n") }
        }
        val bytes = text.toByteArray(Charsets.UTF_8)
        assertTrue(bytes.size < MAX_BYTES)
        File(directory, FINAL).writeBytes(bytes)

        expectFailure(Failure.INVALID_CONTENT) { AnalysisStore(directory).load() }

        assertContentEquals(bytes, File(directory, FINAL).readBytes())
    }

    @Test
    fun `temporary residue blocks a valid enabled old snapshot and leaves all bytes intact`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        val residue = "unfinished $SECRET".toByteArray(Charsets.UTF_8)
        File(directory, TEMP).writeBytes(residue)

        expectFailure(Failure.INCOMPLETE) { AnalysisStore(directory).load() }

        assertContentEquals(before, File(directory, FINAL).readBytes())
        assertContentEquals(residue, File(directory, TEMP).readBytes())
        assertEquals(setOf(FINAL, TEMP), names(directory))
    }

    @Test
    fun `empty pending marker blocks a valid enabled old snapshot without being silently cleaned`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        File(directory, PENDING).writeBytes(byteArrayOf())

        expectFailure(Failure.INCOMPLETE) { AnalysisStore(directory).load() }

        assertContentEquals(before, File(directory, FINAL).readBytes())
        assertTrue(File(directory, PENDING).isFile)
        assertEquals(0L, File(directory, PENDING).length())
        assertEquals(setOf(FINAL, PENDING), names(directory))
    }

    @Test
    fun `owned residue without any final file is incomplete rather than a fresh missing store`() {
        for (name in listOf(TEMP, PENDING)) {
            val directory = temporary.newFolder()
            File(directory, name).writeText("unfinished")

            expectFailure(Failure.INCOMPLETE) { AnalysisStore(directory).load() }

            assertEquals("unfinished", File(directory, name).readText())
            assertEquals(setOf(name), names(directory))
        }
    }

    @Test
    fun `explicit empty disabled replacement recovers owned residue and preserves all foreign content`() {
        val directory = temporary.newFolder()
        seed(directory)
        File(directory, TEMP).writeText("unfinished $SECRET")
        File(directory, PENDING).writeText("pending")
        val foreign = File(directory, "foreign.txt").apply { writeText(FOREIGN) }
        val phrases = File(directory, "user-phrases.tsv").apply { writeText(FOREIGN) }
        val tables = File(directory, "tables").apply { assertTrue(mkdir()) }
        val table = File(tables, "synthetic.tsv").apply { writeText(FOREIGN) }
        val doctor = File(directory, "doctor").apply { assertTrue(mkdir()) }
        val doctorFile = File(doctor, "foreign.jsonl").apply { writeText(FOREIGN) }
        val cleared = AnalysisSnapshot(control = AnalysisControl(generation = 8L))

        AnalysisStore(directory).save(cleared)

        assertContentEquals(AnalysisCodec.encode(cleared), File(directory, FINAL).readBytes())
        assertFalse(File(directory, TEMP).exists())
        assertFalse(File(directory, PENDING).exists())
        assertEquals(cleared, assertNotNull(AnalysisStore(directory).load()))
        assertEquals(setOf(FINAL, foreign.name, phrases.name, tables.name, doctor.name), names(directory))
        for (file in listOf(foreign, phrases, table, doctorFile)) assertEquals(FOREIGN, file.readText())
    }

    @Test
    fun `regular file at the store directory is refused without removing or replacing it`() {
        val directory = temporary.newFile().apply { writeText(FOREIGN) }
        val store = AnalysisStore(directory)

        expectFailure(Failure.UNSAFE_PATH) { store.load() }
        expectFailure(Failure.UNSAFE_PATH) { store.save(snapshot()) }

        assertTrue(directory.isFile)
        assertEquals(FOREIGN, directory.readText())
    }

    @Test
    fun `regular parent makes real IO failure visible rather than acknowledging save or fresh load`() {
        val parent = temporary.newFile().apply { writeText(FOREIGN) }
        val directory = File(parent, "analysis")
        val store = AnalysisStore(directory)

        expectFailure(Failure.IO) { store.save(snapshot()) }
        expectFailure(Failure.IO) { store.load() }

        assertEquals(FOREIGN, parent.readText())
        assertFalse(directory.exists())
    }

    @Test
    fun `directories at any fixed owned path are refused without recursive deletion`() {
        for (name in listOf(FINAL, TEMP, PENDING)) {
            val directory = temporary.newFolder()
            val before = if (name != FINAL) seed(directory) else null
            val obstacle = File(directory, name).apply { assertTrue(mkdir()) }
            val sentinel = File(obstacle, "foreign.txt").apply { writeText(FOREIGN) }
            val store = AnalysisStore(directory)

            expectFailure(Failure.UNSAFE_PATH) { store.load() }
            expectFailure(Failure.UNSAFE_PATH) { store.save(AnalysisSnapshot()) }

            assertTrue(obstacle.isDirectory)
            assertEquals(FOREIGN, sentinel.readText())
            if (before != null) assertContentEquals(before, File(directory, FINAL).readBytes())
            assertEquals(if (name == FINAL) setOf(FINAL) else setOf(FINAL, name), names(directory))
        }
    }

    @Test
    fun `failed recovery with a real temporary directory obstacle preserves pending and old valid bytes`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        val pending = File(directory, PENDING).apply { writeText("pending") }
        val obstacle = File(directory, TEMP).apply { assertTrue(mkdir()) }
        val sentinel = File(obstacle, "foreign.txt").apply { writeText(FOREIGN) }

        expectFailure(Failure.UNSAFE_PATH) { AnalysisStore(directory).save(AnalysisSnapshot()) }

        assertContentEquals(before, File(directory, FINAL).readBytes())
        assertEquals("pending", pending.readText())
        assertEquals(FOREIGN, sentinel.readText())
        expectFailure(Failure.UNSAFE_PATH) { AnalysisStore(directory).load() }
    }

    @Test
    fun `symlink at the store directory is refused without following its target`() {
        val holder = temporary.newFolder()
        val target = temporary.newFolder()
        val before = seed(target)
        val foreign = File(target, "foreign.txt").apply { writeText(FOREIGN) }
        val directory = File(holder, "analysis")
        Files.createSymbolicLink(directory.toPath(), target.toPath())
        val store = AnalysisStore(directory)

        expectFailure(Failure.UNSAFE_PATH) { store.load() }
        expectFailure(Failure.UNSAFE_PATH) { store.save(AnalysisSnapshot()) }

        assertTrue(Files.isSymbolicLink(directory.toPath()))
        assertContentEquals(before, File(target, FINAL).readBytes())
        assertEquals(FOREIGN, foreign.readText())
        assertEquals(setOf(FINAL, foreign.name), names(target))
    }

    @Test
    fun `symlink at any fixed owned path is refused without replacing the link or foreign target`() {
        for (name in listOf(FINAL, TEMP, PENDING)) {
            val directory = temporary.newFolder()
            val before = if (name != FINAL) seed(directory) else null
            val target = temporary.newFile().apply { writeText(FOREIGN) }
            val link = File(directory, name)
            Files.createSymbolicLink(link.toPath(), target.toPath())
            val store = AnalysisStore(directory)

            expectFailure(Failure.UNSAFE_PATH) { store.load() }
            expectFailure(Failure.UNSAFE_PATH) { store.save(AnalysisSnapshot()) }

            assertTrue(Files.isSymbolicLink(link.toPath()))
            assertEquals(FOREIGN, target.readText())
            if (before != null) assertContentEquals(before, File(directory, FINAL).readBytes())
            assertEquals(if (name == FINAL) setOf(FINAL) else setOf(FINAL, name), names(directory))
        }
    }

    @Test
    fun `content removed while it is being read is an IO failure rather than stale consent`() {
        for (whole in listOf(false, true)) {
            val directory = temporary.newFolder()
            seed(directory)
            val interfered = InterferedDirectory(directory, after = "read $FINAL") {
                assertTrue(File(directory, FINAL).delete())
                if (whole) assertTrue(directory.delete())
            }
            val store = AnalysisStore(interfered)

            expectFailure(Failure.IO) { store.load() }

            assertTrue(interfered.interfered)
            assertEquals(!whole, directory.exists())
            assertNull(store.load(), "the next read sees a store that has never been written")
        }
    }

    @Test
    fun `directory swapped for a link while it is being read is refused even when the target is complete`() {
        val directory = temporary.newFolder()
        seed(directory)
        val target = temporary.newFolder()
        seed(target)
        val store = AnalysisStore(InterferedDirectory(directory, after = "read $FINAL") {
            assertTrue(File(directory, FINAL).delete() && directory.delete())
            Files.createSymbolicLink(directory.toPath(), target.toPath())
        })

        expectFailure(Failure.UNSAFE_PATH) { store.load() }

        assertEquals(setOf(FINAL), names(target))
    }

    @Test
    fun `directory removed right after its creation is not acknowledged as saved`() {
        val directory = File(temporary.newFolder(), "analysis")
        val store = AnalysisStore(InterferedDirectory(directory, after = "mkdir analysis") { assertTrue(directory.delete()) })

        expectFailure(Failure.IO) { store.save(snapshot()) }

        assertFalse(directory.exists())
        store.save(snapshot())
        assertEquals(snapshot(), store.load())
    }

    @Test
    fun `owned files removed before the replacement keep the old snapshot and stay incomplete`() {
        val next = snapshot().copy(control = AnalysisControl(generation = 8L))
        for (name in listOf(TEMP, PENDING)) {
            val directory = temporary.newFolder()
            val before = seed(directory)
            val store = AnalysisStore(InterferedDirectory(directory, after = "write $TEMP") {
                assertTrue(File(directory, name).delete())
            })

            expectFailure(Failure.IO) { store.save(next) }

            assertContentEquals(before, File(directory, FINAL).readBytes())
            expectFailure(Failure.INCOMPLETE) { store.load() }
            store.save(next)
            assertEquals(next, store.load())
            assertEquals(setOf(FINAL), names(directory))
        }
    }

    @Test
    fun `owned files changed right after the replacement are not acknowledged as saved`() {
        val next = snapshot().copy(control = AnalysisControl(generation = 8L))
        val changes = mapOf<String, (File) -> Boolean>(TEMP to File::createNewFile, PENDING to File::delete)
        for ((name, change) in changes) {
            val directory = temporary.newFolder()
            seed(directory)
            val store = AnalysisStore(InterferedDirectory(directory, after = "move $TEMP") {
                assertTrue(change(File(directory, name)))
            })

            expectFailure(Failure.IO) { store.save(next) }

            assertContentEquals(AnalysisCodec.encode(next), File(directory, FINAL).readBytes())
            store.save(next)
            assertEquals(next, store.load())
            assertEquals(setOf(FINAL), names(directory))
        }
    }

    @Test
    fun `access refused by the platform is a visible IO failure without its details`() {
        val directory = temporary.newFolder()
        val before = seed(directory)
        fun refusing(after: String) =
            AnalysisStore(InterferedDirectory(directory, after) { throw SecurityException("refused $SECRET") })

        expectFailure(Failure.IO) { refusing("read $FINAL").load() }
        expectFailure(Failure.IO) { refusing("write $TEMP").save(AnalysisSnapshot()) }

        assertContentEquals(before, File(directory, FINAL).readBytes())
    }

    @Test
    fun `content that cannot be checked counts as different until access returns`() {
        val directory = temporary.newFolder()
        seed(directory)
        val store = AnalysisStore(InterferedDirectory(directory, "read $FINAL") {
            throw SecurityException("refused $SECRET")
        })

        assertTrue(store.holds(snapshot()))
        assertFalse(store.holds(snapshot()), "讀不到時交給 save() 處理")
        assertTrue(store.holds(snapshot()))
        assertFalse(store.holds(AnalysisSnapshot()))
    }

    private fun expectFailure(expected: Failure, action: () -> Unit): StoreException {
        val failure = assertFailsWith<StoreException>(block = action)
        assertEquals(expected, failure.failure)
        assertEquals("analysis store: ${expected.name}", failure.message)
        assertNull(failure.cause)
        assertFalse(failure.toString().contains(SECRET))
        return failure
    }

    private fun seed(directory: File, value: AnalysisSnapshot = snapshot()): ByteArray =
        AnalysisCodec.encode(value).also { File(directory, FINAL).writeBytes(it) }

    private fun names(directory: File): Set<String> = assertNotNull(directory.list()).toSet()

    private fun snapshot() = AnalysisSnapshot(
        pairs = listOf(ConfirmedPair(PairKey(" e\u0301 ", " é "), PairCategory.TYPO, 3L, 10L, 20L)),
        observations = listOf(EngineObservation(
            ObservationKey(ObservationKind.REJECTED, ObservationReason.INVALID_CODE_KEY, CodeKind.LIU,
                Language.TRADITIONAL, "synthetic-code", null), 2L, 30L, 40L)),
        control = AnalysisControl(enabled = true, consentVersion = 1, generation = 7L, dropped = 2L,
            pruned = 3L, clockRollback = 4L),
    )

    private fun shortPair(index: Int) = ConfirmedPair(
        PairKey("w${index.toString().padStart(4, '0')}", "correct"), PairCategory.UNKNOWN, 1L, 0L, 0L,
    )

    private companion object {
        const val FINAL = "snapshot.tsv"
        const val TEMP = "snapshot.tsv.tmp"
        const val PENDING = "snapshot.pending"
        const val MAX_BYTES = 1024 * 1024
        const val SECRET = "SYNTHETIC_PRIVATE_VALUE"
        const val FOREIGN = "unrelated synthetic content"
    }
}
