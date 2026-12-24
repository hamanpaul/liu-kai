package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.content.Intent
import android.os.Looper
import android.os.SystemClock
import android.view.View
import android.view.ViewGroup
import android.view.accessibility.AccessibilityNodeInfo
import android.widget.Button
import android.widget.ListView
import android.widget.TextView
import com.hamanpaul.liukai.analysis.AnalysisRuntime
import com.hamanpaul.liukai.analysis.AnalysisStore
import com.hamanpaul.liukai.analysis.AnalysisUnchangedSaveTest
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisRecord
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ConfirmedPair
import com.hamanpaul.liukai.core.analysis.EngineObservation
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.settings.AnalysisActivity
import java.io.File
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import org.junit.runner.JUnitCore

/** 以合成字表與合成紀錄，在真正的「輸入分析」頁驗證推測文字；只在空的測試資料上執行，結束時清除。 */
internal object AnalysisHintsDeviceProbe {
    fun run(inst: Instrumentation): String {
        val unchanged = JUnitCore.runClasses(AnalysisUnchangedSaveTest::class.java)
        check(unchanged.runCount == 7 && unchanged.ignoreCount == 0 && unchanged.wasSuccessful()) {
            "stage=analysis_hints_unit " + unchanged.failures.joinToString("\n")
        }
        return Probe(inst, unchanged.runCount).run()
    }

    private class Probe(private val inst: Instrumentation, private val unitTests: Int) {
        private val context = inst.targetContext
        private val store = AnalysisStore(File(context.filesDir, "analysis"))
        private val snapshotFile = File(context.filesDir, "analysis/snapshot.tsv")
        private val tableFile = File(context.filesDir, "table.liutb")

        fun run(): String {
            check(Looper.myLooper() != Looper.getMainLooper() && shell("getprop ro.kernel.qemu") == "1" &&
                shell("cat /data/local/tmp/liu-kai-analysis-service-fixture") == "liu-kai-analysis-service-v1") {
                "stage=analysis_hints_owned_emulator"
            }
            // 行程剛啟動，還沒有人使用 AnalysisRuntime，可以直接放入紀錄
            val generation = store.load().let { previous ->
                check(previous == null || previous == AnalysisSnapshot(control = AnalysisControl(
                    generation = previous.control.generation))) { "stage=analysis_hints_existing_data" }
                (previous?.control?.generation ?: 0L) + 1L
            }
            val seeded = snapshot(generation, System.currentTimeMillis())
            store.save(seeded)
            check(snapshotFile.setLastModified(MARK)) { "stage=analysis_hints_mark" }
            val stored = snapshotFile.readBytes()
            val table = tableFile.readBytes()
            var page = Page(inst.startActivitySync(Intent(context, AnalysisActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) as AnalysisActivity)
            fun cleanup() {
                tableFile.writeBytes(table)
                onMain { page.activity.finishAndRemoveTask() }
                clear()
            }
            try {
                page.awaitHints("shown", expected)
                page.assertVisible("pair", PAIRS.first().first)
                page.assertVisible("observation", OBSERVATIONS.first().first)
                check(snapshotFile.lastModified() == MARK && snapshotFile.readBytes().contentEquals(stored) &&
                    "推測" !in stored.decodeToString()) { "stage=analysis_hints_stored changed saved data" }

                // 字表損毀時安靜地沒有推測，恢復後重新整理就回來
                tableFile.writeText("synthetic damaged table")
                page.refresh()
                page.awaitHints("damaged_table", expected.mapValues { null })
                tableFile.writeBytes(table)
                page.refresh()
                page.awaitHints("restored_table", expected)

                // 推測還在計算時重建頁面
                val monitor = inst.addMonitor(AnalysisActivity::class.java.name, null, false)
                try {
                    onMain {
                        page.refreshButton.performClick()
                        page.activity.recreate()
                    }
                    page = Page(checkNotNull(monitor.waitForActivityWithTimeout(TIMEOUT_MS)) {
                        "stage=analysis_hints_recreated timed out"
                    } as AnalysisActivity)
                } finally {
                    inst.removeMonitor(monitor)
                }
                page.awaitHints("recreated", expected)

                // 分類後不再推測，其他列不變
                val classified = PAIRS.first().first
                page.editFirstPair(PairCategory.CANDIDATE_SELECTION)
                page.awaitHints("classified", expected + (classified to null))
                val saved = seeded.copy(pairs = seeded.pairs.map {
                    if (it.key == classified) it.copy(category = PairCategory.CANDIDATE_SELECTION) else it
                })
                check(snapshotFile.readBytes().contentEquals(AnalysisCodec.encode(saved))) {
                    "stage=analysis_hints_classified changed anything but the category"
                }
            } catch (failure: Throwable) {
                runCatching { cleanup() }.exceptionOrNull()?.let(failure::addSuppressed)
                throw failure
            }
            cleanup()
            return "Analysis hints verified: unit_tests=$unitTests pairs=${PAIRS.size} observations=${OBSERVATIONS.size} " +
                "last_line=true not_stored=true unchanged_not_rewritten=true damaged_table_silent=true " +
                "recreated=true classified_hidden=true."
        }

        private fun clear() {
            val replies = ArrayBlockingQueue<Any>(1)
            onMain { AnalysisRuntime.get(context).clearAndDisable { replies.add(it) } }
            checkNotNull(replies.poll(TIMEOUT_MS, TimeUnit.MILLISECONDS)) { "stage=analysis_hints_clear timed out" }
            val cleared = store.load()
            check(cleared != null && cleared.pairs.isEmpty() && cleared.observations.isEmpty() &&
                !cleared.control.enabled && cleared.control.consentVersion == 0) { "stage=analysis_hints_clear" }
        }

        private fun snapshot(generation: Long, now: Long): AnalysisSnapshot {
            // 次數遞減，所以頁面順序與清單相同
            val pairs = PAIRS.mapIndexed { index, (key, _) ->
                val category = if (key == CLASSIFIED) PairCategory.TYPO else PairCategory.UNKNOWN
                ConfirmedPair(key, category, 90L - index, now, now)
            }
            val observations = OBSERVATIONS.mapIndexed { index, (key, _) ->
                EngineObservation(key, 90L - index, now, now)
            }
            return AnalysisSnapshot(pairs, observations, AnalysisControl(consentVersion = 1, generation = generation))
        }

        private inner class Page(val activity: AnalysisActivity) {
            val refreshButton = onMain {
                ArrayList<View>().also {
                    activity.window.decorView.findViewsWithText(it, "重新整理", View.FIND_VIEWS_WITH_TEXT)
                }.single() as Button
            }
            private val list = generateSequence<View>(refreshButton) { it.parent as? View }
                .first { it is ListView } as ListView

            fun refresh() {
                await("refresh_ready") { onMain { refreshButton.isEnabled } }
                onMain { refreshButton.performClick() }
            }

            /** 每筆紀錄的文字都是三行，有推測時多一行，且在最後。 */
            fun awaitHints(stage: String, expected: Map<Any?, String?>) {
                var actual: Map<Any?, String?> = emptyMap()
                await(stage, { "expected=$expected actual=$actual" }) {
                    actual = onMain {
                        recordPositions().associate { (key, position) ->
                            val lines = label(list.adapter.getView(position, null, list)).text.lines()
                            check(lines.size in 3..4) { "stage=analysis_hints_$stage unexpected row text" }
                            key to lines.getOrNull(3)
                        }
                    }
                    actual == expected
                }
            }

            /** 捲到這一列後，螢幕上真的看得到推測。 */
            fun assertVisible(stage: String, key: Any?) {
                val hint = checkNotNull(expected[key])
                onMain { list.setSelection(recordPositions().toMap().getValue(key)) }
                await("visible_$stage") {
                    InputPerformanceUiDeviceProbe.currentNodes(inst).any {
                        it.isVisibleToUser && it.packageName == context.packageName &&
                            it.text?.endsWith("\n$hint") == true
                    }
                }
            }

            fun editFirstPair(category: PairCategory) {
                await("edit_ready") { onMain { refreshButton.isEnabled } }
                onMain {
                    val row = list.adapter.getView(recordPositions().first().second, null, list) as ViewGroup
                    ArrayList<View>().also { row.findViewsWithText(it, "編輯分類", View.FIND_VIEWS_WITH_TEXT) }
                        .single().performClick()
                }
                await("category_chosen") {
                    InputPerformanceUiDeviceProbe.currentNodes(inst).any {
                        it.text?.toString() == category.label && it.isVisibleToUser &&
                            it.performAction(AccessibilityNodeInfo.ACTION_CLICK)
                    }
                }
            }

            private fun recordPositions(): List<Pair<Any?, Int>> =
                (0 until list.adapter.count).mapNotNull { position ->
                    (list.adapter.getItem(position) as? AnalysisRecord<*>)?.let { it.key to position }
                }

            private fun label(row: View) = (row as ViewGroup).getChildAt(0) as TextView
        }

        private fun await(stage: String, detail: () -> String = { "" }, condition: () -> Boolean) {
            val deadline = SystemClock.elapsedRealtime() + TIMEOUT_MS
            while (!condition()) {
                check(SystemClock.elapsedRealtime() < deadline) { "stage=analysis_hints_$stage timed out ${detail()}" }
                SystemClock.sleep(40L)
            }
        }

        private fun <T> onMain(action: () -> T): T = InputPerformanceUiDeviceProbe.onMain(inst, action)

        private fun shell(command: String) =
            InputPerformanceUiDeviceProbe.shellBytes(inst, command).decodeToString().trim()
    }

    private fun observation(
        reason: ObservationReason, code: String, codeKind: CodeKind = CodeKind.LIU,
        language: Language = Language.TRADITIONAL,
    ) = ObservationKey(reason.kind ?: ObservationKind.REJECTED, reason, codeKind, language, code, null)

    private const val TIMEOUT_MS = 15_000L
    private const val MARK = 1_600_000_000_000L
    private val CLASSIFIED = PairKey("乙", "甲")

    // 字碼來自合成字表 synthetic-ibus.txt 與 synthetic-lime.txt
    private val PAIRS = listOf(
        PairKey("甲", "乙") to "推測：選錯候選（兩字同碼 a）",
        PairKey("中", "忠") to "推測：漏打（少按一鍵：q → qa）",
        PairKey("天水", "人") to "推測：錯字（多按空白鍵：ab c → abc）",
        PairKey("天", "天 ") to "推測：漏打（少了「 」）",
        PairKey("合成甲乙丙丁", "全然不同的字") to null,
        CLASSIFIED to null,
    )
    private val OBSERVATIONS = listOf(
        observation(ObservationReason.NO_MATCH_AT_CONFIRMATION, "abb") to
            "推測想打：天（ab）、天木（ab b）、地（abv）、人（abc）",
        observation(ObservationReason.NO_MATCH_AT_CONFIRMATION, "xx", CodeKind.HOMOPHONE) to "推測想打：雲（x,）",
        observation(ObservationReason.MAX_CODE_LENGTH, "abcd") to "推測想打：人（abc）、和（abcd）",
        observation(ObservationReason.NO_MATCH_AT_CONFIRMATION, "zz") to null,
        observation(ObservationReason.NO_MATCH_AT_CONFIRMATION, "abb", CodeKind.WILDCARD) to null,
        observation(ObservationReason.NO_MATCH_AT_CONFIRMATION, "abb", language = Language.SIMPLIFIED) to null,
        observation(ObservationReason.INVALID_CODE_KEY, "abb") to null,
    )
    private val expected: Map<Any?, String?> = (PAIRS + OBSERVATIONS).toMap()
}
