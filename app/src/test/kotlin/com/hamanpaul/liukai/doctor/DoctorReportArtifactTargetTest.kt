package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.DoctorBuildMetadata
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEventCodec
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorExportWindow
import com.hamanpaul.liukai.core.doctor.DoctorInputScope
import com.hamanpaul.liukai.core.doctor.DoctorStore
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.doctor.DoctorStoreLimits
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import java.io.ByteArrayOutputStream
import java.io.FilterOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.Path
import java.nio.file.attribute.FileTime
import java.nio.file.attribute.PosixFilePermission
import java.security.MessageDigest
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class DoctorReportArtifactTargetTest {
    @Test
    fun `writer pins the exact complete custom window ZIP and retains all raw history`() {
        withFixture { fixture ->
            val selected = fixture.clock.wall + 10_000L
            val window = DoctorExportWindow(beforeMs = 2_000L, afterMs = 3_000L)
            listOf(-2_001L, -2_000L, 0L, 3_000L, 3_001L).forEach { offset ->
                fixture.appendTouch(selected + offset)
            }
            fixture.clock.wall = selected + 5_000L
            val history = fixture.records()
            val mark = fixture.store.markIssue(selected, window).okValue()
            val prepared = fixture.writer.prepareReportExport(mark).okValue()
            assertEquals(selected - window.beforeMs, prepared.preview.windowStartMs)
            assertEquals(selected + window.afterMs, prepared.preview.windowEndMs)
            assertEquals(3, prepared.preview.recordCount)
            val source = fixture.sourceArchive()
            val original = Files.readAllBytes(source)
            val originalEntries = storedEntries(original)
            val decoded = DoctorEventCodec.decodeJsonl(
                originalEntries.getValue(EVENTS).toString(Charsets.UTF_8),
            )
            assertNull(decoded.failure)
            assertEquals(
                history.filter { it.wallUtcMs in selected - 2_000L..selected + 3_000L },
                decoded.events.map { it.event },
            )
            val markText = originalEntries.getValue(MARK).toString(Charsets.UTF_8)
            assertTrue(markText.contains("\"selectedIssueTimeMs\":$selected"))
            assertTrue(markText.contains("\"beforeMs\":2000"))
            assertTrue(markText.contains("\"afterMs\":3000"))
            val target = DoctorReportArtifactTarget(fixture.reportDirectory)

            assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.saveReportExport(prepared.handle, target))

            val info = assertNotNull(target.committedInfo, "a successful pin must publish durable Info")
            val pinned = fixture.assertArtifact(info, original)
            assertEquals(originalEntries.keys, storedEntries(Files.readAllBytes(pinned)).keys)
            assertFalse(Files.exists(source))
            assertEquals(history, fixture.records())
            fixture.appendTouch(fixture.clock.wall + 10_000L)
            assertEquals(history.size + 1, fixture.records().size)
            assertTrue(original.contentEquals(Files.readAllBytes(pinned)))
            assertEquals(info, DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256).okValue())
        }
    }

    @Test
    fun `constructor has no IO and closing a stage cannot publish before complete`() {
        withFixture { fixture ->
            val prepared = fixture.prepareReport()
            val original = Files.readAllBytes(fixture.sourceArchive())
            val operations = mutableListOf<DoctorReportArtifactIoOperation>()
            val target = DoctorReportArtifactTarget(fixture.reportDirectory, ioFault = { operations += it })
            assertFalse(Files.exists(fixture.reportDirectory))
            assertTrue(target.validate())
            val output = assertNotNull(target.open())
            val stage = children(fixture.reportDirectory)
            assertEquals(1, stage.size, "open must create exactly its own stage")
            assertEquals(fixture.reportDirectory, stage.single().parent)
            assertTrue(Files.isRegularFile(stage.single(), LinkOption.NOFOLLOW_LINKS))
            output.write(original)

            assertFailsWith<IOException> { target.complete() }
            assertNull(target.committedInfo)
            assertTrue(operations.isEmpty(), "an open stream cannot reach a durability step")
            output.flush()
            output.close()
            assertNull(target.committedInfo)
            assertTrue(digestFiles(fixture.reportDirectory).isEmpty())
            assertTrue(operations.isEmpty(), "close only closes the stage")

            target.complete()

            val info = assertNotNull(target.committedInfo)
            fixture.assertArtifact(info, original)
            assertEquals<List<DoctorReportArtifactIoOperation>>(DoctorReportArtifactIoOperation.entries, operations)
            assertFalse(Files.exists(stage.single()))
            assertTrue(Files.exists(fixture.sourceArchive()), "direct target IO cannot consume a writer source")
            assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.cancelReportExport(prepared.handle))
        }
    }

    @Test
    fun `a stage whose close failed is never published even when every byte reads back`() {
        withFixture { fixture ->
            fixture.prepareReport()
            val original = Files.readAllBytes(fixture.sourceArchive())
            val operations = mutableListOf<DoctorReportArtifactIoOperation>()
            val target = DoctorReportArtifactTarget(fixture.reportDirectory, ioFault = { operations += it })
            val output = assertNotNull(target.open())
            // 有些檔案系統到關閉時才回報寫入失敗；本機檔案系統做不出來，改由底層輸出丟出。
            val delegate = output.javaClass.getDeclaredField("delegate").apply { isAccessible = true }
            delegate.set(output, object : FilterOutputStream(delegate.get(output) as OutputStream) {
                override fun close() {
                    super.close()
                    throw IOException("synthetic close failure")
                }
            })
            output.write(original)
            assertFailsWith<IOException> { output.close() }
            output.close()
            assertContentEquals(original, Files.readAllBytes(children(fixture.reportDirectory).single()))

            assertFailsWith<IOException> { target.complete() }

            assertNull(target.committedInfo)
            assertTrue(operations.isEmpty(), "a failed close cannot reach a durability step")
            target.discard()
            assertTrue(children(fixture.reportDirectory).isEmpty())
        }
    }

    @Test
    fun `force and move failures leave no ACK preserve the source and permit an exact retry`() {
        for (failureAt in DoctorReportArtifactIoOperation.entries) {
            withFixture { fixture ->
                val history = fixture.records()
                val prepared = fixture.prepareReport()
                val source = fixture.sourceArchive()
                val original = Files.readAllBytes(source)
                val expectedHash = sha256(original)
                val operations = mutableListOf<DoctorReportArtifactIoOperation>()
                val target = DoctorReportArtifactTarget(fixture.reportDirectory, ioFault = { operation ->
                    operations += operation
                    if (operation == failureAt) throw IOException("synthetic $failureAt failure")
                })

                assertEquals(
                    DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR),
                    fixture.writer.saveReportExport(prepared.handle, target),
                    failureAt.name,
                )

                assertNull(target.committedInfo)
                assertEquals(DoctorReportArtifactIoOperation.entries.take(failureAt.ordinal + 1), operations)
                assertTrue(Files.isRegularFile(source))
                assertTrue(original.contentEquals(Files.readAllBytes(source)))
                assertEquals(history, fixture.records())
                val candidates = digestFiles(fixture.reportDirectory)
                if (failureAt == DoctorReportArtifactIoOperation.FORCE_DIRECTORY) {
                    assertEquals(setOf(fixture.reportDirectory.resolve(fileName(expectedHash))), candidates)
                    assertTrue(original.contentEquals(Files.readAllBytes(candidates.single())))
                    storedEntries(Files.readAllBytes(candidates.single()))
                } else {
                    assertTrue(candidates.isEmpty(), "pre-move failure cannot leave a partial digest file")
                }
                assertEquals(candidates, children(fixture.reportDirectory), "discard removes only failed staging")
                val retry = DoctorReportArtifactTarget(fixture.reportDirectory)

                assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.saveReportExport(prepared.handle, retry))

                val info = assertNotNull(retry.committedInfo)
                fixture.assertArtifact(info, original)
                assertEquals(1, digestFiles(fixture.reportDirectory).size)
                assertFalse(Files.exists(source))
                assertEquals(history, fixture.records())
            }
        }
    }

    @Test
    fun `a completion interrupted after publishing cannot be acknowledged by repeating it on the same target`() {
        withFixture { fixture ->
            fixture.prepareReport()
            val original = Files.readAllBytes(fixture.sourceArchive())
            var failing = true
            val target = DoctorReportArtifactTarget(fixture.reportDirectory, ioFault = { operation ->
                if (failing && operation == DoctorReportArtifactIoOperation.FORCE_DIRECTORY) throw IOException("synthetic")
            })
            assertNotNull(target.open()).use { it.write(original) }
            assertFailsWith<IOException> { target.complete() }
            failing = false

            assertFailsWith<IOException> { target.complete() }

            assertNull(target.committedInfo)
            target.discard()
            val published = fixture.reportDirectory.resolve(fileName(sha256(original)))
            assertEquals(setOf(published), children(fixture.reportDirectory), "discard keeps the complete digest file")
        }
    }

    @Test
    fun `a new report directory requires its parent to sync before durable ACK and source cleanup`() {
        withFixture { fixture ->
            val history = fixture.records()
            val prepared = fixture.prepareReport()
            val source = fixture.sourceArchive()
            val original = Files.readAllBytes(source)
            val parent = fixture.reportDirectory.parent
            val permissions = Files.getPosixFilePermissions(parent)
            assertTrue(permissions.containsAll(setOf(
                PosixFilePermission.OWNER_READ,
                PosixFilePermission.OWNER_WRITE,
                PosixFilePermission.OWNER_EXECUTE,
            )))
            val noRead = permissions - setOf(
                PosixFilePermission.OWNER_READ,
                PosixFilePermission.GROUP_READ,
                PosixFilePermission.OTHERS_READ,
            )
            var reachedDirectoryForce = false
            val target = DoctorReportArtifactTarget(fixture.reportDirectory, ioFault = { operation ->
                if (operation == DoctorReportArtifactIoOperation.FORCE_DIRECTORY) {
                    reachedDirectoryForce = true
                    Files.setPosixFilePermissions(parent, noRead)
                    assertEquals(noRead, Files.getPosixFilePermissions(parent))
                }
            })
            val result = try {
                fixture.writer.saveReportExport(prepared.handle, target)
            } finally {
                Files.setPosixFilePermissions(parent, permissions)
            }

            assertTrue(reachedDirectoryForce)
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.IO_ERROR), result)
            assertNull(target.committedInfo, "a newly created report directory needs a durable parent entry")
            assertTrue(Files.isRegularFile(source))
            assertTrue(original.contentEquals(Files.readAllBytes(source)))
            assertEquals(history, fixture.records())
            val candidate = fixture.reportDirectory.resolve(fileName(sha256(original)))
            assertTrue(Files.isRegularFile(candidate, LinkOption.NOFOLLOW_LINKS))
            assertTrue(original.contentEquals(Files.readAllBytes(candidate)))
            storedEntries(Files.readAllBytes(candidate))
            assertEquals(setOf(candidate), children(fixture.reportDirectory))
            val retry = DoctorReportArtifactTarget(fixture.reportDirectory)

            assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.saveReportExport(prepared.handle, retry))

            fixture.assertArtifact(assertNotNull(retry.committedInfo), original)
            assertFalse(Files.exists(source))
            assertEquals(history, fixture.records())
            assertEquals(setOf(candidate), children(fixture.reportDirectory))
        }
    }

    @Test
    fun `source cleanup failure retains committed Info and complete report while remaining visible`() {
        withFixture { fixture ->
            val history = fixture.records()
            val prepared = fixture.prepareReport()
            val source = fixture.sourceArchive()
            val original = Files.readAllBytes(source)
            val exportDirectory = source.parent
            val permissions = Files.getPosixFilePermissions(exportDirectory)
            assertTrue(permissions.containsAll(setOf(
                PosixFilePermission.OWNER_READ,
                PosixFilePermission.OWNER_WRITE,
                PosixFilePermission.OWNER_EXECUTE,
            )))
            val noWrite = permissions - setOf(
                PosixFilePermission.OWNER_WRITE,
                PosixFilePermission.GROUP_WRITE,
                PosixFilePermission.OTHERS_WRITE,
            )
            val target = DoctorReportArtifactTarget(fixture.reportDirectory, ioFault = { operation ->
                if (operation == DoctorReportArtifactIoOperation.FORCE_DIRECTORY) {
                    Files.setPosixFilePermissions(exportDirectory, noWrite)
                    assertEquals(noWrite, Files.getPosixFilePermissions(exportDirectory))
                }
            })
            val result = try {
                fixture.writer.saveReportExport(prepared.handle, target)
            } finally {
                Files.setPosixFilePermissions(exportDirectory, permissions)
            }

            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED), result)
            val info = assertNotNull(target.committedInfo, "cleanup failure cannot erase an acknowledged pin")
            val pinned = fixture.assertArtifact(info, original)
            assertTrue(Files.isRegularFile(source))
            assertTrue(original.contentEquals(Files.readAllBytes(source)))
            assertEquals(history, fixture.records())
            assertTrue(fixture.store.status().tempBytes > 0L)

            assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.cancelReportExport(prepared.handle))

            assertFalse(Files.exists(source))
            assertTrue(original.contentEquals(Files.readAllBytes(pinned)))
            assertEquals(info, target.committedInfo)
            assertEquals(info, DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256).okValue())
            assertEquals(history, fixture.records())
        }
    }

    @Test
    fun `cancel expiry and a new writer clean temporary exports without deleting pinned reports`() {
        for (cleanup in TemporaryCleanup.entries) {
            withFixture { fixture ->
                val target = fixture.pinReport()
                val info = assertNotNull(target.committedInfo)
                val pinned = fixture.reportDirectory.resolve(info.fileName)
                assertTrue(Files.isRegularFile(pinned))
                val original = Files.readAllBytes(pinned)
                val history = fixture.records()
                val later = fixture.prepareReport()
                val source = fixture.sourceArchive()

                when (cleanup) {
                    TemporaryCleanup.CANCEL -> assertEquals(
                        DoctorStoreResult.Ok(Unit), fixture.writer.cancelReportExport(later.handle),
                    )
                    TemporaryCleanup.EXPIRE -> {
                        fixture.clock.wall = later.handle.expiresAtMs
                        val expiredTarget = DoctorReportArtifactTarget(fixture.reportDirectory)
                        assertEquals(
                            DoctorStoreResult.Error(DoctorStoreFailure.EXPORT_EXPIRED),
                            fixture.writer.saveReportExport(later.handle, expiredTarget),
                        )
                        assertNull(expiredTarget.committedInfo)
                    }
                    TemporaryCleanup.NEW_WRITER -> fixture.newWriter()
                }

                assertFalse(Files.exists(source), cleanup.name)
                assertEquals(info, DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256).okValue())
                fixture.assertArtifact(info, original)
                assertEquals(history, fixture.records())
                assertEquals(setOf(pinned), children(fixture.reportDirectory))
            }
        }
    }

    @Test
    fun `a per report byte cap rejects the whole copy and permits a full unchanged retry`() {
        withFixture { fixture ->
            val history = fixture.records()
            val prepared = fixture.prepareReport()
            val source = fixture.sourceArchive()
            val original = Files.readAllBytes(source)
            val target = DoctorReportArtifactTarget(fixture.reportDirectory, maxBytes = original.size.toLong() - 1L)

            assertTrue(fixture.writer.saveReportExport(prepared.handle, target) is DoctorStoreResult.Error)

            assertNull(target.committedInfo)
            assertTrue(Files.isRegularFile(source))
            assertTrue(original.contentEquals(Files.readAllBytes(source)))
            assertTrue(digestFiles(fixture.reportDirectory).isEmpty())
            assertEquals(history, fixture.records())
            val retry = DoctorReportArtifactTarget(fixture.reportDirectory, maxBytes = original.size.toLong())

            assertEquals(DoctorStoreResult.Ok(Unit), fixture.writer.saveReportExport(prepared.handle, retry))

            fixture.assertArtifact(assertNotNull(retry.committedInfo), original)
            assertEquals(history, fixture.records())
        }
    }

    @Test
    fun `an existing digest is reused only when its regular file bytes match and is never overwritten`() {
        for (existing in ExistingDigest.entries) {
            withFixture { fixture ->
                val prepared = fixture.prepareReport()
                val source = fixture.sourceArchive()
                val original = Files.readAllBytes(source)
                val expectedHash = sha256(original)
                Files.createDirectories(fixture.reportDirectory)
                val candidate = fixture.reportDirectory.resolve(fileName(expectedHash))
                val outside = fixture.root.resolve("outside.zip")
                val badBytes = byteArrayOf(4, 3, 2, 1)
                when (existing) {
                    ExistingDigest.MATCHING -> {
                        Files.write(candidate, original)
                        Files.setLastModifiedTime(candidate, FileTime.fromMillis(1_600_000_000_000L))
                    }
                    ExistingDigest.MISMATCHING -> Files.write(candidate, badBytes)
                    ExistingDigest.SYMLINK -> {
                        Files.write(outside, original)
                        Files.createSymbolicLink(candidate, outside)
                    }
                    ExistingDigest.DIRECTORY -> Files.createDirectory(candidate)
                }
                val originalModified = Files.getLastModifiedTime(candidate, LinkOption.NOFOLLOW_LINKS)
                val operations = mutableListOf<DoctorReportArtifactIoOperation>()
                val target = DoctorReportArtifactTarget(fixture.reportDirectory, ioFault = { operations += it })

                val result = fixture.writer.saveReportExport(prepared.handle, target)

                if (existing == ExistingDigest.MATCHING) {
                    assertEquals(DoctorStoreResult.Ok(Unit), result)
                    fixture.assertArtifact(assertNotNull(target.committedInfo), original)
                    assertFalse(Files.exists(source))
                } else {
                    assertTrue(result is DoctorStoreResult.Error, existing.name)
                    assertNull(target.committedInfo)
                    assertTrue(Files.isRegularFile(source))
                    assertTrue(original.contentEquals(Files.readAllBytes(source)))
                    when (existing) {
                        ExistingDigest.MISMATCHING -> assertTrue(badBytes.contentEquals(Files.readAllBytes(candidate)))
                        ExistingDigest.SYMLINK -> {
                            assertTrue(Files.isSymbolicLink(candidate))
                            assertEquals(outside, Files.readSymbolicLink(candidate))
                            assertTrue(original.contentEquals(Files.readAllBytes(outside)))
                        }
                        ExistingDigest.DIRECTORY -> assertTrue(Files.isDirectory(candidate, LinkOption.NOFOLLOW_LINKS))
                        ExistingDigest.MATCHING -> error("handled above")
                    }
                }
                assertEquals(originalModified, Files.getLastModifiedTime(candidate, LinkOption.NOFOLLOW_LINKS))
                assertFalse(operations.contains(DoctorReportArtifactIoOperation.MOVE_TO_DIGEST))
            }
        }
    }

    @Test
    fun `inspect derives only a lowercase digest filename applies the cap and never scans other files`() {
        withFixture { fixture ->
            val target = fixture.pinReport()
            val info = assertNotNull(target.committedInfo)
            val pinned = fixture.reportDirectory.resolve(info.fileName)
            assertTrue(Files.isRegularFile(pinned))
            val original = Files.readAllBytes(pinned)
            assertEquals(
                info,
                DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256, info.byteCount).okValue(),
            )
            val invalidDigests = listOf(
                "", "0".repeat(63), "0".repeat(65), "g".repeat(64), "A".repeat(64),
                "../${info.sha256}", "${info.sha256}/../outside", "${info.sha256}\\..\\outside",
                "${info.sha256}.zip", info.fileName,
            )
            val before = children(fixture.reportDirectory)
            invalidDigests.forEach { digest ->
                assertTrue(DoctorReportArtifactTarget.inspect(fixture.reportDirectory, digest) is DoctorStoreResult.Error)
            }
            assertTrue(
                DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256, info.byteCount - 1L)
                    is DoctorStoreResult.Error,
            )
            assertEquals(before, children(fixture.reportDirectory))
            assertTrue(original.contentEquals(Files.readAllBytes(pinned)))

            val unrelated = fixture.reportDirectory.resolve("unrelated.zip")
            Files.move(pinned, unrelated)
            assertTrue(DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256) is DoctorStoreResult.Error)
            assertTrue(original.contentEquals(Files.readAllBytes(unrelated)))
            assertFalse(Files.exists(pinned))
        }
    }

    @Test
    fun `inspect validates the full hash entry names STORED size and computed CRC without changing files`() {
        for (corruption in Corruption.entries) {
            withFixture { fixture ->
                val target = fixture.pinReport()
                val info = assertNotNull(target.committedInfo)
                val pinned = fixture.reportDirectory.resolve(info.fileName)
                assertTrue(Files.isRegularFile(pinned))
                val original = Files.readAllBytes(pinned)
                assertEquals(info, DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256).okValue())
                val entries = storedEntries(original)
                val damaged = when (corruption) {
                    Corruption.HASH_MISMATCH -> zipBytes(
                        entries + (EVENTS to (entries.getValue(EVENTS) + byteArrayOf('\n'.code.toByte()))),
                    )
                    Corruption.BAD_CRC -> corruptFirstEntryData(original)
                    Corruption.WRONG_NAME -> zipBytes(entries.mapKeys { (name, _) ->
                        if (name == EVENTS) "doctor/unexpected.jsonl" else name
                    })
                    Corruption.EXTRA_ENTRY -> zipBytes(entries + ("doctor/unexpected.json" to byteArrayOf(1)))
                    Corruption.DEFLATED -> zipBytes(entries, method = ZipEntry.DEFLATED)
                    Corruption.NOT_ZIP -> byteArrayOf(1, 2, 3, 4)
                    Corruption.SYMLINK -> original
                }
                if (corruption == Corruption.HASH_MISMATCH) {
                    storedEntries(damaged)
                    assertTrue(info.sha256 != sha256(damaged))
                }
                val expectedHash = if (corruption == Corruption.HASH_MISMATCH) info.sha256 else sha256(damaged)
                val candidate = fixture.reportDirectory.resolve(fileName(expectedHash))
                if (corruption == Corruption.SYMLINK) {
                    val outside = fixture.root.resolve("outside.zip")
                    Files.write(outside, original)
                    Files.delete(candidate)
                    Files.createSymbolicLink(candidate, outside)
                } else {
                    Files.write(candidate, damaged)
                }

                assertTrue(
                    DoctorReportArtifactTarget.inspect(fixture.reportDirectory, expectedHash) is DoctorStoreResult.Error,
                    corruption.name,
                )

                if (corruption == Corruption.SYMLINK) assertTrue(Files.isSymbolicLink(candidate))
                assertTrue(damaged.contentEquals(Files.readAllBytes(candidate)))
                if (candidate != pinned) assertTrue(original.contentEquals(Files.readAllBytes(pinned)))
            }
        }
    }

    @Test
    fun `discard is idempotent closes only its own stage and preserves pins and foreign files`() {
        withFixture { fixture ->
            val committedTarget = fixture.pinReport()
            val info = assertNotNull(committedTarget.committedInfo)
            val pinned = fixture.reportDirectory.resolve(info.fileName)
            assertTrue(Files.isRegularFile(pinned))
            val original = Files.readAllBytes(pinned)
            val foreign = fixture.reportDirectory.resolve(".doctor-report-foreign-stage.tmp")
            val foreignBytes = byteArrayOf(7, 8, 9)
            Files.write(foreign, foreignBytes)
            val before = children(fixture.reportDirectory)
            val target = DoctorReportArtifactTarget(fixture.reportDirectory)
            assertTrue(target.validate())
            val output = assertNotNull(target.open())
            output.write(byteArrayOf(1, 2, 3))
            val ownedStage = children(fixture.reportDirectory) - before
            assertEquals(1, ownedStage.size)
            assertEquals(fixture.reportDirectory, ownedStage.single().parent)

            assertNull(runCatching { repeat(2) { target.discard() } }.exceptionOrNull())
            assertNull(runCatching { repeat(2) { committedTarget.discard() } }.exceptionOrNull())

            assertNull(target.committedInfo)
            assertEquals(info, committedTarget.committedInfo)
            assertEquals(before, children(fixture.reportDirectory))
            assertFalse(Files.exists(ownedStage.single()))
            assertTrue(foreignBytes.contentEquals(Files.readAllBytes(foreign)))
            fixture.assertArtifact(info, original)
            assertEquals(info, DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256).okValue())
        }
    }

    @Test
    fun `public artifact stream validates limits lifecycle byte writes and rejected argument ranges`() {
        for (limit in listOf(0L, DoctorStoreLimits.DEFAULT.maxExportBytes + 1L)) {
            withFixture { fixture ->
                val target = DoctorReportArtifactTarget(fixture.reportDirectory, maxBytes = limit)
                assertFalse(target.validate())
                assertNull(target.open())
                assertFalse(Files.exists(fixture.reportDirectory))
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_REQUEST),
                    DoctorReportArtifactTarget.inspect(fixture.reportDirectory, "0".repeat(64), limit))
            }
        }
        withFixture { fixture ->
            val target = DoctorReportArtifactTarget(fixture.reportDirectory)
            assertFailsWith<IOException> { target.complete() }
            assertFalse(Files.exists(fixture.reportDirectory))
            assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.INVALID_SNAPSHOT),
                DoctorReportArtifactTarget.inspect(fixture.reportDirectory, "0".repeat(64)))
            fixture.prepareReport()
            val source = fixture.sourceArchive()
            val original = Files.readAllBytes(source)
            val history = fixture.records()
            val output = assertNotNull(target.open())
            assertFalse(target.validate())
            assertNull(target.open())
            original.forEach { output.write(it.toInt() and 0xff) }
            assertFailsWith<IOException> { target.complete() }
            assertNull(target.committedInfo)
            output.close()
            assertFailsWith<IOException> { output.write(1) }
            assertFailsWith<IOException> { output.flush() }
            target.complete()
            val info = assertNotNull(target.committedInfo)
            assertFalse(target.validate())
            assertNull(target.open())
            target.complete()
            assertEquals(info, target.committedInfo)
            fixture.assertArtifact(info, original)
            assertContentEquals(original, Files.readAllBytes(source))
            assertEquals(history, fixture.records())
        }
        for ((offset, length) in listOf(-1 to 1, 0 to -1, 4 to 0, 1 to 3)) {
            withFixture { fixture ->
                val target = DoctorReportArtifactTarget(fixture.reportDirectory)
                val output = assertNotNull(target.open())
                assertFailsWith<IndexOutOfBoundsException> { output.write(byteArrayOf(1, 2, 3), offset, length) }
                assertNull(target.committedInfo)
                target.discard()
                assertTrue(children(fixture.reportDirectory).isEmpty())
            }
        }
        withFixture { fixture ->
            val target = DoctorReportArtifactTarget(fixture.reportDirectory, maxBytes = 1L)
            val output = assertNotNull(target.open())
            output.write(1)
            assertFailsWith<IOException> { output.write(2) }
            assertFailsWith<IOException> { output.write(byteArrayOf(3), 0, 1) }
            assertFailsWith<IOException> { output.flush() }
            output.close()
            assertFailsWith<IOException> { target.complete() }
            assertNull(target.committedInfo)
            target.discard()
            assertTrue(children(fixture.reportDirectory).isEmpty())
        }
    }

    @Test
    fun `real stage mutation valid conflicting ZIP missing entries and failed cleanup never create an ACK`() {
        for (mutation in listOf("size", "existing-valid", "missing", "cleanup")) {
            withFixture { fixture ->
                fixture.prepareReport()
                val source = fixture.sourceArchive()
                val original = Files.readAllBytes(source)
                val history = fixture.records()
                val entries = storedEntries(original)
                val target = DoctorReportArtifactTarget(fixture.reportDirectory)
                assertNotNull(target.open()).use { it.write(original) }
                val stage = children(fixture.reportDirectory).single()
                val changed = zipBytes(entries + (EVENTS to (entries.getValue(EVENTS) + byteArrayOf('\n'.code.toByte()))))
                val destination = fixture.reportDirectory.resolve(fileName(sha256(original)))
                when (mutation) {
                    "size" -> {
                        assertTrue(original.size != changed.size)
                        Files.write(stage, changed)
                    }
                    "existing-valid" -> Files.write(destination, changed)
                    "missing" -> Files.write(stage, zipBytes(entries - EVENTS))
                    "cleanup" -> {
                        Files.delete(stage)
                        Files.createDirectory(stage)
                        val obstruction = Files.write(stage.resolve("synthetic-obstruction"), byteArrayOf(1))
                        target.discard()
                        assertTrue(Files.isDirectory(stage, LinkOption.NOFOLLOW_LINKS))
                        assertTrue(Files.exists(obstruction))
                        assertNull(target.committedInfo)
                        Files.delete(obstruction)
                    }
                }
                if (mutation != "cleanup") assertFailsWith<IOException> { target.complete() }
                assertNull(target.committedInfo)
                assertContentEquals(original, Files.readAllBytes(source))
                assertEquals(history, fixture.records())
                target.discard()
                assertFalse(Files.exists(stage, LinkOption.NOFOLLOW_LINKS))
                if (mutation == "existing-valid") assertContentEquals(changed, Files.readAllBytes(destination))
                target.discard()
            }
        }
        withFixture { fixture ->
            val target = fixture.pinReport()
            val info = assertNotNull(target.committedInfo)
            val pinned = fixture.reportDirectory.resolve(info.fileName)
            val original = Files.readAllBytes(pinned)
            val history = fixture.records()
            val permissions = Files.getPosixFilePermissions(pinned)
            try {
                Files.setPosixFilePermissions(pinned, emptySet())
                assertEquals(DoctorStoreResult.Error(DoctorStoreFailure.PERMISSION_DENIED),
                    DoctorReportArtifactTarget.inspect(fixture.reportDirectory, info.sha256))
            } finally {
                Files.setPosixFilePermissions(pinned, permissions)
            }
            fixture.assertArtifact(info, original)
            assertEquals(history, fixture.records())
        }
    }

    private fun withFixture(block: (Fixture) -> Unit) {
        val root = Files.createTempDirectory("doctor-report-artifact")
        try {
            block(Fixture(root))
        } finally {
            root.toFile().deleteRecursively()
        }
    }

    private class Fixture(val root: Path) {
        val reportDirectory: Path = root.resolve("doctor-reports")
        val clock = MutableClock()
        private val build = DoctorBuildMetadata("0.0.0-test", "1234567")
        val store = DoctorStore.open(root.resolve("doctor"), build, clock)
        private val ring = DoctorSpscRing(8)
        private val metrics = DoctorInstrumentation()
        private val producer = DoctorInputProducer(ring, metrics, clock, Thread.currentThread().id) {}
        val writer = newWriter()

        init {
            producer.setInputState(DoctorInputScope.ORDINARY, DoctorEventMode.LIU, focus = true)
            writer.enable().okValue()
            appendTouch()
        }

        fun newWriter() = DoctorWriterCore(store, ring, producer, metrics, 101L, 102L, 0, build)

        fun appendTouch(at: Long = clock.wall) {
            clock.wall = at
            val operation = producer.beginOperation()
            assertTrue(producer.recordTouch(operation, operation, 1, true, DoctorCallbackSource.DISPATCH, true, 10L))
            assertEquals(1, writer.pumpOneBatch())
        }

        fun records() = store.readRecords().okValue()

        fun prepareReport(): DoctorPreparedExport =
            writer.prepareReportExport(store.markIssue(clock.wall).okValue()).okValue()

        fun sourceArchive(): Path {
            val sources = children(root.resolve("doctor/temp"))
            assertEquals(1, sources.size, "fixture must own exactly one source archive")
            return sources.single()
        }

        fun pinReport(): DoctorReportArtifactTarget {
            val prepared = prepareReport()
            val original = Files.readAllBytes(sourceArchive())
            val target = DoctorReportArtifactTarget(reportDirectory)
            assertEquals(DoctorStoreResult.Ok(Unit), writer.saveReportExport(prepared.handle, target))
            assertArtifact(assertNotNull(target.committedInfo, "successful save requires durable Info"), original)
            return target
        }

        fun assertArtifact(info: DoctorReportArtifactInfo, original: ByteArray): Path {
            assertEquals(sha256(original), info.sha256)
            assertEquals(original.size.toLong(), info.byteCount)
            assertEquals(fileName(info.sha256), info.fileName)
            val pinned = reportDirectory.resolve(info.fileName)
            assertTrue(Files.isRegularFile(pinned, LinkOption.NOFOLLOW_LINKS), "Info requires a regular pinned file")
            val bytes = Files.readAllBytes(pinned)
            assertTrue(original.contentEquals(bytes), "pin must preserve every original ZIP byte")
            assertEquals(info.sha256, sha256(bytes))
            storedEntries(bytes)
            return pinned
        }
    }

    private class MutableClock : DoctorClock {
        var wall = 1_700_000_000_000L
        private var monotonic = 1_000_000L
        override fun wallUtcMs(): Long = wall
        override fun monotonicNs(): Long = monotonic.also { monotonic += 1_000L }
    }

    private enum class TemporaryCleanup { CANCEL, EXPIRE, NEW_WRITER }
    private enum class ExistingDigest { MATCHING, MISMATCHING, SYMLINK, DIRECTORY }
    private enum class Corruption { HASH_MISMATCH, BAD_CRC, WRONG_NAME, EXTRA_ENTRY, DEFLATED, NOT_ZIP, SYMLINK }

    companion object {
        private const val MANIFEST = "doctor/manifest-v1.json"
        private const val MARK = "doctor/mark-v1.json"
        private const val EVENTS = "doctor/events-v1.jsonl"
        private val DIGEST_FILE = Regex("doctor-report-[0-9a-f]{64}\\.zip")

        private fun children(directory: Path): Set<Path> =
            if (!Files.isDirectory(directory)) emptySet() else Files.list(directory).use { paths ->
                paths.iterator().asSequence().toSet()
            }

        private fun digestFiles(directory: Path): Set<Path> =
            children(directory).filter { DIGEST_FILE.matches(it.fileName.toString()) }.toSet()

        private fun fileName(sha256: String): String = "doctor-report-$sha256.zip"

        private fun sha256(bytes: ByteArray): String =
            MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it.toInt() and 0xff) }

        private fun storedEntries(bytes: ByteArray): Map<String, ByteArray> =
            ZipInputStream(bytes.inputStream()).use { zip ->
                val entries = linkedMapOf<String, ByteArray>()
                while (true) {
                    val entry = zip.nextEntry ?: break
                    assertFalse(entries.containsKey(entry.name), "duplicate entry")
                    assertEquals(ZipEntry.STORED, entry.method)
                    val content = zip.readBytes()
                    assertEquals(content.size.toLong(), entry.size)
                    assertEquals(entry.size, entry.compressedSize)
                    assertEquals(CRC32().apply { update(content) }.value, entry.crc)
                    entries[entry.name] = content
                    zip.closeEntry()
                }
                assertEquals(setOf(MANIFEST, MARK, EVENTS), entries.keys)
                entries
            }

        private fun zipBytes(entries: Map<String, ByteArray>, method: Int = ZipEntry.STORED): ByteArray {
            val output = ByteArrayOutputStream()
            ZipOutputStream(output).use { zip ->
                entries.forEach { (name, bytes) ->
                    zip.putNextEntry(ZipEntry(name).apply {
                        time = 0L
                        this.method = method
                        if (method == ZipEntry.STORED) {
                            size = bytes.size.toLong()
                            compressedSize = size
                            crc = CRC32().apply { update(bytes) }.value
                        }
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
            assertEquals(listOf(0x50, 0x4b, 0x03, 0x04), original.take(4).map { it.toInt() and 0xff })
            val dataOffset = 30 + unsignedShort(26) + unsignedShort(28)
            assertTrue(dataOffset < original.size)
            return original.copyOf().apply { this[dataOffset] = (this[dataOffset].toInt() xor 1).toByte() }
        }

        private fun <T> DoctorStoreResult<T>.okValue(): T {
            assertTrue(this is DoctorStoreResult.Ok, "expected Ok, received $this")
            return (this as DoctorStoreResult.Ok<T>).value
        }
    }
}
