package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.Path
import java.security.MessageDigest
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertSame
import kotlin.test.assertTrue

class DoctorLocalReportArchiveTest {
    @Test
    fun `archive contains exactly the frozen UTF8 summary then the complete original ZIP`() = withFixture { fixture ->
        val summary = "本次儲存診斷失敗\r\n版本 0.0.0-test\n完整原始 ZIP\n"
        val target = RecordingTarget(onComplete = {
            assertTrue(it.outputClosed, "target completion requires a successfully closed output")
            fixture.assertSource(fixture.original)
        })

        assertEquals(
            DoctorStoreResult.Ok(Unit),
            DoctorLocalReportArchive.save(fixture.directory, fixture.info, summary, target),
        )

        val entries = unpack(target.bytes.toByteArray())
        assertEquals(listOf("summary.txt", "doctor/${fixture.info.fileName}"), entries.keys.toList())
        assertContentEquals(summary.toByteArray(Charsets.UTF_8), entries.getValue("summary.txt"))
        assertContentEquals(fixture.original, entries.getValue("doctor/${fixture.info.fileName}"))
        assertEquals(listOf(MANIFEST, MARK, EVENTS), unpack(fixture.original).keys.toList())
        assertEquals(listOf("validate", "open"), target.calls.take(2))
        assertEquals(listOf("close", "complete"), target.calls.takeLast(2))
        assertTrue("flush" in target.calls)
        assertFalse("discard" in target.calls)
        fixture.assertSource(fixture.original)
    }

    @Test
    fun `summary limits count UTF8 bytes reject empty or oversized text and never truncate`() = withFixture { fixture ->
        val summaries = listOf(
            "" to false,
            "a".repeat(16_385) to false,
            "界".repeat(5_462) to false,
            "a".repeat(16_384) to true,
            ("界".repeat(5_461) + "a") to true,
        )
        for ((summary, valid) in summaries) {
            val target = RecordingTarget()

            val result = DoctorLocalReportArchive.save(fixture.directory, fixture.info, summary, target)

            if (valid) {
                assertEquals(DoctorStoreResult.Ok(Unit), result)
                assertContentEquals(
                    summary.toByteArray(Charsets.UTF_8),
                    unpack(target.bytes.toByteArray()).getValue("summary.txt"),
                )
            } else {
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST), result)
                assertTrue(target.calls.isEmpty(), "invalid summary must not touch the target")
                assertEquals(0, target.bytes.size())
            }
            fixture.assertSource(fixture.original)
        }
    }

    @Test
    fun `invalid source or mismatched artifact metadata never touches the target`() {
        for (invalid in InvalidArtifact.entries) {
            withFixture { fixture ->
                var info = fixture.info
                when (invalid) {
                    InvalidArtifact.FILE_NAME -> info = info.copy(fileName = "../outside.zip")
                    InvalidArtifact.BYTE_COUNT -> info = info.copy(byteCount = info.byteCount + 1L)
                    InvalidArtifact.SHA256 -> info = info.copy(sha256 = "A".repeat(64))
                    InvalidArtifact.MISSING -> Files.delete(fixture.source)
                    InvalidArtifact.WRONG_BYTES -> Files.write(fixture.source, byteArrayOf(1, 2, 3))
                    InvalidArtifact.CORRUPT_CRC -> {
                        Files.delete(fixture.source)
                        val damaged = corruptFirstEntryData(fixture.original)
                        info = artifactInfo(damaged)
                        Files.write(fixture.directory.resolve(info.fileName), damaged)
                    }
                    InvalidArtifact.DIRECTORY -> {
                        Files.delete(fixture.source)
                        Files.createDirectory(fixture.source)
                    }
                    InvalidArtifact.SYMLINK -> {
                        val outside = fixture.root.resolve("outside.zip")
                        Files.write(outside, fixture.original)
                        Files.delete(fixture.source)
                        Files.createSymbolicLink(fixture.source, outside)
                    }
                }
                val candidate = fixture.directory.resolve(info.fileName)
                val before = children(fixture.directory)
                val sourceBefore = if (Files.isRegularFile(candidate)) Files.readAllBytes(candidate) else null
                val target = RecordingTarget()
                val reason = if (invalid == InvalidArtifact.SHA256) {
                    DoctorStoreFailure.INVALID_REQUEST
                } else {
                    DoctorStoreFailure.INVALID_SNAPSHOT
                }

                assertEquals(
                    DoctorStoreResult.Error(reason),
                    DoctorLocalReportArchive.save(fixture.directory, info, "摘要", target),
                    invalid.name,
                )

                assertTrue(target.calls.isEmpty(), "${invalid.name} must not touch the target")
                assertEquals(0, target.bytes.size())
                assertEquals(before, children(fixture.directory))
                if (sourceBefore != null) assertContentEquals(sourceBefore, Files.readAllBytes(candidate))
                if (invalid == InvalidArtifact.SYMLINK) assertTrue(Files.isSymbolicLink(candidate))
                if (invalid == InvalidArtifact.DIRECTORY) {
                    assertTrue(Files.isDirectory(candidate, LinkOption.NOFOLLOW_LINKS))
                }
            }
        }
    }

    @Test
    fun `target failures never report success and cleanup cannot replace the original typed failure`() = withFixture { fixture ->
        for (stage in FailureStage.entries) {
            for (failure in TargetFailure.entries) {
                val target = RecordingTarget(
                    failAt = stage,
                    failure = { failure.exception() },
                    discardFailure = { IllegalStateException("synthetic cleanup failure") },
                )

                assertEquals(
                    DoctorStoreResult.Error(failure.reason),
                    DoctorLocalReportArchive.save(fixture.directory, fixture.info, "摘要", target),
                    "$stage $failure",
                )

                assertTrue(stage.call in target.calls, "$stage must be the exercised failure")
                assertEquals(1, target.calls.count { it == "discard" })
                assertEquals(if (stage == FailureStage.COMPLETE) 1 else 0, target.calls.count { it == "complete" })
                if (stage == FailureStage.COMPLETE) {
                    assertTrue(target.outputClosed)
                    assertTrue(target.calls.indexOf("close") < target.calls.indexOf("complete"))
                }
                fixture.assertSource(fixture.original)
            }
        }
    }

    @Test
    fun `a rejected target or unavailable output is not completed and retains the source`() = withFixture { fixture ->
        for (rejectValidation in listOf(true, false)) {
            val target = RecordingTarget(valid = !rejectValidation, nullOutput = !rejectValidation)
            val reason = if (rejectValidation) DoctorStoreFailure.INVALID_REQUEST else DoctorStoreFailure.IO_ERROR

            assertEquals(
                DoctorStoreResult.Error(reason),
                DoctorLocalReportArchive.save(fixture.directory, fixture.info, "摘要", target),
            )

            assertEquals("validate", target.calls.first())
            assertEquals(if (rejectValidation) 0 else 1, target.calls.count { it == "open" })
            assertFalse("complete" in target.calls)
            assertEquals(1, target.calls.count { it == "discard" })
            fixture.assertSource(fixture.original)
        }
    }

    @Test
    fun `source changes after inspection are caught by both streaming hash and size checks`() {
        for (sameSize in listOf(true, false)) {
            withFixture { fixture ->
                val replacement = zipBytes(if (sameSize) "{\"event\":2}\n".toByteArray() else ByteArray(40_000) { 7 })
                if (sameSize) assertEquals(fixture.original.size, replacement.size)
                assertFalse(fixture.info.sha256 == sha256(replacement))
                val target = RecordingTarget(onOpen = { Files.write(fixture.source, replacement) })

                assertEquals(
                    DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR),
                    DoctorLocalReportArchive.save(fixture.directory, fixture.info, "摘要", target),
                )

                assertTrue("open" in target.calls, "mutation must occur after successful initial inspection")
                assertFalse("complete" in target.calls)
                assertEquals(1, target.calls.count { it == "discard" })
                fixture.assertSource(replacement)
            }
        }
    }

    @Test
    fun `a source that shrinks after inspection is rejected by its size`() = withFixture { fixture ->
        val replacement = zipBytes(ByteArray(0))
        assertTrue(replacement.size < fixture.original.size)
        val target = RecordingTarget(onOpen = { Files.write(fixture.source, replacement) })

        assertEquals(
            DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR),
            DoctorLocalReportArchive.save(fixture.directory, fixture.info, "摘要", target),
        )

        assertFalse("complete" in target.calls)
        assertEquals(1, target.calls.count { it == "discard" })
        fixture.assertSource(replacement)
    }

    @Test
    fun `an Error thrown by the target escapes only after the partial output is discarded`() = withFixture { fixture ->
        val failure = AssertionError("synthetic fatal failure")
        val target = RecordingTarget(onOpen = { throw failure })

        assertSame(failure, assertFailsWith<AssertionError> {
            DoctorLocalReportArchive.save(fixture.directory, fixture.info, "摘要", target)
        })

        assertFalse("complete" in target.calls)
        assertEquals(1, target.calls.count { it == "discard" })
        fixture.assertSource(fixture.original)
    }

    @Test
    fun `multi chunk archive writes are bounded and successful packaging keeps its source`() {
        withFixture(Random(17).nextBytes(131_073)) { fixture ->
            val target = RecordingTarget(maxWriteBytes = 8_192)

            assertEquals(
                DoctorStoreResult.Ok(Unit),
                DoctorLocalReportArchive.save(fixture.directory, fixture.info, "摘要", target),
            )

            assertTrue(target.writeLengths.size > 1)
            assertTrue(target.writeLengths.all { it in 1..8_192 })
            assertContentEquals(
                fixture.original,
                unpack(target.bytes.toByteArray()).getValue("doctor/${fixture.info.fileName}"),
            )
            fixture.assertSource(fixture.original)
        }
    }

    private class RecordingTarget(
        private val valid: Boolean = true,
        private val nullOutput: Boolean = false,
        private val failAt: FailureStage? = null,
        private val failure: () -> Exception = { IOException("synthetic target failure") },
        private val discardFailure: (() -> Exception)? = null,
        private val maxWriteBytes: Int = Int.MAX_VALUE,
        private val onOpen: () -> Unit = {},
        private val onComplete: (RecordingTarget) -> Unit = {},
    ) : DoctorExportTarget {
        val calls = mutableListOf<String>()
        val bytes = ByteArrayOutputStream()
        val writeLengths = mutableListOf<Int>()
        var outputClosed = false
            private set

        override fun validate(): Boolean {
            visit(FailureStage.VALIDATE)
            return valid
        }

        override fun open(): OutputStream? {
            visit(FailureStage.OPEN)
            if (nullOutput) return null
            onOpen()
            return object : OutputStream() {
                override fun write(value: Int) = write(byteArrayOf(value.toByte()), 0, 1)

                override fun write(buffer: ByteArray, offset: Int, length: Int) {
                    visit(FailureStage.WRITE)
                    if (length > maxWriteBytes) throw IOException("write exceeds bounded chunk")
                    if (length > 0) writeLengths += length
                    bytes.write(buffer, offset, length)
                }

                override fun flush() = visit(FailureStage.FLUSH)

                override fun close() {
                    visit(FailureStage.CLOSE)
                    outputClosed = true
                }
            }
        }

        override fun complete() {
            visit(FailureStage.COMPLETE)
            onComplete(this)
        }

        override fun discard() {
            calls += "discard"
            discardFailure?.let { throw it() }
        }

        private fun visit(stage: FailureStage) {
            calls += stage.call
            if (failAt == stage) throw failure()
        }
    }

    private class Fixture(val root: Path, events: ByteArray) {
        val directory: Path = Files.createDirectory(root.resolve("reports"))
        val original = zipBytes(events)
        val info = artifactInfo(original)
        val source: Path = directory.resolve(info.fileName)

        init {
            Files.write(source, original)
            assertEquals(DoctorStoreResult.Ok(info), DoctorReportArtifactTarget.inspect(directory, info.sha256))
        }

        fun assertSource(expected: ByteArray) {
            assertTrue(Files.isRegularFile(source, LinkOption.NOFOLLOW_LINKS))
            assertContentEquals(expected, Files.readAllBytes(source))
            assertEquals(setOf(source), children(directory))
        }
    }

    private enum class InvalidArtifact { FILE_NAME, BYTE_COUNT, SHA256, MISSING, WRONG_BYTES, CORRUPT_CRC, DIRECTORY, SYMLINK }
    private enum class FailureStage(val call: String) {
        VALIDATE("validate"), OPEN("open"), WRITE("write"), FLUSH("flush"), CLOSE("close"), COMPLETE("complete"),
    }
    private enum class TargetFailure(val reason: DoctorStoreFailure) {
        IO(DoctorStoreFailure.IO_ERROR),
        SECURITY(DoctorStoreFailure.PERMISSION_DENIED),
        PROVIDER_RUNTIME(DoctorStoreFailure.IO_ERROR);

        fun exception(): Exception = when (this) {
            IO -> IOException("synthetic IO failure")
            SECURITY -> SecurityException("synthetic permission failure")
            PROVIDER_RUNTIME -> IllegalStateException("synthetic provider failure")
        }
    }

    companion object {
        private const val MANIFEST = "doctor/manifest-v1.json"
        private const val MARK = "doctor/mark-v1.json"
        private const val EVENTS = "doctor/events-v1.jsonl"

        private fun withFixture(events: ByteArray = "{\"event\":1}\n".toByteArray(), block: (Fixture) -> Unit) {
            val root = Files.createTempDirectory("doctor-local-report")
            try {
                block(Fixture(root, events))
            } finally {
                root.toFile().deleteRecursively()
            }
        }

        private fun artifactInfo(bytes: ByteArray): DoctorReportArtifactInfo {
            val digest = sha256(bytes)
            return DoctorReportArtifactInfo("doctor-report-$digest.zip", bytes.size.toLong(), digest)
        }

        private fun sha256(bytes: ByteArray): String =
            MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it.toInt() and 0xff) }

        private fun children(directory: Path): Set<Path> = Files.list(directory).use { paths ->
            paths.iterator().asSequence().toSet()
        }

        private fun unpack(bytes: ByteArray): Map<String, ByteArray> = ZipInputStream(bytes.inputStream()).use { zip ->
            val entries = linkedMapOf<String, ByteArray>()
            while (true) {
                val entry = zip.nextEntry ?: break
                assertFalse(entry.isDirectory)
                assertFalse(entry.name in entries, "duplicate entry")
                entries[entry.name] = zip.readBytes()
                zip.closeEntry()
            }
            entries
        }

        private fun zipBytes(events: ByteArray): ByteArray {
            val output = ByteArrayOutputStream()
            val entries = linkedMapOf(
                MANIFEST to "{\"schema\":1}\n".toByteArray(),
                MARK to "{\"issueTimeMs\":1700000000000}\n".toByteArray(),
                EVENTS to events,
            )
            ZipOutputStream(output).use { zip ->
                for ((name, bytes) in entries) {
                    zip.putNextEntry(ZipEntry(name).apply {
                        time = 0L
                        method = ZipEntry.STORED
                        size = bytes.size.toLong()
                        compressedSize = size
                        crc = CRC32().apply { update(bytes) }.value
                    })
                    zip.write(bytes)
                    zip.closeEntry()
                }
            }
            return output.toByteArray()
        }

        private fun corruptFirstEntryData(original: ByteArray): ByteArray {
            fun unsignedShort(offset: Int): Int =
                (original[offset].toInt() and 0xff) or ((original[offset + 1].toInt() and 0xff) shl 8)
            val dataOffset = 30 + unsignedShort(26) + unsignedShort(28)
            return original.copyOf().apply { this[dataOffset] = (this[dataOffset].toInt() xor 1).toByte() }
        }
    }
}
