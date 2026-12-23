package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.text.InputType
import android.view.View
import android.view.accessibility.AccessibilityNodeInfo
import android.widget.LinearLayout
import android.widget.TextView
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorExportPreview
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.core.engine.InputMode
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.ZhuyinStage
import com.hamanpaul.liukai.core.ime.SoftKey
import com.hamanpaul.liukai.data.KeyboardSettings
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorLocalReportDraft
import com.hamanpaul.liukai.doctor.DoctorLocalReportOperation
import com.hamanpaul.liukai.doctor.DoctorLocalReportResult
import com.hamanpaul.liukai.doctor.DoctorPreparedExport
import com.hamanpaul.liukai.doctor.DoctorReportArtifactInfo
import com.hamanpaul.liukai.doctor.DoctorReportOperation
import com.hamanpaul.liukai.doctor.DoctorReportResult
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.settings.DoctorLocalReportSection
import com.hamanpaul.liukai.settings.DoctorSettingsSection
import com.hamanpaul.liukai.settings.PerformanceSettingsSection
import com.hamanpaul.liukai.settings.SettingsActivity

/** 設定頁診斷區塊與鍵盤狀態列遇到失效草稿、取消選檔、畫面已關閉時的行為；草稿都是合成的，不寫出任何檔案。 */
internal object SettingsBoundaryDeviceProbe {
    private const val DOCTOR_EXPORT = 2
    private const val PERFORMANCE_EXPORT = 3
    private const val LOCAL_REPORT = 5
    private const val VIEW = "查看本機回報"
    private const val DISCARD = "捨棄回報草稿"

    private val picked = Intent().setData(Uri.parse("content://com.hamanpaul.liukai.synthetic/none"))
    private val prepared = DoctorPreparedExport(
        DoctorExportHandle(1L, 0L, Long.MAX_VALUE), DoctorExportPreview(0L, 1, 0L, 1L, null, null, 0L, 0L),
    )

    fun run(inst: Instrumentation): String {
        val doctor = AndroidDoctorController.get(inst.targetContext)
        check(doctor.awaitWriterIdleForTest(10_000))
        check(doctor.localReportDraft() == null) { "settings boundaries require an unowned draft slot" }
        val activity = inst.startActivitySync(
            Intent(inst.targetContext, SettingsActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        ) as SettingsActivity
        var checks = 0
        try {
            inst.runOnMainSync {
                checks += localReport(activity, doctor) + doctorExport(activity) + performanceExport(activity) + keyboard(activity, doctor)
            }
            check(doctor.awaitWriterIdleForTest(10_000))
            check(doctor.localReportDraft() == null) { "a synthetic draft reached the real controller" }
        } finally {
            inst.runOnMainSync { activity.finish() }
            inst.waitForIdleSync()
        }
        checks += SettingsRaceDeviceProbe.run(inst)
        return "Settings boundaries verified: checks=$checks."
    }

    private fun localReport(activity: Activity, doctor: AndroidDoctorController): Int {
        val page = Page(activity)
        val subscription = doctor.subscribe(Ignored)
        val section = DoctorLocalReportSection(activity, page.root, null, doctor, subscription)
        val draft = DoctorLocalReportDraft(11L, null, true, "合成摘要")
        fun finished(operation: DoctorLocalReportOperation, failure: DoctorStoreFailure? = null) =
            DoctorLocalReportResult(operation, failure)

        section.changed(null)
        page.expect("尚無回報草稿", VIEW to false, DISCARD to true)
        section.changed(draft)
        page.expect("沒有可匯出的對應診斷", VIEW to true)
        page.click(VIEW)
        page.expect("沒有可匯出的對應診斷")
        section.changed(draft.copy(pendingOperation = DoctorLocalReportOperation.PREPARE))
        page.expect("正在準備本次回報", VIEW to false, DISCARD to false)
        section.changed(draft.copy(lastResult = finished(DoctorLocalReportOperation.LOCAL_SAVE)))
        page.expect("本機回報包已儲存", VIEW to false, DISCARD to true)
        section.changed(draft.copy(cleanupOnly = true))
        page.expect("沒有可匯出的對應診斷", VIEW to false)
        section.changed(draft.copy(lastResult = finished(DoctorLocalReportOperation.PREPARE, DoctorStoreFailure.IO_ERROR)))
        page.expect("本次回報未完成", VIEW to false)
        section.changed(
            draft.copy(sourcePrepared = prepared, lastResult = finished(DoctorLocalReportOperation.PIN, DoctorStoreFailure.IO_ERROR)),
        )
        page.expect("本次回報未完成", VIEW to true)

        section.result(DoctorReportResult(DoctorReportOperation.PIN))
        page.expect("本次回報未完成")
        section.result(DoctorReportResult(DoctorReportOperation.PIN, failure = DoctorStoreFailure.IO_ERROR))
        page.expect("本機回報未完成")

        // 同一份草稿只主動詢問一次；詢問期間換了草稿也不疊加對話框。
        repeat(2) { section.changed(draft.copy(sourcePrepared = prepared)) }
        section.changed(draft.copy(draftId = 12L, sourcePrepared = prepared))
        page.expect("本次錯誤的診斷已固定", VIEW to true)

        check(!section.onActivityResult(DOCTOR_EXPORT, Activity.RESULT_OK, picked))
        check(section.onActivityResult(LOCAL_REPORT, Activity.RESULT_CANCELED, picked))
        page.expect("已取消另存")
        check(section.onActivityResult(LOCAL_REPORT, Activity.RESULT_OK, picked))
        page.expect("原回報預覽已失效")
        check(section.onActivityResult(LOCAL_REPORT, Activity.RESULT_OK, null))
        page.expect("已取消另存")

        section.detach()
        page.expectUnchanged {
            section.refresh()
            section.changed(null)
            section.result(DoctorReportResult(DoctorReportOperation.PIN, failure = DoctorStoreFailure.IO_ERROR))
            check(section.onActivityResult(LOCAL_REPORT, Activity.RESULT_OK, picked))
        }

        // 選檔期間畫面重建：回來時草稿已不存在，不得寫入其他草稿。
        val restored = Page(activity)
        val state = Bundle().apply { putLong("local-report-picker-draft", draft.draftId) }
        val resumed = DoctorLocalReportSection(activity, restored.root, state, doctor, subscription)
        resumed.changed(draft.copy(artifactInfo = DoctorReportArtifactInfo("synthetic.zip", 1L, "0".repeat(64))))
        restored.expect("本次回報已固定", VIEW to true)
        check(resumed.onActivityResult(LOCAL_REPORT, Activity.RESULT_OK, picked))
        restored.expect("原回報預覽已失效")
        resumed.detach()
        subscription.detach()
        return page.checks + restored.checks
    }

    private fun doctorExport(activity: Activity): Int {
        val page = Page(activity)
        val section = DoctorSettingsSection(activity, page.root, null)
        check(!section.onActivityResult(99, Activity.RESULT_OK, picked))
        check(section.onActivityResult(DOCTOR_EXPORT, Activity.RESULT_CANCELED, null))
        page.expect("已取消選擇儲存位置。")
        check(section.onActivityResult(DOCTOR_EXPORT, Activity.RESULT_OK, picked))
        page.expect("預覽已失效，請重新建立預覽。")
        check(section.onActivityResult(DOCTOR_EXPORT, Activity.RESULT_OK, null))
        page.expect("已取消選擇儲存位置。")
        section.onDoctorReportResult(DoctorReportResult(DoctorReportOperation.PIN))
        section.detach(changingConfiguration = false)

        // 沒有保留區間的預覽要能原樣存回，選檔期間關閉畫面也不能取消它。
        val export = Bundle().apply {
            putLong("token", 7L)
            putLong("epoch", 0L)
            putLong("expires", Long.MAX_VALUE)
            putInt("count", 1)
            putLong("oldest", -1L)
            putLong("newest", -1L)
            putBoolean("choosing", true)
        }
        val restored = Page(activity)
        val resumed = DoctorSettingsSection(activity, restored.root, Bundle().apply { putBundle("doctor-export", export) })
        val saved = Bundle().also(resumed::saveState).getBundle("doctor-export")!!
        check(saved.getLong("token") == 7L && saved.getLong("oldest") == -1L && saved.getLong("newest") == -1L)
        check(saved.getBoolean("choosing"))
        resumed.detach(changingConfiguration = false)
        return page.checks + 2
    }

    private fun performanceExport(activity: Activity): Int {
        val page = Page(activity)
        val section = PerformanceSettingsSection(activity, page.root, null)
        check(!section.onActivityResult(DOCTOR_EXPORT, Activity.RESULT_OK, picked))
        check(section.onActivityResult(PERFORMANCE_EXPORT, Activity.RESULT_CANCELED, null))
        page.expect("已取消選擇效能 ZIP 的儲存位置。")
        check(section.onActivityResult(PERFORMANCE_EXPORT, Activity.RESULT_OK, null))
        page.expect("未取得有效儲存位置")
        check(section.onActivityResult(PERFORMANCE_EXPORT, Activity.RESULT_OK, picked))
        page.expect("效能預覽已失效")
        section.detach(changingConfiguration = false)
        page.expectUnchanged { section.refresh() }
        page.expectUnchanged(page::clickAll)
        return page.checks
    }

    /** 停在符號層時中文已由服務恢復：返回字母層不得再切換一次中英文；密碼欄的狀態列不可點。 */
    private fun keyboard(activity: Activity, doctor: AndroidDoctorController): Int {
        val sent = ArrayList<SoftKey>()
        var settingsOpened = 0
        val ime = ImeView(activity, object : ImeActions {
            override fun onSoftKey(key: SoftKey) { sent += key }
            override fun onCandidateTap(index: Int) = Unit
            override fun onOpenSettings() { settingsOpened++ }
            override fun onVoice() = Unit
            override fun onPunctuation(text: String) = Unit
            override fun onLanguage(language: Language) = Unit
            override fun onHide() = Unit
        }, doctor)
        fun state(mode: InputMode) = UiState(
            mode = mode, composing = "", candidates = emptyList(), pageStart = 0, homophoneOf = null,
            tableLoaded = true, failed = false, language = Language.entries.first(), languages = Language.entries,
            codeHint = null, nextKeys = null, fieldHasText = false, zhuyinStage = ZhuyinStage.INACTIVE, zhuyinText = "",
            imeActive = true, engineIsComposing = false,
        )
        fun find(description: String): View =
            DoctorExportRetryDeviceProbe.views(ime).first { it.contentDescription?.toString() == description }
        fun shows(description: String, label: String) = DoctorExportRetryDeviceProbe.views(find(description))
            .filterIsInstance<TextView>().any { it.text.toString() == label }
        ime.applySettings(KeyboardSettings(keyPreview = false))

        ime.render(state(InputMode.CHINESE))
        check(find("key:symbols").performClick() && sent == listOf<SoftKey>(SoftKey.ToggleEnglish))
        ime.render(state(InputMode.ENGLISH))
        check(shows("key:symbols", "ABC"))
        check(find("key:symbols").performClick() && sent.last() == SoftKey.ToggleEnglish && sent.size == 2)

        ime.render(state(InputMode.CHINESE))
        check(find("key:symbols").performClick() && sent.size == 3)
        check(shows("key:symbols", "中"))
        check(find("key:symbols").performClick() && sent.size == 3) { "returning to letters toggled the mode again: $sent" }
        check(shows("key:symbols", "?123"))

        val focus = AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS
        find("key:symbols").performAccessibilityAction(focus, null)
        check(sent.size == 3) { "an accessibility focus must not press the key" }

        for (type in listOf(InputType.TYPE_TEXT_VARIATION_PASSWORD, InputType.TYPE_TEXT_VARIATION_NORMAL)) {
            doctor.updateInputState(DoctorEditorState(InputType.TYPE_CLASS_TEXT or type, 0), DoctorEventMode.LIU, true)
            ime.render(state(InputMode.CHINESE))
            check(!find("doctor_status").isClickable)
            find("doctor_status").performClick()
        }
        doctor.updateInputState(null, DoctorEventMode.NONE, false)
        check(settingsOpened == 0) { "the status label opened settings without a draft" }
        return 9
    }

    class Page(activity: Activity) {
        val root = LinearLayout(activity)
        var checks = 0
            private set
        private val labels get() = List(root.childCount, root::getChildAt).filterIsInstance<TextView>()
        private fun button(label: String) = labels.single { it.text.toString() == label }

        fun click(label: String) = check(button(label).performClick())

        fun clickAll() = labels.forEach { it.performClick() }

        fun expect(text: String, vararg enabled: Pair<String, Boolean>) {
            checks++
            check(labels.any { text in it.text }) { "missing \"$text\" in ${labels.map { it.text }}" }
            for ((label, expected) in enabled) check(button(label).isEnabled == expected) { "$text: $label enabled != $expected" }
        }

        fun expectUnchanged(action: () -> Unit) {
            checks++
            val before = labels.map { it.text.toString() to it.isEnabled }
            action()
            check(labels.map { it.text.toString() to it.isEnabled } == before) { "a closed page must not change" }
        }
    }

    private object Ignored : DoctorRuntimeListener {
        override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
        override fun onDoctorResult(result: DoctorUiResult) = Unit
    }
}
