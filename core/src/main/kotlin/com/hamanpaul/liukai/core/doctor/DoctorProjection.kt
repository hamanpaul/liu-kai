package com.hamanpaul.liukai.core.doctor

import com.hamanpaul.liukai.core.ime.EditorPolicy

data class DoctorEditorState(val inputType: Int, val imeOptions: Int)

/** 序號就是磁碟格式的數值，不可調換順序。 */
enum class DoctorInputScope { UNKNOWN, ORDINARY, SENSITIVE }

enum class DoctorTouchSource { DISPATCH, SLOT_FORWARD, KEY_ACTION }

data class DoctorTouchEvent(
    val gestureToken: Long,
    val pointerCount: Int,
    val pressed: Boolean,
    val source: DoctorTouchSource,
) {
    fun toV1Fields(): Map<String, Long> = mapOf(
        "schemaVersion" to 1L,
        "eventCode" to 1L,
        "gestureToken" to gestureToken,
        "pointerCount" to pointerCount.toLong(),
        "pressed" to if (pressed) 1L else 0L,
        "callbackSource" to source.ordinal + 1L,
    )
}

object DoctorEventProjector {
    private const val TYPE_CLASS_TEXT = 0x1
    private const val TYPE_CLASS_NUMBER = 0x2
    private const val IME_FLAG_NO_PERSONALIZED_LEARNING = 0x1000000
    private val TEXT_VARIATIONS = (0x00..0x70 step 0x10) + (0xa0..0xd0 step 0x10)

    fun classify(editor: DoctorEditorState?): DoctorInputScope {
        if (editor == null) return DoctorInputScope.UNKNOWN
        val variation = editor.inputType and 0xff0
        val ordinary = when (editor.inputType and 0x0f) {
            TYPE_CLASS_TEXT -> variation in TEXT_VARIATIONS
            TYPE_CLASS_NUMBER -> variation == 0
            else -> false
        }
        return when {
            editor.imeOptions and IME_FLAG_NO_PERSONALIZED_LEARNING != 0 ||
                EditorPolicy.isPassword(editor.inputType) -> DoctorInputScope.SENSITIVE
            ordinary -> DoctorInputScope.ORDINARY
            else -> DoctorInputScope.UNKNOWN
        }
    }

    fun touch(
        editor: DoctorEditorState?,
        gestureToken: Long,
        pointerCount: Int,
        pressed: Boolean,
        source: DoctorTouchSource,
    ): DoctorTouchEvent? =
        DoctorTouchEvent(gestureToken, pointerCount, pressed, source)
            .takeIf { classify(editor) == DoctorInputScope.ORDINARY }
}
