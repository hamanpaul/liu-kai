package com.hamanpaul.liukai.ime

import android.annotation.SuppressLint
import android.content.Context
import android.content.res.ColorStateList
import android.content.res.Configuration
import android.graphics.*
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.graphics.drawable.StateListDrawable
import android.media.AudioManager
import android.os.*
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.text.style.RelativeSizeSpan
import android.view.*
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.accessibility.AccessibilityNodeInfo
import android.view.inputmethod.EditorInfo
import android.widget.*
import com.hamanpaul.liukai.R
import com.hamanpaul.liukai.core.doctor.DoctorCallbackSource
import com.hamanpaul.liukai.core.engine.*
import com.hamanpaul.liukai.core.ime.EnterAction
import com.hamanpaul.liukai.core.ime.SoftKey
import com.hamanpaul.liukai.core.reading.ZhuyinKeyboard
import com.hamanpaul.liukai.data.KeyboardSettings
import com.hamanpaul.liukai.data.KeyboardTheme
import com.hamanpaul.liukai.data.VoiceMode
import com.hamanpaul.liukai.doctor.*
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.*
import org.json.JSONObject
import kotlin.math.abs

interface ImeActions {
    fun onSoftKey(key: SoftKey)
    fun onCandidateTap(index: Int)
    fun onOpenSettings()
    /** 麥克風鍵、長按「,」／麥克風鍵選單的 🎤、候選列的麥克風：切換到系統的語音輸入。 */
    fun onVoice()
    /** 閒置時候選列的常用標點（選用設定）：直接上屏。 */
    fun onPunctuation(text: String)
    /** 中文模式左右滑動空白鍵切換的語言模式。 */
    fun onLanguage(language: Language)
    /** 退出鍵盤鍵：收起輸入法。 */
    fun onHide()
}

/** 畫面需要的引擎狀態快照。 */
data class UiState(
    val mode: InputMode,
    val composing: String,
    val candidates: List<Candidate>,
    val pageStart: Int,
    val homophoneOf: String?,
    val tableLoaded: Boolean,
    /** 組字失敗：整個輸入畫面加紅框，直到下一次按鍵。 */
    val failed: Boolean,
    /** 目前的語言模式與可切換的語言模式（左右滑動空白鍵依序切換）。 */
    val language: Language,
    val languages: List<Language>,
    /** 同音查碼：從同音字清單上屏的字與字碼，顯示到下一次按鍵。 */
    val codeHint: CodeHint?,
    /** 智慧鍵盤：組字中可接的下一碼（null 為不限制）。 */
    val nextKeys: Set<Char>?,
    /** 輸入欄有文字（含組字）：中文模式空白鍵的 ⎵ 改為底線（與官方相同）。 */
    val fieldHasText: Boolean,
    /** 單次注音同音查詢目前所在階段。 */
    val zhuyinStage: ZhuyinStage,
    /** 目前組成的注音讀音（只在注音入口期間顯示）。 */
    val zhuyinText: String,
    /** 此欄位目前允許輸入法介入（密碼欄為 false）。 */
    val imeActive: Boolean,
    /** 引擎目前是否有任何組字或查詢，包含同音前置入口。 */
    val engineIsComposing: Boolean,
)

/**
 * 輸入畫面：上方候選列、下方螢幕鍵盤。偵測到實體鍵盤時只顯示候選列。
 *
 * 螢幕鍵盤照使用者手機上的官方非 PRO「嘸蝦米輸入法」2.6.8：
 * - 中文模式字母層：鍵帽大寫（Q–P 附數字提示、長按輸入數字）；同音 Z–M ⌫；En ?123 , 空白 .'[] ↵。
 *   空白鍵標示「◂ 嘸 ▸」，左右滑動依序切換 嘸／无／台／日；輸入欄有文字時 ⎵ 改為橘色底線。
 *   長按「,」彈出 ⚙ 🎤；長按「.'[]」彈出常用標點。
 * - 英文模式字母層：鍵帽小寫；⇧ z–m ⌫；中 ?123 🎤 空白 . Enter（Enter 依欄位動作顯示 Next、Search…）；
 *   麥克風的位置依設定「語音輸入」（主鍵盤、符號鍵盤或關閉，不在的位置為「,」），長按彈出 ⚙ 🎤。
 * - ?123 層與 ALT 層：從中文模式一律暫時切到英文數符頁並清除未完成組字，回字母層恢復原模式；原英文維持英文。
 *   符號中的 *、反引號 ` 直接輸出；空白旁按鍵的長按彈出選單不變。
 * - 智慧鍵盤：組字中不能接的鍵留白（短按沒有反應），空白右側「.'[]」長按仍開常用標點；只開／關不動組字，
 *   從清單選標點則取消未完成組字、直接輸出並保持中文，其餘留白長按不開放。
 * 候選列照官方橫式畫面：橘色候選、預設字粗體、灰色分隔線；字碼顯示在輸入欄。官方直式畫面不顯示候選列是官方的
 * 問題，liu-kai 直式、橫式都顯示。候選與按鍵都是獨立的標準 View（含 contentDescription），確保點擊判定可靠、
 * 也可被 UiAutomator 定位。
 */
@SuppressLint("ViewConstructor", "ClickableViewAccessibility")
class ImeView internal constructor(
    context: Context,
    private val actions: ImeActions,
    private val doctor: AndroidDoctorController,
) : LinearLayout(context) {
    private val density = resources.displayMetrics.density
    private fun dp(v: Float) = (v * density).toInt()

    private enum class Layer { LETTERS, SYMBOLS, ALT, ZHUYIN }

    /** Shift：關、單次大寫（打一個字母後放開）、大寫鎖定。 */
    private enum class Shift { OFF, ONCE, LOCKED }

    /** 最近一次 render 的狀態（按鍵與候選列都依它畫）。 */
    private var state = UiState(
        InputMode.CHINESE, "", emptyList(), 0, null, true, false, Language.TRADITIONAL, emptyList(), null, null, false,
        ZhuyinStage.INACTIVE, "", false, false,
    )
    private var settings = KeyboardSettings()
    /** 目前主題的顏色與樣式（見 [Palettes]）。 */
    private var pal = Palettes.of(KeyboardTheme.GRAY, true)
    private var layer = Layer.LETTERS
    private var shift = Shift.OFF
    /** 單次大寫是自動大寫設的（游標處不再需要大寫時自動放開）。 */
    private var autoShifted = false
    private val shifted: Boolean get() = shift != Shift.OFF
    /** 在 ?123／ALT 層打過符號：接著按空白或 Enter 時自動返回字母層（設定「自動返回字元輸入模式」）。 */
    private var typedSymbol = false
    /** 從中文任意狀態進入 ?123 時暫時切到英文；離開符號層前清除並恢復中文。 */
    private var chineseBeforeSymbols = false
    private var enterLabel = "↵"

    private val clickAccessibility = object : AccessibilityDelegate() {
        override fun performAccessibilityAction(host: View, action: Int, args: Bundle?): Boolean {
            // 無障礙點擊沒有對應的觸控，不可沿用佇列中另一次放開的紀錄
            accessibilityClick = action == AccessibilityNodeInfo.ACTION_CLICK
            return try {
                super.performAccessibilityAction(host, action, args)
            } finally {
                accessibilityClick = false
            }
        }
    }
    private var accessibilityClick = false

    private val bar = LinearLayout(context)
    private val composingView = text("", 15f)
    private val candidateRow = object : LinearLayout(context) {
        override fun dispatchDraw(canvas: Canvas) = measureCandidateDraw { super.dispatchDraw(canvas) }
    }
    private val candidateScroll = HorizontalScrollView(context)
    private val contextKey = text("", 15f, bold = true)
    private val voiceKey = icon(R.drawable.liukai_ic_mic, pal.mic, ImageView.ScaleType.CENTER)
    private val doctorStatus = text("Doctor 關閉", 10f)
    private val keyboard = FrameLayout(context)
    private val rowsView = LinearLayout(context)
    /** 彈出鍵盤顯示時蓋住整個鍵盤區：點彈出區以外只收起彈出鍵盤。 */
    private val popupCatcher = View(context)
    private val popupPanel = LinearLayout(context)
    private val failureFrame = solid(Color.TRANSPARENT).apply { setStroke(dp(3f), FAILURE) }
    /** 按鍵放大預覽（按住時顯示在按鍵上方）。 */
    private val preview = PreviewDrawable()
    private var previewKey: String? = null

    /** 目前畫出的按鍵配置與排高（見 [rebuildKeyboard]）。 */
    private var builtRows = emptyList<List<KeyDef>>()
    private var builtHeight = 0
    private val keyViews = LinkedHashMap<String, FrameLayout>()
    private val popupViews = LinkedHashMap<String, View>()
    private val punctViews = LinkedHashMap<String, View>()
    private val candidateViews = ArrayList<TextView>()
    private var contextActionId: String? = null
    /** 有手指按在輸入畫面上（ACTION_DOWN 到 UP／CANCEL）；此時換配置延後，放開後才重建。 */
    private var touching = false
    private var rebuildPending = false
    private val repeatHandler = Handler(Looper.getMainLooper())

    /** 震動與音效的次數（診斷輸出，供端對端測試確認設定生效）。 */
    private var vibrations = 0
    private var sounds = 0
    /** 已處理完的觸控次數（每次放開手指）；測試點擊後等它增加，確認輸入法處理完才進行下一步。
     *  在主執行緒遞增、由 dump 的 binder 執行緒讀取。 */
    @Volatile private var touchesHandled = 0

    init {
        orientation = VERTICAL
        bar.gravity = Gravity.CENTER_VERTICAL
        composingView.gravity = Gravity.CENTER_VERTICAL
        composingView.setPadding(dp(10f), 0, 0, 0)
        composingView.contentDescription = "composing"
        bar.addView(composingView, WRAP_CONTENT, MATCH_PARENT)
        candidateRow.gravity = Gravity.CENTER_VERTICAL
        candidateScroll.isHorizontalScrollBarEnabled = false
        candidateScroll.contentDescription = "candidates"
        candidateScroll.addView(candidateRow, WRAP_CONTENT, MATCH_PARENT)
        bar.addView(candidateScroll, LayoutParams(0, MATCH_PARENT, 1f))
        trackClick(contextKey)
        bar.addView(contextKey, dp(54f), MATCH_PARENT)
        voiceKey.background = pressedBackground()
        bar.addView(voiceKey.onClick("key:voice") { actions.onVoice() }, dp(44f), MATCH_PARENT)
        doctorStatus.apply {
            gravity = Gravity.NO_GRAVITY
            isSingleLine = true
            contentDescription = "doctor_status"
            setOnClickListener {
                if (doctor.isOrdinaryInputField() && doctor.localReportDraft() != null) actions.onOpenSettings()
            }
        }
        bar.addView(doctorStatus, LayoutParams(WRAP_CONTENT, MATCH_PARENT).apply { marginEnd = dp(4f) })
        addView(bar, MATCH_PARENT, dp(42f))

        rowsView.orientation = VERTICAL
        rowsView.setPadding(0, dp(2.3f), 0, dp(0.8f))
        keyboard.addView(rowsView, MATCH_PARENT, WRAP_CONTENT)
        popupCatcher.visibility = GONE
        keyboard.addView(popupCatcher.onClick("popup_catcher", ::dismissPopup), MATCH_PARENT, 0)
        popupPanel.orientation = VERTICAL
        popupPanel.visibility = GONE
        popupPanel.elevation = dp(6f).toFloat()
        popupPanel.setPadding(dp(2f), dp(2f), dp(2f), 0)
        keyboard.addView(popupPanel, WRAP_CONTENT, WRAP_CONTENT)
        addView(keyboard, MATCH_PARENT, WRAP_CONTENT)
        applyPalette()
        // 輸入法視窗在手勢導覽下會延伸到導覽列底下：以導覽列高度補底部 padding，避免最下排按鍵被遮住。
        // 視窗剛附加時第一次 inset 通知的導覽列高度是 0（隨後才是實際值），若照單全收，視窗會以沒有
        // padding 的高度排版，直到下一次重新排版才長高、鍵盤跳動；因此取視窗尺寸推算的導覽列高度為下限。
        setPadding(0, 0, 0, navigationBarHeight(windowMetrics.windowInsets))
        setOnApplyWindowInsetsListener { v, insets ->
            val height = maxOf(navigationBarHeight(insets), navigationBarHeight(windowMetrics.windowInsets))
            v.setPadding(0, 0, 0, height)
            insets
        }
    }

    private val windowMetrics: WindowMetrics
        get() = context.getSystemService(WindowManager::class.java).currentWindowMetrics

    private fun navigationBarHeight(insets: WindowInsets) = insets.getInsets(WindowInsets.Type.navigationBars()).bottom

    // ---- 給服務呼叫的介面 ----

    /** 中文模式（有字表）：字母層用中文配置、鍵帽大寫。 */
    private val chinese: Boolean get() = state.tableLoaded && state.mode == InputMode.CHINESE

    /** 回到字母層、放開 Shift、收起彈出鍵盤（換到新的輸入欄時呼叫）。 */
    fun resetLayout() {
        releaseShift()
        dismissPopup()
        showLetters()
        rebuildKeyboard()
    }

    /** 套用鍵盤設定（輸入法每次顯示鍵盤時讀取）。 */
    fun applySettings(settings: KeyboardSettings) {
        this.settings = settings
        // 震動、音效次數從這次顯示鍵盤開始計算
        vibrations = 0
        sounds = 0
        pal = Palettes.of(settings.theme, settings.showKeys)
        applyPalette()
    }

    /** 套用主題色到整個輸入畫面並重建按鍵。 */
    private fun applyPalette() {
        setBackgroundColor(pal.bg)
        bar.setBackgroundColor(pal.bar)
        composingView.setTextColor(pal.hint)
        contextKey.setTextColor(pal.strip)
        contextKey.background = pressedBackground()
        voiceKey.setColorFilter(pal.mic)
        // 彈出時其餘按鍵變暗
        popupCatcher.setBackgroundColor(pal.popupDim)
        popupPanel.background = solid(pal.popupBg)
        rebuildKeyboard(force = true)
    }

    /**
     * 自動大寫（英文模式）：游標處需要大寫時設為單次大寫；不再需要時放開自動設的單次大寫。
     * 大寫鎖定與使用者手動設的 Shift 不受影響。
     */
    fun setAutoCaps(caps: Boolean) {
        val unchanged = if (caps) shifted else !autoShifted
        if (unchanged) return
        shift = if (caps) Shift.ONCE else Shift.OFF
        autoShifted = caps
        rebuildKeyboard()
    }

    /** Enter 鍵標籤依輸入欄的動作（Next、Search…）；會換行的欄位顯示 ↵。中文模式與官方相同一律顯示 ↵。 */
    fun setEnterAction(action: EnterAction) {
        enterLabel = when (action) {
            is EnterAction.EditorAction -> ACTION_LABELS.getOrDefault(action.actionId, "↵")
            EnterAction.NewLine -> "↵"
        }
        rebuildKeyboard()
    }

    fun setKeyboardVisible(visible: Boolean) {
        keyboard.visibility = if (visible) VISIBLE else GONE
        refreshBar()
    }

    fun render(state: UiState) {
        refreshDoctorStatus(doctor.status())
        foreground = if (state.failed) failureFrame else null
        val previous = this.state
        this.state = state
        val reading = state.zhuyinStage == ZhuyinStage.COMPOSING || state.zhuyinStage == ZhuyinStage.CANDIDATES
        val target = if (reading) Layer.ZHUYIN else if (layer == Layer.ZHUYIN) Layer.LETTERS else layer
        val layerChanged = target != layer
        val modeChanged = state.mode != previous.mode || state.tableLoaded != previous.tableLoaded
        if (layerChanged) typedSymbol = false
        // 中文模式與注音層沒有 Shift；切換時放開，避免回到英文時仍是大寫
        if (modeChanged || layerChanged && reading) releaseShift()
        layer = target
        // 字碼顯示在輸入欄（與官方相同），候選列左側只顯示同音查詢的字與同音查碼的結果
        composingView.text = when {
            reading -> state.zhuyinText
            state.homophoneOf != null -> "音:${state.homophoneOf}"
            state.codeHint != null -> hintText(state.codeHint)
            else -> ""
        }
        // 注音階段改變時同一格的標籤與選字鍵標籤也會變，收起輸入畫面再顯示時則由此恢復注音層
        if (layerChanged || modeChanged || state.zhuyinStage != previous.zhuyinStage ||
            state.nextKeys != previous.nextKeys || state.language != previous.language ||
            state.fieldHasText != previous.fieldHasText
        ) {
            rebuildKeyboard()
        } else {
            refreshBar()
        }
        candidateScroll.post { candidateScroll.scrollTo(0, 0) }
        queuePerformanceDraw()
    }

    /** 同音查碼的顯示文字，例如「忠 qa」（多個字碼以／分隔）。 */
    fun hintText(hint: CodeHint): String = "${hint.text} ${hint.codes.joinToString("／")}"

    // ---- 候選列 ----

    /** 字母層閒置時列出常用標點（設定「閒置時顯示常用標點」，官方 PRO）。 */
    private val showsPunctuation: Boolean
        get() = settings.idleStrip && state.candidates.isEmpty() && state.composing.isEmpty() && layer == Layer.LETTERS

    /**
     * 重建候選列：有候選時列出候選（每個候選後面一條分隔線）；設定「閒置時顯示常用標點」時，字母層閒置時列出
     * 常用標點，並在右端顯示麥克風。鍵盤收起時（實體鍵盤）另有同音／注音鍵。
     */
    private fun refreshBar() {
        candidateRow.removeAllViews()
        candidateViews.clear()
        punctViews.clear()
        voiceKey.visibility = if (settings.idleStrip) VISIBLE else GONE
        val action = when {
            keyboard.visibility == VISIBLE || !state.imeActive || state.mode != InputMode.CHINESE -> null
            state.zhuyinStage == ZhuyinStage.ENTRY -> ZHUYIN_ENTRY
            state.engineIsComposing -> null
            else -> HOMOPHONE
        }
        contextActionId = action?.id
        contextKey.visibility = if (action == null) GONE else VISIBLE
        contextKey.text = (action ?: HOMOPHONE).label
        contextKey.contentDescription = if (action == null) "" else "key:${action.id}"
        contextKey.setOnClickListener(if (action == null) null else clickListener { onKey(action) })
        state.candidates.forEachIndexed { index, cand ->
            candidateRow.addView(candidateView(index, cand).also(candidateViews::add))
            addSeparator(0.8f)
        }
        if (!showsPunctuation) return
        PUNCTUATION.forEachIndexed { i, p ->
            if (i > 0) addSeparator(1f)
            val view = text(p, 20f, pal.strip)
            view.minWidth = dp(38f)
            view.background = pressedBackground()
            punctViews["punct:$p"] = view
            candidateRow.addView(view.onClick("key:punct:$p") { actions.onPunctuation(p) })
        }
    }

    private fun addSeparator(width: Float) =
        candidateRow.addView(shape(solid(pal.separator)), dp(width), dp(20f))

    /** 候選（量測官方橫式畫面）：橘色 22sp、預設字（空白上屏的字）粗體、左右各 14.5dp。 */
    private fun candidateView(index: Int, cand: Candidate): TextView {
        val label = SpannableStringBuilder(cand.text)
        cand.annotation?.let { note ->
            label.append(" $note", RelativeSizeSpan(0.6f), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
            label.setSpan(ForegroundColorSpan(ACCENT), cand.text.length, label.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        val view = text(label, 22f, pal.strip, bold = index == state.pageStart)
        view.setPadding(dp(14.5f), 0, dp(14.5f), 0)
        view.background = pressedBackground()
        return view.onClick("cand:$index:${cand.text}") {
            TouchDiagnostics.candidateTap(index, view, candidateScroll)
            actions.onCandidateTap(index)
        }
    }

    // ---- 鍵盤：依按鍵表（companion object）建立與更新 ----

    /**
     * 依目前狀態更新鍵盤。按鍵配置不變（打字時智慧鍵盤、大小寫、空白鍵語言與底線的變化）時只就地更新各鍵的內容，
     * 不拆掉按鍵 View：拆掉正被按住的鍵會讓它收到 CANCEL 而漏字（快打時下一鍵常在前一鍵放開前就按下）。
     * 配置改變（切換鍵盤層、中英模式、設定）時重建；有手指按在鍵盤上時延到全部放開才重建。force 為強制重建（主題、設定）。
     */
    private fun rebuildKeyboard(force: Boolean = false) {
        val startedNs = TouchDiagnostics.beginRebuild(layer.name, force, touching, rebuildPending)
        val rows = rowsFor(layer)
        // 排高依設定的按鍵高度（直式、橫式各五段，量測官方）；按鍵格在排內上 5dp 下 1.6dp 內縮
        val rowHeight = dp(rowHeightDp())
        when {
            !force && rows == builtRows && rowHeight == builtHeight ->
                rows.forEach { row -> row.forEach { decorate(keyViews.getValue(it.id), it) } }
            touching -> rebuildPending = true
            else -> {
                rowsView.removeAllViews()
                keyViews.clear()
                rows.forEach { rowsView.addView(buildRow(it), MATCH_PARENT, rowHeight) }
                builtRows = rows
                builtHeight = rowHeight
            }
        }
        // 常用標點只在字母層顯示，切換鍵盤層或模式時跟著更新
        refreshBar()
        TouchDiagnostics.endRebuild(layer.name, startedNs, keyViews.size, rebuildPending)
    }

    private fun rowsFor(layer: Layer): List<List<KeyDef>> {
        // 「,」鍵：長按彈出 ⚙（設定），語音輸入沒有關閉時再加 🎤；英文模式設定的語音輸入位置在這一層時改為麥克風鍵
        val comma = if (settings.voice == VoiceMode.OFF) COMMA_NO_VOICE else COMMA
        val voiceHere = settings.voice == if (layer == Layer.LETTERS) VoiceMode.MAIN else VoiceMode.SYMBOLS
        val bottom = when {
            chinese -> bottomRow(comma, ROOT_PERIOD)
            else -> bottomRow(if (voiceHere) MIC else comma, PERIOD)
        }
        return when (layer) {
            Layer.LETTERS -> {
                val letters = if (!chinese) ENGLISH_LETTERS
                else if (state.zhuyinStage == ZhuyinStage.ENTRY) ZHUYIN_ENTRY_LETTERS else CHINESE_LETTERS
                // 設定「顯示退出鍵盤鍵」：最下排最左邊加退出鍵（與官方相同，其餘鍵依比例縮窄）
                letters + listOf(
                    if (!settings.doneKey) bottom
                    else listOf(HIDE) + bottom.map { it.copy(weight = DONE_ROW_WEIGHTS.getValue(it.id)) },
                )
            }
            Layer.SYMBOLS -> SYMBOL_KEYS + listOf(bottom)
            Layer.ALT -> ALT_ROWS
            Layer.ZHUYIN -> zhuyinRows()
        }
    }

    /** 顯示鍵帽直接取自引擎共用的實體鍵映射；輸出的 char 仍是相同的實體鍵值。 */
    private fun zhuyinRows(): List<List<KeyDef>> {
        val selecting = state.zhuyinStage == ZhuyinStage.CANDIDATES
        val space = SPACE.copy(label = if (selecting) "選字" else "ˉ")
        return ZHUYIN_KEYS.map { row ->
            row.map { key ->
                val label = if (selecting && key in '0'..'9') key.toString() else ZhuyinKeyboard.glyphForKey(key)!!
                KeyDef("zhuyin:$label", label, char = key)
            }
        } + listOf((if (settings.doneKey) listOf(HIDE) else emptyList()) + listOf(BACKSPACE, space, ENTER))
    }

    private val landscape: Boolean get() = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE

    /** 排高（dp）：直式、橫式各依設定的按鍵高度；注音層多一排，按比例縮小。 */
    private fun rowHeightDp(): Float {
        val configured = if (landscape) LANDSCAPE_ROW_DP[settings.landscapeHeight.ordinal]
        else PORTRAIT_ROW_DP[settings.portraitHeight.ordinal]
        return if (layer == Layer.ZHUYIN) configured * 0.8f else configured
    }

    /** 按鍵字體縮放：直式、橫式各依設定的字體大小。 */
    private fun fontScale(): Float =
        FONT_SCALE[(if (landscape) settings.landscapeFont else settings.portraitFont).ordinal]

    /**
     * 智慧鍵盤留白的鍵（照官方）：設定開啟、中文模式、組字中，不能接的字母鍵、「,」與「.'[]」，以及同音鍵。
     * 留白的鍵只剩鍵格，不顯示標籤與數字提示，短按沒有反應；句點的既有長按 popup 是唯一例外。
     */
    private fun blank(def: KeyDef): Boolean {
        val next = state.nextKeys
        if (!settings.smartKeyboard || !chinese || next == null || def.roots == null) return false
        return def.roots.none { it in next }
    }

    private fun buildRow(keys: List<KeyDef>): View {
        val row = LinearLayout(context)
        row.gravity = Gravity.CENTER_HORIZONTAL
        row.weightSum = if (layer == Layer.ZHUYIN) keys.sumOf { it.weight.toDouble() }.toFloat() else ROW_WEIGHT
        keys.forEach { def ->
            // 按鍵獨立分格：寬度依比例分給外層的位置格（每排 10 等分，與官方相同），
            // 按鍵格在位置格內左右各縮 2.5dp、上 5dp 下 1.5dp；若把間隙設在按比例分配的子 View 上，
            // LinearLayout 會先扣掉間隙再分配，按鍵數不同的排（a–l 只有 9 鍵）格寬就會不一致。
            val slot = FrameLayout(context)
            val key = buildKey(def)
            keyViews[def.id] = key
            slot.place(key, MATCH_PARENT, MATCH_PARENT, Gravity.TOP) {
                setMargins(dp(2.5f), dp(5f), dp(2.5f), dp(1.6f))
            }
            // Keep the measured key inset for appearance, but route touches in the full proportional slot
            // through the same key View. Dispatching a copy preserves child gesture behavior (long press,
            // repeat, and space swipes) without mutating or retaining the parent MotionEvent.
            slot.setOnTouchListener { _, event ->
                val forwarded = MotionEvent.obtain(event)
                forwarded.offsetLocation(-key.left.toFloat(), -key.top.toFloat())
                if (event.actionMasked == MotionEvent.ACTION_UP) dispatchedClick?.releaseTarget = key
                try {
                    traced(DoctorCallbackSource.SLOT_FORWARD, operation, pointers, fingerDown) {
                        val startedNs = TouchDiagnostics.startDispatch()
                        val handled = key.dispatchTouchEvent(forwarded)
                        TouchDiagnostics.slotForward(def.id, slot, key, event, startedNs, handled)
                        handled
                    }
                } finally {
                    forwarded.recycle()
                }
            }
            row.addView(slot, LayoutParams(0, MATCH_PARENT, def.weight))
        }
        return row
    }

    /**
     * 建立按鍵：監聽器只設一次，在動作當下依目前狀態判斷；留白鍵仍不可短按，只有既有句點 popup 可長按。
     * 內容由 [decorate] 畫，狀態改變時就地重畫。
     */
    private fun buildKey(def: KeyDef): FrameLayout {
        val key = TouchDiagnostics.keyFrame(context, def.id)
        key.contentDescription = "key:${def.id}"
        key.isClickable = true
        key.isFocusable = false
        when (def.id) {
            "backspace" -> attachRepeat(key)
            "space" -> attachSpace(key, def)
            else -> {
                val previews = def.id !in NO_PREVIEW
                trackClick(key) { action -> if (previews) updatePreview(key, def, action) }
                key.setOnClickListener { clicked ->
                    val isBlank = blank(def)
                    val startedNs = TouchDiagnostics.beginKeyAction(def.id, isBlank)
                    var handled = false
                    try {
                        if (!isBlank) {
                            clickAction(clicked) { onKey(def) }
                            handled = true
                        }
                    } finally {
                        TouchDiagnostics.endKeyAction(def.id, isBlank, startedNs, handled)
                    }
                }
            }
        }
        key.accessibilityDelegate = clickAccessibility
        // 長按：彈出選單（「,」「.」、麥克風）＞重音字母＞數字（組字中即為選字鍵）
        val kind = when {
            def.popup != null -> "popup"
            def.accents != null -> "accent"
            def.hint != null -> "hint"
            else -> null
        }
        if (kind != null) {
            key.setOnLongClickListener {
                val isBlank = blank(def)
                val allowed = !isBlank || def.id == "."
                TouchDiagnostics.gesture(def.id, "long_press_start", "kind=$kind blank=$isBlank")
                try {
                    if (allowed) keyAction { onLongPress(key, def) }
                } finally {
                    TouchDiagnostics.gesture(def.id, "long_press_end", "kind=$kind handled=$allowed")
                }
                allowed
            }
        }
        decorate(key, def)
        return key
    }

    /** 畫按鍵內容：鍵格、「…」、標籤或圖示、Shift／ALT 指示、數字提示；智慧鍵盤留白時只剩鍵格與「…」。 */
    private fun decorate(key: FrameLayout, def: KeyDef) {
        key.removeAllViews()
        key.background = when {
            // 不分格時按鍵透明，只有按下時顯示按下色
            !pal.cells -> keyStates(Color.TRANSPARENT, Color.TRANSPARENT)
            def.id == "enter" -> keyStates(pal.enter, pal.enter)
            def.function -> keyStates(pal.fnTop, pal.fnBottom)
            else -> keyStates(pal.keyTop, pal.keyBottom)
        }
        if (def.popup != null) {
            // 右下角「…」表示可長按彈出（留白時仍顯示，與官方相同）
            val mark = text("…", 10f, pal.popupMark)
            mark.setPadding(0, 0, dp(6f), 0)
            key.place(mark, WRAP_CONTENT, WRAP_CONTENT, Gravity.BOTTOM or Gravity.END)
        }
        if (blank(def)) return
        // 不分格時空白鍵為膠囊、Enter 為圓形（量測官方：膠囊高約 26dp、圓直徑約 36dp）
        if (!pal.cells && def.id == "space") key.place(shape(solid(pal.spacePill, 13f)), MATCH_PARENT, dp(26f))
        if (!pal.cells && def.id == "enter") key.place(shape(oval(pal.enterCircle)), dp(36f), dp(36f))
        val icon = iconFor(def)
        when {
            def.id == "space" && layer != Layer.ZHUYIN -> spaceContent(key)
            icon != null ->
                key.place(icon(icon, if (def.id == "enter") pal.enterText else pal.icon), WRAP_CONTENT, WRAP_CONTENT)
            else -> {
                val label = labelFor(def)
                val long = label.length > 1
                // ?123、ABC、ALT、Next 等功能鍵標籤小一號、粗體；注音層的空白鍵不用粗體
                val bold = if (def.id == "space") null else long || pal.classic
                val color = if (def.id == "enter") pal.enterText else pal.text
                key.place(text(label, (if (long) 15f else 24f) * fontScale(), color, bold), MATCH_PARENT, MATCH_PARENT)
            }
        }
        if (def.id == "shift" || def.id == "alt") {
            // Shift、ALT 的指示：經典灰為右上角圓點（啟用黃綠、鎖定橘色），其餘主題為下方橫線
            val color = when {
                !(if (def.id == "shift") shifted else layer == Layer.ALT) -> pal.indicatorOff
                shift == Shift.LOCKED -> pal.indicatorLock
                else -> pal.indicatorOn
            }
            if (pal.classic) {
                key.place(shape(oval(color)), dp(6f), dp(6f), Gravity.TOP or Gravity.END) {
                    topMargin = dp(4f)
                    marginEnd = dp(3.5f)
                }
            } else {
                key.place(shape(solid(color)), dp(24f), dp(2f), Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL) {
                    bottomMargin = dp(3f)
                }
            }
        }
        def.hint?.let {
            val hint = text(it.toString(), 10f, pal.hint, bold = true)
            hint.setPadding(0, dp(1f), dp(3f), 0)
            key.place(hint, WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.END)
        }
    }

    /**
     * 空白鍵的內容（量測官方，以鍵的中心定位，與按鍵高度無關）：中文模式在中心上方 5.7dp 顯示「◂ 嘸 ▸」，
     * 下方 11dp 為 ⎵，輸入欄有文字時 ⎵ 改為帶光暈的底線；英文模式只有 ⎵。
     */
    private fun spaceContent(key: FrameLayout) {
        if (chinese) {
            val label = text(LANGUAGE_LABELS.getValue(state.language), 15f * fontScale(), pal.spaceLabel)
            label.compoundDrawablePadding = dp(8f)
            label.setCompoundDrawablesWithIntrinsicBounds(
                R.drawable.liukai_ic_arrow_left, 0, R.drawable.liukai_ic_arrow_right, 0,
            )
            label.compoundDrawableTintList = ColorStateList.valueOf(pal.spaceLabel)
            label.translationY = -dp(5.7f).toFloat()
            key.place(label, WRAP_CONTENT, WRAP_CONTENT)
        }
        if (chinese && state.fieldHasText) {
            // 底線：寬為鍵寬 71%（以 weightSum 分配）、核心 1.5dp，外圍 1.5dp 半透明光暈
            val line = LayerDrawable(arrayOf(solid(withAlpha(pal.spaceLine, 0x60), 2.25f), solid(pal.spaceLine, 0.75f)))
            line.setLayerInset(1, dp(1.5f), dp(1.5f), dp(1.5f), dp(1.5f))
            val holder = LinearLayout(context)
            holder.gravity = Gravity.CENTER_HORIZONTAL
            holder.weightSum = 1f
            holder.translationY = dp(12.4f).toFloat()
            holder.addView(shape(line), LayoutParams(0, MATCH_PARENT, SPACE_LINE_RATIO))
            key.place(holder, MATCH_PARENT, dp(4.5f))
        } else {
            val mark = icon(R.drawable.liukai_ic_space, pal.icon)
            mark.translationY = dp(11f).toFloat()
            key.place(mark, WRAP_CONTENT, WRAP_CONTENT)
        }
    }

    /** 以圖示顯示的鍵；Enter 在中文模式或會換行的欄位顯示 ↵ 圖示（空白鍵另外繪製，見 [spaceContent]）。 */
    private fun iconFor(def: KeyDef): Int? =
        if (def.id == "enter" && (chinese || enterLabel == "↵")) R.drawable.liukai_ic_enter else def.icon

    /**
     * 按鍵標籤。中英鍵與官方相同顯示「要切去的模式」：中文模式各層顯示 En，英文模式顯示「中」；?123／ALT 層的
     * 第二顆鍵回字母層，中文模式標「中」、英文模式標「ABC」。沒有字表時中英鍵顯示「無表」。中文模式與 Shift 時字母鍵帽大寫。
     */
    private fun labelFor(def: KeyDef): String = when (def.id) {
        "toggle_english" -> if (!state.tableLoaded) "無表" else if (chinese) "En" else "中"
        "symbols" -> if (layer == Layer.LETTERS) "?123" else if (chinese) "中" else "ABC"
        "enter" -> enterLabel
        else -> if ((chinese || shifted) && def.roots != null) def.label.uppercase() else def.label
    }

    // ---- 按鍵動作 ----

    private fun onKey(def: KeyDef) = if (def.action != null) def.action.invoke(this) else typeChar(def.char)

    private fun onLongPress(key: View, def: KeyDef) = when {
        def.popup != null -> showPopup(key, def.popup)
        def.accents != null ->
            showPopup(key, def.accents.map { KeyDef((if (shifted) it.uppercaseChar() else it).toString()) })
        else -> actions.onSoftKey(SoftKey.Text(def.hint!!))
    }

    private fun releaseShift() {
        shift = Shift.OFF
        autoShifted = false
    }

    /** 關 → 單次大寫 → 大寫鎖定 → 關（官方：再按一次為大寫鎖定）。 */
    private fun cycleShift() {
        shift = Shift.entries[(shift.ordinal + 1) % Shift.entries.size]
        autoShifted = false
        rebuildKeyboard()
    }

    private fun toggleSymbols() {
        releaseShift()
        if (layer == Layer.LETTERS) {
            typedSymbol = false
            layer = Layer.SYMBOLS
            chineseBeforeSymbols = chinese
            if (chinese) actions.onSoftKey(SoftKey.EnterSymbols)
        } else {
            showLetters()
        }
        rebuildKeyboard()
    }

    private fun toggleAlt() {
        layer = if (layer == Layer.ALT) Layer.SYMBOLS else Layer.ALT
        rebuildKeyboard()
    }

    /** 切換中英文一律回到字母層（官方：?123／ALT 層的 En、中 都切到另一模式的字母層）。 */
    private fun toggleEnglish() {
        layer = Layer.LETTERS
        typedSymbol = false
        chineseBeforeSymbols = false
        actions.onSoftKey(SoftKey.ToggleEnglish)
        rebuildKeyboard()
    }

    /** 送出空白或 Enter；在 ?123／ALT 層打過符號時自動返回字母層（設定「自動返回字元輸入模式」）。 */
    private fun sendAndReturn(key: SoftKey) {
        actions.onSoftKey(key)
        if (settings.autoReturn && typedSymbol) {
            showLetters()
            rebuildKeyboard()
        }
    }

    /** 回到字母層，並恢復進入符號層前的中文模式。 */
    private fun showLetters() {
        layer = Layer.LETTERS
        typedSymbol = false
        val restore = chineseBeforeSymbols && state.mode != InputMode.CHINESE
        chineseBeforeSymbols = false
        if (restore) actions.onSoftKey(SoftKey.ToggleEnglish)
    }

    /** 送出字元：Shift 時字母大寫（單次大寫用過即放開）；在 ?123／ALT 層打的字元記為「打過符號」。 */
    private fun typeChar(char: Char) {
        val upper = shifted && char.isLetter()
        if (upper && shift == Shift.ONCE) {
            releaseShift()
            rebuildKeyboard()
        }
        if (layer == Layer.SYMBOLS || layer == Layer.ALT) typedSymbol = true
        actions.onSoftKey(SoftKey.Text(if (upper) char.uppercaseChar() else char))
    }

    /** 常用標點從中文模式選取時先清除引擎狀態，再以英文輸入 literal；完成或失敗都恢復中文。 */
    private fun typePeriodPopupChar(char: Char) {
        val restoreChinese = state.mode == InputMode.CHINESE
        try {
            if (restoreChinese) actions.onSoftKey(SoftKey.EnterSymbols)
            typeChar(char)
        } finally {
            if (restoreChinese) actions.onSoftKey(SoftKey.ToggleEnglish)
        }
    }

    /** 切到可用語言模式清單中的下一個（step＝1）或上一個（step＝−1），頭尾相接。 */
    private fun switchLanguage(step: Int) {
        val langs = state.languages
        actions.onLanguage(langs[(langs.indexOf(state.language) + step + langs.size) % langs.size])
    }

    /**
     * 空白鍵：點按輸入空白；中文模式左右滑動超過 [LANGUAGE_SWIPE_DP] 依序切換語言模式（往右 嘸→无→台→日→嘸，往左反向），
     * 不輸入空白（照官方）。英文模式滑動仍是輸入空白。按鍵被移除（例如按住時鍵盤重建）時收到 CANCEL，不輸入空白。
     */
    private fun attachSpace(key: View, def: KeyDef) {
        var startX = 0f
        key.setOnTouchListener { v, ev ->
            updatePreview(v, def, ev.actionMasked)
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    TouchDiagnostics.gesture(def.id, "space_down", "")
                    v.isPressed = true
                    startX = ev.x
                }
                MotionEvent.ACTION_UP -> {
                    v.isPressed = false
                    val dx = ev.x - startX
                    if (chinese && layer != Layer.ZHUYIN && abs(dx) >= dp(LANGUAGE_SWIPE_DP)) {
                        TouchDiagnostics.gesture(def.id, "space_swipe", "dx=$dx")
                        switchLanguage(if (dx > 0) 1 else -1)
                    } else {
                        // Match ordinary key clicks: queue the action so overlapping pointers commit in
                        // UP order. Running this from the space touch listener can overtake a pending key click.
                        val performance = doctor.performanceAction
                        val click = dispatchedClick
                        val enqueuedNs = now()
                        v.post {
                            record(performance, Phase.OWNED_POST_QUEUE, enqueuedNs)
                            keyAction(click) {
                                TouchDiagnostics.gesture(def.id, "space_click", "dx=$dx")
                                onKey(def)
                            }
                        }
                    }
                }
                MotionEvent.ACTION_CANCEL -> {
                    TouchDiagnostics.gesture(def.id, "space_cancel", "")
                    v.isPressed = false
                }
            }
            true
        }
    }

    private fun attachRepeat(key: View) {
        val repeat = object : Runnable {
            override fun run() {
                // 先排下一次再刪：刪到輸入欄變空時鍵盤會同步重建、送 CANCEL 移除排程，若刪完才排會把自己排回去而停不下來
                TouchDiagnostics.gesture("backspace", "repeat_tick", "intervalMs=60")
                repeatHandler.postDelayed(this, 60)
                onKey(BACKSPACE)
            }
        }
        key.setOnTouchListener { v, ev ->
            val action = ev.actionMasked
            if (action == MotionEvent.ACTION_DOWN) {
                TouchDiagnostics.gesture("backspace", "repeat_start", "delayMs=400 intervalMs=60")
                v.isPressed = true
                onKey(BACKSPACE)
                // The synchronous action may cancel/detach this key; do not revive its repeat.
                if (v.isPressed) repeatHandler.postDelayed(repeat, 400)
            } else if (action != MotionEvent.ACTION_MOVE) {
                // UP 或 CANCEL：放開即停止連續刪除
                val phase = if (action == MotionEvent.ACTION_CANCEL) "repeat_cancel" else "repeat_stop"
                TouchDiagnostics.gesture("backspace", phase, "")
                v.isPressed = false
                repeatHandler.removeCallbacks(repeat)
            }
            true
        }
    }

    // ---- 按鍵預覽與彈出鍵盤 ----

    /** 按住時在按鍵上方顯示放大的標籤（設定「按鍵時顯示彈出式視窗」）；放開或取消時收起。 */
    private fun updatePreview(key: View, def: KeyDef, action: Int) {
        if (action == MotionEvent.ACTION_DOWN) {
            if (settings.keyPreview && !blank(def)) showPreview(key, def)
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            overlay.remove(preview)
            previewKey = null
        }
    }

    private fun showPreview(key: View, def: KeyDef) {
        val area = key.areaIn(this)
        preview.show(def)
        if (pal.classic) {
            // 經典灰（量測官方）：寬為鍵寬加 2/3 個字母鍵寬（字母鍵即 5/3 鍵寬）、高為鍵高 9/7 的黑框，
            // 底邊在鍵頂上方 0.3 鍵高
            val letterWidth = rowsView.width / ROW_WEIGHT.toInt() - dp(5f)
            val width = key.width + letterWidth * 2 / 3
            val bottom = area.top - key.height * 3 / 10
            val left = area.left + key.width / 2 - width / 2
            preview.setBounds(left, maxOf(0, bottom - key.height * 9 / 7), left + width, bottom)
        } else {
            // 其餘主題：蓋住按鍵並往上延伸一個鍵高，標籤畫在上半部
            preview.setBounds(area.left, maxOf(0, area.top - key.height), area.right, area.bottom)
        }
        overlay.remove(preview)
        overlay.add(preview)
        previewKey = def.id
    }

    /** 在 [ancestor] 座標中的範圍。 */
    private fun View.areaIn(ancestor: ViewGroup) = Rect(0, 0, width, height).also {
        ancestor.offsetDescendantRectToMyCoords(this, it)
    }

    private fun showPopup(anchor: View, popup: List<KeyDef>) {
        popupPanel.removeAllViews()
        popupViews.clear()
        popup.chunked(POPUP_COLUMNS).forEach { keys ->
            val row = LinearLayout(context)
            keys.forEach { def ->
                val cell = if (def.icon == null) text(def.label, 20f, bold = true)
                else icon(def.icon, pal.text, ImageView.ScaleType.CENTER)
                cell.background = keyStates(pal.popupKeyTop, pal.popupKeyBottom)
                popupViews["popup:${def.id}"] = cell.onClick("key:popup:${def.id}") {
                    dismissPopup()
                    onKey(def)
                }
                val params = LayoutParams(dp(40f), dp(56f))
                params.setMargins(dp(1f), dp(1f), dp(1f), dp(1f))
                row.addView(cell, params)
            }
            popupPanel.addView(row)
        }
        // 彈出面板底部的線（經典灰為橘色，其餘主題透明）
        popupPanel.addView(shape(solid(pal.popupLine)), MATCH_PARENT, dp(2.7f))
        // 攔截層與按鍵區同高：若用 MATCH_PARENT，wrap_content 的鍵盤區會被撐到整個螢幕高
        popupCatcher.layoutParams = FrameLayout.LayoutParams(MATCH_PARENT, rowsView.height)
        popupCatcher.visibility = VISIBLE
        popupPanel.visibility = VISIBLE
        popupPanel.measure(MeasureSpec.UNSPECIFIED, MeasureSpec.UNSPECIFIED)
        // 彈出區置於按鍵上方；與官方相同，面板最右一格（預設字）對齊按下的鍵、往左展開，不超出鍵盤區
        val area = anchor.areaIn(keyboard)
        val width = popupPanel.measuredWidth
        popupPanel.translationX = (area.right - width).coerceIn(0, keyboard.width - width).toFloat()
        popupPanel.translationY = maxOf(0, area.top - popupPanel.measuredHeight).toFloat()
    }

    private fun dismissPopup() {
        popupCatcher.visibility = GONE
        popupPanel.visibility = GONE
        popupPanel.removeAllViews()
        popupViews.clear()
    }

    // ---- 觸控分派與 Doctor／效能量測 ----

    /** 一次放開手指時的觸控紀錄；點擊另外排入佇列執行，執行時據此連回原本的觸控。 */
    private class Click(
        val generation: Int,
        val operation: Long,
        val pointers: Int,
        val fingerDown: Boolean,
        val performance: Action?,
    ) {
        var returnedNs = 0L
        var releaseTarget: View? = null
    }

    /** 目前觸控的 Doctor 操作（0 為沒有）、手指數與是否仍按住。 */
    private var operation = 0L
    private var pointers = 0
    private var fingerDown = false
    /** 收起或移除輸入畫面時遞增，使之前排入佇列的點擊不再連回舊的觸控。 */
    private var clickGeneration = 0
    private var dispatchedClick: Click? = null
    private var postedClick: Click? = null
    /** 等候下一次候選列繪製的效能量測，與最近一次 render 的候選列內容。 */
    private var pendingDraw: Action? = null
    private var drawnAppearance: Any? = null
    private var doctorSubscription: DoctorRuntimeSubscription? = null
    private val doctorListener = object : DoctorRuntimeListener {
        override fun onDoctorStatus(status: DoctorRuntimeStatus) = refreshDoctorStatus(status)

        override fun onDoctorResult(result: DoctorUiResult) = Unit

        override fun onLocalReportChanged(draft: DoctorLocalReportDraft?) = refreshDoctorStatus(doctor.status())
    }

    private fun refreshDoctorStatus(status: DoctorRuntimeStatus) {
        val draft = if (doctor.isOrdinaryInputField()) doctor.localReportDraft() else null
        val last = draft?.lastResult
        val open = draft != null && !(last?.operation == DoctorLocalReportOperation.LOCAL_SAVE && last.failure == null)
        val label = when {
            open -> if (draft?.pendingOperation != null) "診斷準備中" else "問題回報，點此查看"
            status.collecting -> "Doctor 收集中"
            status.enabled -> "Doctor 中斷"
            else -> "Doctor 關閉"
        }
        if (!label.contentEquals(doctorStatus.text)) doctorStatus.text = label
        doctorStatus.isClickable = open
    }

    private fun now() = SystemClock.elapsedRealtimeNanos()

    private fun record(action: Action?, phase: Phase, startNs: Long, result: Result = Result.OK, endNs: Long = now()) {
        if (action != null) doctor.recordPerformance(action, phase, startNs, endNs - startNs, result)
    }

    private fun recordDrawStatus(action: Action?, result: Result) {
        if (action != null) doctor.recordPerformanceStatus(action, Phase.CANDIDATE_DRAW, result)
    }

    private fun queuePerformanceDraw() {
        val appearance = Triple(state.candidates, state.pageStart, showsPunctuation)
        val action = doctor.performanceAction
        if (appearance == drawnAppearance) {
            // A normal selection notification may render identical candidates before the next
            // frame. It must not steal the pending draw from the input that changed them.
            if (action !== pendingDraw) recordDrawStatus(action, Result.NOT_APPLICABLE)
            return
        }
        drawnAppearance = appearance
        recordDrawStatus(pendingDraw, Result.COALESCED)
        val empty = candidateRow.childCount == 0
        pendingDraw = action?.takeIf { !empty && doctor.performance.isCurrent(it) }
        if (empty) recordDrawStatus(action, Result.NOT_APPLICABLE)
    }

    private inline fun measureCandidateDraw(draw: () -> Unit) {
        val action = pendingDraw ?: return draw()
        val startedNs = now()
        var result = Result.FAILED
        try {
            draw()
            result = Result.OK
        } finally {
            pendingDraw = null
            record(action, Phase.CANDIDATE_DRAW, startedNs, result)
        }
    }

    internal fun cancelPerformanceUi() {
        recordDrawStatus(pendingDraw, Result.CANCELLED)
        pendingDraw = null
        drawnAppearance = null
        doctor.performance.setUiActive(false)
        clickGeneration++
    }

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        val startedNs = now()
        val action = ev.actionMasked
        val ended = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL
        val released = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP
        if (action == MotionEvent.ACTION_DOWN) operation = doctor.beginOperation()
        pointers = if (operation > 0L) ev.pointerCount else 0
        fingerDown = !ended
        val performance = doctor.beginPerformanceAction(Source.UI, operation)
        var handled = false
        val chainStarted = doctor.beginTouchChain(operation, operation, pointers, fingerDown)
        val click = if (released && (operation > 0L || performance != null)) {
            Click(clickGeneration, operation, pointers, fingerDown, performance)
        } else {
            null
        }
        // View schedules performClick during ACTION_UP. Post its context first so its queue slot
        // precedes that callback and cannot be overwritten by a later gesture dispatched in between.
        if (click != null) post { postedClick = click }
        dispatchedClick = click
        try {
            return doctor.withPerformanceAction(performance) {
                doctor.withOperation(operation, operation, pointers, fingerDown) {
                    TouchDiagnostics.dispatchEvent(ev, this, keyboard, keyViews)
                    if (action == MotionEvent.ACTION_DOWN) {
                        touching = true
                        // 按下鍵盤區時的震動與音效（設定「按鍵時震動」「按鍵時播放音效」）
                        if (ev.y >= keyboard.top) keyFeedback()
                    }
                    val dispatchStartedNs = TouchDiagnostics.startDispatch()
                    handled = super.dispatchTouchEvent(ev)
                    if (ended) touching = false
                    // 放開時的點擊（performClick）另外排入佇列執行；延後的重建與觸控計數排在它之後才算處理完
                    if (ended || released) {
                        post {
                            if (postedClick === click) postedClick = null
                            if (ended) finishTouch()
                        }
                    }
                    TouchDiagnostics.endDispatch(ev, dispatchStartedNs, handled)
                    handled
                }
            }
        } finally {
            dispatchedClick = null
            if (chainStarted) doctor.finishTouchChain(handled, (now() - startedNs) / 1_000L)
            doctor.recordDispatch(startedNs)
            if (ended) operation = 0L
            // Include the existing synchronous Doctor finalization. Only this final observer
            // emission is outside the dispatch measurement, rather than calling it queue wait.
            val returnedNs = now()
            click?.returnedNs = returnedNs
            record(performance, Phase.DISPATCH, startedNs, if (handled) Result.OK else Result.FAILED, returnedNs)
        }
    }

    private fun finishTouch() {
        if (rebuildPending) {
            rebuildPending = false
            rebuildKeyboard(force = true)
        }
        touchesHandled++
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        doctor.performance.setUiActive(true)
        doctorSubscription?.detach()
        doctorSubscription = doctor.subscribe(doctorListener)
    }

    override fun onDetachedFromWindow() {
        cancelPerformanceUi()
        doctorSubscription?.detach()
        doctorSubscription = null
        postedClick = null
        operation = 0L
        super.onDetachedFromWindow()
    }

    /** 記下放開手指時所在的 View（執行點擊時用來核對），並把觸控動作交給 [onTouch]。 */
    private fun trackClick(view: View, onTouch: (Int) -> Unit = {}) {
        view.accessibilityDelegate = clickAccessibility
        view.setOnTouchListener { target, event ->
            if (event.actionMasked == MotionEvent.ACTION_UP) dispatchedClick?.releaseTarget = target
            onTouch(event.actionMasked)
            false
        }
    }

    private fun <V : View> V.onClick(id: String, action: () -> Unit): V {
        contentDescription = id
        trackClick(this)
        setOnClickListener(clickListener(action))
        return this
    }

    private fun clickListener(action: () -> Unit) = OnClickListener { clickAction(it, action) }

    private fun clickAction(view: View, action: () -> Unit) =
        keyAction(postedClick?.takeIf { it.releaseTarget === view && !accessibilityClick }, action)

    /** 執行按鍵動作並連回觸控：[queued] 為排入佇列的點擊，null 表示長按等仍在觸控中的動作。 */
    private fun keyAction(queued: Click? = null, action: () -> Unit) {
        val click = queued ?: Click(clickGeneration, operation, pointers, fingerDown, doctor.performanceAction)
        if (queued != null) record(click.performance, Phase.QUEUE_AFTER_DISPATCH, click.returnedNs)
        doctor.withPerformanceAction(click.performance, queued != null) {
            if (click.operation > 0L && click.generation == clickGeneration) {
                traced(DoctorCallbackSource.KEY_ACTION, click.operation, click.pointers, click.fingerDown) {
                    action()
                    true
                }
            } else {
                action()
            }
        }
    }

    private inline fun traced(
        source: DoctorCallbackSource,
        operation: Long,
        pointers: Int,
        fingerDown: Boolean,
        action: () -> Boolean,
    ): Boolean {
        val startedNs = now()
        var handled = false
        try {
            handled = doctor.withOperation(operation, operation, pointers, fingerDown, action)
            return handled
        } finally {
            val durationUs = (now() - startedNs) / 1_000L
            doctor.recordTouch(operation, operation, pointers, fingerDown, source, handled, durationUs)
        }
    }

    private fun keyFeedback() {
        if (settings.vibrate) {
            val click = VibrationEffect.createPredefined(VibrationEffect.EFFECT_CLICK)
            context.getSystemService(Vibrator::class.java).vibrate(click)
            vibrations++
        }
        if (settings.sound) {
            context.getSystemService(AudioManager::class.java).playSoundEffect(AudioManager.FX_KEYPRESS_STANDARD, -1f)
            sounds++
        }
    }

    // ---- 診斷輸出 ----

    /**
     * 診斷輸出：候選列、各候選與各按鍵的螢幕座標、目前鍵盤層與各排按鍵、Enter 標籤、彈出鍵盤（供 dump() 與端對端測試使用）。
     * 輸入法視窗貼齊螢幕底部，以「螢幕底 − 視窗高 + 視窗內座標」換算；不用 getLocationOnScreen，
     * 因為視窗進場動畫由系統移動、不觸發重新排版，快取的視窗位置在下次排版前都是舊值。
     */
    fun describe(json: JSONObject) {
        val row = bounds(candidateScroll)
        val views = keyViews + popupViews + punctViews + listOfNotNull(
            contextActionId?.let { it to contextKey },
            ("voice" to voiceKey).takeIf { voiceKey.visibility == VISIBLE },
        )
        mapOf(
            "keyboardVisible" to (keyboard.visibility == VISIBLE),
            "failureHint" to (foreground != null),
            "candidateRow" to row,
            // 探測點：候選列左上角內縮 20px（避開組字失敗的紅框；橫式時加上視窗的左偏移），畫面上一定是候選列底色；
            // 測試以截圖確認鍵盤真的畫在螢幕上
            "probe" to mapOf(
                "x" to bounds(bar).getValue("x") + PROBE_INSET,
                "y" to row.getValue("y") + PROBE_INSET,
                "color" to hex(pal.bar),
            ),
            "candidates" to state.candidates.mapIndexed { i, cand ->
                val view = candidateViews[i]
                bounds(view) + mapOf(
                    "index" to i,
                    "text" to cand.text,
                    "annotation" to cand.annotation,
                    "bold" to (view.typeface == Typeface.DEFAULT_BOLD),
                    "color" to hex(view.currentTextColor),
                )
            },
            "keys" to views.mapValues { bounds(it.value) },
            "layer" to layer.name.lowercase(),
            "rows" to perKey { it.id },
            // 各鍵顯示的標籤：以圖示顯示的鍵（⇧ ⌫ ␣ ↵ 🎤）為其代表字元，中文模式空白鍵為語言模式，留白的鍵為空字串
            "rowLabels" to perKey(::shownLabel),
            "strip" to punctViews.keys,
            "enterLabel" to shownLabel(ENTER),
            "popup" to popupViews.keys,
            "rowRects" to perKey { bounds(keyViews.getValue(it.id)).values },
            "rowColors" to perKey { hex(if (it.function) pal.fnTop else pal.keyTop) },
            "palette" to mapOf(
                "bg" to hex(pal.bg),
                "bar" to hex(pal.bar),
                "text" to hex(pal.text),
                "strip" to hex(pal.strip),
                "cells" to pal.cells,
            ),
            "touches" to touchesHandled,
            "fontScale" to fontScale().toDouble(),
            "rowHeight" to dp(rowHeightDp()),
            "shift" to shift.name.lowercase(),
            "blank" to builtRows.flatten().filter(::blank).map { it.id },
            "spaceUnderline" to (chinese && state.fieldHasText && layer != Layer.ZHUYIN),
            "preview" to previewKey,
            "feedback" to mapOf("vibrate" to vibrations, "sound" to sounds),
        ).forEach { (name, value) -> json.put(name, JSONObject.wrap(value)) }
    }

    private fun <T> perKey(value: (KeyDef) -> T) = builtRows.map { row -> row.map(value) }

    /** 診斷輸出用的按鍵標籤（見 describe 的 rowLabels）。 */
    private fun shownLabel(def: KeyDef): String = when {
        blank(def) -> ""
        def.id == "space" && chinese && layer != Layer.ZHUYIN -> LANGUAGE_LABELS.getValue(state.language)
        iconFor(def) != null -> def.label
        else -> labelFor(def)
    }

    /**
     * x 取螢幕座標（橫式時輸入法視窗在螢幕缺口右側，視窗內座標少了視窗的左偏移；視窗不會水平移動），y 見 [describe]。
     */
    private fun bounds(v: View): Map<String, Int> {
        val window = IntArray(2)
        val screen = IntArray(2)
        v.getLocationInWindow(window)
        v.getLocationOnScreen(screen)
        val windowTop = windowMetrics.bounds.bottom - rootView.height
        return mapOf("x" to screen[0], "y" to windowTop + window[1], "w" to v.width, "h" to v.height)
    }

    private fun hex(color: Int) = String.format("#%06X", color and 0xFFFFFF)

    // ---- 繪圖小工具 ----

    /** [bold] 為 null 時沿用系統主題的字型。 */
    private fun text(label: CharSequence, sp: Float, color: Int = pal.text, bold: Boolean? = null): TextView {
        val view = TextView(context)
        view.text = label
        view.textSize = sp
        view.setTextColor(color)
        view.gravity = Gravity.CENTER
        if (bold != null) view.typeface = if (bold) Typeface.DEFAULT_BOLD else Typeface.DEFAULT
        return view
    }

    private fun icon(drawable: Int, tint: Int, scale: ImageView.ScaleType = ImageView.ScaleType.FIT_CENTER): ImageView {
        val view = ImageView(context)
        view.setImageResource(drawable)
        view.setColorFilter(tint)
        view.scaleType = scale
        return view
    }

    private fun shape(drawable: Drawable) = View(context).apply { background = drawable }

    private inline fun FrameLayout.place(
        view: View,
        width: Int,
        height: Int,
        gravity: Int = Gravity.CENTER,
        margins: FrameLayout.LayoutParams.() -> Unit = {},
    ) = addView(view, FrameLayout.LayoutParams(width, height, gravity).apply(margins))

    private fun solid(color: Int, radius: Float = 0f) = GradientDrawable().apply {
        setColor(color)
        cornerRadius = dp(radius).toFloat()
    }

    private fun gradient(top: Int, bottom: Int) = solid(top, 1f).apply { colors = intArrayOf(top, bottom) }

    private fun oval(color: Int) = solid(color).apply { shape = GradientDrawable.OVAL }

    private fun states(pressed: Drawable, normal: Drawable) = StateListDrawable().apply {
        addState(intArrayOf(android.R.attr.state_pressed), pressed)
        addState(intArrayOf(), normal)
    }

    /** 候選：平時透明、按下時加深。 */
    private fun pressedBackground() = states(solid(withAlpha(pal.text, 0x33)), solid(Color.TRANSPARENT))

    /** 上淺下深的漸層按鍵格（官方「經典灰」），按下時改用較亮的漸層。 */
    private fun keyStates(top: Int, bottom: Int) =
        states(gradient(pal.pressedTop, pal.pressedBottom), gradient(top, bottom))

    /**
     * 按鍵放大預覽：圓角底色與放大的標籤或圖示。經典灰為獨立黑框加灰色邊、標籤置中；其餘主題為半透明長條、
     * 標籤在上半部（按鍵上方）。
     */
    private inner class PreviewDrawable : GradientDrawable() {
        private var text = ""
        private var icon: Drawable? = null
        /** 圖示在中心下方的位移（空白鍵的 ⎵ 與按鍵上相同偏下）。 */
        private var iconOffset = 0
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            textAlign = Paint.Align.CENTER
            typeface = Typeface.DEFAULT_BOLD
            textSize = dp(34f).toFloat()
        }

        fun show(def: KeyDef) {
            val space = def.id == "space"
            text = labelFor(def)
            icon = (if (space) R.drawable.liukai_ic_space else iconFor(def))?.let { context.getDrawable(it)!!.mutate() }
            icon?.setTint(pal.text)
            iconOffset = if (space) dp(14f) else 0
            paint.color = pal.text
            cornerRadius = dp(4f).toFloat()
            setColor(pal.previewBg)
            setStroke(if (pal.classic) dp(1.5f) else 0, GRAY_PREVIEW_BORDER)
        }

        override fun draw(canvas: Canvas) {
            super.draw(canvas)
            val b = bounds
            val centerY = if (pal.classic) b.exactCenterY() else b.top + b.height() / 4f
            val d = icon
            if (d == null) {
                canvas.drawText(text, b.exactCenterX(), centerY - (paint.descent() + paint.ascent()) / 2, paint)
            } else {
                val left = b.centerX() - d.intrinsicWidth / 2
                val top = centerY.toInt() + iconOffset - d.intrinsicHeight / 2
                d.setBounds(left, top, left + d.intrinsicWidth, top + d.intrinsicHeight)
                d.draw(canvas)
            }
        }
    }

    /**
     * 按鍵表的一格（鍵盤與彈出鍵盤共用）；action 為 null 時送出字元 char（Tab 鍵標籤為 ⇥、送出 \t）。
     * function 為功能鍵（深灰底）；icon 為以圖示取代文字標籤的按鍵（Shift、Backspace、麥克風）。
     */
    private data class KeyDef(
        val id: String,
        val label: String = id,
        val weight: Float = 1f,
        val hint: Char? = null,
        val popup: List<KeyDef>? = null,
        val char: Char = label[0],
        val action: (ImeView.() -> Unit)? = null,
        val function: Boolean = action != null || popup != null,
        val icon: Int? = null,
        /** 英文字母長按彈出的重音字母（官方：a、s、c、n）。 */
        val accents: String? = null,
        /** 按這個鍵可輸入的字根（智慧鍵盤用，見 [blank]）；null 為不受限制的鍵，空字串為組字中一律留白的鍵。 */
        val roots: String? = id.takeIf { it.length == 1 && it[0] in 'a'..'z' },
    )

    companion object {
        // 主題色見 Palettes；以下為與主題無關的顏色
        /** 經典灰按鍵預覽黑框的灰色邊。 */
        private val GRAY_PREVIEW_BORDER = Color.rgb(0x46, 0x46, 0x46)
        private val ACCENT = Color.rgb(0x4D, 0xB6, 0xAC)
        private val FAILURE = Color.rgb(0xE5, 0x39, 0x35)

        private const val ROW_WEIGHT = 10f
        /**
         * 各段按鍵高度的排高（dp，依 KeyHeight：高、稍高、適中、稍低、低），量測官方（非 PRO 2.6.8 與 PRO 3.0.9 相同）：
         * 直式排距 188／172／157／141／125px，橫式 144／132／120／108／96px（420dpi，1dp＝2.625px）。
         */
        private val PORTRAIT_ROW_DP = floatArrayOf(71.62f, 65.52f, 59.81f, 53.71f, 47.62f)
        private val LANDSCAPE_ROW_DP = floatArrayOf(54.86f, 50.29f, 45.71f, 41.14f, 36.57f)
        /** 各段字體大小相對「適中」的比例（依 FontSize：大、稍大、適中、稍小、小），量測官方字形高度。 */
        private val FONT_SCALE = floatArrayOf(1.2f, 1.09f, 1f, 0.92f, 0.8f)

        /** 中文模式空白鍵左右滑動超過這個距離（dp）切換語言模式。 */
        private const val LANGUAGE_SWIPE_DP = 30f
        /** 中文模式空白鍵底線的寬度相對鍵寬的比例（量測官方 298／419px）。 */
        private const val SPACE_LINE_RATIO = 0.71f
        private const val PROBE_INSET = 20
        private const val POPUP_COLUMNS = 7
        /** 按住不顯示放大預覽的鍵（官方：Shift、切換鍵盤的鍵、退格）。 */
        private val NO_PREVIEW = setOf("shift", "toggle_english", "symbols", "alt", "hide")
        /** 空白鍵上的語言模式標籤（官方：嘸 无 台 日）。 */
        private val LANGUAGE_LABELS = mapOf(
            Language.TRADITIONAL to "嘸",
            Language.SIMPLIFIED to "无",
            Language.TW_SIMPLIFIED to "台",
            Language.JAPANESE to "日",
        )

        private val ACTION_LABELS = mapOf(
            EditorInfo.IME_ACTION_GO to "Go",
            EditorInfo.IME_ACTION_SEARCH to "Search",
            EditorInfo.IME_ACTION_SEND to "Send",
            EditorInfo.IME_ACTION_NEXT to "Next",
            EditorInfo.IME_ACTION_DONE to "Done",
            EditorInfo.IME_ACTION_PREVIOUS to "Prev",
        )

        /** 閒置時候選列的常用標點（官方 PRO 手冊截圖）。 */
        private val PUNCTUATION = listOf("!", "?", ",", "\"", ":", "(", ")", "-")

        private fun chars(chars: String) = chars.map { KeyDef(it.toString()) }

        /** 英文字母與長按的重音字母（官方實測）。 */
        private fun accented(chars: String) = chars.map { KeyDef(it.toString(), accents = ACCENTS[it]) }

        private val ACCENTS = mapOf('a' to "àáâãäåæ", 's' to "§ß", 'c' to "ç", 'n' to "ñ")

        /** 長按「.」與中文模式「.'[]」的常用標點（官方實測）。 */
        private val PERIOD_POPUP = ":/&()-+;@'\"?!,".map { KeyDef(it.toString(), action = { typePeriodPopupChar(it) }) }
        private val SETTINGS_POPUP = listOf(KeyDef("settings", "⚙", action = { actions.onOpenSettings() }))
        private val MIC_POPUP = SETTINGS_POPUP +
            KeyDef("voice", "🎤", action = { actions.onVoice() }, icon = R.drawable.liukai_ic_mic)

        /** 「,」：長按彈出 ⚙ 🎤（語音輸入關閉時只有 ⚙）。 */
        private val COMMA = KeyDef(",", popup = MIC_POPUP, roots = ",")
        private val COMMA_NO_VOICE = COMMA.copy(popup = SETTINGS_POPUP)
        /** 麥克風鍵：點按語音輸入，長按彈出 ⚙ 🎤。 */
        private val MIC = MIC_POPUP.last().copy(id = "mic", popup = MIC_POPUP)
        private val PERIOD = KeyDef(".", popup = PERIOD_POPUP, roots = ".'[]")
        /** 中文模式的句點鍵：點按為字根「.」，長按彈出常用標點。 */
        private val ROOT_PERIOD = PERIOD.copy(label = ".'[]")

        private val SHIFT =
            KeyDef("shift", "⇧", 1.5f, action = ImeView::cycleShift, icon = R.drawable.liukai_ic_shift)
        private val HOMOPHONE =
            KeyDef("homophone", "同音", 1.5f, action = { actions.onSoftKey(SoftKey.Homophone) }, roots = "")
        private val ZHUYIN_ENTRY = KeyDef("zhuyin", "注音", 1.5f, action = { actions.onSoftKey(SoftKey.Zhuyin) })
        private val BACKSPACE = KeyDef(
            "backspace", "⌫", 1.5f,
            action = { actions.onSoftKey(SoftKey.Backspace) }, icon = R.drawable.liukai_ic_backspace,
        )
        private val ALT = KeyDef("alt", "ALT", 1.5f, action = ImeView::toggleAlt)
        /** 退出鍵盤鍵（設定「顯示退出鍵盤鍵」時放在字母層最下排最左邊）。 */
        private val HIDE =
            KeyDef("hide", "⌨", 1.1f, action = { actions.onHide() }, icon = R.drawable.liukai_ic_keyboard_hide)
        private val TOGGLE_ENGLISH = KeyDef("toggle_english", "中", 1.3f, action = ImeView::toggleEnglish)
        private val SYMBOLS = KeyDef("symbols", "?123", 1.2f, action = ImeView::toggleSymbols)
        private val SPACE = KeyDef("space", "␣", 4f, action = { sendAndReturn(SoftKey.Space) })
        private val ENTER = KeyDef("enter", "↵", 1.5f, action = { sendAndReturn(SoftKey.Enter) })

        /** 各層共用的最下排：中英鍵 ?123（或 中、ABC） 逗號位置 空白 句點鍵 Enter。 */
        private fun bottomRow(comma: KeyDef, period: KeyDef) =
            listOf(TOGGLE_ENGLISH, SYMBOLS, comma, SPACE, period, ENTER)

        /** 最下排加退出鍵後各鍵的比例（量測官方截圖）。 */
        private val DONE_ROW_WEIGHTS = mapOf(
            "toggle_english" to 1.1f, "symbols" to 1.1f, "," to 1f, "mic" to 1f,
            "space" to 3.2f, "." to 1f, "enter" to 1.5f,
        )

        // 以下為各層除共用最下排外的按鍵
        private val TOP_LETTERS = "qwertyuiop".mapIndexed { i, c -> KeyDef(c.toString(), hint = "1234567890"[i]) }
        private val ENGLISH_LETTERS = listOf(
            TOP_LETTERS,
            accented("asdfghjkl"),
            listOf(SHIFT) + accented("zxcvbnm") + BACKSPACE,
        )
        private val CHINESE_LETTERS = listOf(
            TOP_LETTERS,
            chars("asdfghjkl"),
            listOf(HOMOPHONE) + chars("zxcvbnm") + BACKSPACE,
        )
        /** 同音鍵按下後，同一格改為注音鍵。 */
        private val ZHUYIN_ENTRY_LETTERS = CHINESE_LETTERS.dropLast(1) +
            listOf(listOf(ZHUYIN_ENTRY) + CHINESE_LETTERS.last().drop(1))
        private val SYMBOL_KEYS = listOf(
            chars("1234567890"),
            chars("@#$%&*-+()"),
            listOf(ALT) + chars("!\"':;/?") + BACKSPACE,
        )
        private val ALT_ROWS = listOf(
            chars("~`|•√π÷×{}"),
            listOf(KeyDef("tab", "⇥", char = '\t')) + chars("£¢€°^_=[]"),
            listOf(ALT) + chars("™®©¶\\<>") + BACKSPACE,
            bottomRow(KeyDef("„", function = true), KeyDef("…", function = true)),
        )
        /** 注音層各鍵對應的實體鍵。 */
        private val ZHUYIN_KEYS = listOf("1234567890-", "qwertyuiop", "asdfghjkl;", "zxcvbnm,./")
    }
}
