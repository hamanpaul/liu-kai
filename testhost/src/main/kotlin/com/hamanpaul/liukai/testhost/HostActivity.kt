package com.hamanpaul.liukai.testhost

import android.app.Activity
import android.os.Bundle
import android.os.SystemClock
import android.text.InputType
import android.view.WindowInsets
import android.view.WindowManager
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputConnectionWrapper
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView

/**
 * 端對端測試宿主：一般、密碼、NO_PERSONALIZED、TYPE_NULL、多行、搜尋（imeOptions=actionSearch）、句首大寫與結果標籤。
 * 欄位不設 hint（uiautomator 會把空欄位的 hint 當成文字回報）；欄位設固定 id，旋轉重建 Activity 時由框架保存並還原文字與焦點。
 */
class HostActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // 私有螢幕重現流程：取得焦點時不得要求收起鍵盤
        if (intent.getBooleanExtra("keep_ime", false)) {
            window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_UNCHANGED)
        }
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        fun field(desc: String, type: Int) = object : EditText(this) {
            override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection? {
                val original = super.onCreateInputConnection(outAttrs) ?: return null
                // Fixed positive control, confined to this test APK and its ordinary field.
                if (desc != "plain" || !intent.getBooleanExtra("performance_delay_read", false)) return original
                return object : InputConnectionWrapper(original, false) {
                    override fun getTextBeforeCursor(n: Int, flags: Int): CharSequence? {
                        SystemClock.sleep(150L)
                        return super.getTextBeforeCursor(n, flags)
                    }
                }
            }
        }.apply {
            id = root.childCount + 1
            contentDescription = desc
            inputType = type
            root.addView(this)
        }
        field("plain", InputType.TYPE_CLASS_TEXT).requestFocus()
        field("password", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD)
        field("private", InputType.TYPE_CLASS_TEXT).apply {
            imeOptions = imeOptions or EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING
        }
        object : EditText(this) {
            override fun onCheckIsTextEditor(): Boolean = true

            override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection? {
                val connection = super.onCreateInputConnection(outAttrs)
                outAttrs.inputType = InputType.TYPE_NULL
                return connection
            }
        }.apply {
            id = root.childCount + 1
            contentDescription = "unknown"
            root.addView(this)
        }
        field("multiline", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE)
        val result = TextView(this).apply { contentDescription = "result" }
        field("search", InputType.TYPE_CLASS_TEXT).apply {
            imeOptions = EditorInfo.IME_ACTION_SEARCH
            setOnEditorActionListener { v, actionId, _ ->
                result.text = "action=$actionId text=${v.text}"
                true
            }
        }
        root.addView(result)
        // 放在最後，不影響既有欄位的位置與 id
        field("sentence", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES)
        // targetSdk 35 強制 edge-to-edge：以系統列與輸入法的 insets 補 padding，避免輸入欄被遮住。
        root.setOnApplyWindowInsetsListener { v, insets ->
            val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.ime())
            // 輸入法視窗剛出現、還沒回報內容高度時，系統會短暫把整個視窗都算成它的 insets。照著補 padding，
            // 所有欄位就沒有高度：這時建立的輸入連線找不到下一欄，Enter 動作會變成 Done。留不下空間時沿用原本的 padding。
            if (bars.top + bars.bottom < windowManager.currentWindowMetrics.bounds.height()) {
                v.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            }
            insets
        }
        setContentView(root)
    }
}
