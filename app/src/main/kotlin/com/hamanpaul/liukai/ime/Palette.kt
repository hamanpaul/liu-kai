package com.hamanpaul.liukai.ime

import android.graphics.Color
import com.hamanpaul.liukai.data.KeyboardTheme

internal fun withAlpha(color: Int, alpha: Int) = color and 0xFFFFFF or (alpha shl 24)

private fun opaque(rgb: Int) = withAlpha(rgb, 0xFF)

/** 按下的按鍵格：按鍵色往字色靠四分之一。 */
private fun pressed(key: Int, text: Int): Int {
    fun channel(of: (Int) -> Int) = (of(key) * 3 + of(text)) / 4
    return Color.rgb(channel(Color::red), channel(Color::green), channel(Color::blue))
}

/**
 * 鍵盤主題色。經典灰取自官方非 PRO 2.6.8 與 PRO 3.0.9（兩者按鍵相同）；其餘主題取自 PRO 3.0.9 各主題在「顯示按鍵」
 * 開與關時的模擬器截圖（420dpi，英文字母層），沒有量測值的顏色由其他顏色推得（建構子的預設值）。
 * cells＝按鍵獨立分格（顯示按鍵，經典灰一律分格）；不分格時按鍵扁平、空白鍵為膠囊、Enter 為圓形。
 */
class Palette(
    val cells: Boolean,
    val bar: Int,
    val bg: Int,
    val keyTop: Int,
    val fnTop: Int,
    val text: Int,
    val hint: Int,
    /** Shift、Backspace 等圖示。 */
    val icon: Int,
    /** 候選字與候選列的常用標點（經典灰為官方候選的橘色）。 */
    val strip: Int,
    val mic: Int,
    /** 分格時 Enter 鍵的底色。 */
    val enter: Int,
    /** 不分格時 Enter 的圓形底色。 */
    val enterCircle: Int,
    val enterText: Int,
    /** 不分格時的空白鍵膠囊。 */
    val spacePill: Int,
    /**
     * 經典灰：單字元標籤也用粗體、Shift／ALT 指示為右上角圓點、按鍵預覽為按鍵上方獨立的黑框。其餘主題單字元為一般字重、
     * 指示為圖示下方的橫線、預覽為蓋住按鍵往上延伸的半透明長條。
     */
    val classic: Boolean = false,
    val keyBottom: Int = keyTop,
    val fnBottom: Int = fnTop,
    val pressedTop: Int = pressed(keyTop, text),
    val pressedBottom: Int = pressedTop,
    /** 可長按彈出的鍵右下角「…」。 */
    val popupMark: Int = hint,
    /** 候選之間的分隔線。 */
    val separator: Int = withAlpha(strip, 0x55),
    /** 中文模式空白鍵的語言標籤與左右箭頭。 */
    val spaceLabel: Int = hint,
    /** 輸入欄有文字時中文模式空白鍵下方的底線（經典灰為橘色）。 */
    val spaceLine: Int = enterCircle,
    val indicatorOff: Int = hint,
    val indicatorOn: Int = enterCircle,
    val indicatorLock: Int = enterCircle,
    val popupBg: Int = bg,
    val popupKeyTop: Int = keyTop,
    val popupKeyBottom: Int = popupKeyTop,
    /** 彈出面板底部的線（經典灰為橘色，其餘透明）。 */
    val popupLine: Int = Color.TRANSPARENT,
    val popupDim: Int = withAlpha(Color.BLACK, 0x66),
    val previewBg: Int = withAlpha(text, 0x40),
)

object Palettes {
    /** 經典灰（使用者手機的設定）：黑底、上淺下深漸層按鍵、黃綠指示點、深色彈出面板與橘線、按鍵上方黑框預覽、橘色候選。 */
    private val GRAY = Palette(
        cells = true, classic = true,
        bg = Color.BLACK, bar = Color.BLACK,
        keyTop = opaque(0x8A8A8A), keyBottom = opaque(0x6F6F6F), fnTop = opaque(0x4B4C4C), fnBottom = opaque(0x323232),
        pressedTop = opaque(0xDBDBDB), pressedBottom = opaque(0xC1C1C1),
        text = Color.WHITE, hint = opaque(0xC4C4C4), popupMark = opaque(0x767676), icon = Color.WHITE,
        strip = opaque(0xFCAE00), mic = opaque(0xA6ADB0), separator = opaque(0x444444),
        spaceLabel = opaque(0xC0C0C0), spaceLine = opaque(0xF17100), spacePill = opaque(0x343535),
        enter = opaque(0x4B4C4C), enterCircle = opaque(0x4B4C4C), enterText = Color.WHITE,
        indicatorOff = opaque(0x3A3B3B), indicatorOn = opaque(0xD0DD27), indicatorLock = opaque(0xF58A1F),
        popupBg = opaque(0x141414), popupKeyTop = opaque(0x686868), popupKeyBottom = opaque(0x4B4B4B),
        popupLine = opaque(0xC37629), popupDim = withAlpha(Color.BLACK, 0x8F), previewBg = opaque(0x0B0B0B),
    )

    /** 其他主題的量測值：bar、bg、按鍵、功能鍵、字、數字提示、圖示、標點、麥克風、Enter 格、Enter 圓、Enter 字、空白膠囊。 */
    private val MEASURED = mapOf(
        KeyboardTheme.WHITE to intArrayOf(
            0xDDE1E4, 0xECEFF1, 0xFDFDFE, 0xF4F5F7, 0x37474F, 0x9AA2A6, 0x7F8B8F,
            0x4A555D, 0x58666D, 0xF4F5F7, 0x4DB6AC, 0x37474F, 0xD1D5D9,
        ),
        KeyboardTheme.BLACK to intArrayOf(
            0x191D21, 0x263238, 0x404B4F, 0x313C40, 0xD9DBDC, 0x8C9395, 0x8B969A,
            0xCFCFD0, 0xABB3B7, 0x235E73, 0x80CBC4, 0xD3DFE3, 0x3C474C,
        ),
        KeyboardTheme.RED to intArrayOf(
            0xB71C1C, 0xC62828, 0xD04E4E, 0xCA3838, 0xF6DBDB, 0xE39595, 0xCB9294,
            0xCFCFD0, 0xCBB3B6, 0xF44336, 0xF44336, 0xFDD9D6, 0xD66363,
        ),
        KeyboardTheme.GREEN to intArrayOf(
            0x0B4E51, 0x0B5749, 0x176C5C, 0x207D6B, 0xD0E1DE, 0x74A79D, 0x80A5A1,
            0xCFCFD0, 0xA8BDC0, 0x0A4144, 0x207D6B, 0xCED9D9, 0x4E857B,
        ),
        KeyboardTheme.BLUE to intArrayOf(
            0x0D47A1, 0x1565C0, 0x3E80CB, 0x457BD5, 0xD8E6F5, 0x8BB3E0, 0x84AAD1,
            0xCFCFD0, 0xA9BBD0, 0x2196F3, 0x2196F3, 0xD2EAFD, 0x558FD1,
        ),
        KeyboardTheme.PURPLE to intArrayOf(
            0x73003D, 0x9B0046, 0xA8099F, 0x872F97, 0xEECDEC, 0xCB6BC5, 0xBA82A0,
            0xCFCFD0, 0xBDADBC, 0xBB1A93, 0xBB1A93, 0xF1D1E9, 0xB64679,
        ),
        KeyboardTheme.PINK to intArrayOf(
            0xF191B1, 0xF6BCCF, 0xF3CDD9, 0xFDDBE7, 0x37474F, 0x958A94, 0x837682,
            0x4A555D, 0x5C5662, 0xE2779B, 0xE2779B, 0x37464F, 0xF8CEDC,
        ),
        KeyboardTheme.YELLOW to intArrayOf(
            0xFDD286, 0xFFE9A4, 0xFED66B, 0xF9BC7B, 0x37474E, 0x9A8E5D, 0x878871,
            0x4A555D, 0x5F635A, 0xE6A763, 0xF9BC7B, 0x37474E, 0xFFEFBD,
        ),
        KeyboardTheme.COCOA to intArrayOf(
            0x3E2723, 0x4E342E, 0x6D5853, 0x5B433E, 0xE2DDDC, 0xA79B98, 0x9B9796,
            0xCFCFD0, 0xB2B5B7, 0x8D6E63, 0x8D6E63, 0xE8E2E0, 0x7F6C67,
        ),
    )

    fun of(theme: KeyboardTheme, showKeys: Boolean): Palette {
        val c = MEASURED[theme]?.map(::opaque) ?: return GRAY
        val key = if (showKeys) 2 else 1
        val function = if (showKeys) 3 else 1
        return Palette(
            showKeys, c[0], c[1], c[key], c[function], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], c[12],
        )
    }
}
