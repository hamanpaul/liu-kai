package com.hamanpaul.liukai.settings

import android.app.Activity
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.provider.OpenableColumns
import android.provider.Settings
import android.view.inputmethod.InputMethodManager
import android.widget.ScrollView
import android.widget.TextView
import com.hamanpaul.liukai.core.table.ImportResult
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.data.TableStore
import com.hamanpaul.liukai.data.readAllAndClose
import java.io.FileNotFoundException
import java.util.Optional
import java.util.concurrent.Executors

/** 設定頁：啟用引導、嘸蝦米鍵盤設定、匯入／清除字表、目前字表資訊與試打區。 */
class SettingsActivity : Activity() {
    private lateinit var status: TextView
    private lateinit var report: TextView
    private lateinit var doctorSettings: DoctorSettingsSection
    private val io = Executors.newSingleThreadExecutor()
    private val inputMethods get() = getSystemService(InputMethodManager::class.java)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = page()
        fun link(label: String, activity: Class<out Activity>) =
            root.button(label) { startActivity(Intent(this, activity)) }
        status = root.label(size = 16f)
        link("加字加詞", UserPhrasesActivity::class.java)
        link("輸入分析", AnalysisActivity::class.java)
        root.button("1. 在系統設定啟用 liu-kai") { startActivity(Intent(Settings.ACTION_INPUT_METHOD_SETTINGS)) }
        root.button("2. 切換輸入法") { inputMethods.showInputMethodPicker() }
        link("嘸蝦米鍵盤設定", KeyboardSettingsActivity::class.java)
        root.button("3. 匯入字表（可多選：liu_ibus_final.txt + lime_liu7.txt）") { openDocument(1, multiple = true) }
        root.button("清除字表") {
            TableStore.clear(this)
            report.text = "已清除匯入的字表"
            refresh()
        }
        report = root.label(size = 13f)
        report.setTextIsSelectable(true)
        doctorSettings = DoctorSettingsSection(this, root, savedInstanceState)
        root.label("試打區")
        root.editor("try_area").minLines = 3
        showInFrame(ScrollView(this).apply { addView(root) })
    }

    override fun onResume() {
        super.onResume()
        refresh()
        doctorSettings.refreshPerformance()
    }

    /** 結束背景執行緒，避免 Activity 重建（例如旋轉）時累積。 */
    override fun onDestroy() {
        doctorSettings.detach(isChangingConfigurations)
        io.shutdown()
        super.onDestroy()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        doctorSettings.saveState(outState)
        super.onSaveInstanceState(outState)
    }

    private fun refresh() {
        val enabled = inputMethods.enabledInputMethodList.any { it.packageName == packageName }
        val current = Settings.Secure.getString(contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD)
        val selected = current.startsWith("$packageName/")
        inBackground({ TableStore.load(this) }) { loaded ->
            val table = loaded.fold(
                { if (it == null) "尚未匯入" else if (it.bundled) "內建" else "已匯入" },
                { "損毀（${it.message}），請重新匯入" },
            )
            status.text = "輸入法：${if (enabled) "已啟用" else "未啟用"}／${if (selected) "使用中" else "未切換"}\n字表：$table"
            loaded.getOrNull()?.let { if (report.text.isEmpty()) report.text = it.image.report }
        }
    }

    /** 在背景執行 [work]，再回主執行緒以結果更新畫面。 */
    private fun <T> inBackground(work: () -> T, show: (Result<T>) -> Unit) = io.execute {
        val result = runCatching(work)
        runOnUiThread { show(result) }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (doctorSettings.onActivityResult(requestCode, resultCode, data)) return
        if (resultCode != RESULT_OK) return
        // 本頁只發出一種請求（選檔），RESULT_OK 時必有 data；多選時在 clipData，單選時在 data。
        val clip = data!!.clipData
        val uris = if (clip != null) List(clip.itemCount) { clip.getItemAt(it).uri } else listOf(data.data!!)
        report.text = "匯入中…"
        inBackground({ describe(TableStore.import(this, uris.map(::read))) }) { imported ->
            report.text = imported.getOrElse { "匯入失敗：${it.message}" }
            refresh()
        }
    }

    private fun read(uri: Uri): NamedBytes {
        // SAF 文件必有 DISPLAY_NAME 欄位
        val name = contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)!!.use {
            it.moveToFirst()
            it.getString(0)
        }
        // 文件提供者暫時無法開啟時回傳 null：以明確訊息失敗（顯示「匯入失敗：無法開啟檔案：…」）
        val stream = Optional.ofNullable(contentResolver.openInputStream(uri))
            .orElseThrow { FileNotFoundException("無法開啟檔案：$name") }
        return NamedBytes(name, stream.readAllAndClose())
    }

    private fun describe(result: ImportResult): String = buildString {
        append("匯入成功\n${result.bundle.report()}\n全部區段：\n")
        result.allSections.forEachIndexed { i, s ->
            append("  [$i] ${s.kind} ${s.name ?: ""} 原始 ${s.rawRows} 列／去重 ${s.uniquePairs} 組\n")
        }
    }
}
