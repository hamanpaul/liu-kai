package com.hamanpaul.liukai.ime

import android.content.Context
import android.content.ContextWrapper
import com.hamanpaul.liukai.BuildConfig
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.core.table.UserPhrase
import com.hamanpaul.liukai.data.TableStore
import com.hamanpaul.liukai.data.UserPhraseStore
import java.io.File
import java.nio.file.Files

/** Exercise production loading against isolated storage. No real table or settings files are changed. */
internal object DecoderDeviceProbe {
    fun run(target: Context): String {
        check(BuildConfig.BUNDLED_A2)
        val folder = Files.createTempDirectory(target.cacheDir.toPath(), "decoder-").toFile()
        val context = object : ContextWrapper(target) {
            override fun getFilesDir() = folder
            override fun getCacheDir() = folder
        }
        try {
            TableStore.clear(context)
            // Simulate the previous APK's seeded copy. A new APK must supply
            // the index even if that copy can no longer be opened.
            val old = File(folder, "table.liutb")
            fun seed(data: String) = TableStore.seedBundled(folder) { data.byteInputStream() }
            seed("old bundled data")
            check(old.readText() == "old bundled data" && File(folder, "table.bundled").exists())
            seed("must not overwrite an existing copy")
            check(old.readText() == "old bundled data")
            check(old.delete())
            seed("must not reseed when the marker remains")
            check(!old.exists() && TableStore.load(context) == null)
            old.writeText("old bundled data")
            val builtIn = checkNotNull(TableStore.load(context))
            check(builtIn.bundled && builtIn === TableStore.load(context))
            check(builtIn.traditional.candidates("pyy").isEmpty())
            check(builtIn.traditional.hasPrefix("pyy"))
            check(!builtIn.traditional.hasPrefix("q999"))
            check(builtIn.traditional.candidates("ve") == listOf("佳", "隹"))
            check(builtIn.traditional.codesOf("佳") == listOf("ve"))
            check(builtIn.traditional.codesOf("複字").isEmpty())
            check(builtIn.traditional.wildcard("pyya", 1) == listOf("儔" to "pyya"))
            check(builtIn.traditional.wildcard("ve", 2) == listOf("佳" to "ve", "隹" to "ve"))
            check("TRADITIONAL" in builtIn.report && "dictionary.a2" in builtIn.report)
            check(builtIn.traditional.candidates("ffy") == listOf("房", "燡", "堃", "烾"))
            check(builtIn.traditional.candidates("yoo") == listOf("吉"))
            check(builtIn.traditional.candidates("pyya").contains("儔"))
            check(builtIn.traditional.candidates("pyyr").contains("僥"))
            check(builtIn.traditional.readingRank("佳")!!.first == "ve")
            check(builtIn.readings.homophonesByReading("ㄒㄧㄚ", builtIn.traditional).contains("蝦"))
            check(builtIn.others.getValue(Language.SIMPLIFIED).candidates("pyy").count { it == "佳" } == 1)
            check(builtIn.others.getValue(Language.TW_SIMPLIFIED).candidates("pyy").count { it == "佳" } == 1)
            check(old.readText() == "old bundled data")
            check(!File(folder, "table.image").exists())

            UserPhraseStore.save(context, listOf(
                UserPhrase("pyy", "首選"), UserPhrase("pyy", "佳"), UserPhrase("q123456", "長碼"),
                UserPhrase("a", "佳"), UserPhrase("z", "𠮷"),
            ))
            val custom = checkNotNull(TableStore.load(context)).traditional
            check(custom.candidates("pyy") == listOf("首選", "佳"))
            check(custom.candidates("ve") == listOf("佳", "隹"))
            check(custom.isCode("q123456") && custom.hasPrefix("q123") && '4' in custom.nextChars("q123"))
            check(custom.maxCodeLength == 7 && '6' in custom.alphabet)
            check(custom.codesOf("佳") == listOf("a", "ve", "pyy"))
            check(custom.readingRank("佳")!! == ("a" to builtIn.traditional.readingRank("佳")!!.second))
            check(custom.readingRank("首選") == ("pyy" to 0L))
            check(custom.readingRank("隹") == builtIn.traditional.readingRank("隹"))
            check(custom.readingRank("無此字詞") == null)
            check(custom.isCode("ve") && !custom.isCode("q123"))
            check(custom.hasPrefix("ve") && !custom.hasPrefix("q999"))
            check(custom.wildcard("pyy*", 2) == listOf("首選" to "pyy", "佳" to "pyy"))
            check(custom.wildcard("q1*", 2) == listOf("長碼" to "q123456"))
            check(custom.wildcard("?*", 20).isEmpty())
            check(custom.codesOf("𠮷").contains("z"))

            val imported = listOf("synthetic-ibus.txt", "synthetic-lime.txt").map { name ->
                NamedBytes(name, target.assets.open(name).use { it.readBytes() })
            }
            TableStore.import(context, imported)
            val external = checkNotNull(TableStore.load(context))
            check(!external.bundled && external.traditional.candidates("pyy") == listOf("首選", "佳"))
            check(external === TableStore.load(context))
            old.writeText("damaged user import")
            check(runCatching { TableStore.load(context) }.isFailure)
            TableStore.clear(context)
            check(TableStore.load(context)!!.traditional.candidates("pyy") == listOf("首選", "佳"))
            UserPhraseStore.save(context, emptyList())
            check(TableStore.load(context)!!.traditional.candidates("pyy").isEmpty())
            return "A2 migration, custom phrases, import and reset verified."
        } finally {
            TableStore.clear(context)
            check(folder.deleteRecursively())
        }
    }
}
