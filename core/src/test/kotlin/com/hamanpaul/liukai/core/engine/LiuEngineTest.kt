package com.hamanpaul.liukai.core.engine

import com.hamanpaul.liukai.core.Fixtures
import com.hamanpaul.liukai.core.engine.ImeEvent.Key
import com.hamanpaul.liukai.core.reading.Readings
import com.hamanpaul.liukai.core.table.CodeLookup
import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.SectionKind
import com.hamanpaul.liukai.core.table.TableEntry
import com.hamanpaul.liukai.core.table.UserPhrase
import com.hamanpaul.liukai.core.table.UserPhrases
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

class LiuEngineTest {
    private val e = Fixtures.engine()

    private fun type(s: String): List<EngineResult> = s.map { e.handle(Key(it)) }

    private fun texts() = e.candidates.map { it.text }

    private fun enterZhuyin(engine: LiuEngine = e) {
        engine.handle(ImeEvent.HomophoneKey)
        engine.handle(ImeEvent.HomophoneKey)
    }

    @Test
    fun `兩平台用正式讀音表查候選並只輸出選中的字`() {
        val readings = Readings.loadBundled()
        val table = CompiledTable.build(listOf(TableEntry("wpdt", "樂"), TableEntry("rcd", "勒")))
        val rows = requireNotNull(javaClass.getResource("/zhuyin-candidates.tsv"))
            .readText().lineSequence().drop(1).filter { it.isNotBlank() }.toList()
        assertTrue(rows.isNotEmpty())
        for (row in rows) {
            val fields = row.split('\t')
            assertEquals(5, fields.size)
            val (keys, seedCode, candidate, primary, secondary) = fields
            assertEquals(listOf(primary, secondary), readings.of(candidate))
            val engine = LiuEngine(table, readings)
            for (direct in listOf(true, false)) {
                engine.handle(ImeEvent.HomophoneKey)
                if (direct) engine.handle(ImeEvent.HomophoneKey)
                for (key in if (direct) keys else seedCode) engine.handle(Key(key))
                if (!direct || engine.zhuyinStage == ZhuyinStage.COMPOSING) engine.handle(ImeEvent.Space)
                val position = engine.candidates.indexOfFirst { it.text == candidate }
                assertTrue(position >= 0, "missing $candidate in $row, direct=$direct")
                assertEquals(EngineResult(true, candidate), engine.handle(ImeEvent.Select(position)))
                assertFalse(engine.isComposing)
                engine.handle(Key('r'))
                assertEquals("r", engine.composing)
                engine.handle(ImeEvent.Escape)
            }
        }
    }

    @Test
    fun `輸入字碼顯示候選，空白上屏首選`() {
        type("ba")
        assertEquals("ba", e.composing)
        assertEquals(listOf("日", "月"), texts())
        assertEquals(EngineResult(true, "日"), e.handle(ImeEvent.Space))
        assertEquals("", e.composing)
        assertTrue(e.candidates.isEmpty())
    }

    @Test
    fun `無組字時空白交給 App；空碼按空白清除組字並直接出空白`() {
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.Space))
        type("xv")
        assertEquals(EngineResult(true, " "), e.handle(ImeEvent.Space))
        assertEquals("", e.composing)
        assertFalse(e.failed)
    }

    @Test
    fun `觸控點選與數字鍵選字：0 為預設字，1–9 為第 2–10 個候選`() {
        type("ba")
        assertEquals(EngineResult(true, "月"), e.handle(ImeEvent.Select(1)))
        type("c")
        assertEquals(EngineResult(true, "土"), e.handle(Key('2')))
        type("c")
        assertEquals(EngineResult(true, "水"), e.handle(Key('0')))
    }

    @Test
    fun `VRSF：碼加鍵非任何字碼前綴且碼為完整碼時選第 2 到 9 候選`() {
        type("ba")
        assertEquals(EngineResult(true, "月"), e.handle(Key('v')))
        type("c")
        assertEquals(EngineResult(true, "土"), e.handle(Key('r')))
    }

    @Test
    fun `第二層可續接且可用數字選字，不改動原有輔助鍵及其提示`() {
        val base = listOf(TableEntry("a", "甲"), TableEntry("a", "乙"), TableEntry("b", "字"))
        val primary = CompiledTable.build(base)
        val both = CompiledTable.build(base + listOf(
            TableEntry("avzz", "星"), TableEntry("b", "霧"), TableEntry("brx", "松"),
            TableEntry("qzy", "雲"), TableEntry("qzy", "雨"),
        ))
        e.setTables(object : CodeLookup by both {
            override fun hasSelectionPrefix(prefix: String) = primary.hasPrefix(prefix)
            override fun selectionCount(code: String) = primary.candidates(code).size
        }, Readings.EMPTY)
        type("a")
        assertEquals(EngineResult(true, "乙"), e.handle(Key('v')))
        type("b")
        assertEquals(listOf("字", "霧"), texts())
        assertEquals(setOf('r'), e.nextKeys)
        assertEquals(EngineResult(true, "霧"), e.handle(Key('1')))
        type("brx")
        assertEquals(EngineResult(true, "松"), e.handle(ImeEvent.Space))
        type("qz")
        assertEquals(setOf('y'), e.nextKeys)
        type("y")
        assertEquals(emptySet(), e.nextKeys)
        assertEquals(EngineResult.CONSUMED, e.handle(Key('v')))
        assertEquals("qzyv", e.composing)
    }

    private fun engineOf(entries: List<TableEntry>) = LiuEngine(CompiledTable.build(entries), Readings.EMPTY)

    private fun manyCodes(code: String, count: Int) =
        "甲乙丙丁戊己庚辛壬癸子丑".take(count).map { TableEntry(code, it.toString()) }

    @Test
    fun `VRSFWLCB：v r s f w l c b 依序選第 2 到 9 個候選，與 Windows 對照一致`() {
        for ((i, key) in "vrsfwlc".withIndex()) {
            e.handle(ImeEvent.Escape)
            type("a")
            assertEquals(EngineResult(true, "乙丙丁戊己庚辛"[i].toString()), e.handle(Key(key)), "key $key")
        }
        val engine = engineOf(manyCodes("q", 12) + TableEntry("m", "字"))
        for ((i, key) in "vrsfwlcb".withIndex()) {
            engine.handle(ImeEvent.Escape)
            engine.handle(Key('q'))
            assertEquals(EngineResult(true, "乙丙丁戊己庚辛壬"[i].toString()), engine.handle(Key(key)), "key $key")
        }
    }

    @Test
    fun `VRSFWLCB：候選不足時 w l c b 仍當字根附加`() {
        // w l c b 各自是獨立字碼且 q 加上它們都不是任何字碼的前綴；zzz 讓最長碼大於 2，只有候選數不足擋下選字
        val engine = engineOf(manyCodes("q", 5) + "wlcb".map { TableEntry("$it", "字") } + TableEntry("zzz", "字"))
        for (key in "wlcb") {
            engine.handle(ImeEvent.Escape)
            engine.handle(Key('q'))
            assertEquals(EngineResult.CONSUMED, engine.handle(Key(key)))
            assertEquals("q$key", engine.composing)
        }
    }

    @Test
    fun `VRSFWLCB：智慧鍵盤依候選數加入可選的新增鍵`() {
        val engine = engineOf(manyCodes("q", 9) + manyCodes("p", 6))
        engine.handle(Key('q'))
        assertEquals(setOf('v', 'r', 's', 'f', 'w', 'l', 'c', 'b'), engine.nextKeys)
        engine.handle(ImeEvent.Escape)
        engine.handle(Key('p'))
        assertEquals(setOf('v', 'r', 's', 'f', 'w'), engine.nextKeys)
    }

    @Test
    fun `VRSFWLCB：第二層有碼加 w 的續碼時 w 仍選第一層候選`() {
        val base = manyCodes("q", 7)
        val primary = CompiledTable.build(base)
        val both = CompiledTable.build(base + TableEntry("qw", "層"))
        val engine = LiuEngine(object : CodeLookup by both {
            override fun hasSelectionPrefix(prefix: String) = primary.hasPrefix(prefix)
            override fun selectionCount(code: String) = primary.candidates(code).size
        }, Readings.EMPTY)
        engine.handle(Key('q'))
        assertEquals(EngineResult(true, "己"), engine.handle(Key('w')))
    }

    @Test
    fun `VRSF 衝突：碼加鍵是合法碼的前綴時當字根`() {
        type("abv")
        assertEquals("abv", e.composing)
        assertEquals(listOf("地"), texts())
        e.handle(ImeEvent.Escape)
        type("vv")
        assertEquals(listOf("風"), texts())
    }

    @Test
    fun `VRSF：候選不足或碼不完整時當字根附加`() {
        type("br")
        assertEquals("br", e.composing)
        assertTrue(e.candidates.isEmpty())
        e.handle(ImeEvent.Escape)
        type("cs")
        assertEquals("cs", e.composing)
        e.handle(ImeEvent.Escape)
        type("xv")
        assertEquals("xv", e.composing)
    }

    @Test
    fun `標點也可以是字根`() {
        type("x,")
        assertEquals(listOf("雲"), texts())
    }

    @Test
    fun `打滿最長碼後再打字根為組字失敗`() {
        type("abcd")
        assertEquals(listOf("和"), texts())
        assertEquals(EngineResult.CONSUMED, e.handle(Key('a')))
        assertEquals("", e.composing)
        assertTrue(e.failed)
    }

    @Test
    fun `Backspace、Esc、Enter`() {
        type("ab")
        e.handle(ImeEvent.Backspace)
        assertEquals("a", e.composing)
        e.handle(ImeEvent.Escape)
        assertEquals("", e.composing)
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.Backspace))
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.Escape))
        type("ab")
        assertEquals(EngineResult(true, "ab"), e.handle(ImeEvent.Enter))
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.Enter))
    }

    @Test
    fun `翻頁後數字鍵與空白以目前頁為準`() {
        type("a")
        assertEquals(12, e.candidates.size)
        e.handle(ImeEvent.PageDown)
        assertEquals(10, e.pageStart)
        assertEquals(EngineResult(true, "丑"), e.handle(Key('1')))
        type("a")
        e.handle(Key('='))
        assertEquals(EngineResult(true, "子"), e.handle(ImeEvent.Space))
        type("a")
        e.handle(ImeEvent.PageDown)
        e.handle(ImeEvent.PageDown)
        assertEquals(10, e.pageStart)
        e.handle(Key('-'))
        assertEquals(0, e.pageStart)
    }

    @Test
    fun `組字中按非字根鍵：組字失敗，清除組字、不出字並標示失敗，下一個事件清除標示`() {
        type("ba")
        assertEquals(EngineResult.CONSUMED, e.handle(Key('!')))
        assertEquals("", e.composing)
        assertTrue(e.candidates.isEmpty())
        assertTrue(e.failed)
        type("b")
        assertFalse(e.failed)
        assertEquals(EngineResult.CONSUMED, e.handle(Key('A')))
        assertTrue(e.failed)
        assertEquals(EngineResult.PASS, e.handle(Key('A')))
        assertFalse(e.failed)
    }

    @Test
    fun `重置引擎時清除失敗標示`() {
        type("ba!")
        assertTrue(e.failed)
        e.reset()
        assertFalse(e.failed)
    }

    @Test
    fun `萬用字元 * 比對零到多個字根，候選附字碼`() {
        type("a*")
        assertEquals("甲", texts().first())
        val tian = e.candidates.first { it.text == "天" }
        assertEquals("ab", tian.annotation)
        e.handle(ImeEvent.Escape)
        type("*d")
        assertEquals(listOf("和"), texts())
    }

    @Test
    fun `問號不是萬用字元：組字中按下為組字失敗，無組字時交給 App`() {
        type("ba")
        assertEquals(EngineResult.CONSUMED, e.handle(Key('?')))
        assertTrue(e.failed)
        assertEquals(EngineResult.PASS, e.handle(Key('?')))
    }

    @Test
    fun `同音字：組字後按反引號查首選的讀音與同音字`() {
        type("q")
        e.handle(Key('`'))
        assertEquals("中", e.homophoneOf)
        assertEquals(listOf("中", "鐘", "忠"), texts())
        assertEquals("ㄓㄨㄥ／ㄓㄨㄥˋ", e.candidates[0].annotation)
        assertEquals("ㄓㄨㄥ", e.candidates[1].annotation)
        assertEquals(EngineResult(true, "忠"), e.handle(ImeEvent.Select(2)))
        assertNull(e.homophoneOf)
    }

    @Test
    fun `同音鍵前置查詢：按同音鍵後打字碼，空白選字列出該字的同音字，組字區清空`() {
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.HomophoneKey))
        assertEquals(ZhuyinStage.ENTRY, e.zhuyinStage)
        assertTrue(e.isComposing)
        assertEquals("'", e.displayComposing)
        type("q")
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
        assertEquals("'q", e.displayComposing)
        assertEquals(listOf("中", "仲"), texts())
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Space))
        assertEquals("中", e.homophoneOf)
        assertEquals(listOf("中", "鐘", "忠"), texts())
        assertTrue(e.isComposing)
        assertEquals("", e.displayComposing)
        assertEquals(EngineResult(true, "忠"), e.handle(ImeEvent.Select(2)))
        assertNull(e.homophoneOf)
        assertFalse(e.isComposing)
    }

    @Test
    fun `同音鍵前置查詢：數字鍵與觸控選的是要查同音的字`() {
        e.handle(ImeEvent.HomophoneKey)
        type("q1")
        assertEquals("仲", e.homophoneOf)
        e.handle(ImeEvent.Escape)
        assertFalse(e.isComposing)
        e.handle(ImeEvent.HomophoneKey)
        type("q")
        e.handle(ImeEvent.Select(0))
        assertEquals("中", e.homophoneOf)
    }

    @Test
    fun `同音鍵前置查詢：Backspace 從同音字回到字碼，再刪光字碼後離開查詢`() {
        e.handle(ImeEvent.HomophoneKey)
        type("q")
        e.handle(ImeEvent.Space)
        e.handle(ImeEvent.Backspace)
        assertNull(e.homophoneOf)
        assertEquals("'q", e.displayComposing)
        e.handle(ImeEvent.Backspace)
        assertEquals("'", e.displayComposing)
        assertTrue(e.isComposing)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Backspace))
        assertFalse(e.isComposing)
        assertEquals("", e.displayComposing)
    }

    @Test
    fun `同音鍵前置查詢：還沒打字碼時 Enter 只離開查詢，打了字碼時送出字碼`() {
        e.handle(ImeEvent.HomophoneKey)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Enter))
        assertFalse(e.isComposing)
        e.handle(ImeEvent.HomophoneKey)
        type("q")
        assertEquals(EngineResult(true, "q"), e.handle(ImeEvent.Enter))
    }

    @Test
    fun `組字中按同音鍵與反引號相同，查首選的同音字；同音字列表中再按不動作`() {
        type("q")
        e.handle(ImeEvent.HomophoneKey)
        assertEquals("中", e.homophoneOf)
        assertEquals("q", e.displayComposing)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.HomophoneKey))
        assertEquals("中", e.homophoneOf)
        assertEquals(listOf("中", "鐘", "忠"), texts())
    }

    @Test
    fun `英文模式同音鍵交給 App`() {
        e.handle(EngineEvent.ToggleEnglish)
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.HomophoneKey))
    }

    @Test
    fun `同音模式 Backspace 回到原字碼候選`() {
        type("q`")
        assertEquals("中", e.homophoneOf)
        e.handle(ImeEvent.Backspace)
        assertNull(e.homophoneOf)
        assertEquals(listOf("中", "仲"), texts())
    }

    @Test
    fun `沒有讀音資料時仍顯示原字`() {
        val noReadings = LiuEngine(Fixtures.traditional, Readings.EMPTY)
        "q".forEach { noReadings.handle(Key(it)) }
        noReadings.handle(Key('`'))
        assertEquals(listOf("中"), noReadings.candidates.map { it.text })
        assertEquals("無讀音資料", noReadings.candidates[0].annotation)
    }

    @Test
    fun `中英切換`() {
        e.handle(EngineEvent.ToggleEnglish)
        assertEquals(InputMode.ENGLISH, e.mode)
        assertEquals(EngineResult.PASS, e.handle(Key('a')))
        e.handle(EngineEvent.ToggleEnglish)
        assertEquals(InputMode.CHINESE, e.mode)
    }

    @Test
    fun `假名：一般模式直接打羅馬拼音加逗號為平假名、加句點為片假名，候選順序照字表`() {
        type("ka,")
        assertEquals(listOf("か"), texts())
        assertEquals(EngineResult(true, "か"), e.handle(ImeEvent.Space))
        type("ka.")
        assertEquals(listOf("カ"), texts())
        e.handle(ImeEvent.Escape)
        type("a,")
        assertEquals(listOf("あ", "ぁ"), texts())
        assertEquals(EngineResult(true, "ぁ"), e.handle(Key('v')))
    }

    @Test
    fun `日文區段只併入假名，日文漢字不會出現在候選`() {
        type("aa")
        assertTrue(e.candidates.isEmpty())
        e.handle(ImeEvent.Escape)
        type("x,")
        assertEquals(listOf("雲"), texts())
    }

    @Test
    fun `沒有字表時按鍵全部交給 App`() {
        val empty = LiuEngine(null)
        assertEquals(EngineResult.PASS, empty.handle(Key('a')))
        assertEquals(EngineResult.PASS, empty.handle(ImeEvent.Space))
    }

    @Test
    fun `setTables 換表並重置組字；預設設定每頁 10 個候選`() {
        type("b")
        e.setTables(Fixtures.traditional, Readings.EMPTY)
        assertEquals("", e.composing)
        assertEquals(10, e.config.pageSize)
    }

    @Test
    fun `翻頁事件：沒有組字時放行，第一頁往前與最後一頁往後都停在原頁`() {
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.PageDown))
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.PageUp))
        type("a")
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.PageUp))
        assertEquals(0, e.pageStart)
        e.handle(ImeEvent.PageDown)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.PageDown))
        assertEquals(10, e.pageStart)
    }

    @Test
    fun `數字 0 選目前頁預設字、9 選第 10 個候選；超出候選數的數字鍵為組字失敗`() {
        type("a")
        assertEquals(EngineResult(true, "甲"), e.handle(Key('0')))
        type("a")
        assertEquals(EngineResult(true, "癸"), e.handle(Key('9')))
        type("c")
        assertEquals(EngineResult.CONSUMED, e.handle(Key('5')))
        assertEquals("", e.composing)
        assertTrue(e.failed)
    }

    @Test
    fun `自訂每頁 5 個候選時，數字 5 以上不選字（組字失敗）`() {
        val small = LiuEngine(Fixtures.traditional, Readings.EMPTY, EngineConfig(pageSize = 5))
        small.handle(Key('a'))
        assertEquals(EngineResult.CONSUMED, small.handle(Key('5')))
        assertTrue(small.failed)
        small.handle(Key('a'))
        assertEquals(EngineResult(true, "戊"), small.handle(Key('4')))
    }

    @Test
    fun `非 ASCII 數字不當選字鍵，視為非字根鍵`() {
        type("ba")
        assertEquals(EngineResult.CONSUMED, e.handle(Key('٣')))
        assertTrue(e.failed)
    }

    @Test
    fun `萬用字元組字中按 VRSF 鍵一律當字根`() {
        type("a*v")
        assertEquals("a*v", e.composing)
    }

    @Test
    fun `空碼時按非字根鍵同樣是組字失敗`() {
        type("xv")
        assertEquals(EngineResult.CONSUMED, e.handle(Key('!')))
        assertEquals("", e.composing)
        assertTrue(e.failed)
    }

    @Test
    fun `點選不存在的候選不動作；無候選時按反引號不進同音模式`() {
        type("ba")
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Select(-1)))
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Select(2)))
        e.handle(ImeEvent.Escape)
        type("xv`")
        assertNull(e.homophoneOf)
    }

    @Test
    fun `刪光字根後候選清空，再按 Backspace 交給 App`() {
        type("b")
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Backspace))
        assertEquals("", e.composing)
        assertTrue(e.candidates.isEmpty())
        assertEquals(EngineResult.PASS, e.handle(ImeEvent.Backspace))
    }

    @Test
    fun `同音模式：數字鍵選字、翻頁鍵翻頁、其他鍵為組字失敗`() {
        type("q`")
        assertEquals(EngineResult(true, "鐘"), e.handle(Key('1')))
        type("q`")
        assertEquals(EngineResult.CONSUMED, e.handle(Key('=')))
        assertEquals(EngineResult.CONSUMED, e.handle(Key('-')))
        assertEquals("中", e.homophoneOf)
        assertEquals(EngineResult.CONSUMED, e.handle(Key('!')))
        assertNull(e.homophoneOf)
        assertEquals("", e.composing)
        assertTrue(e.failed)
        type("q`")
        assertEquals(EngineResult.CONSUMED, e.handle(Key('A')))
        assertTrue(e.failed)
    }

    private fun withLanguages(): LiuEngine =
        Fixtures.engine().also { it.setTables(Fixtures.traditional, Fixtures.readings, Fixtures.languageTables) }

    private fun LiuEngine.typeAndSpace(code: String): EngineResult {
        code.forEach { handle(Key(it)) }
        return handle(ImeEvent.Space)
    }

    @Test
    fun `語言模式：嘸（繁）、无（簡）、台（打繁出簡）、日各查自己的字表`() {
        val m = withLanguages()
        assertEquals(listOf(Language.TRADITIONAL, Language.SIMPLIFIED, Language.TW_SIMPLIFIED, Language.JAPANESE), m.languages)
        assertEquals(Language.TRADITIONAL, m.language)
        assertTrue(m.selectLanguage(Language.SIMPLIFIED))
        assertEquals(EngineResult(true, "简"), m.typeAndSpace("z"))
        m.selectLanguage(Language.TW_SIMPLIFIED)
        assertEquals(EngineResult(true, "钟"), m.typeAndSpace("qq"))
        m.selectLanguage(Language.JAPANESE)
        assertEquals(EngineResult(true, "寸"), m.typeAndSpace("aa"))
        assertEquals(EngineResult(true, "か"), m.typeAndSpace("ka,"))
        m.selectLanguage(Language.TRADITIONAL)
        assertEquals(EngineResult(true, "鐘"), m.typeAndSpace("qq"))
    }

    @Test
    fun `切換語言模式清除組字；沒有該段字表時不切換也不清除`() {
        type("b")
        assertEquals(listOf(Language.TRADITIONAL), e.languages)
        assertFalse(e.selectLanguage(Language.JAPANESE))
        assertEquals(Language.TRADITIONAL, e.language)
        assertEquals("b", e.composing)
        val m = withLanguages()
        m.handle(Key('b'))
        assertTrue(m.selectLanguage(Language.SIMPLIFIED))
        assertEquals("", m.composing)
    }

    @Test
    fun `重新載入字表時保留語言模式；新字表沒有該段時回到繁中；沒有字表時沒有語言可選`() {
        val m = withLanguages()
        m.selectLanguage(Language.JAPANESE)
        m.setTables(Fixtures.traditional, Fixtures.readings, Fixtures.languageTables)
        assertEquals(Language.JAPANESE, m.language)
        m.setTables(Fixtures.traditional, Fixtures.readings)
        assertEquals(Language.TRADITIONAL, m.language)
        m.setTables(null, Readings.EMPTY)
        assertEquals(emptyList(), m.languages)
        assertEquals(Language.TRADITIONAL, m.language)
    }

    @Test
    fun `字表只有繁中段時沒有其他語言模式字表`() {
        val bundle = Fixtures.importResult.bundle
        val onlyTraditional = bundle.copy(sections = bundle.sections.take(1), stats = bundle.stats.take(1))
        assertEquals(emptyMap(), onlyTraditional.languageTables())
        assertEquals(setOf(Language.SIMPLIFIED, Language.TW_SIMPLIFIED, Language.JAPANESE), Fixtures.languageTables.keys)
    }

    @Test
    fun `同音查碼：從同音字清單上屏後提供該字的字碼（短碼在前），下一個事件清除`() {
        type("q`")
        assertEquals(EngineResult(true, "忠"), e.handle(ImeEvent.Select(2)))
        val hint = e.codeHint!!
        assertEquals("忠" to listOf("qa"), hint.text to hint.codes)
        e.handle(Key('b'))
        assertNull(e.codeHint)
        e.handle(ImeEvent.HomophoneKey)
        e.handle(ImeEvent.Escape)
        e.handle(ImeEvent.HomophoneKey)
        type("b")
        e.handle(ImeEvent.Space)
        e.handle(ImeEvent.Space)
        assertEquals(CodeHint("木", listOf("b")), e.codeHint)
    }

    @Test
    fun `同音入口第二次按鍵切換注音並直接查主要讀音後出字回到字根鍵盤`() {
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.HomophoneKey))
        assertEquals(ZhuyinStage.ENTRY, e.zhuyinStage)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.HomophoneKey))
        assertEquals(ZhuyinStage.COMPOSING, e.zhuyinStage)
        assertNull(e.nextKeys)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.HomophoneKey))

        e.handle(Key('5'))
        assertEquals(EngineResult.CONSUMED, e.handle(Key('5')))
        for (key in "j/") e.handle(Key(key))
        assertEquals("ㄓㄨㄥ", e.zhuyinText)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Space))
        assertEquals(ZhuyinStage.CANDIDATES, e.zhuyinStage)
        assertNull(e.nextKeys)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.HomophoneKey))
        assertNull(e.homophoneOf)
        assertEquals(listOf("中", "鐘", "忠"), texts())

        assertEquals(EngineResult(true, "忠"), e.handle(ImeEvent.Select(2)))
        assertEquals(CodeHint("忠", listOf("qa")), e.codeHint)
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
        assertFalse(e.isComposing)
        assertEquals(EngineResult.CONSUMED, e.handle(Key('b')))
        assertEquals("b", e.composing)
    }

    @Test
    fun `注音聲調鍵只完成讀音，候選階段數字鍵才選字`() {
        enterZhuyin()
        for (key in "5j/") e.handle(Key(key))
        assertEquals(EngineResult.CONSUMED, e.handle(Key('4')))
        assertEquals(ZhuyinStage.CANDIDATES, e.zhuyinStage)
        assertEquals(listOf("仲"), texts())
        assertNull(e.codeHint)
        assertEquals(EngineResult(true, "仲"), e.handle(ImeEvent.Select(0)))

        enterZhuyin()
        for (key in "5j/") e.handle(Key(key))
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Space))
        assertEquals(ZhuyinStage.CANDIDATES, e.zhuyinStage)
        assertEquals(EngineResult(true, "鐘"), e.handle(Key('1')))
    }

    @Test
    fun `注音候選退回組音可修正且查無結果仍保留讀音`() {
        enterZhuyin()
        for (key in "5j/") e.handle(Key(key))
        e.handle(ImeEvent.Space)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Backspace))
        assertEquals(ZhuyinStage.COMPOSING, e.zhuyinStage)
        assertEquals("ㄓㄨㄥ", e.zhuyinText)
        assertEquals(EngineResult.CONSUMED, e.handle(Key('a')))
        assertEquals("ㄇㄨㄥ", e.zhuyinText)

        e.handle(ImeEvent.Escape)
        enterZhuyin()
        e.handle(Key('q'))
        assertEquals("ㄆ", e.zhuyinText)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Space))
        assertEquals(ZhuyinStage.COMPOSING, e.zhuyinStage)
        assertTrue(e.candidates.isEmpty())
        assertEquals("ㄆ", e.zhuyinText)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Backspace))
        assertEquals(ZhuyinStage.COMPOSING, e.zhuyinStage)
        assertEquals("", e.zhuyinText)
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Backspace))
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
    }

    @Test
    fun `輕聲按空白確認後查詢且Enter Esc 與重置不提交注音`() {
        val neutralReadings = Readings.parse(sequenceOf("中\t˙ㄓㄨㄥ"))
        val neutral = LiuEngine(Fixtures.traditional, neutralReadings)
        enterZhuyin(neutral)
        for (key in "5j/7") neutral.handle(Key(key))
        assertEquals(ZhuyinStage.COMPOSING, neutral.zhuyinStage)
        assertEquals("ㄓㄨㄥ˙", neutral.zhuyinText)
        assertEquals(EngineResult.CONSUMED, neutral.handle(ImeEvent.Space))
        assertEquals(ZhuyinStage.CANDIDATES, neutral.zhuyinStage)
        assertEquals(listOf("中"), neutral.candidates.map { it.text })
        assertEquals(EngineResult(true, "中"), neutral.handle(ImeEvent.Space))

        enterZhuyin()
        for (key in "5j/") e.handle(Key(key))
        assertEquals(EngineResult(true, null), e.handle(ImeEvent.Enter))
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
        enterZhuyin()
        e.handle(Key('5'))
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Escape))
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
        enterZhuyin()
        e.handle(Key('5'))
        e.reset()
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
        assertEquals("", e.zhuyinText)
    }

    @Test
    fun `聲調候選退回組音保留完整讀音`() {
        enterZhuyin()
        for (key in "5j/4") e.handle(Key(key))
        assertEquals(ZhuyinStage.CANDIDATES, e.zhuyinStage)
        e.handle(ImeEvent.Backspace)
        assertEquals(ZhuyinStage.COMPOSING, e.zhuyinStage)
        assertEquals("ㄓㄨㄥˋ", e.zhuyinText)
        assertEquals(EngineResult.CONSUMED, e.handle(Key('4')))
        assertEquals(ZhuyinStage.CANDIDATES, e.zhuyinStage)
    }

    @Test
    fun `空注音空白不送空白字元且注音候選按Enter清除不選字`() {
        enterZhuyin()
        assertEquals(EngineResult.CONSUMED, e.handle(ImeEvent.Space))
        assertEquals(ZhuyinStage.COMPOSING, e.zhuyinStage)
        assertTrue(e.candidates.isEmpty())
        assertEquals(EngineResult.CONSUMED, e.handle(Key('!')))
        assertTrue(e.failed)
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)

        enterZhuyin()
        for (key in "5j/") e.handle(Key(key))
        e.handle(ImeEvent.Space)
        assertEquals(ZhuyinStage.CANDIDATES, e.zhuyinStage)
        assertEquals(EngineResult(true, null), e.handle(ImeEvent.Enter))
        assertEquals(ZhuyinStage.INACTIVE, e.zhuyinStage)
        assertFalse(e.failed)
    }

    @Test
    fun `滿長讀音仍可替換同類符號與聲調`() {
        val toneReplacement = LiuEngine(
            Fixtures.traditional,
            Readings.parse(sequenceOf("中\tㄓㄨㄥˇ")),
        )
        enterZhuyin(toneReplacement)
        for (key in "5j/4") toneReplacement.handle(Key(key))
        assertEquals(ZhuyinStage.COMPOSING, toneReplacement.zhuyinStage)
        toneReplacement.handle(Key('3'))
        assertEquals(ZhuyinStage.CANDIDATES, toneReplacement.zhuyinStage)
        assertEquals(listOf("中"), toneReplacement.candidates.map { it.text })

        val symbolReplacement = LiuEngine(
            Fixtures.traditional,
            Readings.parse(sequenceOf("中\tㄓㄩㄥˇ")),
        )
        enterZhuyin(symbolReplacement)
        for (key in "5j/3") symbolReplacement.handle(Key(key))
        assertEquals(ZhuyinStage.COMPOSING, symbolReplacement.zhuyinStage)
        symbolReplacement.handle(Key('m'))
        assertEquals(ZhuyinStage.CANDIDATES, symbolReplacement.zhuyinStage)
        assertEquals("ㄓㄩㄥˇ", symbolReplacement.zhuyinText)
    }

    @Test
    fun `一般上屏不提供字碼`() {
        type("ba")
        e.handle(ImeEvent.Space)
        assertNull(e.codeHint)
    }

    private fun withUserPhrases(): LiuEngine {
        val phrases = listOf(UserPhrase("liukai", "嘸蝦米輸入法"), UserPhrase("a1", "甲一"), UserPhrase("ba", "巴"))
        val entries = Fixtures.importResult.bundle.section(SectionKind.TRADITIONAL)!!.entries
        return LiuEngine(CompiledTable.build(UserPhrases.merge(entries, phrases)), Fixtures.readings)
    }

    @Test
    fun `加字加詞：自訂拆碼可比字表最長碼長，同碼時排在字表候選前面`() {
        val m = withUserPhrases()
        assertEquals(EngineResult(true, "嘸蝦米輸入法"), m.typeAndSpace("liukai"))
        "ba".forEach { m.handle(Key(it)) }
        assertEquals(listOf("巴", "日", "月"), m.candidates.map { it.text })
    }

    @Test
    fun `加字加詞：拆碼含數字時數字接續字碼，否則仍是選字；沒有組字時數字交給 App`() {
        val m = withUserPhrases()
        assertEquals(EngineResult(true, "甲一"), m.typeAndSpace("a1"))
        m.handle(Key('a'))
        assertEquals(EngineResult(true, "丙"), m.handle(Key('2')))
        assertEquals(EngineResult.PASS, m.handle(Key('1')))
        assertFalse(m.isComposing)
    }

    @Test
    fun `智慧鍵盤：組字中可接的下一碼，加上可選字的 VRSF`() {
        assertNull(e.nextKeys)
        type("b")
        // b 之後只有 ba；b 只有一個候選，VRSF 沒有可選的字
        assertEquals(setOf('a'), e.nextKeys)
        e.handle(ImeEvent.Escape)
        type("ba")
        // ba 是完整字碼且有 2 個候選：v 可選第 2 個
        assertEquals(setOf('v'), e.nextKeys)
        e.handle(ImeEvent.Escape)
        type("c")
        assertEquals(setOf('v', 'r'), e.nextKeys)
    }

    @Test
    fun `智慧鍵盤：萬用字元與同音字清單時不限制；同音鍵前置查詢照字碼計算`() {
        type("a*")
        assertNull(e.nextKeys)
        e.handle(ImeEvent.Escape)
        type("q`")
        assertNull(e.nextKeys)
        e.handle(ImeEvent.Escape)
        e.handle(ImeEvent.HomophoneKey)
        assertEquals(Fixtures.traditional.nextChars(""), e.nextKeys)
    }
}
