package com.hamanpaul.liukai.doctor

import com.hamanpaul.liukai.core.doctor.*
import java.nio.file.Files
import java.nio.file.Path
import kotlin.random.Random
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/** 一批一起寫必須和一次寫一筆留下相同的檔案、狀態、計數與遺失註記。 */
class DoctorWriterBatchTest {
    private val roots = mutableListOf<Path>()

    @AfterTest
    fun cleanUp() = roots.forEach { it.toFile().deleteRecursively() }

    @Test
    fun `a batch leaves exactly what one event at a time leaves`() {
        var failures = 0
        repeat(12) { seed ->
            val random = Random(seed)
            val failAt = if (seed % 4 == 0) Int.MAX_VALUE else random.nextInt(1, 25)
            val writers = listOf(Fixture(failAt), Fixture(failAt))
            repeat(8) {
                val scopes = List(random.nextInt(0, 12)) {
                    if (random.nextInt(4) == 0) DoctorInputScope.UNKNOWN else DoctorInputScope.ORDINARY
                }
                val resume = random.nextInt(3) == 0
                val results = writers.mapIndexed { index, fixture ->
                    scopes.forEach(fixture::enqueue)
                    val processed = if (index == 0) fixture.writer.pumpOneBatch() else fixture.pumpOneByOne()
                    val state = fixture.writer.state()
                    if (state.interrupted && resume) fixture.writer.enable()
                    listOf(processed, state, fixture.writer.queued, fixture.ring.depth, fixture.metrics.snapshot(),
                        fixture.files())
                }
                assertEquals(results[1], results[0], "seed $seed")
            }
            if (writers[0].appends >= failAt) failures += 1
        }
        assertTrue(failures > 5, "only $failures failing runs")
    }

    @Test
    fun `a full queue is one batch and leaves what one event at a time leaves`() {
        for (failAt in listOf(Int.MAX_VALUE, 90)) {
            val writers = List(2) { Fixture(failAt, maxRecordBytes = 20_000L, capacity = 128) }
            for (fixture in writers) {
                repeat(128) { fixture.enqueue(DoctorInputScope.ORDINARY) }
                assertEquals(128L, fixture.writer.queued)
            }
            assertEquals(minOf(failAt, 128), writers[0].writer.pumpOneBatch())
            assertEquals(minOf(failAt, 128), writers[1].pumpOneByOne())
            val left = writers.map { fixture ->
                listOf(fixture.writer.state(), fixture.ring.depth, fixture.metrics.snapshot(), fixture.files())
            }
            assertEquals(left[1], left[0])
        }
    }

    @Test
    fun `only events behind the first refused one leave a sequence gap`() {
        for (behind in 0..2) {
            val fixture = Fixture(failAt = 1)
            repeat(1 + behind) { fixture.enqueue(DoctorInputScope.ORDINARY) }
            assertEquals(1, fixture.writer.pumpOneBatch())
            assertEquals(1L + behind, fixture.metrics.snapshot().dropped)
            fixture.writer.enable().orRefuse()
            fixture.enqueue(DoctorInputScope.ORDINARY)
            assertEquals(1, fixture.writer.pumpOneBatch())
            val gap = fixture.store.readRecords().orRefuse().single().gapFromSequence
            assertEquals(if (behind == 0) null else behind.toLong(), gap)
        }
    }

    @Test
    fun `events left behind a failed writer are not reported as pending work`() {
        val fixture = Fixture(failAt = 1)
        assertEquals(0L, fixture.writer.queued)
        fixture.enqueue(DoctorInputScope.ORDINARY)
        assertEquals(1L, fixture.writer.queued)
        assertEquals(1, fixture.writer.pumpOneBatch())
        // 生產端關閉前已在途中的事件仍可能落進佇列。
        fixture.ring.tryWrite { it.sequence = 9L }
        assertEquals(1L, fixture.ring.depth)
        assertEquals(0L, fixture.writer.queued)
        assertEquals(0, fixture.writer.pumpOneBatch())
    }

    @Test
    fun `a failed commit is found wherever it is retained and only inside the prepared window`() {
        val fixture = Fixture(maxRecordBytes = 1_500L)
        val store = fixture.store
        repeat(20) { index ->
            fixture.clock.wall += 1_000L
            store.append(commit(fixture, index + 1L, handled = index % 5 != 2)).orRefuse()
        }
        val segments = fixture.files().keys.count { it.startsWith("records") }
        assertTrue(segments > 3, "only $segments segments")
        val writer = fixture.writer
        val mark = writer.markIssue(fixture.clock.wall, DoctorExportWindow(9_000L, 0L)).orRefuse()
        val prepared = writer.prepareReportExport(mark).orRefuse()
        val found = (1L..21L).filter { writer.hasFailedCommit(prepared, it).orRefuse() }
        assertEquals(listOf(13L, 18L), found)
    }

    private fun commit(fixture: Fixture, operation: Long, handled: Boolean) = DoctorEventRecord(
        101L, 102L, fixture.store.status().epoch, operation, operation, operation, fixture.clock.wall, 0,
        DoctorEventCode.EDIT_APPLIED, DoctorCallbackSource.KEY_ACTION, DoctorInputScope.ORDINARY, DoctorEventMode.LIU,
        DoctorEventPhase.COMMIT, true, handled,
        if (handled) DoctorResultCode.OK else DoctorResultCode.REJECTED, 1L,
    )

    private inner class Fixture(
        private val failAt: Int = Int.MAX_VALUE,
        maxRecordBytes: Long = 2_000L,
        capacity: Int = 8,
    ) {
        val root: Path = Files.createTempDirectory("doctor-writer-batch").also(roots::add)
        val clock = Clock()
        var appends = 0
        val store = DoctorStore.open(
            root, BUILD, clock, DoctorStoreLimits(maxRecordBytes = maxRecordBytes),
        ) { operation ->
            DoctorStoreFailure.IO_ERROR.takeIf { operation == DoctorIoOperation.APPEND_RECORD && ++appends == failAt }
        }
        val ring = DoctorSpscRing(capacity)
        val metrics = DoctorInstrumentation()
        val producer = DoctorInputProducer(ring, metrics, clock, Thread.currentThread().id) {}
        val writer = DoctorWriterCore(store, ring, producer, metrics, 101L, 102L, 0, BUILD)

        init {
            writer.enable().orRefuse()
        }

        fun enqueue(scope: DoctorInputScope) {
            producer.setInputState(scope, DoctorEventMode.LIU, focus = scope == DoctorInputScope.ORDINARY)
            val operation = producer.beginOperation()
            if (scope == DoctorInputScope.UNKNOWN) producer.recordLifecycle(DoctorEventCode.FOCUS)
            else producer.recordTouch(operation, operation, 1, true, DoctorCallbackSource.DISPATCH, true, 10L)
        }

        fun pumpOneByOne(): Int {
            var processed = 0
            while (writer.pumpOneBatch(limit = 1) > 0) processed += 1
            return processed
        }

        /** 索引記錄檔案時間，本來就會不同。 */
        fun files(): Map<String, String> = root.toFile().walk()
            .filter { it.isFile && it.name != "doctor-index-v1" }
            .associate { it.relativeTo(root.toFile()).path to it.readText() }
    }

    private class Clock : DoctorClock {
        var wall = 1_700_000_000_000L
        private var ticks = 0L
        override fun wallUtcMs() = wall
        override fun monotonicNs() = ++ticks
    }

    companion object {
        private val BUILD = DoctorBuildMetadata("0.0.0-test", "1234567")
    }
}
