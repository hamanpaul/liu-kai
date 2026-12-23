package com.hamanpaul.liukai.data

import android.content.Context
import com.hamanpaul.liukai.core.table.UserPhrase
import com.hamanpaul.liukai.core.table.UserPhrases
import java.io.File

/** 加字加詞的自訂字詞：存成 app 私有的 TSV（拆碼、字詞），載入字表時併入繁中查詢。 */
object UserPhraseStore {
    private fun file(context: Context) = File(context.filesDir, "user_phrases.tsv")

    fun load(context: Context): List<UserPhrase> {
        val file = file(context)
        return if (file.exists()) UserPhrases.parse(file.readText()) else emptyList()
    }

    fun save(context: Context, phrases: List<UserPhrase>) =
        writeAtomically(file(context), UserPhrases.serialize(phrases).toByteArray())

    /** 檔案的變更戳記（字表快取用）；沒有檔案時為 0。 */
    fun stamp(context: Context): Long = stamp(file(context))
}
