package com.hamanpaul.liukai.core.analysis

/** 共用文字邊界；回報無法保存的原因，不截斷、正規化或回傳原文錯誤訊息。 */
internal fun analysisTextProblem(text: String): CodeUnavailableReason? {
    if (text.isEmpty()) return CodeUnavailableReason.EMPTY
    var offset = 0
    var codePoints = 0
    var nonblank = false
    while (offset < text.length) {
        val codePoint = text.codePointAt(offset)
        // 不成對的代理字元會照原樣讀出
        if (Character.isISOControl(codePoint) || codePoint in 0xD800..0xDFFF) return CodeUnavailableReason.INVALID_TEXT
        if (++codePoints > 64) return CodeUnavailableReason.TOO_LONG
        if (!Character.isWhitespace(codePoint) && !Character.isSpaceChar(codePoint)) nonblank = true
        offset += Character.charCount(codePoint)
    }
    return if (nonblank) null else CodeUnavailableReason.INVALID_TEXT
}
