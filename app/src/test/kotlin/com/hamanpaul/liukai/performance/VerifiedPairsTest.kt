package com.hamanpaul.liukai.performance

import java.io.IOException
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import java.nio.file.attribute.FileTime
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith

/** 也在裝置上執行；那裡的修改時間只到秒，所以案例之間都相差整秒。 */
class VerifiedPairsTest {
    private val root = Files.createTempDirectory("verified-pairs")
    private val reads = mutableListOf<String>()
    private var nowMs = 1_000_000L
    private val verified = VerifiedPairs<String> { nowMs }

    @AfterTest
    fun cleanUp() {
        root.toFile().deleteRecursively()
    }

    @Test
    fun `settled pairs are read once and results follow the requested order`() {
        write("a", "a1", "a2")
        write("b", "b1", "b2")
        assertEquals(listOf("a1a2", "b1b2"), load("a", "b"))
        assertEquals(listOf("b1b2", "a1a2"), load("b", "a"))
        assertEquals(listOf("a", "b"), reads)
        load("a")
        load("a", "b")
        assertEquals(listOf("a", "b", "b"), reads)
        verified.clear()
        load("a", "b")
        assertEquals(listOf("a", "b", "b", "a", "b"), reads)
    }

    @Test
    fun `the system clock decides when real files have settled`() {
        write("a", "a1", "a2")
        val real = VerifiedPairs<String>()
        repeat(2) { real.load(pairs("a")) { base -> base.also(reads::add) } }
        assertEquals(listOf("a"), reads)
    }

    @Test
    fun `any visible change to either file is read again`() {
        val changes = listOf<(Path) -> Unit>(
            { Files.write(it, "longer".toByteArray()).also(::settle) },
            { Files.setLastModifiedTime(it, FileTime.fromMillis(nowMs - 9_000L)) },
            {
                // 換成大小與時間都相同的另一個檔案，只有檔案身分不同。
                val replacement = Files.write(root.resolve("replacement"), "xx".toByteArray())
                settle(replacement)
                Files.move(replacement, it, REPLACE_EXISTING)
            },
        )
        for (change in changes) {
            for (part in 0..1) {
                write("a", "a1", "a2")
                verified.clear()
                load("a")
                reads.clear()
                change(files("a")[part])
                assertEquals(listOf(content("a")), load("a"))
                assertEquals(listOf("a"), reads)
                load("a")
                assertEquals(listOf("a"), reads)
            }
        }
    }

    @Test
    fun `a file modified moments ago or in the future is never trusted`() {
        write("a", "a1", "a2")
        for (ageMs in listOf(1_000L, 0L, -5_000L)) {
            files("a").forEach { Files.setLastModifiedTime(it, FileTime.fromMillis(nowMs - ageMs)) }
            reads.clear()
            repeat(3) { load("a") }
            assertEquals(listOf("a", "a", "a"), reads, "age $ageMs")
        }
        files("a").forEach { Files.setLastModifiedTime(it, FileTime.fromMillis(nowMs - 2_000L)) }
        reads.clear()
        repeat(3) { load("a") }
        assertEquals(listOf("a"), reads)
    }

    @Test
    fun `failures propagate and leave nothing newly trusted`() {
        write("a", "a1", "a2")
        write("b", "b1", "b2")
        load("a")
        reads.clear()
        assertFailsWith<IllegalStateException> { verified.load(pairs("a", "b")) { error("corrupt $it") } }
        assertEquals(listOf("a1a2", "b1b2"), load("a", "b"))
        assertEquals(listOf("b"), reads)
        Files.delete(files("a")[1])
        assertFailsWith<IOException> { load("a") }
    }

    private fun files(base: String) = listOf(root.resolve("$base-1"), root.resolve("$base-2"))

    private fun pairs(vararg bases: String) = bases.associateWith(::files)

    private fun content(base: String) = files(base).joinToString("") { Files.readAllBytes(it).decodeToString() }

    private fun load(vararg bases: String) = verified.load(pairs(*bases)) { base ->
        reads += base
        content(base)
    }

    private fun write(base: String, vararg contents: String) = files(base).zip(contents).forEach { (file, text) ->
        settle(Files.write(file, text.toByteArray()))
    }

    private fun settle(file: Path) {
        Files.setLastModifiedTime(file, FileTime.fromMillis(nowMs - 10_000L))
    }
}
