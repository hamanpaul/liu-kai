package com.hamanpaul.liukai.cli

import com.hamanpaul.liukai.core.reading.PinyinZhuyin
import com.hamanpaul.liukai.core.table.ImportResult
import com.hamanpaul.liukai.core.table.NamedBytes
import com.hamanpaul.liukai.core.table.TableBundle
import com.hamanpaul.liukai.core.table.TableImportException
import com.hamanpaul.liukai.core.table.TableImporter
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStream
import java.io.PrintStream

private const val USAGE = """liu-kai-cli <command> [options]

commands:
  stats   <file>...                         匯入字表並印出各區段統計（不寫檔）
  convert <file>... --out <tsv>             匯入字表並輸出中性 TSV（請寫到 repo 外）
  bundle  <file>... --out <liutable>        匯入字表並輸出 app 直接載入的二進位字表（建置時內建進 APK）
  gen-readings --unihan <Unihan_Readings.txt> [--grades <Unihan_DictionaryLikeData.txt>] --out <readings.tsv>
                                            由 Unihan kMandarin 產生注音讀音表（可附 kGradeLevel 常用度）
"""

/**
 * 失敗時以未捕捉例外結束（JVM 結束碼 1），只印訊息不印 stack trace。
 * 不用 exitProcess：永不返回的呼叫會讓覆蓋率工具記錄不到該段程式。
 */
fun main(args: Array<String>) {
    Thread.setDefaultUncaughtExceptionHandler { _, e -> System.err.println(e.message) }
    val code = run(args.toList(), System.out, System.err)
    check(code == 0) { "liu-kai-cli 失敗（結束碼 $code）" }
}

fun run(args: List<String>, out: PrintStream, err: PrintStream): Int {
    val command = args.firstOrNull().orEmpty()
    val rest = args.drop(1)
    try {
        when (command) {
            "stats" -> printStats(importFiles(rest), out)
            "convert" -> export(command, rest, out) { bundle, target ->
                target.write(TableImporter.writeNeutral(bundle.sections).toByteArray())
            }
            "bundle" -> export(command, rest, out, TableBundle::write)
            "gen-readings" -> genReadings(rest, out)
            "-h", "--help", "help" -> out.print(USAGE)
            else -> {
                err.print(USAGE)
                return 2
            }
        }
        return 0
    } catch (e: TableImportException) {
        err.println("匯入失敗：${e.message}")
        return 1
    } catch (e: IllegalArgumentException) {
        err.println("參數錯誤：${e.message}")
        return 2
    }
}

private fun option(args: List<String>, name: String): String? {
    val i = args.indexOf(name)
    return if (i >= 0) requireNotNull(args.getOrNull(i + 1)) { "$name 需要值" } else null
}

private fun requiredFile(command: String, args: List<String>, name: String): File =
    File(requireNotNull(option(args, name)) { "$command 需要 $name" })

/** 匯入選項以外的參數（選項都帶一個值）所指的字表檔。 */
private fun importFiles(args: List<String>): ImportResult {
    val files = args.filterIndexed { i, arg ->
        !arg.startsWith("--") && args.getOrNull(i - 1)?.startsWith("--") != true
    }
    require(files.isNotEmpty()) { "需要至少一個字表檔" }
    return TableImporter.import(files.map { NamedBytes(File(it).name, File(it).readBytes()) })
}

private fun printStats(result: ImportResult, out: PrintStream) {
    out.println("sources:")
    for (s in result.bundle.sources) out.println("  ${s.name}  sha256=${s.sha256}")
    out.println("sections:")
    result.allSections.forEachIndexed { i, s ->
        out.println(
            "  [$i] kind=${s.kind} name=${s.name ?: "-"} rawRows=${s.rawRows} uniquePairs=${s.uniquePairs} " +
                "uniqueCodes=${s.uniqueCodes} uniqueTexts=${s.uniqueTexts}",
        )
    }
}

private fun export(command: String, args: List<String>, out: PrintStream, write: (TableBundle, OutputStream) -> Unit) {
    val target = requiredFile(command, args, "--out")
    val result = importFiles(args)
    target.absoluteFile.parentFile.mkdirs()
    val stream = FileOutputStream(target)
    write(result.bundle, stream)
    stream.close()
    printStats(result, out)
    out.println("wrote ${target.path}")
}

/** Unihan 檔（`U+4E2D<TAB>欄位<TAB>值`）中某個欄位的「字、值」。 */
private fun unihan(file: File, field: String): List<Pair<String, String>> = file.useLines { lines ->
    lines.map { it.split('\t') }.filter { it.size >= 3 && it[1] == field }
        .map { (code, _, value) -> String(Character.toChars(code.removePrefix("U+").toInt(16))) to value.trim() }
        .toList()
}

/** kMandarin 有兩個值時第二個為台灣讀音；輸出以台灣讀音為主要讀音。 */
private fun genReadings(args: List<String>, out: PrintStream) {
    val source = requiredFile("gen-readings", args, "--unihan")
    val target = requiredFile("gen-readings", args, "--out")
    val grades = option(args, "--grades")?.let { unihan(File(it), "kGradeLevel").toMap() }.orEmpty()
    val characters = unihan(source, "kMandarin")
    val lines = characters.mapNotNull { (ch, mandarin) ->
        val values = mandarin.split(' ').reversed()
        // 教育部《重編國語辭典》「勒」先列 lè，再列 lēi（dictView.jsp?ID=3203）。
        val zhuyin = (if (ch == "勒") listOf("lè") + values else values).mapNotNull(PinyinZhuyin::convert).distinct()
        if (zhuyin.isEmpty()) null else listOfNotNull(ch, zhuyin.joinToString(" "), grades[ch]).joinToString("\t")
    }
    target.absoluteFile.parentFile.mkdirs()
    target.writeText(
        "# 由 liu-kai-cli gen-readings 自 Unicode Unihan kMandarin／kGradeLevel 產生" +
            "（Unicode License v3，見 THIRD_PARTY_NOTICES.md）\n" +
            "# 欄位：字<TAB>注音讀音（第一個為主要讀音，台灣讀音優先）[<TAB>kGradeLevel]\n" +
            lines.joinToString("") { "$it\n" },
    )
    val graded = lines.count { line -> line.count { it == '\t' } == 2 }
    out.println("readings=${lines.size} skipped=${characters.size - lines.size} graded=$graded wrote ${target.path}")
}
