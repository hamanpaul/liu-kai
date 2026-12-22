package com.hamanpaul.liukai.settings

import android.app.Activity
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.provider.Settings
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ScrollView
import android.widget.TextView
import com.hamanpaul.liukai.core.table.ImportResult
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.data.TableStore
import com.hamanpaul.liukai.data.readAllAndClose
import java.io.FileNotFoundException
import java.util.Optional
import java.util.concurrent.Executors

/** 內部儲存的 Download 資料夾：字表檔通常下載到這裡，選檔時直接從那裡開始。 */
internal val DOWNLOAD_FOLDER: Uri =
    DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download")

/** 設定頁：啟用引導、嘸蝦米鍵盤設定、匯入／清除字表、目前字表資訊與試打區。 */
class SettingsActivity : Activity() {
    private lateinit var status: TextView
    private lateinit var report: TextView
    private lateinit var doctorSettings: DoctorSettingsSection
    private val io = Executors.newSingleThreadExecutor()
    private val inputMethods get() = getSystemService(InputMethodManager::class.java)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = column()
        val pad = dp(16)
        root.setPadding(pad, pad, pad, pad)
        fun page(label: String, activity: Class<out Activity>) =
            root.button(label) { startActivity(Intent(this, activity)) }
        status = root.label(size = 16f)
        page("加字加詞", UserPhrasesActivity::class.java)
        page("輸入分析", AnalysisActivity::class.java)
        root.button("1. 在系統設定啟用 liu-kai") { startActivity(Intent(Settings.ACTION_INPUT_METHOD_SETTINGS)) }
        root.button("2. 切換輸入法") { inputMethods.showInputMethodPicker() }
        page("嘸蝦米鍵盤設定", KeyboardSettingsActivity::class.java)
        root.button("3. 匯入字表（可多選：liu_ibus_final.txt + lime_liu7.txt）") {
            val picker = documentIntent(Intent.ACTION_OPEN_DOCUMENT, "*/*")
                .putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
                .putExtra(DocumentsContract.EXTRA_INITIAL_URI, DOWNLOAD_FOLDER)
            startActivityForResult(picker, 1)
        }
        root.button("清除字表") {
            TableStore.clear(this)
            report.text = "已清除匯入的字表"
            refresh()
        }
        report = root.label(size = 13f)
        report.setTextIsSelectable(true)
        doctorSettings = DoctorSettingsSection(this, root, savedInstanceState)
        root.label("試打區")
        root.addView(EditText(this).apply { minLines = 3; contentDescription = "try_area" })
        // targetSdk 35 強制 edge-to-edge：以系統列與輸入法的 insets 補 padding。padding 加在外層容器而不是 ScrollView：
        // ScrollView 判斷焦點欄位與游標是否可見時不扣自己的 padding，鍵盤較高時試打區會被蓋住也不捲動；
        // 讓 ScrollView 實際縮小，才會把焦點欄位捲到鍵盤上方。
        val frame = FrameLayout(this)
        frame.addView(ScrollView(this).apply { addView(root) })
        frame.padWithInsets()
        setContentView(frame)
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
        io.execute {
            val loaded = runCatching { TableStore.load(this) }
            val table = loaded.fold(
                { if (it == null) "尚未匯入" else if (it.bundled) "內建" else "已匯入" },
                { "損毀（${it.message}），請重新匯入" },
            )
            runOnUiThread {
                status.text = "輸入法：${if (enabled) "已啟用" else "未啟用"}／${if (selected) "使用中" else "未切換"}\n字表：$table"
                loaded.getOrNull()?.let { if (report.text.isEmpty()) report.text = it.image.report }
            }
        }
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
        io.execute {
            val message = runCatching { describe(TableStore.import(this, uris.map(::read))) }
                .getOrElse { "匯入失敗：${it.message}" }
            runOnUiThread {
                report.text = message
                refresh()
            }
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
