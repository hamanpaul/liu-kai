package com.hamanpaul.liukai.ime

import com.hamanpaul.liukai.performance.InputPerformanceDeadlineTest
import com.hamanpaul.liukai.performance.InputPerformanceRecorderTest
import com.hamanpaul.liukai.performance.InputPerformanceResourcesTest
import com.hamanpaul.liukai.performance.PerformanceRuntimeTest
import com.hamanpaul.liukai.performance.VerifiedPairsTest
import com.hamanpaul.liukai.doctor.DoctorPerformanceProducerTest
import org.junit.runner.JUnitCore

/** Runs the same pure performance/privacy regressions on ART; test logic stays in one place. */
internal object InputPerformanceUnitDeviceProbe {
    fun run(): String {
        val result = JUnitCore.runClasses(
            InputPerformanceRecorderTest::class.java,
            InputPerformanceResourcesTest::class.java,
            PerformanceRuntimeTest::class.java,
            DoctorPerformanceProducerTest::class.java,
            InputPerformanceDeadlineTest::class.java,
            VerifiedPairsTest::class.java,
        )
        check(result.runCount > 0 && result.ignoreCount == 0 && result.wasSuccessful()) {
            "Performance device regressions failed: " + result.failures.joinToString("\n")
        }
        return "Performance device regressions verified: ${result.runCount} tests."
    }
}
