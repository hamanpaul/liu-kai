package com.hamanpaul.liukai.core.ime

import com.hamanpaul.liukai.core.engine.*

/**
 * 輸入法的平台無關控制層：接收實體鍵、軟鍵盤、候選列與游標事件，
 * 回傳要對 App 執行的 InputConnection 操作。Android 服務只負責轉送事件與執行操作。
 */
class ImeController(val engine: LiuEngine) {
    var tableLoaded = false
    /** 有輸入連線可寫入。輸入欄剛解除綁定時沒有，但已在途中的按鍵與點擊仍會送達：不組字、不送出任何東西。 */
    var connected = true
    private var passwordField = false
    private val tracker = CompositionTracker()
    private val shift = ShiftTapDetector()
    /** keyDown 被消耗的鍵，其 keyUp 也要攔下，避免 App 收到不成對的事件。 */
    private val consumedKeys = HashSet<Int>()
    /** keyDown 經 InputConnection 轉送的鍵，其 keyUp 也要轉送。 */
    private val forwardedKeys = HashSet<Int>()
    /** 完成注音讀音的實體按鍵，在 keyUp 前不可把硬體 repeat 解讀成候選選字。 */
    private val zhuyinCompletionKeys = HashSet<Int>()

    val imeActive: Boolean get() = tableLoaded && !passwordField && connected

    /** 目前正在組字，需要顯示候選列。 */
    val needsCandidates: Boolean get() = engine.isComposing

    fun startInput(inputType: Int) {
        finishInput()
        consumedKeys.clear()
        forwardedKeys.clear()
        passwordField = EditorPolicy.isPassword(inputType)
    }

    fun finishInput() {
        engine.reset()
        tracker.reset()
        zhuyinCompletionKeys.clear()
    }

    fun keyDown(
        keyCode: Int, repeatCount: Int, unicodeChar: Int, ctrl: Boolean, alt: Boolean, meta: Boolean,
    ): ImeOutcome {
        shift.onKeyDown(keyCode, repeatCount)
        if (ShiftTapDetector.isShift(keyCode)) return PASS
        // 失去輸入連線前就攔下、還按著的鍵攔到放開
        if (!imeActive) return if (keyCode in consumedKeys) consume(keyCode, emptyList()) else PASS
        if (repeatCount > 0 && keyCode in zhuyinCompletionKeys) return consume(keyCode, emptyList())
        val action = HardwareKeys.translate(keyCode, unicodeChar, ctrl, alt, meta)
        if (action !is KeyAction.Engine) return PASS
        val beforeStage = engine.zhuyinStage
        val result = engine.handle(action.event)
        if (beforeStage == ZhuyinStage.COMPOSING && engine.zhuyinStage == ZhuyinStage.CANDIDATES) {
            zhuyinCompletionKeys += keyCode
        }
        val ops = tracker.sync(result, engine)
        if (result.consumed) return consume(keyCode, ops)
        // 控制鍵（Enter、Backspace 等）App 需要按鍵語意：經 InputConnection 轉送按鍵事件
        val text = textOf(action.event) ?: return consume(keyCode, ops + IcOp.ForwardKey, forwardedKeys)
        // 放行的可見字元直接上屏：轉送的按鍵事件會排在 App 輸入佇列中尚未處理完的按鍵之後，
        // 之後的組字／上屏卻直接執行而先到，造成亂序；上屏與它們同走 InputConnection 的文字通道。
        return consume(keyCode, ops + IcOp.Commit(text))
    }

    /** 攔下這次 keyDown 並記在 [keys]，讓 keyUp 比照處理。 */
    private fun consume(keyCode: Int, ops: List<IcOp>, keys: MutableSet<Int> = consumedKeys): ImeOutcome {
        keys += keyCode
        return ImeOutcome(true, ops)
    }

    /** 可見字元鍵的文字；其他鍵為 null。 */
    private fun textOf(event: EngineEvent): String? = when (event) {
        is ImeEvent.Key -> event.char.toString()
        ImeEvent.Space -> " "
        else -> null
    }

    fun keyUp(keyCode: Int): ImeOutcome {
        zhuyinCompletionKeys -= keyCode
        return when {
            shift.onKeyUp(keyCode) && imeActive -> ImeOutcome(false, dispatch(EngineEvent.ToggleEnglish))
            consumedKeys.remove(keyCode) -> ImeOutcome(true, emptyList())
            // 沒有輸入連線可轉送時由系統送達，App 才收得到成對的 keyUp
            forwardedKeys.remove(keyCode) && connected -> ImeOutcome(true, listOf(IcOp.ForwardKey))
            else -> PASS
        }
    }

    fun softKey(key: SoftKey, imeOptions: Int, inputType: Int): List<IcOp> {
        val event = key.event
        if (event is ImeEvent && !imeActive) {
            return if (connected) passThrough(key, imeOptions, inputType) else emptyList()
        }
        val result = engine.handle(event)
        val ops = tracker.sync(result, engine)
        return if (result.consumed) ops else ops + passThrough(key, imeOptions, inputType)
    }

    /** 切換語言模式（長按「同音」的選單）：清除欄位內的組字。 */
    fun selectLanguage(lang: Language): List<IcOp> {
        engine.selectLanguage(lang)
        return tracker.sync(EngineResult.CONSUMED, engine)
    }

    fun tapCandidate(index: Int): List<IcOp> = dispatch(ImeEvent.Select(index))

    private fun dispatch(event: EngineEvent): List<IcOp> = tracker.sync(engine.handle(event), engine)

    fun selectionMoved(newSelStart: Int, newSelEnd: Int, candidatesStart: Int, candidatesEnd: Int): List<IcOp> {
        if (!tracker.selectionMoved(newSelStart, newSelEnd, candidatesStart, candidatesEnd)) return emptyList()
        engine.reset()
        return listOf(IcOp.FinishComposing)
    }

    /** 軟鍵盤沒有對應的 App 端 KeyEvent，未被引擎消耗的鍵由此直接送出；同音鍵沒有要送出的內容。 */
    private fun passThrough(key: SoftKey, imeOptions: Int, inputType: Int): List<IcOp> {
        val op = when (key) {
            is SoftKey.Text, SoftKey.Space -> IcOp.Commit(textOf(key.event)!!)
            SoftKey.Backspace -> IcOp.SendKey(HardwareKeys.KEYCODE_DEL)
            SoftKey.Enter -> when (val enter = EditorPolicy.enterAction(imeOptions, inputType)) {
                is EnterAction.EditorAction -> IcOp.EditorAction(enter.actionId)
                EnterAction.NewLine -> IcOp.SendKey(HardwareKeys.KEYCODE_ENTER)
            }
            else -> return emptyList()
        }
        return listOf(op)
    }
}

private val PASS = ImeOutcome(false, emptyList())
