package com.hamanpaul.liukai.settings

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract
import android.view.Gravity
import android.view.View
import android.view.WindowInsets
import android.widget.*
import com.hamanpaul.liukai.data.ImePrefs

internal fun Context.dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

/** 直向排列的容器。 */
internal fun Context.column() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

/** 四邊留白的設定頁內容。 */
internal fun Context.page() = column().apply {
    val pad = dp(16)
    setPadding(pad, pad, pad, pad)
}

/** 加入一段文字；沒有指定 [size]（sp）時用主題的字級。 */
internal fun LinearLayout.label(text: String = "", size: Float? = null): TextView = TextView(context).also {
    it.text = text
    if (size != null) it.textSize = size
    addView(it)
}

internal fun LinearLayout.button(label: String, action: () -> Unit): Button = Button(context).also {
    it.text = label
    it.setOnClickListener { action() }
    addView(it)
}

/** 加入一個輸入欄；[description] 供無障礙服務與端對端測試辨識。 */
internal fun LinearLayout.editor(description: String): EditText = EditText(context).also {
    it.contentDescription = description
    addView(it)
}

/** 依系統列（以及輸入法）的 inset 補 padding。 */
internal fun View.padWithInsets(types: Int = WindowInsets.Type.systemBars() or WindowInsets.Type.ime()) =
    setOnApplyWindowInsetsListener { view, insets ->
        val bars = insets.getInsets(types)
        view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
        insets
    }

/**
 * 顯示整頁內容。targetSdk 35 強制 edge-to-edge：以系統列與輸入法的 insets 補 padding。padding 加在外框而不是可捲動的
 * [content]：ScrollView 判斷焦點欄位與游標是否可見時不扣自己的 padding，鍵盤較高時試打區會被蓋住也不捲動；
 * 讓它實際縮小，才會把焦點欄位捲到鍵盤上方。
 */
internal fun Activity.showInFrame(content: View): FrameLayout = FrameLayout(this).also {
    it.addView(content)
    it.padWithInsets()
    setContentView(it)
}

/** 確定與取消兩個按鈕的對話框；[cancel] 在按 [negative] 或返回關閉時執行。 */
internal fun Activity.dialog(
    title: String,
    positive: String,
    message: String? = null,
    view: View? = null,
    negative: String = "取消",
    cancel: () -> Unit = {},
    action: () -> Unit = {},
): AlertDialog.Builder = AlertDialog.Builder(this)
    .setTitle(title)
    .setMessage(message)
    .setView(view)
    .setNegativeButton(negative) { _, _ -> cancel() }
    .setPositiveButton(positive) { _, _ -> action() }
    .setOnCancelListener { cancel() }

/** 以系統檔案選擇器開啟（[action]）[type] 類型的文件。 */
internal fun documentIntent(action: String, type: String): Intent =
    Intent(action).addCategory(Intent.CATEGORY_OPENABLE).setType(type)

/** 內部儲存的 Download 資料夾：字表檔通常下載到這裡，選檔時直接從那裡開始。 */
internal val DOWNLOAD_FOLDER: Uri =
    DocumentsContract.buildDocumentUri("com.android.externalstorage.documents", "primary:Download")

/** 請使用者從下載資料夾開始選擇要開啟的檔案；結果由 onActivityResult 以 [request] 收到。 */
internal fun Activity.openDocument(request: Int, multiple: Boolean = false) {
    val document = documentIntent(Intent.ACTION_OPEN_DOCUMENT, "*/*")
    if (multiple) document.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
    startActivityForResult(document.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DOWNLOAD_FOLDER), request)
}

/** 請使用者選擇新檔案的儲存位置（可指定從 [folder] 開始）；結果由 onActivityResult 以 [request] 收到。 */
internal fun Activity.createDocument(
    name: String, request: Int, type: String = "application/zip", folder: Uri? = null,
) {
    val document = documentIntent(Intent.ACTION_CREATE_DOCUMENT, type).putExtra(Intent.EXTRA_TITLE, name)
    if (folder != null) document.putExtra(DocumentsContract.EXTRA_INITIAL_URI, folder)
    startActivityForResult(document, request)
}

/**
 * 設定頁的共用元件（照官方「嘸蝦米鍵盤設定」的樣式：分區標題、標題＋說明＋右側勾選框、單選對話框）。
 * 值一律寫入 [ImePrefs]；輸入法在下一次顯示鍵盤時讀取。
 */
internal class SettingsUi(private val activity: Activity) {
    private val root = activity.column()

    /** 把 root 放進可捲動、依系統列 inset 補 padding 的容器，設為 Activity 內容。 */
    fun show() {
        val scroll = ScrollView(activity).apply { addView(root) }
        scroll.padWithInsets(WindowInsets.Type.systemBars())
        activity.setContentView(scroll)
    }

    fun section(title: String) = with(root.label(title, 16f)) {
        setTextColor(0xFF00897B.toInt())
        setPadding(context.dp(16), context.dp(18), context.dp(16), context.dp(6))
    }

    private fun row(title: String, summary: String?, trailing: View? = null): LinearLayout {
        val row = LinearLayout(activity).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(context.dp(16), context.dp(12), context.dp(12), context.dp(12))
            isClickable = true
            minimumHeight = context.dp(64)
        }
        val texts = activity.column()
        texts.label(title, 18f)
        if (summary != null) texts.label(summary, 14f).alpha = 0.7f
        row.addView(texts, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        if (trailing != null) row.addView(trailing)
        root.addView(row)
        return row
    }

    /** 點選即開啟另一頁的項目。 */
    fun link(title: String, summary: String, onClick: () -> Unit) =
        row(title, summary).setOnClickListener { onClick() }

    /** 勾選項目：點整列切換並寫入偏好。 */
    fun check(title: String, key: String, value: Boolean, summary: String? = null) {
        val box = CheckBox(activity)
        box.isChecked = value
        box.isClickable = false
        row(title, summary, box).setOnClickListener {
            box.isChecked = !box.isChecked
            ImePrefs.set(activity, key, box.isChecked.toString())
        }
    }

    /** 不可點的資訊項目（官方「關於」）。 */
    fun info(title: String) {
        row(title, null).isClickable = false
    }

    /**
     * 單選對話框項目（官方「顯示退出鍵盤鍵」「直式鍵盤高度」等）：說明列顯示目前的選項；
     * [summary] 為各選項的說明文字（官方「語音輸入」），省略時顯示選項本身。
     */
    fun <T> choice(
        title: String, key: String, options: List<T>, current: T, label: (T) -> String, summary: (T) -> String = label,
    ) {
        var selected = options.indexOf(current)
        val row = row(title, summary(current))
        val summaryView = (row.getChildAt(0) as LinearLayout).getChildAt(1) as TextView
        row.setOnClickListener {
            AlertDialog.Builder(activity)
                .setTitle(title)
                .setSingleChoiceItems(options.map(label).toTypedArray(), selected) { dialog, which ->
                    selected = which
                    ImePrefs.set(activity, key, options[which].toString())
                    summaryView.text = summary(options[which])
                    dialog.dismiss()
                }
                .setNegativeButton("取消", null)
                .show()
        }
    }
}
