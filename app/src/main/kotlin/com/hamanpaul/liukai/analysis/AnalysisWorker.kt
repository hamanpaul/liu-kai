package com.hamanpaul.liukai.analysis

import java.util.concurrent.ScheduledThreadPoolExecutor
import java.util.concurrent.ThreadFactory
import java.util.concurrent.TimeUnit

/** Tasks execute serially and asynchronously on the worker. */
internal interface AnalysisWorker {
    fun schedule(delayMs: Long, action: () -> Unit): Cancellation

    fun interface Cancellation {
        fun cancel()
    }
}

/** Serial background scheduling for analysis work. The executor starts its thread on the first task. */
internal class ScheduledAnalysisWorker(
    threadFactory: ThreadFactory = ThreadFactory { action ->
        Thread(action, "liu-kai-analysis").apply { isDaemon = true }
    },
) : AnalysisWorker, AutoCloseable {
    private val executor = ScheduledThreadPoolExecutor(1, threadFactory).apply { removeOnCancelPolicy = true }

    override fun schedule(delayMs: Long, action: () -> Unit): AnalysisWorker.Cancellation {
        require(delayMs >= 0) { "delayMs must be non-negative" }
        val future = executor.schedule(action, delayMs, TimeUnit.MILLISECONDS)
        return AnalysisWorker.Cancellation { future.cancel(false) }
    }

    override fun close() {
        executor.shutdownNow()
    }
}
