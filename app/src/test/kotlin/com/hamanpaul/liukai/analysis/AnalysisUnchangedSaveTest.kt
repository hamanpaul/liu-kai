package com.hamanpaul.liukai.analysis

import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Failure
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ConfirmedPair
import com.hamanpaul.liukai.core.analysis.EngineObservation
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.engine.ImeEvent
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.LiuEngine
import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.TableEntry
import java.io.File
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertIs
import kotlin.test.assertNull
import kotlin.test.assertTrue
import org.junit.Rule
import org.junit.rules.TemporaryFolder

/** 磁碟上已是相同內容時不重寫檔案；需要存檔或回報失敗的情況與每次都重寫時相同。 */
class AnalysisUnchangedSaveTest {
    @get:Rule val temporary = TemporaryFolder()

    @Test
    fun `開啟頁面與重新整理在資料沒有變化時不寫檔`() {
        val h = Harness(content)
        val before = h.file.readBytes()

        repeat(3) {
            val view = h.inspect()
            assertFalse(h.rewritten(), "相同的內容不必再同步到磁碟")
            assertEquals(listOf("多", "少"), view.pairs.map { it.key.correct }, "仍依次數排序")
            assertEquals(content.control, view.control)
            assertEquals(view, h.controller.state.savedSnapshot)
        }

        assertContentEquals(before, h.file.readBytes())
        assertNull(h.controller.state.lastNotSaved)
    }

    @Test
    fun `讀到新觀察後存檔一次，之後不再寫檔`() {
        val h = Harness(content)
        h.reject()

        val view = h.inspect()

        assertTrue(h.rewritten())
        assertEquals(1L, view.observations.single { it.key == REJECTION }.count)
        assertContentEquals(AnalysisCodec.encode(view), h.file.readBytes())
        h.inspect()
        assertFalse(h.rewritten())
        h.reject()
        h.worker.run()
        assertTrue(h.rewritten(), "自動存檔的批次照常寫入")
        h.inspect()
        assertFalse(h.rewritten())
    }

    @Test
    fun `紀錄過期時即使沒有新資料也存檔`() {
        val h = Harness(content)
        h.nowUtcMs = 30L * 24L * 60L * 60L * 1_000L + 150L

        val view = h.inspect()

        assertTrue(h.rewritten())
        assertEquals(listOf("多"), view.pairs.map { it.key.correct })
        assertEquals(content.control.pruned + 1L, view.control.pruned)
        assertEquals(view, h.read())
    }

    @Test
    fun `人工命令沒有改變內容時仍回覆已儲存`() {
        val h = Harness(content)
        var reply: Reply? = null

        h.controller.editCategory(PairKey("無此配對", "正"), PairCategory.TYPO) { reply = it }
        h.worker.run()

        assertEquals(h.controller.state.savedSnapshot, assertIs<Reply.Saved>(reply).snapshot)
        assertFalse(h.rewritten())
        h.controller.editCategory(PairKey("誤", "多"), PairCategory.TYPO) { reply = it }
        h.worker.run()
        assertTrue(h.rewritten())
        assertEquals(assertIs<Reply.Saved>(reply).snapshot, h.read())
    }

    @Test
    fun `檔案被移除或留有未完成的寫入時補存完整快照`() {
        val damages = listOf<(Harness) -> Unit>(
            { assertTrue(it.file.delete()) },
            { assertTrue(it.directory.deleteRecursively()) },
            { File(it.directory, "snapshot.pending").writeText("PENDING\n") },
            { File(it.directory, "snapshot.tsv.tmp").writeText("synthetic unfinished") },
        )
        for (damage in damages) {
            val h = Harness(content)
            damage(h)

            val view = h.inspect()

            assertEquals(listOf("snapshot.tsv"), h.directory.list()?.toList())
            assertContentEquals(AnalysisCodec.encode(view), h.file.readBytes())
        }
    }

    @Test
    fun `檔案內容被外力換掉或損壞時補存記憶體中的快照`() {
        val other = AnalysisCodec.encode(content.copy(control = content.control.copy(dropped = 9L)))
        assertEquals(AnalysisCodec.encode(content).size, other.size, "大小相同也要發現")
        for (bytes in listOf(other, ByteArray(other.size), byteArrayOf())) {
            val h = Harness(content)
            h.file.writeBytes(bytes)

            val view = h.inspect()

            assertEquals(content.control, view.control)
            assertContentEquals(AnalysisCodec.encode(view), h.file.readBytes())
            assertEquals(view, h.read())
            h.rewritten()
            h.inspect()
            assertFalse(h.rewritten(), "補存之後內容相同，不再重寫")
        }
    }

    @Test
    fun `內容相同仍回報不安全的路徑並停止收集`() {
        val h = Harness(content)
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        var reply: Reply? = null

        h.controller.inspect { reply = it }
        h.worker.run()

        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), reply)
        assertFalse(h.controller.state.captureEnabled)
        assertTrue(obstacle.isDirectory)
        assertFalse(h.rewritten())
    }

    private inner class Harness(initial: AnalysisSnapshot) {
        val directory = File(temporary.newFolder(), "analysis")
        val file = File(directory, "snapshot.tsv")
        val worker = InlineWorker()
        var nowUtcMs = 1_000L
        val controller = AndroidAnalysisController(AnalysisStore(directory), Runnable::run, worker) { nowUtcMs }
        private val engine = LiuEngine(CompiledTable.build(listOf(TableEntry("a", "合成甲"), TableEntry("ab", "合成乙"))))

        init {
            AnalysisStore(directory).save(initial)
            controller.start {}
            worker.run()
            controller.editorChanged(DoctorEditorState(1, 0), true)
            rewritten()
        }

        fun reject() = controller.withEngineObservation(engine) {
            engine.handle(ImeEvent.Key('a'))
            engine.handle(ImeEvent.Key('!'))
        }

        fun inspect(): AnalysisSnapshot {
            var reply: Reply? = null
            controller.inspect { reply = it }
            worker.run()
            return assertIs<Reply.Viewed>(reply).snapshot
        }

        fun read() = AnalysisStore(directory).load()

        /** 上次詢問之後檔案是否重寫過：以固定的修改時間做記號，重寫會換掉它。 */
        fun rewritten(): Boolean {
            val rewritten = file.lastModified() != MARK
            assertTrue(file.setLastModified(MARK))
            return rewritten
        }
    }

    private class InlineWorker : AnalysisWorker {
        private val tasks = ArrayDeque<() -> Unit>()
        override fun schedule(delayMs: Long, action: () -> Unit): AnalysisWorker.Cancellation {
            tasks.addLast(action)
            return AnalysisWorker.Cancellation { tasks.remove(action) }
        }
        fun run() { while (tasks.isNotEmpty()) tasks.removeFirst()() }
    }

    private companion object {
        const val MARK = 1_600_000_000_000L
        val REJECTION = ObservationKey(ObservationKind.REJECTED, ObservationReason.INVALID_CODE_KEY,
            CodeKind.LIU, Language.TRADITIONAL, "a", null)

        /** 存檔依文字排序、頁面依次數排序，兩者順序不同。 */
        val content = AnalysisSnapshot(
            pairs = listOf(
                ConfirmedPair(PairKey("誤", "少"), PairCategory.UNKNOWN, 1L, 100L, 100L),
                ConfirmedPair(PairKey("誤", "多"), PairCategory.UNKNOWN, 5L, 100L, 200L),
            ),
            observations = listOf(EngineObservation(REJECTION.copy(codeSnapshot = "b"), 1L, 300L, 300L)),
            control = AnalysisControl(
                enabled = true, consentVersion = 1, generation = 7L, dropped = 1L, pruned = 2L, clockRollback = 3L,
            ),
        )
    }
}
