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
        val start = try { clock() } catch (_: Throwable) { null }
        var completed = false
        try {
            val value = action()
            completed = true
            return value
        } finally {
            // Diagnostic failures must never skip work or replace the action's exception.
            if (start != null && start >= 0L) {
                val end = try { clock() } catch (_: Throwable) { null }
                if (end != null && end >= start) {
                    // Non-negative ordered Long timestamps make subtraction/addition safe.
                    try {
                        val result = if (completed && !failed()) EngineTimingResult.OK else EngineTimingResult.FAILED
                        sink(phase, start, end - start, result)
                    } catch (_: Throwable) { }
                }
            }
        }
    }
}
