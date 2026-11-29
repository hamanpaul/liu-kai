package com.hamanpaul.liukai.analysis

import java.util.concurrent.RejectedExecutionException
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

/** Serial background scheduling for analysis work. */
internal class ScheduledAnalysisWorker(
    private val threadFactory: ThreadFactory = ThreadFactory { action ->
        Thread(action, "liu-kai-analysis").apply { isDaemon = true }
    },
) : AnalysisWorker, AutoCloseable {
    private val lifecycleLock = Any()
    private var closed = false
    private var executor: ScheduledThreadPoolExecutor? = null

    override fun schedule(delayMs: Long, action: () -> Unit): AnalysisWorker.Cancellation {
        require(delayMs >= 0) { "delayMs must be non-negative" }

        val future = synchronized(lifecycleLock) {
            if (closed) throw RejectedExecutionException("analysis worker is closed")
            executorLocked().schedule(Runnable { action() }, delayMs, TimeUnit.MILLISECONDS)
        }
        return AnalysisWorker.Cancellation {
            future.cancel(false)
            Unit
        }
    }

    override fun close() {
        val ownedExecutor = synchronized(lifecycleLock) {
            if (closed) {
                null
            } else {
                closed = true
                executor
            }
        }
        ownedExecutor?.shutdownNow()
    }

    private fun executorLocked(): ScheduledThreadPoolExecutor {
        return executor ?: ScheduledThreadPoolExecutor(1, threadFactory).apply {
            removeOnCancelPolicy = true
        }.also { executor = it }
    }
}
