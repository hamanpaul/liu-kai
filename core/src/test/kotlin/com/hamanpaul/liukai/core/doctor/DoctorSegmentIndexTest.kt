package com.hamanpaul.liukai.core.doctor

import java.io.ByteArrayOutputStream
import java.nio.file.LinkOption
import java.nio.file.Path
import java.nio.file.attribute.FileTime
import java.util.Random
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream
import kotlin.io.path.*
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue
import org.junit.Rule
import org.junit.rules.TemporaryFolder

/** 索引與合併寫入都只能省時間；結果必須與「每次重掃、逐筆寫入」完全相同。 */
class DoctorSegmentIndexTest {
    @get:Rule val temporary = TemporaryFolder()
    private val small = DoctorStoreLimits.DEFAULT.copy(maxRawBytes = 12_000, maxRecordBytes = 3_000)
    private var settledFiles = 0L

    @Test fun `indexed grouped stores match rescanned one by one stores under random operations`() {
        for (seed in 0 until 10L) RandomRun(seed).run()
    }

    @Test fun `an unchanged segment is not read again until its size time epoch or index entry differs`() {
        val context = filled()
        val segment = context.doctorRecordFiles().first()
        assertTrue(index(context).readText().contains(segment.name))
        // 內容換成等長的壞資料但保留時間：只有真的沒有重讀時才不會發現。
        val time = segment.getLastModifiedTime()
        val original = segment.readBytes()
        fun damaged() = context.open().status().ignoredLines
        val garbage = "{bad}\n".padStart(original.size).toByteArray()
        segment.writeBytes(garbage)
        segment.setLastModifiedTime(time)
        val indexed = index(context).readText()
        assertEquals(0L, damaged())
        val lines = indexed.lines()
        fun sealed(body: String) = body + CRC32().apply { update(body.toByteArray()) }.value
        val rejected = listOf(
            "", "garbage", indexed.dropLast(1), indexed.replaceFirst(segment.name, "doctor-record-99999999.jsonl"),
            sealed(indexed.substringBeforeLast('\n').plus("\n").replace("V1 0", "V1 1")),
            sealed("${lines[0]}\nnot an entry\n"), sealed("${lines[0]}\n${segment.name} 1 2 3 4\n"),
        )
        for (text in rejected) {
            index(context).writeText(text)
            assertEquals(1L, damaged(), text)
            // 壞段不進索引；下一次啟動仍要回報。
            assertFalse(index(context).readText().contains(segment.name))
            assertEquals(1L, damaged(), text)
        }
        segment.writeBytes(original)
        settle(context)
        assertEquals(0L, damaged())
        segment.writeBytes(garbage)
        assertEquals(1L, damaged(), "a same-size rewrite has a different time")
        segment.setLastModifiedTime(FileTime.fromMillis(time.toMillis() + 1))
        assertEquals(1L, damaged())
    }

    @Test fun `a recently written segment is never trusted`() {
        val context = filled(settled = false)
        assertFalse(index(context).exists())
        val segment = context.doctorRecordFiles().first()
        // 前提：檔案在 open 時仍算「剛寫過」；設成未來時間，不受前面寫入耗時影響。
        unsettle(context)
        val time = segment.getLastModifiedTime()
        val store = context.open()
        segment.writeBytes("{bad}\n".padStart(segment.fileSize().toInt()).toByteArray())
        segment.setLastModifiedTime(time)
        store.refreshRetention().success()
        assertEquals(1L, store.status().ignoredLines)
    }

    @Test fun `rotation adds segments that have settled and the index holds only numbers`() {
        val context = filled(events = 7, settled = false)
        val store = context.open()
        settle(context)
        repeat(6) { store.append(context.touchEvent(store, 100L + it)).success() }
        val lines = index(context).readText().lines()
        assertEquals("LIUKAI_DOCTOR_INDEX_V1 0", lines.first())
        assertEquals(context.doctorRecordFiles().take(lines.size - 2).map { it.name }, lines.drop(1).dropLast(1).map {
            assertTrue(Regex("doctor-record-\\d{8}\\.jsonl( \\d+){5}").matches(it), it)
            it.substringBefore(' ')
        })
        assertTrue(lines.size >= 3)
    }

    @Test fun `an unusable index path never blocks collection but must be gone before clear completes`() {
        val context = filled(settled = false)
        index(context).createDirectory().resolve("occupied").createFile()
        settle(context)
        val store = context.open()
        store.append(context.touchEvent(store, 50)).success()
        assertEquals(null, store.status().failure)
        assertEquals(DoctorStoreFailure.CLEAR_INCOMPLETE, store.clear().failure())
        assertTrue(context.open().status().pendingClear)
        index(context).resolve("occupied").deleteExisting()
        store.clear().success()
        assertFalse(index(context).exists())
        assertFalse(context.open().status().pendingClear)
        assertFalse(index(context).exists(), "nothing to index after clear")
    }

    @Test fun `an index link is not followed when writing`() {
        val context = filled(settled = false)
        val outside = temporary.newFile().toPath().also { it.writeText("outside") }
        index(context).createSymbolicLinkPointingTo(outside)
        settle(context)
        assertEquals(null, context.open().status().failure)
        assertEquals("outside", outside.readText())
    }

    @Test fun `an oversized or linked index is ignored and replaced`() {
        val outside = temporary.newFolder().toPath().resolve("index")
        fun oversized(text: String): String {
            val filler = (1..110_000).joinToString("") { "doctor-record-${90_000_000 + it}.jsonl 1 2 3 4 5\n" }
            val body = text.substringBeforeLast('\n') + "\n" + filler
            return body + CRC32().apply { update(body.toByteArray()) }.value
        }
        val replacements = listOf<(Path) -> Unit>(
            { it.writeText(oversized(it.readText())) },
            { it.moveTo(outside).also { target -> it.createSymbolicLinkPointingTo(target) } },
        )
        for (replace in replacements) {
            val context = filled()
            val segment = context.doctorRecordFiles().first()
            val time = segment.getLastModifiedTime()
            segment.writeBytes("{bad}\n".padStart(segment.fileSize().toInt()).toByteArray())
            segment.setLastModifiedTime(time)
            replace(index(context))
            // 內容本身有效，採用它就不會重讀、也不會發現壞掉的段。
            assertEquals(1L, context.open().status().ignoredLines)
            context.open()
            assertTrue(index(context).isRegularFile(LinkOption.NOFOLLOW_LINKS))
            assertTrue(index(context).fileSize() < 4_096)
        }
        assertTrue(outside.readText().startsWith("LIUKAI_DOCTOR_INDEX_V1 0\n"), "the link target is not ours to change")

        val nothingSettled = filled(settled = false)
        unsettle(nothingSettled)
        index(nothingSettled).writeText(oversized("LIUKAI_DOCTOR_INDEX_V1 0\n0"))
        nothingSettled.open()
        assertFalse(index(nothingSettled).exists(), "an ignored index must not stay behind")
    }

    @Test fun `clear removes a populated index and a stale one cannot describe the next epoch`() {
        val context = filled()
        val stale = index(context).readText()
        val segment = context.doctorRecordFiles().first()
        val size = segment.fileSize().toInt()
        val time = segment.getLastModifiedTime()
        val store = context.open()
        store.clear().success()
        assertFalse(index(context).exists())
        index(context).writeText(stale)
        assertTrue(context.open().readRecords().success().isEmpty())
        // 檔名、大小與時間都和舊索引相同，仍要因為 epoch 不同而重讀。
        segment.writeBytes("{bad}\n".padStart(size).toByteArray())
        segment.setLastModifiedTime(time)
        index(context).writeText(stale)
        assertEquals(1L, context.open().status().ignoredLines)
    }

    @Test fun `expired records leave the index together with their segment`() {
        val steps = listOf<(DoctorStoreTestContext, DoctorStore) -> Unit>(
            { _, store -> store.refreshRetention().success() },
            { context, store -> store.append(context.touchEvent(store, 900)).success() },
            { context, _ -> context.open() },
        )
        for ((at, step) in steps.withIndex()) {
            val context = filled()
            val text = index(context).readText()
            fun kept() = index(context).takeIf { it.exists() }?.readText()?.lines()?.drop(1)?.dropLast(1).orEmpty()
            assertEquals(context.doctorRecordFiles().size, kept().size)
            val store = context.open()
            // 最舊的一筆是 11 秒前寫的；每次前進一秒就有一筆到期。
            context.clock.advance(small.maxAgeMs - 11_000)
            repeat(14) {
                context.clock.advance(1_000)
                step(context, store)
                for (line in kept()) {
                    val fields = line.split(' ')
                    assertTrue(context.root.resolve("records").resolve(fields[0]).exists(), "$at/$it $line")
                    assertTrue(fields[4].toLong() + small.maxAgeMs >= context.clock.wallUtcMs(), "$at/$it $line")
                }
            }
            // 刪除分段之後、改寫索引之前當機，以及留下的索引本來就毀損。
            context.clock.advance(small.maxAgeMs)
            for (left in listOf(text, text.dropLast(1))) {
                index(context).writeText(left)
                context.open()
                assertFalse(index(context).exists(), "$at")
            }
        }
    }

    @Test fun `a segment that cannot be deleted does not keep the times of deleted ones`() {
        val context = filled()
        val store = context.open()
        val (first, second) = context.doctorRecordFiles()
        second.deleteExisting()
        second.createDirectory()
        context.clock.advance(small.maxAgeMs)
        assertEquals(DoctorStoreFailure.IO_ERROR, store.refreshRetention().failure())
        assertFalse(first.exists())
        assertFalse(index(context).readText().contains(first.name))
    }

    @Test fun `an index that cannot be rewritten is removed`() {
        val context = filled()
        val store = context.open()
        val outside = temporary.newFile().toPath().also { it.writeText("outside") }
        index(context).deleteExisting()
        index(context).createSymbolicLinkPointingTo(outside)
        context.clock.advance(small.maxAgeMs - 8_000)
        store.refreshRetention().success()
        assertTrue(context.doctorRecordFiles().isNotEmpty())
        assertFalse(index(context).exists(LinkOption.NOFOLLOW_LINKS))
        assertEquals("outside", outside.readText())
    }

    @Test fun `writes remove expired records at once and rewrite a segment at most once per early trim period`() {
        // 保留期縮為 10,080 秒時，提早移除的範圍是一秒。
        val limits = DoctorStoreLimits.DEFAULT.copy(maxAgeMs = 10_080_000)
        val context = DoctorStoreTestContext(temporary.newFolder().toPath(), limits = limits)
        val store = context.open()
        store.enable().success()
        val start = context.clock.wallUtcMs()
        val walls = List(300) { start + it * 100L }
        store.appendAll(walls.mapIndexed { at, wall -> context.touchEvent(store, at.toLong(), wall) })
        val file = context.doctorRecordFiles().single()
        var rewrites = 0
        var first = file.useLines { it.first() }
        for (step in 1..200) {
            context.clock.setWallUtcMs(start + limits.maxAgeMs + step * 50L)
            store.append(context.touchEvent(store, 1_000L + step)).success()
            val now = context.clock.wallUtcMs()
            val kept = DoctorLines.read(file.readBytes()).lines.map { it.wallUtcMs }.filter { it in walls }
            assertTrue(kept.all { it + limits.maxAgeMs >= now }, "an expired record survived a write")
            val removed = walls - kept.toSet()
            assertTrue(removed.all { it + limits.maxAgeMs < now + 1_000 }, "a record was removed too early")
            val line = file.useLines { it.first() }
            if (line != first) rewrites += 1
            first = line
        }
        assertTrue(rewrites in 5..11, "$rewrites rewrites in ten seconds")
        val before = store.readRecords().success()
        context.clock.advance(100)
        assertEquals(before.filter { it.wallUtcMs + limits.maxAgeMs >= context.clock.wallUtcMs() },
            store.readRecords().success(), "reading stays exact")
        assertEquals(300L - before.count { it.wallUtcMs in walls }, context.open().status().sequenceGap)
    }

    @Test fun `a failure inside a batch keeps earlier events and their sequence gaps`() {
        val context = DoctorStoreTestContext(temporary.newFolder().toPath())
        val store = context.open()
        store.enable().success()
        fun batch() = List(4) { context.touchEvent(store, it.toLong()).copy(dropCount = if (it == 1) 3 else null) }
        assertEquals(0, store.appendAll(emptyList()).sizes.size)
        val rejected = store.appendAll(batch().toMutableList().also { it[3] = it[3].copy(producerId = 0) })
        assertEquals(3 to DoctorStoreFailure.INVALID_SCHEMA, rejected.sizes.size to rejected.failure)
        assertEquals(null, store.status().failure)
        assertEquals(3L, store.status().sequenceGap)
        assertEquals(store.status().rawBytes, rejected.sizes.sum().toLong())
        context.faults.failNext(DoctorIoOperation.PERSIST_CONTROL, DoctorStoreFailure.DISK_FULL)
        val unsaved = store.appendAll(batch())
        assertEquals(1 to DoctorStoreFailure.DISK_FULL, unsaved.sizes.size to unsaved.failure)
        assertEquals(DoctorStoreFailure.DISK_FULL, store.status().failure)
        // 恢復後的第一筆要先清掉錯誤標記，之後才能合併。
        assertEquals(4, store.appendAll(batch()).sizes.size)
        assertEquals(null, store.status().failure)
        assertEquals(3 + 2 + 4, store.readRecords().success().size)
    }

    @Test fun `any record looks at every retained segment`() {
        val context = filled(events = 14)
        val store = context.open()
        val records = store.readRecords().success()
        val epoch = store.status().epoch
        for (record in records) {
            val at = record.wallUtcMs
            fun found(operation: Long, window: LongRange) =
                store.anyRecord(epoch, operation, window) { it == record }.success()
            assertTrue(found(record.operationId, at..at))
            assertTrue(found(record.operationId, 0..Long.MAX_VALUE))
            assertFalse(found(record.operationId, at + 1..at + 9))
            assertFalse(found(record.operationId, at - 9..at - 1))
            assertFalse(found(record.operationId + 1_000, 0..Long.MAX_VALUE))
            assertFalse(store.anyRecord(epoch, record.operationId, 0..Long.MAX_VALUE) { it.handled.not() }.success())
        }
        assertEquals(DoctorStoreFailure.EPOCH_MISMATCH, store.anyRecord(epoch + 1, 1, 0L..1L) { true }.failure())
    }

    @Test fun `an unchanged archive gives the parsed preview and any change is validated in full`() {
        val context = filled()
        val store = context.open()
        val mark = store.markIssue(context.clock.wallUtcMs()).success()
        val snapshot = store.prepareExport(mark).success()
        val parsing = context.open()
        val original = snapshot.archive.readBytes()
        assertEquals(parsing.previewExport(snapshot).success(), store.previewExport(snapshot).success())
        assertEquals(12, store.previewExport(snapshot).success().recordCount)
        // 換成內容不同但自身完整的 ZIP：每一種不一致都要由完整驗證擋下。
        val entries = ZipFile(snapshot.archive.toFile()).use { zip ->
            DOCTOR_ENTRIES.associateWith { zip.readStored(it)!!.decodeToString() }
        }
        for (name in DOCTOR_ENTRIES) {
            val otherEpoch = entries.getValue(name).replace("\"epoch\":0", "\"epoch\":1")
            snapshot.archive.writeBytes(zipped(entries + (name to otherEpoch)))
            assertEquals(DoctorStoreFailure.INVALID_SNAPSHOT, store.previewExport(snapshot).failure(), name)
        }
        val random = Random(1)
        repeat(400) {
            val changed = original.clone()
            changed[random.nextInt(changed.size)] = random.nextInt(256).toByte()
            snapshot.archive.writeBytes(changed)
            assertEquals(parsing.previewExport(snapshot), store.previewExport(snapshot))
        }
        snapshot.archive.writeBytes(original)
        val changed = snapshot.copy(createdAtMs = snapshot.createdAtMs - 1)
        assertEquals(DoctorStoreFailure.INVALID_SNAPSHOT, store.previewExport(changed).failure())
        store.saveExport(snapshot, context.root.resolve("saved.zip")).success()
        assertContentEquals(original, context.root.resolve("saved.zip").readBytes())
    }

    @Test fun `an export keeps file order and skips records outside the window`() {
        val context = DoctorStoreTestContext(temporary.newFolder().toPath())
        val store = context.open()
        store.enable().success()
        val now = context.clock.wallUtcMs()
        val events = listOf(1_000L, 900_000L, 5_000L, 2_000L, 0L).mapIndexed { at, age ->
            context.touchEvent(store, at.toLong(), now - age)
        }
        assertEquals(events.size, store.appendAll(events).sizes.size)
        val snapshot = store.prepareExport(store.markIssue(now).success()).success()
        val selected = events - events[1]
        val content = ZipFile(snapshot.archive.toFile()).use { it.readStored(DOCTOR_ENTRIES[0])!!.decodeToString() }
        assertEquals(selected, DoctorEventCodec.decodeJsonl(content).events.map { it.event })
        val preview = store.previewExport(snapshot).success()
        assertEquals(listOf(4L, now - 5_000, now),
            listOf(preview.recordCount.toLong(), preview.oldestRetainedMs, preview.newestRetainedMs))
        assertEquals(context.open().previewExport(snapshot).success(), preview)
    }

    @Test fun `exports that validation could refuse are always parsed`() {
        val root = temporary.newFolder().toPath()
        val unnamed = DoctorStore.open(root, DoctorBuildMetadata("", ""), ManualDoctorClock())
        val refused = unnamed.prepareExport(unnamed.markIssue(1).success()).success()
        assertEquals(DoctorStoreFailure.INVALID_SNAPSHOT, unnamed.previewExport(refused).failure())
        val limits = DoctorStoreLimits.DEFAULT.copy(maxExportBytes = DoctorStoreLimits.DEFAULT.maxExportBytes + 1)
        val context = DoctorStoreTestContext(temporary.newFolder().toPath(), limits = limits)
        val large = context.open()
        val snapshot = large.prepareExport(large.markIssue(1).success()).success()
        assertEquals(0, large.previewExport(snapshot).success().recordCount)
    }

    private fun zipped(entries: Map<String, String>): ByteArray {
        val output = ByteArrayOutputStream()
        ZipOutputStream(output).use { zip ->
            for ((name, text) in entries) {
                val bytes = text.toByteArray()
                zip.putNextEntry(ZipEntry(name).apply {
                    method = ZipEntry.STORED
                    size = bytes.size.toLong()
                    crc = CRC32().apply { update(bytes) }.value
                })
                zip.write(bytes)
            }
        }
        return output.toByteArray()
    }

    private fun filled(events: Int = 12, settled: Boolean = true): DoctorStoreTestContext {
        val context = DoctorStoreTestContext(temporary.newFolder().toPath(), limits = small)
        val store = context.open()
        store.enable().success()
        repeat(events) {
            context.clock.advance(1_000)
            store.append(context.touchEvent(store, it.toLong())).success()
        }
        if (settled) {
            settle(context)
            context.open()
        }
        return context
    }

    private fun index(context: DoctorStoreTestContext): Path = context.root.resolve("doctor-index-v1")

    /** 把所有記錄檔的時間設成未來，讓「剛寫過」的前提不受前面寫入耗時影響。 */
    private fun unsettle(context: DoctorStoreTestContext) {
        val future = FileTime.fromMillis(System.currentTimeMillis() + 3_600_000L)
        context.doctorRecordFiles().forEach { it.setLastModifiedTime(future) }
    }

    /** 測試不等檔案靜止，直接把時間改到過去；每次都不同，才像真的又被改過。 */
    private fun settle(context: DoctorStoreTestContext) {
        val recent = System.currentTimeMillis() - 1_000_000L
        for (path in context.doctorRecordFiles().filter { it.getLastModifiedTime().toMillis() > recent }) {
            settledFiles += 1
            path.setLastModifiedTime(FileTime.fromMillis(1_600_000_000_000 + settledFiles))
        }
    }

    /** 記下每次詢問的順序，並讓指定的第幾次失敗。 */
    private class CountedFaults : ScriptedDoctorIoFaults() {
        val asked = mutableListOf<DoctorIoOperation>()
        var failAt = -1

        override fun failureBefore(operation: DoctorIoOperation): DoctorStoreFailure? {
            asked += operation
            return DoctorStoreFailure.IO_ERROR.takeIf { asked.size == failAt }
        }
    }

    /** 兩個儲存收到同樣的操作與故障：一個用索引並整批寫入，另一個每次重掃並逐筆寫入。 */
    private inner class RandomRun(private val seed: Long) {
        private val random = Random(seed)
        private val clock = ManualDoctorClock()
        private val faults = List(2) { CountedFaults() }
        private val contexts = faults.map { DoctorStoreTestContext(temporary.newFolder().toPath(), clock, small, it) }
        private val fast = contexts[0]
        private val plain = contexts[1]
        private var stores = contexts.map { it.open() }
        private var sequence = 0L

        fun run() {
            stores.forEach { it.enable().success() }
            repeat(40) { step ->
                val operation = random.nextInt(12)
                same("$seed/$step operation $operation") { perform(operation, it) }
                if (random.nextBoolean()) settle(fast)
                index(plain).deleteIfExists()
                val now = FileTime.fromMillis(System.currentTimeMillis())
                for (path in plain.doctorRecordFiles()) path.setLastModifiedTime(now)
            }
        }

        /** 兩邊用同一段亂數，操作才會相同。 */
        private fun same(message: String, action: (Int) -> Any?) {
            val state = random.nextLong()
            val results = stores.indices.map { which ->
                random.setSeed(state)
                val before = sequence
                val wall = clock.wallUtcMs()
                val result = action(which)
                if (which == 0) {
                    sequence = before
                    clock.setWallUtcMs(wall)
                }
                listOf(result, faults[which].asked.joinToString(), stores[which].status(),
                    contexts[which].root.resolve("doctor-control-v1").readText()) +
                    contexts[which].doctorRecordFiles().flatMap { listOf(it.name) + it.readText().lines() }
            }
            for ((expected, actual) in results[1].zip(results[0])) assertEquals(expected, actual, message)
            assertEquals(results[1].size, results[0].size, message)
        }

        private fun perform(operation: Int, which: Int): Any? {
            val store = stores[which]
            val context = contexts[which]
            return when (operation) {
                0, 1, 2, 3 -> append(which, List(1 + random.nextInt(9)) { event(context, store) })
                4 -> {
                    val oldest = store.status().oldestRetainedMs
                    if (oldest != null && random.nextBoolean()) {
                        val nearExpiry = oldest + small.maxAgeMs + random.nextInt(180_000) - 90_000
                        clock.setWallUtcMs(maxOf(clock.wallUtcMs(), nearExpiry))
                    } else {
                        clock.setWallUtcMs(clock.wallUtcMs() + random.nextInt(3 * 86_400_000))
                    }
                    if (random.nextBoolean()) append(which, listOf(event(context, store))) else store.refreshRetention()
                }
                5 -> store.readRecords()
                6 -> stores = stores.toMutableList().also { it[which] = context.open() }
                7 -> {
                    fun span() = random.nextInt(400_000_000).toLong()
                    val window = DoctorExportWindow(span(), span())
                    val mark = DoctorIssueMark(store.status().epoch, clock.wallUtcMs(), clock.wallUtcMs(), window)
                    when (val prepared = store.prepareExport(mark)) {
                        is DoctorStoreResult.Error -> prepared.reason
                        is DoctorStoreResult.Ok -> listOf(prepared.value.archive.readBytes().toList(),
                            store.previewExport(prepared.value), store.cancelExport(prepared.value))
                    }
                }
                8 -> damage(context)
                9 -> {
                    val operationId = random.nextInt(sequence.toInt() + 2).toLong()
                    val window = clock.wallUtcMs() - random.nextInt(600_000_000)..clock.wallUtcMs()
                    if (which == 0) store.anyRecord(store.status().epoch, operationId, window) { it.handled }
                    else when (val records = store.readRecords()) {
                        is DoctorStoreResult.Error -> records
                        is DoctorStoreResult.Ok -> DoctorStoreResult.Ok(records.value.any {
                            it.operationId == operationId && it.wallUtcMs in window && it.handled
                        })
                    }
                }
                10 -> if (random.nextInt(4) == 0) store.clear() else store.disable() to store.enable()
                else -> {
                    faults[which].failAt = faults[which].asked.size + 1 + random.nextInt(12)
                    append(which, List(8) { event(context, store) })
                }
            }
        }

        private fun append(which: Int, events: List<DoctorEventRecord>): Pair<Int, DoctorStoreFailure?> {
            if (which == 0) return stores[0].appendAll(events).let { it.sizes.size to it.failure }
            for ((index, event) in events.withIndex()) {
                val result = stores[1].append(event)
                if (result is DoctorStoreResult.Error) return index to result.reason
            }
            return events.size to null
        }

        private fun event(context: DoctorStoreTestContext, store: DoctorStore): DoctorEventRecord {
            val number = sequence++
            val wall = clock.wallUtcMs() - random.nextInt(1_000)
            val event = context.touchEvent(store, number, wall)
                .copy(operationId = number + 1, handled = random.nextBoolean())
            return when (random.nextInt(20)) {
                0 -> event.copy(dropCount = 2)
                1 -> event.copy(gapFromSequence = number)
                2 -> event.copy(producerId = 0)
                3 -> context.healthEvent(store, number, DoctorInputScope.SENSITIVE, wall)
                else -> event
            }
        }

        private fun damage(context: DoctorStoreTestContext): Any? {
            val files = context.doctorRecordFiles()
            if (files.isEmpty()) return null
            val path = files[random.nextInt(files.size)]
            val bytes = path.readBytes()
            val at = random.nextInt(bytes.size + 1)
            path.writeBytes(when (random.nextInt(4)) {
                0 -> bytes.copyOf(at)
                1 -> bytes + "{bad}\n".toByteArray()
                2 -> bytes.clone().also { if (at < it.size) it[at] = (32 + random.nextInt(95)).toByte() }
                else -> bytes + bytes.decodeToString().substringBefore('\n')
                    .replace("\"epoch\":", " \"epoch\":9").toByteArray()
            })
            return path.name
        }
    }
}
