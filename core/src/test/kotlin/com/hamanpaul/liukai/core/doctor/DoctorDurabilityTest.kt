package com.hamanpaul.liukai.core.doctor

import jdk.jfr.Recording
import jdk.jfr.consumer.RecordingFile
import kotlin.io.path.Path
import kotlin.io.path.exists
import kotlin.io.path.name
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import org.junit.Rule
import org.junit.rules.TemporaryFolder

/** 合併寫入省下的只能是重複的 force；資料與改過的目錄內容都要在返回前落盤。 */
class DoctorDurabilityTest {
    @get:Rule val temporary = TemporaryFolder()

    @Test fun `every write forces its segment and the directory whenever a segment appears or disappears`() {
        val context = DoctorStoreTestContext(
            temporary.newFolder().toPath(), limits = DoctorStoreLimits.DEFAULT.copy(maxRecordBytes = 3_000),
        )
        val store = context.open()
        store.enable().success()
        fun forced(count: Int) = forcedPaths {
            assertEquals(count, store.appendAll(List(count) { context.touchEvent(store, it.toLong()) }).sizes.size)
        }
        val first = "doctor-record-00000000.jsonl"
        val second = "doctor-record-00000001.jsonl"
        assertEquals(listOf(first, "records"), forced(1))
        assertEquals(listOf(first), forced(1))
        assertEquals(listOf(first), forced(4))
        assertEquals(listOf(first, second, "records"), forced(6), "a rotation inside a batch")
        assertEquals(listOf(second), forced(1))
        assertEquals(1, forcedPaths { store.clear().success() }.count { it == "records" })
        assertEquals(listOf(first, "records"), forced(1))
        val reopened = context.open()
        assertEquals(listOf(first, "records"),
            forcedPaths { reopened.append(context.touchEvent(reopened, 9)).success() },
            "an earlier process may have died before forcing the directory")
    }

    @Test fun `records removed by age or by size stay removed after a power loss`() {
        val limits = DoctorStoreLimits.DEFAULT.copy(maxAgeMs = 1_000, maxRecordBytes = 1_000, maxRawBytes = 2_000)
        val context = DoctorStoreTestContext(temporary.newFolder().toPath(), limits = limits)
        val store = context.open()
        store.enable().success()
        store.appendAll(List(4) { context.touchEvent(store, it.toLong()) })
        val before = context.doctorRecordFiles()
        fun forces(action: () -> Unit) = forcedPaths(action).count { it == "records" }
        // 換段與淘汰各改動一次目錄。
        assertEquals(2, forces { store.append(context.touchEvent(store, 9)).success() })
        assertFalse(before.first().exists())
        context.clock.advance(1_001)
        assertEquals(context.doctorRecordFiles().size, forces { store.refreshRetention().success() })
        assertEquals(emptyList(), context.doctorRecordFiles())
    }

    private fun forcedPaths(action: () -> Unit): List<String> = Recording().use { recording ->
        recording.enable("jdk.FileForce").withoutThreshold()
        recording.start()
        action()
        recording.stop()
        val file = temporary.newFile().toPath()
        recording.dump(file)
        RecordingFile.readAllEvents(file).map { Path(it.getString("path")).name }
    }
}
