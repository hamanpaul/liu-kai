package com.hamanpaul.liukai.ime

import com.hamanpaul.liukai.doctor.AndroidDoctorBuildTest
import com.hamanpaul.liukai.doctor.DoctorInputProducerAdditionalTest
import com.hamanpaul.liukai.doctor.DoctorInputProducerTest
import com.hamanpaul.liukai.doctor.DoctorInstrumentationTest
import com.hamanpaul.liukai.doctor.DoctorReportArtifactTargetTest
import com.hamanpaul.liukai.doctor.DoctorLocalReportArchiveTest
import com.hamanpaul.liukai.doctor.DoctorLocalReportSessionTest
import com.hamanpaul.liukai.doctor.DoctorLocalReportSessionAdditionalTest
import com.hamanpaul.liukai.doctor.DoctorRingFunctionContractTest
import com.hamanpaul.liukai.doctor.DoctorProducerFunctionContractTest
import com.hamanpaul.liukai.doctor.DoctorSettingsPresentationAdditionalTest
import com.hamanpaul.liukai.doctor.DoctorSettingsPresentationTest
import com.hamanpaul.liukai.doctor.DoctorSpscRingTest
import com.hamanpaul.liukai.doctor.DoctorStatusThrottleTest
import com.hamanpaul.liukai.doctor.DoctorWriterBatchTest
import com.hamanpaul.liukai.doctor.DoctorWriterCoreTest
import com.hamanpaul.liukai.doctor.DoctorWriterParkTest
import org.junit.runner.JUnitCore

/** Reuses the JVM regressions on the device; no test logic is copied. */
internal object DoctorUnitDeviceProbe {
    fun run(): String {
        val result = JUnitCore.runClasses(
            AndroidDoctorBuildTest::class.java,
            DoctorInputProducerTest::class.java,
            DoctorInputProducerAdditionalTest::class.java,
            DoctorInstrumentationTest::class.java,
            DoctorSettingsPresentationTest::class.java,
            DoctorSettingsPresentationAdditionalTest::class.java,
            DoctorSpscRingTest::class.java,
            DoctorWriterCoreTest::class.java,
            DoctorReportArtifactTargetTest::class.java,
            DoctorLocalReportArchiveTest::class.java,
            DoctorLocalReportSessionTest::class.java,
            DoctorLocalReportSessionAdditionalTest::class.java,
            DoctorRingFunctionContractTest::class.java,
            DoctorProducerFunctionContractTest::class.java,
            DoctorWriterBatchTest::class.java,
            DoctorWriterParkTest::class.java,
            DoctorStatusThrottleTest::class.java,
        )
        check(result.runCount > 0 && result.ignoreCount == 0 && result.wasSuccessful()) {
            "Doctor device regressions failed: " + result.failures.joinToString("\n")
        }
        return "Doctor device regressions verified: ${result.runCount} tests."
    }
}
