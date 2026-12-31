#ifndef BOSHIAMY_PORTABLE_FOCUS_HPP
#define BOSHIAMY_PORTABLE_FOCUS_HPP
#include "../tsf/com_support.hpp"

#include <oleacc.h>
#include <uiautomation.h>

#include <optional>
#include <string_view>

/** 目前輸入到哪個視窗、是不是密碼欄、游標在螢幕哪裡。 */
namespace boshiamy::portable {

struct Target {
    HWND window = nullptr, focus = nullptr;
    bool operator==(const Target& other) const { return window == other.window && focus == other.focus; }
    bool operator!=(const Target& other) const { return !(*this == other); }
};

/** 只讀系統已有的狀態，不等待對方程式，攔截鍵盤時可以直接呼叫。 */
inline Target current_target() {
    Target target{GetForegroundWindow()};
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (target.window && GetGUIThreadInfo(GetWindowThreadProcessId(target.window, nullptr), &info))
        target.focus = info.hwndFocus;
    return target;
}

/** 傳統編輯框自己標明的密碼欄；瀏覽器等自繪欄位要靠 FocusProbe。 */
inline bool is_password_edit(HWND window) {
    wchar_t name[64]{};
    if (!window || !GetClassNameW(window, name, static_cast<int>(std::size(name)))) return false;
    const std::wstring_view type(name);
    const bool edit = type == L"Edit" || type.find(L".EDIT.") != type.npos || type.find(L"RichEdit") != type.npos ||
        type.find(L"RICHEDIT") != type.npos;
    return edit && (GetWindowLongPtrW(window, GWL_STYLE) & ES_PASSWORD);
}

/**
 * 焦點換了就通知視窗。WPF 在同一個視窗裡換焦點時只發 UIA 事件，傳統的 WinEvent 收不到。
 * UIA 規定訂閱要放在沒有視窗的執行緒，否則可能和自己的選單互相等待。
 */
class FocusListener {
    class Handler final : public com::Object<com::Exposed<IUIAutomationFocusChangedEventHandler,
                                                          IID_IUIAutomationFocusChangedEventHandler>> {
        const HWND window_;
        const UINT message_;

    public:
        Handler(HWND window, UINT message) : window_(window), message_(message) {}
        HRESULT STDMETHODCALLTYPE HandleFocusChangedEvent(IUIAutomationElement*) override {
            PostMessageW(window_, message_, 0, 0);
            return S_OK;
        }
    };

    const HWND window_;
    const UINT message_;
    const win32::Handle stop_, thread_;

    static DWORD WINAPI run(void* self) {
        const auto& listener = *static_cast<FocusListener*>(self);
        const HANDLE stop = listener.stop_.get();
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
        {
            com::Ref<IUIAutomation> automation;
            const auto handler = com::adopt(new Handler(listener.window_, listener.message_));
            CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                             reinterpret_cast<void**>(automation.out()));
            // 從這裡開始不再使用 listener：訂閱可能比主程式結束得還晚。
            if (automation) automation->AddFocusChangedEventHandler(nullptr, handler);
            WaitForSingleObject(stop, INFINITE);
            if (automation) automation->RemoveFocusChangedEventHandler(handler);
        }
        CoUninitialize();
        return 0;
    }

public:
    FocusListener(HWND window, UINT message)
        : window_(window), message_(message), stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          thread_(CreateThread(nullptr, 0, run, this, 0, nullptr)) {}
    ~FocusListener() {
        SetEvent(stop_.get());
        // 取消訂閱要等別的程式回應；對方卡住時不陪它等。
        WaitForSingleObject(thread_.get(), 2000);
    }
};

/** 會等待對方程式回答的查詢；只能在畫面執行緒使用，不可在攔截鍵盤時呼叫。 */
class FocusProbe {
public:
    FocusProbe() {
        CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation,
                         reinterpret_cast<void**>(automation_.out()));
    }

    bool password() const {
        const auto element = focused();
        BOOL password = FALSE;
        return element && SUCCEEDED(element->get_CurrentIsPassword(&password)) && password;
    }

    /** 游標的螢幕座標；依序問系統游標、輔助功能的游標、文字範圍。都沒有時為空。 */
    std::optional<RECT> caret(const Target& target) const {
        for (const auto& found : {system_caret(target), accessible_caret(target), text_caret()})
            if (found) return found;
        return std::nullopt;
    }

private:
    com::Ref<IUIAutomation> automation_;

    static std::optional<RECT> usable(const RECT& rect) {
        const bool valid = rect.bottom > rect.top && rect.right >= rect.left && MonitorFromRect(&rect, MONITOR_DEFAULTTONULL);
        return valid ? std::optional(rect) : std::nullopt;
    }
    static std::optional<RECT> system_caret(const Target& target) {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (!GetGUIThreadInfo(GetWindowThreadProcessId(target.window, nullptr), &info)) return std::nullopt;
        // 主控台會留下已經關閉的視窗的游標；不屬於目前視窗的都不可信。
        if (!info.hwndCaret || GetAncestor(info.hwndCaret, GA_ROOT) != target.window) return std::nullopt;
        MapWindowPoints(info.hwndCaret, nullptr, reinterpret_cast<POINT*>(&info.rcCaret), 2);
        return usable(info.rcCaret);
    }
    static std::optional<RECT> accessible_caret(const Target& target) {
        com::Ref<IAccessible> caret;
        const HWND window = target.focus ? target.focus : target.window;
        if (FAILED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CARET), IID_IAccessible,
                                              reinterpret_cast<void**>(caret.out()))) || !caret) return std::nullopt;
        VARIANT self{};
        self.vt = VT_I4;
        self.lVal = CHILDID_SELF;
        long x = 0, y = 0, width = 0, height = 0;
        if (caret->accLocation(&x, &y, &width, &height, self) != S_OK) return std::nullopt;
        return usable({x, y, x + width, y + height});
    }
    com::Ref<IUIAutomationElement> focused() const {
        com::Ref<IUIAutomationElement> element;
        DWORD process = 0;
        GetWindowThreadProcessId(GetForegroundWindow(), &process);
        // 自己的視窗也要由這個執行緒回答，問了會互相等待。
        if (automation_ && process != GetCurrentProcessId()) automation_->GetFocusedElement(element.out());
        return element;
    }
    template <class Pattern>
    static com::Ref<Pattern> pattern(IUIAutomationElement* element, PATTERNID id, REFIID iid) {
        com::Ref<Pattern> result;
        element->GetCurrentPatternAs(id, iid, reinterpret_cast<void**>(result.out()));
        return result;
    }
    std::optional<RECT> text_caret() const {
        const auto element = focused();
        if (!element) return std::nullopt;
        com::Ref<IUIAutomationTextRange> range;
        BOOL active = FALSE;
        if (const auto text = pattern<IUIAutomationTextPattern2>(element, UIA_TextPattern2Id, IID_IUIAutomationTextPattern2))
            text->GetCaretRange(&active, range.out());
        if (!range) {
            com::Ref<IUIAutomationTextRangeArray> selected;
            const auto text = pattern<IUIAutomationTextPattern>(element, UIA_TextPatternId, IID_IUIAutomationTextPattern);
            if (text && SUCCEEDED(text->GetSelection(selected.out())) && selected) selected->GetElement(0, range.out());
        }
        if (!range) return std::nullopt;
        if (const auto found = first_rectangle(range)) return found;
        // 空的範圍沒有面積，改量游標所在的那個字。
        range->ExpandToEnclosingUnit(TextUnit_Character);
        return first_rectangle(range);
    }
    static std::optional<RECT> first_rectangle(IUIAutomationTextRange* range) {
        SAFEARRAY* bounds = nullptr;
        if (FAILED(range->GetBoundingRectangles(&bounds)) || !bounds) return std::nullopt;
        std::optional<RECT> result;
        double* values = nullptr;
        LONG last = -1;
        if (SUCCEEDED(SafeArrayGetUBound(bounds, 1, &last)) && last >= 3 &&
            SUCCEEDED(SafeArrayAccessData(bounds, reinterpret_cast<void**>(&values)))) {
            const RECT rect{static_cast<LONG>(values[0]), static_cast<LONG>(values[1]), static_cast<LONG>(values[0]),
                            static_cast<LONG>(values[1] + values[3])};
            result = usable(rect);
            SafeArrayUnaccessData(bounds);
        }
        SafeArrayDestroy(bounds);
        return result;
    }
};

} // namespace boshiamy::portable
#endif
