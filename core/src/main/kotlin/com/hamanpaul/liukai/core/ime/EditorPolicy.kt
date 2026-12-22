package com.hamanpaul.liukai.core.ime

/** 依 EditorInfo 決定輸入法行為。常數與 android.text.InputType／EditorInfo 相同。 */
object EditorPolicy {
    private const val TYPE_MASK_CLASS_AND_VARIATION = 0xfff
    /** 文字欄的密碼、可見密碼、網頁密碼，以及數字密碼（變化＋類別）。 */
    private val PASSWORD_TYPES = setOf(0x81, 0x91, 0xe1, 0x12)
    private const val TYPE_TEXT_FLAG_MULTI_LINE = 0x20000
    private const val IME_MASK_ACTION = 0xff
    private const val IME_ACTION_NONE = 1
    private const val IME_FLAG_NO_ENTER_ACTION = 0x40000000

    fun isPassword(inputType: Int): Boolean = inputType and TYPE_MASK_CLASS_AND_VARIATION in PASSWORD_TYPES

    fun enterAction(imeOptions: Int, inputType: Int): EnterAction {
        val action = imeOptions and IME_MASK_ACTION
        val newLine = imeOptions and IME_FLAG_NO_ENTER_ACTION or (inputType and TYPE_TEXT_FLAG_MULTI_LINE) != 0
        // 未指定（0）與 NONE（1）都沒有欄位動作
        return if (newLine || action <= IME_ACTION_NONE) EnterAction.NewLine else EnterAction.EditorAction(action)
    }
}
