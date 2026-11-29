package com.hamanpaul.liukai.core.analysis

/** 共用文字邊界；回報無法保存的原因，不截斷、正規化或回傳原文錯誤訊息。 */
internal fun analysisTextProblem(text: String): CodeUnavailableReason? {
    if (text.isEmpty()) return CodeUnavailableReason.EMPTY
    var offset = 0
    var codePoints = 0
    var nonblank = false
    while (offset < text.length) {
        val first = text[offset]
        val codePoint = if (Character.isHighSurrogate(first)) {
            if (offset + 1 >= text.length || !Character.isLowSurrogate(text[offset + 1])) {
                return CodeUnavailableReason.INVALID_TEXT
            }
            Character.toCodePoint(first, text[offset + 1])
        } else {
            if (Character.isLowSurrogate(first)) return CodeUnavailableReason.INVALID_TEXT
            first.code
        }
        if (Character.isISOControl(codePoint)) return CodeUnavailableReason.INVALID_TEXT
        codePoints++
        if (codePoints > 64) return CodeUnavailableReason.TOO_LONG
        if (!Character.isWhitespace(codePoint) && !Character.isSpaceChar(codePoint)) nonblank = true
        offset += Character.charCount(codePoint)
    }
    return if (nonblank) null else CodeUnavailableReason.INVALID_TEXT
}
