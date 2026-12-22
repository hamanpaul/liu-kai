package com.hamanpaul.liukai.settings

import android.app.Activity
import android.os.Bundle
import android.view.WindowManager
import android.widget.EditText
import com.hamanpaul.liukai.data.*

/**
 * 嘸蝦米鍵盤設定：項目、順序與文字照使用者手機上的官方非 PRO「嘸蝦米輸入法」2.6.8 的設定頁。
 * 英文的拼字建議、自動完成、輕觸修正，中文的關聯字詞不實作（使用者 2026-09-27、09-28 裁決）；HTC Desire Z 切換鍵是
 * 舊機型實體鍵的支援，不適用；
 * 官方 PRO 的主題與閒置常用標點列保留為選用設定（使用者 2026-09-28 裁決），放在「其他設定」。
 */
class KeyboardSettingsActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val s = ImePrefs.settings(this)
        with(SettingsUi(this)) {
            check("按鍵時震動", ImePrefs.VIBRATE, s.vibrate)
            check("按鍵時播放音效", ImePrefs.SOUND, s.sound)
            check("按鍵時顯示彈出式視窗", ImePrefs.KEY_PREVIEW, s.keyPreview)
            check("自動返回字元輸入模式", ImePrefs.AUTO_RETURN, s.autoReturn, "在符號模式，輸入空白或換行之後，自動返回字元鍵盤")
            choice("顯示退出鍵盤鍵", ImePrefs.DONE_KEY, listOf(true, false), s.doneKey, { if (it) "永遠顯示" else "永遠隱藏" })
            choice("語音輸入", ImePrefs.VOICE, VoiceMode.entries, s.voice, VoiceMode::label, VoiceMode::summary)
            section("英文輸入設定")
            check("自動大寫", ImePrefs.AUTO_CAP, s.autoCap)
            section("中文輸入設定")
            check("智慧鍵盤", ImePrefs.SMART_KEYBOARD, s.smartKeyboard)
            section("鍵盤配置設定")
            fun height(title: String, key: String, current: KeyHeight) =
                choice(title, key, KeyHeight.entries, current, KeyHeight::label)
            fun font(title: String, key: String, current: FontSize) =
                choice(title, key, FontSize.entries, current, FontSize::label)
            height("直式鍵盤高度", ImePrefs.PORTRAIT_HEIGHT, s.portraitHeight)
            font("直式鍵大小", ImePrefs.PORTRAIT_FONT, s.portraitFont)
            height("橫式鍵盤高度", ImePrefs.LANDSCAPE_HEIGHT, s.landscapeHeight)
            font("橫式鍵大小", ImePrefs.LANDSCAPE_FONT, s.landscapeFont)
            link("檢視鍵盤", "點擊可檢視鍵盤外觀", ::viewKeyboard)
            section("其他設定")
            choice("鍵盤主題", ImePrefs.THEME, KeyboardTheme.entries, s.theme, KeyboardTheme::label)
            check("顯示按鍵", ImePrefs.SHOW_KEYS, s.showKeys)
            check("閒置時顯示常用標點", ImePrefs.IDLE_STRIP, s.idleStrip, "沒有組字時，候選列顯示常用標點與麥克風")
            section("關於")
            info("liu-kai v${packageManager.getPackageInfo(packageName, 0).versionName}")
            show()
        }
    }

    /** 官方「檢視鍵盤」：對話框內的輸入欄取得焦點並叫出鍵盤，套用目前的設定。 */
    private fun viewKeyboard() {
        val field = EditText(this)
        val dialog = dialog("檢視鍵盤", "確定", view = field).create()
        dialog.window!!.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE)
        dialog.show()
        field.requestFocus()
    }
}
