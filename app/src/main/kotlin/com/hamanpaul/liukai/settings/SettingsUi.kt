package com.hamanpaul.liukai.settings

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.view.Gravity
import android.view.View
import android.view.WindowInsets
import android.widget.*
import com.hamanpaul.liukai.data.ImePrefs

internal fun Context.dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

/** 直向排列的容器。 */
internal fun Context.column() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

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

/** 依系統列（以及輸入法）的 inset 補 padding。 */
internal fun View.padWithInsets(types: Int = WindowInsets.Type.systemBars() or WindowInsets.Type.ime()) =
    setOnApplyWindowInsetsListener { view, insets ->
        val bars = insets.getInsets(types)
        view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
        insets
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

/** 請使用者選擇新檔案的儲存位置；結果由 onActivityResult 以 [request] 收到。 */
internal fun Activity.createDocument(name: String, request: Int, type: String = "application/zip") =
    startActivityForResult(
        documentIntent(Intent.ACTION_CREATE_DOCUMENT, type).putExtra(Intent.EXTRA_TITLE, name),
        request,
    )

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
