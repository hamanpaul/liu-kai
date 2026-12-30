package com.hamanpaul.liukai.ime

import android.app.Activity
import android.app.Instrumentation
import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.Looper
import android.os.SystemClock
import android.text.InputType
import android.view.View
import android.view.ViewGroup.LayoutParams
import android.view.inspector.WindowInspector
import android.widget.Button
import android.widget.DatePicker
import android.widget.TextView
import android.widget.TimePicker
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorEventMode
import com.hamanpaul.liukai.core.doctor.DoctorExportPreview
import com.hamanpaul.liukai.core.doctor.DoctorStoreFailure
import com.hamanpaul.liukai.doctor.AndroidDoctorController
import com.hamanpaul.liukai.doctor.DoctorExportHandle
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.doctor.DoctorLocalReportCause
import com.hamanpaul.liukai.doctor.DoctorLocalReportDraft
import com.hamanpaul.liukai.doctor.DoctorLocalReportOperation
import com.hamanpaul.liukai.doctor.DoctorLocalReportResult
import com.hamanpaul.liukai.doctor.DoctorLocalReportSource
import com.hamanpaul.liukai.doctor.DoctorPreparedExport
import com.hamanpaul.liukai.doctor.DoctorRuntimeListener
import com.hamanpaul.liukai.doctor.DoctorRuntimeStatus
import com.hamanpaul.liukai.doctor.DoctorUiOperation
import com.hamanpaul.liukai.doctor.DoctorUiResult
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.performance.InputPerformanceStore
import com.hamanpaul.liukai.performance.PerformanceResult
import com.hamanpaul.liukai.settings.DoctorLocalReportSection
import com.hamanpaul.liukai.settings.DoctorSettingsSection
import com.hamanpaul.liukai.settings.KeyboardSettingsActivity
import com.hamanpaul.liukai.settings.PerformanceSettingsSection
import com.hamanpaul.liukai.settings.createDocument
import java.io.File
import java.io.OutputStream
import java.lang.ref.WeakReference
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.zip.ZipInputStream

/**
 * 設定頁診斷區塊的競態：背景狀態已變而畫面還沒收到、點擊與關閉交錯、選檔結果重複或晚到。
 * 回報草稿、效能預覽與存檔都由真的 controller 處理；區塊放在沒有診斷功能的設定頁，免得真的設定頁也跟著反應。
 */
internal class SettingsRaceDeviceProbe private constructor(private val inst: Instrumentation) {
    private val doctor = AndroidDoctorController.get(inst.targetContext)
    private val results = LinkedBlockingQueue<DoctorUiResult>()
    private val listener = object : DoctorRuntimeListener {
        override fun onDoctorStatus(status: DoctorRuntimeStatus) = Unit
        override fun onDoctorResult(result: DoctorUiResult) { results.offer(result) }
    }
    private val subscription = doctor.subscribe(listener)
    private val host = inst.startActivitySync(
        Intent(inst.targetContext, KeyboardSettingsActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
    )
    private val pages = ArrayList<SettingsBoundaryDeviceProbe.Page>()
    private val blocked = ArrayList<BlockingTarget>()
    private val documents = LinkedHashMap<Uri, String>()
    private val reports = File(inst.targetContext.filesDir, "doctor-reports")

    // ---- 本機回報 ----

    /** 沒有草稿時仍能捨棄上次程序留下的回報暫存。 */
    private fun discardLeftovers() {
        val orphan = File(reports, "doctor-report-${"0".repeat(64)}.zip")
        check(reports.isDirectory || reports.mkdir())
        orphan.writeText("synthetic-leftover")
        val page = page()
        val section = main { reportSection(page) }
        settle()
        main { page.click(DISCARD) }
        main { dialogButton("捨棄").performClick() }
        settle()
        check(!orphan.exists() && doctor.localReportDraft() == null) { "leftover report file survived an explicit discard" }
        main { section.detach() }
    }

    /** 草稿在背景失敗後，畫面上還沒更新的「查看」不得當成可用的預覽。 */
    private fun failedPreparation() {
        // 1970 年沒有任何記錄，固定診斷必定失敗。
        offerError(errorAtMs = 1L)
        val failed = draft()
        check(failed.lastResult?.operation == DoctorLocalReportOperation.PREPARE && failed.lastResult?.failure != null)
        val page = page()
        val section = main { reportSection(page).also { it.changed(STALE) } }
        main { page.click(VIEW) }
        page.expect("本次診斷無法固定；請先捨棄草稿")

        // 捨棄也失敗時，草稿既沒有診斷也沒有回報檔：看得到「查看」，但沒有內容可看。
        check(!reports.exists() || reports.delete()) { "report directory was not empty" }
        reports.writeText("synthetic-blocker")
        try {
            doctor.discardLocalReport(failed.draftId, subscription)
            settle()
            check(draft().lastResult == DoctorLocalReportResult(DoctorLocalReportOperation.DISCARD, DoctorStoreFailure.IO_ERROR))
            main { section.refresh() }
            page.expect("本次回報未完成", VIEW to true)
            main { page.click(VIEW) }
            page.expect("原回報預覽已失效，沒有可用的對應診斷。")
            check(!dialogShows(CONSENT) && !dialogShows(REPORT_PREVIEW))
        } finally {
            check(reports.delete())
        }
        discardDraft()
        main { section.detach() }
    }

    /** 選檔回來時草稿已不是當初那一份、還沒固定或已經存好，都不得寫入；處理中與關閉後也不開預覽。 */
    private fun liveDraft() {
        control(DoctorUiOperation.ENABLE) { doctor.setEnabled(true, subscription) }
        main {
            doctor.updateInputState(DoctorEditorState(InputType.TYPE_CLASS_TEXT, 0), DoctorEventMode.LIU, true)
            doctor.recordInputStarted()
            doctor.updateInputState(null, DoctorEventMode.NONE, false)
        }
        settle()
        offerError(System.currentTimeMillis())
        val offered = draft()
        check(offered.sourcePrepared != null && offered.lastResult?.failure == null) { "real diagnostics were not offered: $offered" }
        rejectPicked(offered.draftId + 1L)
        rejectPicked(offered.draftId)

        val closed = page()
        main {
            reportSection(closed).also { it.changed(STALE); it.detach() }
            closed.expectUnchanged { closed.click(VIEW) }
        }
        settle()
        check(!dialogShows(CONSENT)) { "a closed page opened a report preview" }

        val page = page()
        val section = main { reportSection(page) }
        ui.awaitCondition("report consent was not offered") { dialogShows(CONSENT) }
        main { dialogButton("建立回報").performClick() }
        ui.awaitCondition("report was not pinned") { doctor.localReportDraft()?.artifactInfo != null }
        settle()
        val pinned = draft()
        rejectPicked(pinned.draftId + 1L)

        val monitor = PerformanceUiErrorDeviceProbe.createDocumentMonitor {
            throw ActivityNotFoundException("synthetic absent document activity")
        }
        inst.addMonitor(monitor)
        try {
            main { section.refresh(); page.click(VIEW) }
            main { dialogButton("另存本機回報包").performClick() }
            settle()
        } finally { inst.removeMonitor(monitor) }
        page.expect("無法開啟儲存位置，請稍後重試；回報草稿仍保留。")
        check(main { Bundle().also(section::saveState) }.getLong(PICKER) == 0L) { "a picker that never opened is still awaited" }
        check(draft() == pinned)

        val target = BlockingTarget().also(blocked::add)
        doctor.saveLocalReport(pinned.draftId, target, subscription)
        target.awaitWrite()
        check(draft().pendingOperation == DoctorLocalReportOperation.LOCAL_SAVE)
        fun viewIsIgnored(state: String) {
            main {
                section.changed(STALE)
                page.expectUnchanged { page.click(VIEW) }
            }
            check(!dialogShows(REPORT_PREVIEW)) { "$state report opened its preview again" }
        }
        viewIsIgnored("saving")
        target.release.countDown()
        settle()
        check(draft().saved)
        viewIsIgnored("saved")
        rejectPicked(pinned.draftId)
        main { section.detach() }
        discardDraft()
    }

    private fun rejectPicked(pickerDraftId: Long) {
        val before = draft()
        val page = page()
        main {
            val section = reportSection(page, Bundle().apply { putLong(PICKER, pickerDraftId) })
            check(section.onActivityResult(LOCAL_REPORT, Activity.RESULT_OK, Intent().setData(NOWHERE)))
            section.detach()
        }
        page.expect("原回報預覽已失效，沒有寫入其他草稿。")
        settle()
        check(draft() == before) { "a stale picker result reached the current draft" }
    }

    private fun reportSection(page: SettingsBoundaryDeviceProbe.Page, state: Bundle? = null) =
        DoctorLocalReportSection(host, page.root, state, doctor, subscription)

    private fun draft() = checkNotNull(doctor.localReportDraft()) { "report draft disappeared" }

    private fun offerError(errorAtMs: Long) {
        doctor.offerRuntimeError(
            DoctorLocalReportCause(DoctorLocalReportSource.STORE, DoctorStoreFailure.IO_ERROR, errorAtMs, doctor.status().epoch),
        )
        settle()
    }

    private fun discardDraft() {
        doctor.localReportDraft()?.let { doctor.discardLocalReport(it.draftId, subscription) }
        settle()
        check(doctor.localReportDraft() == null)
    }

    // ---- Doctor 診斷 ----

    /** 還原的預覽排在下一次 UI 回呼，但頁面先關閉。不得重開已取消的預覽。 */
    private fun doctorPreviewClosing() {
        val restored = page()
        val state = Bundle().apply {
            putBundle("doctor-export", Bundle().apply {
                putLong("token", 7L)
                putLong("epoch", doctor.status().epoch)
                putLong("expires", Long.MAX_VALUE)
            })
        }
        main {
            check(restored.root.isAttachedToWindow)
            val section = DoctorSettingsSection(host, restored.root, state)
            check(Bundle().also(section::saveState).containsKey("doctor-export"))
            section.detach(changingConfiguration = false)
            check(!Bundle().also(section::saveState).containsKey("doctor-export"))
        }
        settle()
        check(!dialogShows("診斷 ZIP 預覽")) { "a dismissed page reopened the cancelled Doctor preview" }
    }

    /** 對話框關閉前連按兩次只清除一次；1970 年以前的問題時間不能標記。 */
    private fun doctorDialogs() {
        val page = page()
        val section = main { DoctorSettingsSection(host, page.root, null) }
        settle()
        val epoch = doctor.status().epoch
        main { page.click("清除診斷記錄") }
        main { dialogButton("清除").let { button -> repeat(2) { button.performClick() } } }
        settle()
        page.expect("診斷記錄已清除。")
        check(doctor.status().epoch == epoch + 1L) { "one confirmed dialog cleared more than once" }

        main { page.click("標記剛才的問題") }
        main { dialogButton("改選問題時間").performClick() }
        main { picker<DatePicker>().run { first.updateDate(1960, 0, 2); second.performClick() } }
        main { picker<TimePicker>().second.performClick() }
        main { dialogButton("標記").performClick() }
        check(dialogShows("請輸入有效的非負時間。") && dialogShows("標記問題")) { "an issue time before 1970 was accepted" }
        settle()
        page.expect("診斷記錄已清除。")
        main { section.detach(changingConfiguration = false) }
    }

    /** 日期或時間選擇器與它的確定按鈕。 */
    private inline fun <reified T : View> picker(): Pair<T, Button> {
        val root = WindowInspector.getGlobalWindowViews().single { window -> views(window).any { it is T } }
        return views(root).filterIsInstance<T>().single() to root.findViewById(android.R.id.button1)
    }

    // ---- 輸入效能記錄 ----

    private fun performanceClosing() {
        // 重建後的畫面在預覽開啟前又關閉：不開對話框，預覽留給下一個畫面。
        val (first, state) = previewed()
        main {
            first.detach(changingConfiguration = true)
            performanceSection(page(), state).detach(changingConfiguration = true)
        }
        settle()
        check(!dialogShows(PERFORMANCE_PREVIEW)) { "a closed page opened a performance preview" }
        check(doctor.performanceStatus().prepared) { "rotation released the reviewed performance preview" }

        // 已送出的取消在旋轉之後才處理：不得取消新畫面仍在使用的預覽。
        val rotating = main { performanceSection(page(), state) }
        settle()
        main {
            dialogButton("取消").performClick()
            rotating.detach(changingConfiguration = true)
        }
        settle()
        check(doctor.performanceStatus().prepared) { "a late cancel released the preview of the next page" }

        // 建立預覽途中畫面已被回收：遲到的預覽要釋放。
        val target = BlockingTarget().also(blocked::add)
        doctor.savePerformanceExport(token(state), target) {}
        target.awaitWrite()
        val collected = pendingPreview()
        ui.awaitCondition("a pending request kept its closed page alive") {
            Runtime.getRuntime().gc()
            System.runFinalization()
            collected.get() == null
        }
        target.release.countDown()
        settle()
        check(!doctor.performanceStatus().prepared) { "a late preview stayed pinned for a collected page" }
        check(doctor.performanceStatus().failure == null)
    }

    /** 另成一個函式，讓呼叫端的堆疊不留下區塊的參照。 */
    private fun pendingPreview(): WeakReference<PerformanceSettingsSection> = main {
        val page = SettingsBoundaryDeviceProbe.Page(host)
        val section = performanceSection(page)
        page.click(PREVIEW)
        page.expect("效能操作處理中…")
        WeakReference(section)
    }

    private fun performanceExpiry() {
        val (first, state) = previewed()
        main { first.detach(changingConfiguration = true) }

        // 重建時還有效，輪到開啟預覽時已逾期。
        val late = page()
        main {
            val section = performanceSection(late, expiring(state, afterMs = 200L))
            check(stateOf(section) != null) { "fixture expired before its page was created" }
            SystemClock.sleep(250L)
        }
        settle()
        late.expect("效能預覽已逾期，請重新建立。")
        check(!dialogShows(PERFORMANCE_PREVIEW) && !doctor.performanceStatus().prepared)

        // 預覽開著時逾期，不再開啟選檔。
        val (second, fresh) = previewed()
        main { second.detach(changingConfiguration = true) }
        val opened = page()
        val expired = main { performanceSection(opened, expiring(fresh, afterMs = 1_500L)) }
        settle()
        check(dialogShows(PERFORMANCE_PREVIEW))
        SystemClock.sleep(1_600L)
        check(launches { main { dialogButton(CHOOSE).performClick() } } == 0) { "an expired preview opened the file picker" }
        opened.expect("效能預覽已失效或逾期，請重新建立。")
        check(!doctor.performanceStatus().prepared)

        // 先取消再選擇位置，兩個點擊都已送出：取消後不再開啟選檔。
        val cancelled = page()
        val (third, _) = previewed(cancelled)
        check(launches { main { listOf("取消", CHOOSE).map(::dialogButton).forEach { it.performClick() } } } == 0) {
            "a cancelled preview opened the file picker"
        }
        cancelled.expect("已取消效能匯出，既有記錄仍保留。")
        check(!doctor.performanceStatus().prepared)
        main { listOf(expired, third).forEach { it.detach(changingConfiguration = false) } }
    }

    private fun performanceSaves() {
        val name = "liu-kai-settings-race-${UUID.randomUUID()}.zip"
        main { host.createDocument(name, 77) }
        val uri = DoctorExportRetryDeviceProbe.pickerSave(inst, name) { documents[it] = name }
        val resolver = host.contentResolver
        ui.awaitCondition("the picked document was not granted") {
            try {
                resolver.takePersistableUriPermission(uri, GRANT)
                true
            } catch (_: SecurityException) {
                false
            }
        }
        val picked = Intent().setData(uri)

        // 連按兩次會開兩個選檔畫面，兩份結果連續送達：只存一次。
        val page = page()
        val (section, _) = previewed(page)
        val opened = launches { main { dialogButton(CHOOSE).let { button -> repeat(2) { button.performClick() } } } }
        check(opened == 2) { "double click fixture opened $opened pickers" }
        main { repeat(2) { check(section.onActivityResult(PERFORMANCE_EXPORT, Activity.RESULT_OK, picked)) } }
        settle()
        page.expect("效能 ZIP 已儲存。")
        check(doctor.performanceStatus().run { failure == null && !prepared }) { "a duplicate result queued a second save" }
        checkExported(uri)
        main { section.detach(changingConfiguration = false) }

        // 存檔途中關閉畫面：照樣存完，也不再送出取消。
        val (closing, _) = previewed()
        main {
            check(closing.onActivityResult(PERFORMANCE_EXPORT, Activity.RESULT_OK, picked))
            closing.detach(changingConfiguration = false)
        }
        settle()
        check(doctor.performanceStatus().run { failure == null && !prepared }) { "closing the page cancelled a finished save" }
        checkExported(uri)
    }

    /** 兩次執行的遺失數加總溢位時，明說超過容量限制；清除後恢復。 */
    private fun performanceLimit() {
        val directory = File(inst.targetContext.filesDir, "performance")
        val lost = InputPerformanceRecorder.Batch(
            1L, InputPerformanceRecorder.Mode.DOCTOR_ON, emptyList(), emptyList(), Long.MAX_VALUE, 0L, 0L,
        )
        val build = InputPerformanceStore.Build("0.0.0", "0000000", "development-synthetic")
        InputPerformanceStore(directory, build).append(lost)
        val refused = runCatching { InputPerformanceStore(directory, build).append(lost) }.exceptionOrNull()
        check((refused as? InputPerformanceStore.StoreException)?.failure == InputPerformanceStore.Failure.LIMIT_EXCEEDED)
        val page = page()
        val section = main { performanceSection(page).also { page.click(PREVIEW) } }
        settle()
        page.expect("效能資料超過容量限制，操作未完成。")
        check(!dialogShows(PERFORMANCE_PREVIEW) && !doctor.performanceStatus().prepared)
        main { section.detach(changingConfiguration = false) }
        control(DoctorUiOperation.CLEAR) { doctor.clear(subscription) }
        check(doctor.performanceStatus().run { failure == null && summary.fileCount == 0 })
    }

    private fun performanceSection(page: SettingsBoundaryDeviceProbe.Page, state: Bundle? = null) =
        PerformanceSettingsSection(host, page.root, state)

    /** 由畫面建立一份真的預覽，回傳區塊與它保存的狀態。 */
    private fun previewed(page: SettingsBoundaryDeviceProbe.Page = page()): Pair<PerformanceSettingsSection, Bundle> {
        val section = main { performanceSection(page).also { page.click(PREVIEW) } }
        settle()
        check(dialogShows(PERFORMANCE_PREVIEW) && doctor.performanceStatus().prepared) { "performance preview did not open" }
        return section to Bundle().apply { putBundle(PERFORMANCE_STATE, checkNotNull(main { stateOf(section) })) }
    }

    private fun stateOf(section: PerformanceSettingsSection) = Bundle().also(section::saveState).getBundle(PERFORMANCE_STATE)

    private fun token(state: Bundle) = checkNotNull(state.getBundle(PERFORMANCE_STATE)).getLong("token")

    private fun expiring(state: Bundle, afterMs: Long) = Bundle().apply {
        putBundle(PERFORMANCE_STATE, Bundle(state.getBundle(PERFORMANCE_STATE)).apply {
            putLong("expires", SystemClock.elapsedRealtime() + afterMs)
        })
    }

    /** 讀出存好的 ZIP，並清空文件供下一次存檔使用。 */
    private fun checkExported(uri: Uri) {
        val names = ZipInputStream(checkNotNull(host.contentResolver.openInputStream(uri))).use { zip ->
            generateSequence { zip.nextEntry }.map { it.name }.toList()
        }
        check("manifest.json" in names) { "the picked document holds no performance export: $names" }
        checkNotNull(host.contentResolver.openOutputStream(uri, "wt")).close()
    }

    /** [action] 期間要求開啟選檔畫面的次數；不真的開啟。 */
    private fun launches(action: () -> Unit): Int {
        val monitor = PerformanceUiErrorDeviceProbe.createDocumentMonitor {
            Instrumentation.ActivityResult(Activity.RESULT_CANCELED, null)
        }
        inst.addMonitor(monitor)
        try {
            action()
            settle()
        } finally { inst.removeMonitor(monitor) }
        return monitor.hits
    }

    // ---- 共用 ----

    private fun <T> main(action: () -> T): T =
        if (Looper.myLooper() == Looper.getMainLooper()) action() else ui.onMain(inst, action)

    /** 寫入端與主執行緒都做完，包含完成通知再送出的後續工作。 */
    private fun settle() = repeat(3) {
        check(doctor.awaitWriterIdleForTest(10_000L)) { "settings race writer timeout" }
        inst.waitForIdleSync()
    }

    private fun control(operation: DoctorUiOperation, action: () -> Unit) {
        results.clear()
        main(action)
        val result = results.poll(10L, TimeUnit.SECONDS) ?: error("settings race $operation timeout")
        check(result.operation == operation && result.success) { "settings race control failed: $result" }
        settle()
    }

    /** 放在畫面上的頁面：重建後的區塊要等排版完成才會開啟預覽。 */
    private fun page(): SettingsBoundaryDeviceProbe.Page = main {
        SettingsBoundaryDeviceProbe.Page(host).also {
            host.addContentView(it.root, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
            pages += it
        }
    }

    private fun views(root: View) = DoctorExportRetryDeviceProbe.views(root)

    /** 本頁以外的視窗，也就是目前開著的對話框。 */
    private fun dialogViews() = (WindowInspector.getGlobalWindowViews() - host.window.decorView).flatMap(::views)

    private fun dialogButton(label: String): Button =
        dialogViews().filterIsInstance<Button>().single { it.text.toString() == label && it.isShown }

    private fun dialogShows(text: String): Boolean = main {
        dialogViews().any { it is TextView && it.text.toString() == text && it.isShown }
    }

    private fun runAll(): Int {
        val enabled = run { settle(); doctor.status().enabled }
        try {
            control(DoctorUiOperation.DISABLE) { doctor.setEnabled(false, subscription) }
            control(DoctorUiOperation.CLEAR) { doctor.clear(subscription) }
            discardLeftovers()
            failedPreparation()
            liveDraft()
            control(DoctorUiOperation.DISABLE) { doctor.setEnabled(false, subscription) }
            doctorDialogs()
            doctorPreviewClosing()
            performanceClosing()
            performanceExpiry()
            performanceSaves()
            performanceLimit()
            return pages.sumOf { it.checks }
        } finally {
            blocked.forEach { it.release.countDown() }
            documents.forEach { (uri, name) -> DoctorExportRetryDeviceProbe.deleteOwnedDocument(inst, uri, name) }
            discardDraft()
            main { host.finish() }
            control(if (enabled) DoctorUiOperation.ENABLE else DoctorUiOperation.DISABLE) {
                doctor.setEnabled(enabled, subscription)
            }
            subscription.detach()
            listener.hashCode() // The subscription is weak; keep its real consumer alive through cleanup.
        }
    }

    /** 停在第一次寫入，讓寫入端維持忙碌。 */
    private class BlockingTarget : DoctorExportTarget {
        private val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        fun awaitWrite() = check(entered.await(10L, TimeUnit.SECONDS)) { "writer did not reach the blocking destination" }
        override fun validate() = true
        override fun open(): OutputStream = object : OutputStream() {
            override fun write(value: Int) = hold()
            override fun write(bytes: ByteArray, offset: Int, length: Int) = hold()
        }
        private fun hold() {
            entered.countDown()
            check(release.await(30L, TimeUnit.SECONDS)) { "blocking destination was not released" }
        }
        override fun discard() = Unit
    }

    companion object {
        private val ui = InputPerformanceUiDeviceProbe
        private const val PERFORMANCE_EXPORT = 3
        private const val LOCAL_REPORT = 5
        private const val GRANT = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
        private const val PICKER = "local-report-picker-draft"
        private const val PERFORMANCE_STATE = "performance-export"
        private const val VIEW = "查看本機回報"
        private const val DISCARD = "捨棄回報草稿"
        private const val CONSENT = "建立本機回報？"
        private const val REPORT_PREVIEW = "本機回報預覽"
        private const val PREVIEW = "預覽效能匯出"
        private const val PERFORMANCE_PREVIEW = "效能 ZIP 預覽"
        private const val CHOOSE = "選擇儲存位置"
        private val NOWHERE = Uri.parse("content://com.hamanpaul.liukai.synthetic/none")

        /** 畫面上次收到、已經過時的草稿：看得到「查看」，也不會自動詢問。 */
        private val STALE = DoctorLocalReportDraft(
            11L,
            DoctorPreparedExport(
                DoctorExportHandle(1L, 0L, Long.MAX_VALUE), DoctorExportPreview(0L, 1, 0L, 1L, null, null, 0L, 0L),
            ),
            true, "合成摘要",
            lastResult = DoctorLocalReportResult(DoctorLocalReportOperation.PIN, DoctorStoreFailure.IO_ERROR),
        )

        fun run(inst: Instrumentation): Int = SettingsRaceDeviceProbe(inst).runAll()
    }
}
