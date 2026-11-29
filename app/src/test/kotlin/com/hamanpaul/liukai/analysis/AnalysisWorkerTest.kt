package com.hamanpaul.liukai.analysis

import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.ThreadFactory
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertIs
import kotlin.test.assertNotNull
import kotlin.test.assertNotSame
import kotlin.test.assertNull
import kotlin.test.assertSame
import kotlin.test.assertTrue

class AnalysisWorkerTest {
    @Test
    fun `construction and unused close are lazy while delay and lifecycle are validated`() {
        val createdThreads = AtomicInteger()
        val threads = CopyOnWriteArrayList<Thread>()
        val factory = recordingThreadFactory(createdThreads, threads)
        val unused = ScheduledAnalysisWorker(factory)

        assertEquals(0, createdThreads.get(), "construction must not activate the executor")
        val negative = runCatching { unused.schedule(-1) {} }
        assertIs<IllegalArgumentException>(negative.exceptionOrNull(), "negative delay must be rejected")
        unused.close()
        assertEquals(0, createdThreads.get(), "closing an unused worker must remain lazy")
        val rejected = runCatching { unused.schedule(0) {} }
        assertIs<RejectedExecutionException>(rejected.exceptionOrNull(), "closed worker must reject new work")

        val worker = ScheduledAnalysisWorker(factory)
        val completed = CountDownLatch(1)
        val callbackThread = AtomicReference<Thread?>()
        try {
            schedule(worker, 0) {
                callbackThread.set(Thread.currentThread())
                completed.countDown()
            }

            assertTrue(completed.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "scheduled work did not run")
            assertNotSame(Thread.currentThread(), assertNotNull(callbackThread.get()), "work must run off the caller")
            assertEquals(1, createdThreads.get(), "one schedule must create one worker thread")
            assertEquals("liu-kai-analysis", threads.single().name)
            assertTrue(threads.single().isDaemon, "worker thread must be daemon")
        } finally {
            worker.close()
        }
    }

    @Test
    fun `jobs run in submission order on one background thread`() {
        val createdThreads = AtomicInteger()
        val factoryThreads = CopyOnWriteArrayList<Thread>()
        val executingThreads = CopyOnWriteArrayList<Thread>()
        val worker = ScheduledAnalysisWorker(recordingThreadFactory(createdThreads, factoryThreads))
        val firstStarted = CountDownLatch(1)
        val releaseFirst = CountDownLatch(1)
        val secondStarted = CountDownLatch(1)
        val order = CopyOnWriteArrayList<String>()

        try {
            schedule(worker, 0) {
                executingThreads.add(Thread.currentThread())
                firstStarted.countDown()
                releaseFirst.await(TIMEOUT_SECONDS, TimeUnit.SECONDS)
                order.add("first")
            }
            assertTrue(firstStarted.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "first job did not start")

            schedule(worker, 0) {
                executingThreads.add(Thread.currentThread())
                order.add("second")
                secondStarted.countDown()
            }

            assertFalse(
                secondStarted.await(100, TimeUnit.MILLISECONDS),
                "second job must remain queued while the first job is running",
            )
            releaseFirst.countDown()
            assertTrue(secondStarted.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "second job did not run")

            assertEquals(listOf("first", "second"), order)
            assertEquals(1, createdThreads.get(), "serial work must use a single worker thread")
            assertEquals(1, factoryThreads.size)
            assertEquals("liu-kai-analysis", factoryThreads.single().name)
            assertTrue(factoryThreads.single().isDaemon)
            assertEquals(2, executingThreads.size)
            assertSame(executingThreads[0], executingThreads[1])
            assertNotSame(Thread.currentThread(), executingThreads[0])
        } finally {
            releaseFirst.countDown()
            worker.close()
        }
    }

    @Test
    fun `cancel prevents a queued job before a later barrier`() {
        val worker = ScheduledAnalysisWorker()
        val firstStarted = CountDownLatch(1)
        val releaseFirst = CountDownLatch(1)
        val barrierCompleted = CountDownLatch(1)
        val cancelledJobRan = AtomicInteger()

        try {
            schedule(worker, 0) {
                firstStarted.countDown()
                releaseFirst.await(TIMEOUT_SECONDS, TimeUnit.SECONDS)
            }
            assertTrue(firstStarted.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "first job did not start")

            schedule(worker, 0) { cancelledJobRan.incrementAndGet() }.cancel()
            schedule(worker, 0) { barrierCompleted.countDown() }

            releaseFirst.countDown()
            assertTrue(barrierCompleted.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "barrier did not run")
            assertEquals(0, cancelledJobRan.get(), "cancelled queued work must not execute")
        } finally {
            releaseFirst.countDown()
            worker.close()
        }
    }

    @Test
    fun `delay is honored and close rejects work while a task is active`() {
        val worker = ScheduledAnalysisWorker()
        val releaseActive = CountDownLatch(1)
        try {
            val warmup = CountDownLatch(1)
            val defaultWorkerThread = AtomicReference<Thread?>()
            schedule(worker, 0) {
                defaultWorkerThread.set(Thread.currentThread())
                warmup.countDown()
            }
            assertTrue(warmup.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "worker warmup did not run")
            val workerThread = assertNotNull(defaultWorkerThread.get())
            assertEquals("liu-kai-analysis", workerThread.name)
            assertTrue(workerThread.isDaemon, "default worker thread must be daemon")

            val delayMs = 250L
            val requestedAtNs = System.nanoTime()
            val delayedCompleted = CountDownLatch(1)
            val actualAtNs = AtomicLong()
            schedule(worker, delayMs) {
                actualAtNs.set(System.nanoTime())
                delayedCompleted.countDown()
            }
            assertTrue(delayedCompleted.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "delayed job did not run")
            assertTrue(
                actualAtNs.get() - requestedAtNs >= TimeUnit.MILLISECONDS.toNanos(delayMs),
                "job ran before its requested delay",
            )

            val activeStarted = CountDownLatch(1)
            val activeDeadlineNs = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
            schedule(worker, 0) {
                activeStarted.countDown()
                while (releaseActive.count > 0) {
                    val remainingNs = activeDeadlineNs - System.nanoTime()
                    if (remainingNs <= 0L) break
                    try {
                        releaseActive.await(remainingNs, TimeUnit.NANOSECONDS)
                    } catch (_: InterruptedException) {
                        // Keep the task active after close interrupts it; finally releases the latch.
                    }
                }
            }
            assertTrue(activeStarted.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "active job did not start")

            val closeCompleted = CountDownLatch(1)
            val closeFailure = AtomicReference<Throwable?>()
            Thread({
                try {
                    worker.close()
                } catch (failure: Throwable) {
                    closeFailure.set(failure)
                } finally {
                    closeCompleted.countDown()
                }
            }, "analysis-worker-close-test").apply {
                isDaemon = true
                start()
            }

            assertTrue(closeCompleted.await(TIMEOUT_SECONDS, TimeUnit.SECONDS), "close waited for active work")
            assertNull(closeFailure.get(), "close must complete without throwing")
            val afterClose = runCatching { worker.schedule(0) {} }
            assertIs<RejectedExecutionException>(afterClose.exceptionOrNull(), "close must reject future work")
        } finally {
            releaseActive.countDown()
            worker.close()
        }
    }

    private fun schedule(
        worker: AnalysisWorker,
        delayMs: Long,
        action: () -> Unit,
    ): AnalysisWorker.Cancellation {
        val outcome = runCatching { worker.schedule(delayMs, action) }
        assertTrue(outcome.isSuccess, "schedule($delayMs) threw ${outcome.exceptionOrNull()}")
        return outcome.getOrThrow()
    }

    private fun recordingThreadFactory(
        createdThreads: AtomicInteger,
        threads: MutableList<Thread>,
    ): ThreadFactory = ThreadFactory { action ->
        createdThreads.incrementAndGet()
        Thread(action, "liu-kai-analysis").apply {
            isDaemon = true
            threads.add(this)
        }
    }

    private companion object {
        const val TIMEOUT_SECONDS = 5L
    }
}
