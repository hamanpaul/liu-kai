package com.hamanpaul.liukai.core.ime

import com.hamanpaul.liukai.core.Fixtures
import com.hamanpaul.liukai.core.engine.InputMode
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.LiuEngine
import com.hamanpaul.liukai.core.reading.Readings
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class ImeControllerTest {
    private val keyA = 29
    private val keyB = 30
    private val keyJ = 38
    private val space = 62
    private val shiftLeft = 59
    private val del = 67
    private val enter = 66
    private val classText = 0x1
    private val textPassword = 0x80
    private val multiLine = 0x20000
    private val actionSearch = 3

    private val c = ImeController(Fixtures.engine()).apply {
        tableLoaded = true
        startInput(classText)
    }

    private fun down(keyCode: Int, ch: Char = 0.toChar(), ctrl: Boolean = false, repeat: Int = 0) =
        c.keyDown(keyCode, repeat, ch.code, ctrl, alt = false, meta = false)

    private fun enterZhuyin() {
        c.softKey(SoftKey.Homophone, 0, classText)
        c.softKey(SoftKey.Zhuyin, 0, classText)
    }

    @Test
    fun `服務端讀取結果欄位：consumed、ops 與各操作的內容`() {
        assertTrue(c.tableLoaded)
        val typed = down(keyB, 'b')
        assertTrue(typed.consumed)
        assertEquals("B", (typed.ops.single() as IcOp.SetComposing).text)
        assertEquals("木", (down(space, ' ').ops.single() as IcOp.Commit).text)
        assertEquals(del, (c.softKey(SoftKey.Backspace, 0, classText).single() as IcOp.SendKey).keyCode)
        assertEquals(actionSearch, (c.softKey(SoftKey.Enter, actionSearch, classText).single() as IcOp.EditorAction).actionId)
    }

    @Test
    fun `實體鍵盤打字：組字、空白上屏，並攔下對應的 keyUp`() {
        assertEquals(ImeOutcome(true, listOf(IcOp.SetComposing("B"))), down(keyB, 'b'))
        assertTrue(c.needsCandidates)
        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(keyB))
        assertEquals(ImeOutcome(true, listOf(IcOp.Commit("木"))), down(space, ' '))
        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(space))
        assertFalse(c.needsCandidates)
    }

    @Test
    fun `引擎放行的可見字元直接上屏（與組字、上屏同走有序的文字通道），keyUp 攔下`() {
        assertEquals(ImeOutcome(true, listOf(IcOp.Commit(" "))), down(space, ' '))
        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(space))
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(space))
        assertEquals(ImeOutcome(true, listOf(IcOp.Commit("1"))), down(8, '1'))
        down(shiftLeft)
        c.keyUp(shiftLeft)
        assertEquals(InputMode.ENGLISH, c.engine.mode)
        assertEquals(ImeOutcome(true, listOf(IcOp.Commit("a"))), down(keyA, 'a'))
    }

    @Test
    fun `引擎放行的控制鍵（Enter、Backspace 等）經 InputConnection 轉送按鍵事件，keyUp 也轉送一次`() {
        assertEquals(ImeOutcome(true, listOf(IcOp.ForwardKey)), down(enter, '\n'))
        assertEquals(ImeOutcome(true, listOf(IcOp.ForwardKey)), c.keyUp(enter))
        assertEquals(ImeOutcome(true, listOf(IcOp.ForwardKey)), down(del))
        assertEquals(ImeOutcome(true, listOf(IcOp.ForwardKey)), c.keyUp(del))
    }

    @Test
    fun `修飾鍵組合與無字元的鍵直接交給系統`() {
        assertEquals(ImeOutcome(false, emptyList()), down(keyA, 'a', ctrl = true))
        assertEquals(ImeOutcome(false, emptyList()), down(19))
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(19))
    }

    @Test
    fun `組字中按標點：組字失敗，移除組字且不放行按鍵`() {
        down(keyB, 'b')
        assertEquals(ImeOutcome(true, listOf(IcOp.ClearComposing)), down(8, '!'))
        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(8))
        assertTrue(c.engine.failed)
    }

    @Test
    fun `一般組字按 En 只提交一次小寫字根，接著直接輸入英文`() {
        c.softKey(SoftKey.Text('a'), 0, classText)
        assertEquals(listOf(IcOp.SetComposing("AB")), c.softKey(SoftKey.Text('b'), 0, classText))
        assertEquals(listOf(IcOp.Commit("ab")), c.softKey(SoftKey.ToggleEnglish, 0, classText))
        assertFalse(c.needsCandidates)
        assertEquals(listOf(IcOp.Commit("c")), c.softKey(SoftKey.Text('c'), 0, classText))
        assertEquals(emptyList(), c.softKey(SoftKey.ToggleEnglish, 0, classText))
        assertEquals(InputMode.CHINESE, c.engine.mode)
    }

    @Test
    fun `一般組字單按實體 Shift 在放開時提交字根並放行 Shift`() {
        down(keyA, 'a')
        c.keyUp(keyA)
        down(keyB, 'b')
        c.keyUp(keyB)
        assertEquals(ImeOutcome(false, emptyList()), down(shiftLeft))
        assertEquals(ImeOutcome(false, listOf(IcOp.Commit("ab"))), c.keyUp(shiftLeft))
        assertFalse(c.needsCandidates)
        assertEquals(InputMode.ENGLISH, c.engine.mode)
    }

    @Test
    fun `標點頁與常用標點暫切英文時仍取消一般組字`() {
        c.softKey(SoftKey.Text('a'), 0, classText)
        c.softKey(SoftKey.Text('b'), 0, classText)
        assertEquals(listOf(IcOp.ClearComposing), c.softKey(SoftKey.EnterSymbols, 0, classText))
        assertEquals(InputMode.ENGLISH, c.engine.mode)
        assertEquals(listOf(IcOp.Commit("@")), c.softKey(SoftKey.Text('@'), 0, classText))
        assertEquals(emptyList(), c.softKey(SoftKey.ToggleEnglish, 0, classText))
        assertEquals(InputMode.CHINESE, c.engine.mode)
    }

    @Test
    fun `切英文時取消同音、注音與萬用字元查詢`() {
        fun cancelQuery() {
            assertTrue(c.needsCandidates)
            assertEquals(listOf(IcOp.ClearComposing), c.softKey(SoftKey.ToggleEnglish, 0, classText))
            assertFalse(c.needsCandidates)
            c.softKey(SoftKey.ToggleEnglish, 0, classText)
        }
        c.softKey(SoftKey.Homophone, 0, classText)
        c.softKey(SoftKey.Text('q'), 0, classText)
        cancelQuery()
        c.softKey(SoftKey.Text('q'), 0, classText)
        c.softKey(SoftKey.Text('`'), 0, classText)
        cancelQuery()
        enterZhuyin()
        c.softKey(SoftKey.Text('5'), 0, classText)
        cancelQuery()
        c.softKey(SoftKey.Text('q'), 0, classText)
        c.softKey(SoftKey.Text('*'), 0, classText)
        cancelQuery()
    }

    @Test
    fun `單按 Shift 切換中英；Shift 本身一律放行給系統`() {
        assertEquals(ImeOutcome(false, emptyList()), down(shiftLeft))
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(shiftLeft))
        assertEquals(InputMode.ENGLISH, c.engine.mode)
        down(shiftLeft)
        down(keyA, 'A')
        c.keyUp(shiftLeft)
        assertEquals(InputMode.ENGLISH, c.engine.mode)
    }

    @Test
    fun `Ctrl+J 與其他修飾鍵組合一樣交給 App（沒有日文模式）`() {
        assertEquals(ImeOutcome(false, emptyList()), down(keyJ, 'j', ctrl = true))
        assertEquals(InputMode.CHINESE, c.engine.mode)
    }

    @Test
    fun `密碼欄與未匯入字表時輸入法不介入，Shift 單按也不切換`() {
        c.startInput(classText or textPassword)
        assertFalse(c.imeActive)
        assertEquals(ImeOutcome(false, emptyList()), down(keyB, 'b'))
        down(shiftLeft)
        c.keyUp(shiftLeft)
        assertEquals(InputMode.CHINESE, c.engine.mode)
        val noTable = ImeController(LiuEngine(null)).apply { startInput(classText) }
        assertFalse(noTable.imeActive)
    }

    @Test
    fun `沒有輸入連線時不組字也不送出任何東西，實體鍵交給系統，模式仍可切換`() {
        c.connected = false
        assertFalse(c.imeActive)
        assertEquals(ImeOutcome(false, emptyList()), down(keyB, 'b'))
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(keyB))
        for (key in listOf(SoftKey.Text('b'), SoftKey.Space, SoftKey.Backspace, SoftKey.Enter, SoftKey.Homophone)) {
            assertEquals(emptyList(), c.softKey(key, 0, classText))
        }
        assertEquals(emptyList(), c.tapCandidate(0))
        assertFalse(c.needsCandidates)
        // 符號層進出靠中英切換鍵，漏掉一次畫面與引擎就會不一致
        assertEquals(emptyList(), c.softKey(SoftKey.ToggleEnglish, 0, classText))
        assertEquals(InputMode.ENGLISH, c.engine.mode)
        assertEquals(emptyList(), c.softKey(SoftKey.ToggleEnglish, 0, classText))
        assertEquals(InputMode.CHINESE, c.engine.mode)
        c.connected = true
        assertEquals(ImeOutcome(true, listOf(IcOp.SetComposing("B"))), down(keyB, 'b'))
    }

    @Test
    fun `按住時失去輸入連線：攔下的鍵攔到放開，轉送的鍵改由系統送達`() {
        down(enter, '\n')
        down(keyB, 'b')
        c.connected = false
        c.finishInput()
        assertEquals(ImeOutcome(true, emptyList()), down(keyB, 'b', repeat = 1))
        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(keyB))
        assertEquals(ImeOutcome(false, emptyList()), down(keyB, 'b'))
        assertEquals(ImeOutcome(false, emptyList()), down(enter, '\n', repeat = 1))
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(enter))
        c.connected = true
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(enter))
    }

    @Test
    fun `沒有輸入連線時單按 Shift 不切換，期間按過的鍵也算配合 Shift`() {
        c.connected = false
        down(shiftLeft)
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(shiftLeft))
        c.connected = true
        down(shiftLeft)
        c.connected = false
        down(keyA, 'A')
        c.connected = true
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(shiftLeft))
        assertEquals(InputMode.CHINESE, c.engine.mode)
    }

    @Test
    fun `軟鍵盤：字元鍵組字、點選候選上屏、反引號查同音`() {
        assertEquals(listOf(IcOp.SetComposing("C")), c.softKey(SoftKey.Text('c'), 0, classText))
        assertEquals(listOf(IcOp.Commit("火")), c.tapCandidate(1))
        c.softKey(SoftKey.Text('q'), 0, classText)
        assertEquals(listOf(IcOp.SetComposing("Q")), c.softKey(SoftKey.Text('`'), 0, classText))
        assertEquals("中", c.engine.homophoneOf)
    }

    @Test
    fun `軟鍵盤同音鍵：前置查詢的組字帶「'」，選字後欄位組字清空並列出同音字`() {
        assertEquals(listOf(IcOp.SetComposing("'")), c.softKey(SoftKey.Homophone, 0, classText))
        assertEquals(listOf(IcOp.SetComposing("'Q")), c.softKey(SoftKey.Text('q'), 0, classText))
        assertEquals(listOf(IcOp.SetComposing("")), c.softKey(SoftKey.Space, 0, classText))
        assertEquals("中", c.engine.homophoneOf)
        assertEquals(listOf(IcOp.Commit("鐘")), c.tapCandidate(1))
    }

    @Test
    fun `英文模式與輸入法不介入時同音鍵不送出任何東西`() {
        c.softKey(SoftKey.ToggleEnglish, 0, classText)
        assertEquals(emptyList(), c.softKey(SoftKey.Homophone, 0, classText))
        c.startInput(classText or textPassword)
        assertEquals(emptyList(), c.softKey(SoftKey.Homophone, 0, classText or textPassword))
    }

    @Test
    fun `軟鍵盤：引擎不處理的鍵直接送出`() {
        assertEquals(listOf(IcOp.Commit(" ")), c.softKey(SoftKey.Space, 0, classText))
        assertEquals(listOf(IcOp.SendKey(del)), c.softKey(SoftKey.Backspace, 0, classText))
        assertEquals(listOf(IcOp.Commit("!")), c.softKey(SoftKey.Text('!'), 0, classText))
        assertEquals(listOf(IcOp.SendKey(enter)), c.softKey(SoftKey.Enter, 0, classText or multiLine))
        assertEquals(listOf(IcOp.EditorAction(actionSearch)), c.softKey(SoftKey.Enter, actionSearch, classText))
    }

    @Test
    fun `軟鍵盤：組字中按非字根鍵為組字失敗；空碼按空白出空白`() {
        c.softKey(SoftKey.Text('b'), 0, classText)
        assertEquals(listOf(IcOp.ClearComposing), c.softKey(SoftKey.Text('!'), 0, classText))
        c.softKey(SoftKey.Text('x'), 0, classText)
        assertEquals(listOf(IcOp.Commit(" ")), c.softKey(SoftKey.Space, 0, classText))
    }

    @Test
    fun `軟鍵盤：切換鍵與輸入法不介入時的放行`() {
        assertEquals(emptyList(), c.softKey(SoftKey.ToggleEnglish, 0, classText))
        assertEquals(InputMode.ENGLISH, c.engine.mode)
        c.softKey(SoftKey.ToggleEnglish, 0, classText)
        assertEquals(InputMode.CHINESE, c.engine.mode)
        c.startInput(classText or textPassword)
        assertEquals(listOf(IcOp.Commit("b")), c.softKey(SoftKey.Text('b'), 0, classText or textPassword))
        assertEquals(emptyList(), c.softKey(SoftKey.Homophone, 0, classText or textPassword))
        assertEquals(emptyList(), c.softKey(SoftKey.Zhuyin, 0, classText or textPassword))
    }

    @Test
    fun `游標移出組字區時結束組字並重置引擎`() {
        down(keyB, 'b')
        assertEquals(emptyList(), c.selectionMoved(1, 1, 0, 1))
        assertEquals(listOf(IcOp.FinishComposing), c.selectionMoved(0, 0, 0, 1))
        assertEquals("", c.engine.composing)
    }

    @Test
    fun `startInput 與 finishInput 清除狀態`() {
        down(keyB, 'b')
        c.finishInput()
        assertEquals("", c.engine.composing)
        assertEquals(emptyList(), c.selectionMoved(0, 0, 0, 1))
        down(keyB, 'b')
        down(space, ' ')
        c.startInput(classText)
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(keyB))
        assertEquals(ImeOutcome(false, emptyList()), c.keyUp(space))
    }

    @Test
    fun `切英文只送出中文模式的一般字根，日文組字仍取消`() {
        c.engine.setTables(Fixtures.traditional, Fixtures.readings, Fixtures.languageTables)
        for (language in Language.entries) {
            c.selectLanguage(language)
            assertEquals(language, c.engine.language)
            c.softKey(SoftKey.Text('a'), 0, classText)
            assertEquals("a", c.engine.composing)
            val expected = if (language == Language.JAPANESE) IcOp.ClearComposing else IcOp.Commit("a")
            assertEquals(listOf(expected), c.softKey(SoftKey.ToggleEnglish, 0, classText))
            assertEquals(InputMode.ENGLISH, c.engine.mode)
            assertEquals("", c.engine.composing)
            c.softKey(SoftKey.ToggleEnglish, 0, classText)
        }
    }

    @Test
    fun `切換語言模式時清除欄位內的組字`() {
        c.engine.setTables(Fixtures.traditional, Fixtures.readings, Fixtures.languageTables)
        c.softKey(SoftKey.Text('b'), 0, classText)
        assertEquals(listOf(IcOp.ClearComposing), c.selectLanguage(Language.SIMPLIFIED))
        assertEquals(Language.SIMPLIFIED, c.engine.language)
        assertEquals(emptyList(), c.selectLanguage(Language.JAPANESE))
        assertEquals(Language.JAPANESE, c.engine.language)
    }

    @Test
    fun `硬體注音按鍵直查讀音候選`() {
        enterZhuyin()

        // Daqian physical keys: 5=ㄓ, j=ㄨ, /=ㄥ, 4=ˋ.
        down(12, '5')
        down(keyJ, 'j')
        down(76, '/')
        down(11, '4')

        assertTrue(c.engine.candidates.isNotEmpty())
        assertEquals(null, c.engine.homophoneOf)
        assertTrue(c.engine.candidates.any { it.text == "仲" })
    }

    @Test
    fun `注音組音中一般硬體按鍵仍接收 repeat`() {
        enterZhuyin()

        assertTrue(down(12, '5').consumed)
        assertTrue(down(12, '5', repeat = 1).consumed)
        assertEquals("ㄓ", c.engine.zhuyinText)
    }

    @Test
    fun `硬體注音聲調確認鍵長按不會再選候選`() {
        enterZhuyin()
        down(12, '5')
        down(keyJ, 'j')
        down(76, '/')

        val confirm = down(11, '4')
        assertTrue(confirm.consumed)
        val candidates = c.engine.candidates
        assertTrue(candidates.isNotEmpty())
        assertEquals("仲", candidates.first().text)

        assertEquals(ImeOutcome(true, emptyList()), down(11, '4', repeat = 1))
        assertEquals(candidates, c.engine.candidates)
        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(11))
        assertTrue(down(7, '0').ops.any { it is IcOp.Commit })
        assertTrue(c.engine.codeHint != null)
    }

    @Test
    fun `硬體一聲空白確認的 repeat 不會選字，放開後仍可選字`() {
        enterZhuyin()
        down(12, '5')
        down(keyJ, 'j')
        down(76, '/')

        assertTrue(down(space, ' ').consumed)
        val candidates = c.engine.candidates
        assertTrue(candidates.isNotEmpty())
        assertTrue(candidates.any { it.text == "中" })
        assertEquals(ImeOutcome(true, emptyList()), down(space, ' ', repeat = 1))
        assertEquals(candidates, c.engine.candidates)

        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(space))
        val select = down(7, '0')
        assertTrue(select.ops.any { it is IcOp.Commit })
        assertTrue(c.engine.codeHint != null)
    }

    @Test
    fun `硬體輕聲空白確認的 repeat 不會選字`() {
        c.engine.setTables(
            Fixtures.traditional,
            Readings.parse(sequenceOf("中\t˙ㄓㄨㄥ")),
        )
        enterZhuyin()
        down(14, '7')
        down(12, '5')
        down(keyJ, 'j')
        down(76, '/')

        assertTrue(down(space, ' ').consumed)
        val candidates = c.engine.candidates
        assertTrue(candidates.isNotEmpty())
        assertEquals(ImeOutcome(true, emptyList()), down(space, ' ', repeat = 1))
        assertEquals(candidates, c.engine.candidates)

        assertEquals(ImeOutcome(true, emptyList()), c.keyUp(space))
        assertTrue(down(7, '0').ops.any { it is IcOp.Commit })
    }
}
