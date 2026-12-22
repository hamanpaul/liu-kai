package com.hamanpaul.liukai.core.engine

/** Fixed, content-free performance boundaries; nested spans retain inclusive durations. */
enum class EngineTimingPhase { ENGINE_HANDLE, LOOKUP, CANDIDATE_BUILD }

enum class EngineTimingResult { OK, FAILED }

/** Supplied by the platform only while anonymous input timing is explicitly active. */
class EngineTiming(
    val clock: () -> Long,
    val sink: (EngineTimingPhase, Long, Long, EngineTimingResult) -> Unit,
) {
    internal inline fun <T> measure(
        phase: EngineTimingPhase,
        failed: () -> Boolean,
        action: () -> T,
    ): T {
        val start = runCatching(clock).getOrDefault(-1L)
        var completed = false
        try {
            return action().also { completed = true }
        } finally {
            // Diagnostic failures must never skip work or replace the action's exception.
            if (start >= 0L) {
                runCatching {
                    val end = clock()
                    // Non-negative ordered Long timestamps make the subtraction safe.
                    if (end >= start) {
                        val result = if (completed && !failed()) EngineTimingResult.OK else EngineTimingResult.FAILED
                        sink(phase, start, end - start, result)
                    }
                }
            }
        }
    }
}
