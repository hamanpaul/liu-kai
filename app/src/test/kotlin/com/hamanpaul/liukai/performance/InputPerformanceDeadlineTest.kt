package com.hamanpaul.liukai.performance

import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Batch
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Limits
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Mode
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Phase
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Source
import java.io.File
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

/** 寫入端只在期限到時才醒，取得的批次與時刻必須和每一刻都醒來檢查完全相同。 */
class InputPerformanceDeadlineTest {
    @Test
    fun `waking only at deadlines drains the same batches at the same moments`() {
        var batches = 0
        var episodes = 0
        repeat(300) { seed ->
            val random = Random(seed)
            val limits = Limits(
                historyCapacity = 8, pendingSampleCapacity = 24, batchSize = random.nextInt(3, 9),
                pendingBatchCapacity = 8, episodeSampleCapacity = 6, triggerCapacity = 3, pendingEpisodeCapacity = 2,
                beforeNs = random.nextLong(1L, 80L), afterNs = random.nextLong(1L, 120L),
                maxEpisodeNs = random.nextLong(1L, 300L), slowThresholdNs = 5L, severeThresholdNs = 8L,
                batchMaxDelayNs = random.nextLong(20L, 90L),
            )
            var now = 0L
            var wakeNs = 0L
            var wakes = 0
            val eager = InputPerformanceRecorder({ now }, limits)
            val lazy = InputPerformanceRecorder({ now }, limits) { wakeNs = now }
            val recorders = listOf(eager, lazy)
            recorders.forEach { it.start(Mode.BENCHMARK_OFF) }
            var density = 10
            for (moment in 1L..2_000L) {
                now = moment
                if (random.nextInt(150) == 0) density = listOf(2, 10, 60)[random.nextInt(3)]
                if (random.nextInt(120) == 0) {
                    val ordinary = random.nextInt(4) > 0
                    recorders.forEach { it.onFieldChanged(ordinary, focused = true) }
                    wakeNs = now
                }
                if (random.nextInt(density) == 0) {
                    val duration = random.nextLong(0L, 10L).coerceAtMost(now)
                    // 量測的起點不能早於 action，所以 action 在較早的時刻開始。
                    now = moment - duration
                    val actions = recorders.map { it.beginAction(Source.HARDWARE) }
                    now = moment
                    recorders.zip(actions).forEach { (recorder, action) ->
                        action?.let { recorder.recordSpan(it, Phase.LOOKUP, it.startNs) }
                    }
                }
                val expected = eager.drainBatch()
                var actual: Batch? = null
                if (now >= wakeNs) {
                    wakes += 1
                    actual = lazy.drainBatch()
                    // 取出資料後控制迴圈會馬上再跑一輪。
                    wakeNs = if (actual == null) lazy.nextDrainNs() else now
                }
                assertEquals(expected, actual, "seed $seed at $now")
                if (expected != null) {
                    batches += 1
                    episodes += expected.episodes.size
                }
            }
            assertTrue(wakes < 1_600, "seed $seed woke $wakes times")
        }
        assertTrue(batches > 1_000 && episodes > 300, "$batches batches, $episodes episodes")
    }

    @Test
    fun `no deadline exists without capture and an open field bounds the wait by one batch delay`() {
        var now = 1_000L
        val recorder = InputPerformanceRecorder({ now })
        assertEquals(Long.MAX_VALUE, recorder.nextDrainNs())
        recorder.start(Mode.BENCHMARK_OFF)
        assertEquals(Long.MAX_VALUE, recorder.nextDrainNs())
        recorder.onFieldChanged(ordinary = true, focused = true)
        assertEquals(500_001_000L, recorder.nextDrainNs())
        val action = assertNotNull(recorder.beginAction(Source.HARDWARE))
        now = 2_000L
        assertTrue(recorder.recordSpan(action, Phase.LOOKUP, action.startNs))
        recorder.onFieldChanged(ordinary = true, focused = false)
        // 離開欄位後，留在記憶體的歷史仍在 250 ms 後清掉，剩下的樣本仍準時寫出。
        assertEquals(250_002_001L, recorder.nextDrainNs())
        now = 250_002_001L
        assertNull(recorder.drainBatch())
        assertEquals(0, recorder.snapshot().historySamples)
        assertEquals(500_002_000L, recorder.nextDrainNs())
        now = 500_002_000L
        assertNotNull(recorder.drainBatch())
        assertEquals(Long.MAX_VALUE, recorder.nextDrainNs())
    }

    @Test
    fun `a full batch signals once and is due immediately`() {
        var signals = 0
        val limits = Limits(batchSize = 4, pendingSampleCapacity = 32)
        val recorder = InputPerformanceRecorder({ 100L }, limits) { signals += 1 }
        recorder.start(Mode.BENCHMARK_OFF)
        recorder.onFieldChanged(ordinary = true, focused = true)
        val action = assertNotNull(recorder.beginAction(Source.HARDWARE))
        repeat(6) {
            assertEquals(if (it < 4) 0 else 1, signals)
            assertTrue(recorder.recordSpan(action, Phase.LOOKUP, action.startNs))
        }
        assertEquals(0L, recorder.nextDrainNs())
        assertEquals(4, assertNotNull(recorder.drainBatch()).samples.size)
        assertEquals(1, signals)
    }

    @Test
    fun `resource polls are due exactly one second after the last reading of an open field`() {
        var now = 5_000_000_000L
        val recorder = InputPerformanceRecorder({ now })
        val sampler =
            InputPerformanceResources({ now }, { InputPerformanceResources.Readings() }, recorder::resourceLease)
        assertEquals(Long.MAX_VALUE, sampler.nextPollNs())
        recorder.start(Mode.BENCHMARK_OFF)
        recorder.onFieldChanged(ordinary = true, focused = true)
        assertTrue(sampler.nextPollNs() <= now)
        assertNull(sampler.poll())
        assertEquals(6_000_000_000L, sampler.nextPollNs())
        now = 5_999_999_999L
        assertNull(sampler.poll())
        now += 1L
        assertNotNull(sampler.poll())
        assertEquals(7_000_000_000L, sampler.nextPollNs())
    }

    @Test
    fun `a prepared export must be released at its expiry`() {
        val build = InputPerformanceStore.Build("0.0.0", "0000000", "development-synthetic")
        val runtime = PerformanceRuntime(File("unused"), build, { 0L })
        assertEquals(Long.MAX_VALUE, runtime.nextExpiryNs)
        // JVM 單元測試沒有可用的 org.json，無法真的準備匯出，直接放入一份。
        val summary = InputPerformanceStore.Summary()
        val snapshot = InputPerformanceStore.Snapshot(emptyMap(), summary, Any(), 0L)
        val field = runtime.javaClass.getDeclaredField("prepared").apply { isAccessible = true }
        val owned = field.type.declaredConstructors.single().apply { isAccessible = true }
        field.set(runtime, owned.newInstance(PerformancePreparedExport(1L, summary, emptyList(), 900L), snapshot, 0L))
        assertEquals(900_000_000L, runtime.nextExpiryNs)
    }
}
