package com.hamanpaul.liukai.settings

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.provider.DocumentsContract
import android.text.InputType
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Toast
import com.hamanpaul.liukai.core.table.UserPhrase
import com.hamanpaul.liukai.core.table.UserPhrases
import com.hamanpaul.liukai.data.UserPhraseStore
import com.hamanpaul.liukai.data.readAllAndClose

/**
 * 加字加詞（照官方）：自訂拆碼與字詞，工具列為 儲存、新增、編輯、刪除、上移、下移、匯入、匯出。
 * 編輯後按「儲存」才寫入；輸入法在下一次開始輸入時套用。匯入的字詞加在清單最後，匯出為 TSV（拆碼、字詞）。
 */
class UserPhrasesActivity : Activity() {
    private var phrases: List<UserPhrase> = emptyList()
    /** 清單內的索引；-1 為沒有選取。 */
    private var selected = -1
    private lateinit var list: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        phrases = UserPhraseStore.load(this)
        val root = column()
        val bar = LinearLayout(this)
        // 八個工具鈕等寬排成一列（與官方相同，不需捲動）
        fun tool(label: String, onClick: () -> Unit) = with(bar.button(label, onClick)) {
            textSize = 13f
            minWidth = 0
            minimumWidth = 0
            setPadding(0, 0, 0, 0)
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }
        tool("儲存") {
            UserPhraseStore.save(this, phrases)
            toast("已儲存（重新開始輸入後套用）")
        }
        tool("新增") { edit(null) }
        tool("編輯") { withSelection(::edit) }
        tool("刪除") { withSelection { update(phrases.filterIndexed { i, _ -> i != it }, -1) } }
        tool("上移") { withSelection { update(UserPhrases.moveUp(phrases, it), maxOf(0, it - 1)) } }
        tool("下移") { withSelection { update(UserPhrases.moveDown(phrases, it), minOf(phrases.size - 1, it + 1)) } }
        tool("匯入") { chooseDocument(IMPORT, documentIntent(Intent.ACTION_OPEN_DOCUMENT, "*/*")) }
        tool("匯出") {
            val document = documentIntent(Intent.ACTION_CREATE_DOCUMENT, "text/tab-separated-values")
            chooseDocument(EXPORT, document.putExtra(Intent.EXTRA_TITLE, "liu-kai-phrases.tsv"))
        }
        root.addView(bar)
        list = column()
        root.addView(ScrollView(this).apply { addView(list) })
        root.padWithInsets()
        setContentView(root)
        refresh()
    }

    /** 匯入、匯出都從內部儲存的「下載」資料夾開始。 */
    private fun chooseDocument(request: Int, document: Intent) =
        startActivityForResult(document.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DOWNLOAD_FOLDER), request)

    private fun toast(message: String, duration: Int = Toast.LENGTH_SHORT) =
        Toast.makeText(this, message, duration).show()

    private fun withSelection(action: (Int) -> Unit) = if (selected >= 0) action(selected) else toast("請先選取字詞")

    private fun update(phrases: List<UserPhrase>, selected: Int) {
        this.phrases = phrases
        this.selected = selected
        refresh()
    }

    private fun refresh() {
        list.removeAllViews()
        if (phrases.isEmpty()) list.label("沒有字詞資料").setPadding(48, 48, 48, 48)
        phrases.forEachIndexed { i, phrase ->
            with(list.label("${phrase.code}\t${phrase.text}", 18f)) {
                contentDescription = "phrase:$i"
                setPadding(48, 24, 48, 24)
                setBackgroundColor(if (i == selected) 0xFF80CBC4.toInt() else 0)
                setOnClickListener { update(phrases, i) }
            }
        }
    }

    /** 新增（index 為 null）或編輯字詞；拆碼不合法或沒有字詞時提示且不變更。 */
    private fun edit(index: Int?) {
        val form = column()
        form.setPadding(48, 16, 48, 0)
        fun field(label: String, description: String): EditText {
            form.label(label)
            return EditText(this).apply {
                contentDescription = description
                form.addView(this)
            }
        }
        val codeField = field("拆碼", "phrase_code")
        // 拆碼只有英數與 , .：以「可見密碼」類型讓輸入法直接輸入英數（liu-kai 不在此欄組字）
        codeField.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
        val textField = field("字詞", "phrase_text")
        if (index != null) {
            codeField.setText(phrases[index].code)
            textField.setText(phrases[index].text)
        }
        form.label("拆碼可接受英文字母、數字、及「，」「.」二個符號，但第一碼只能接受使用英文字母或「，」「.」 這二個符號。")
        dialog(if (index == null) "新增字詞" else "編輯字詞", "確定", view = form) {
            val code = codeField.text.toString()
            val text = textField.text.toString()
            val phrase = UserPhrase(code.lowercase(), text)
            when {
                !UserPhrases.validCode(code) -> toast("拆碼不合法")
                text.isEmpty() -> toast("請輸入字詞")
                index == null -> update(phrases + phrase, phrases.size)
                else -> update(phrases.mapIndexed { i, old -> if (i == index) phrase else old }, index)
            }
        }.show()
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (resultCode != RESULT_OK) return
        // 只發出匯入與匯出兩種請求，RESULT_OK 時必有 data
        val uri = data!!.data!!
        if (requestCode == IMPORT) {
            val message = runCatching {
                val text = contentResolver.openInputStream(uri)!!.readAllAndClose().decodeToString()
                val imported = UserPhrases.parse(text)
                update(phrases + imported, selected)
                "已匯入 ${imported.size} 筆（按儲存後生效）"
            }.getOrElse { "匯入失敗：${it.message}" }
            toast(message, Toast.LENGTH_LONG)
        } else {
            contentResolver.openOutputStream(uri)!!.use { it.write(UserPhrases.serialize(phrases).toByteArray()) }
            toast("已匯出 ${phrases.size} 筆")
        }
    }

    private companion object {
        const val IMPORT = 1
        const val EXPORT = 2
    }
}
