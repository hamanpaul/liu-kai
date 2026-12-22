#ifndef BOSHIAMY_LOOKUP_WINDOW_HPP
#define BOSHIAMY_LOOKUP_WINDOW_HPP
#include "../lookup.hpp"
#include "../recommended_codes.hpp"
#include "root_chart_window.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace boshiamy {
/** 查碼視窗：輸入字查碼、輸入碼查字；關閉後結束程式。 */
class LookupWindow : public WindowBase {
public:
    LookupWindow(HINSTANCE instance, const Dictionary& dictionary, RecommendedCodes recommended)
        : WindowBase(instance), lookup_(dictionary), recommended_(std::move(recommended)), chart_(instance) {}
    ~LookupWindow() { destroy(); }

    bool create() {
        if (!open(L"BoshiamyLookupWindowClass", L"嘸蝦米查碼", WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                  WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 520, 420))
            return false;
        constexpr DWORD list_style = WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT;
        // 位置由 layout() 決定；加上選單後的 WM_SIZE 會先排一次。
        query_ = add_child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 0, 0, kQuery, WS_EX_CLIENTEDGE);
        button_ = add_child(L"BUTTON", L"查詢", WS_TABSTOP, 0, 0, 0, 0, kQuery);
        language_ = add_child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 0, 0, kLanguage);
        results_ = add_child(L"LISTBOX", L"", list_style, 0, 0, 0, 0, kResults, WS_EX_CLIENTEDGE);
        status_ = add_child(L"STATIC", L"", 0, 0, 0, 0, 0, kStatus);
        if (!query_ || !button_ || !language_ || !results_ || !status_) return false;
        for (const HWND control : {query_, results_}) {
            const auto replacement = reinterpret_cast<LONG_PTR>(key_procedure);
            SetWindowLongPtrW(control, GWLP_USERDATA, SetWindowLongPtrW(control, GWLP_WNDPROC, replacement));
        }

        const HMENU menu = CreateMenu(), options = CreatePopupMenu(), modes = CreatePopupMenu();
        AppendMenuW(options, MF_CHECKED, kTopmost, L"保持最上層");
        AppendMenuW(options, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(options, MF_STRING, kRootChart, L"嘸蝦米字根表");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(options), L"功能");
        const wchar_t* const names[][2] = {
            {L"繁體中文", L"繁體中文"},
            {L"簡體中文", L"簡體中文"},
            {L"繁轉簡", L"打繁出簡"},
            {L"日本語", L"日文"},
        };
        int command = kFirstMode;
        for (const auto& [option, item] : names) {
            SendMessageW(language_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option));
            AppendMenuW(modes, command == kFirstMode ? MF_CHECKED : MF_STRING, command, item);
            ++command;
        }
        SendMessageW(language_, CB_SETCURSEL, 0, 0);
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(modes), L"輸入模式");
        SetMenu(hwnd(), menu);
        query_clipboard();
        return true;
    }

private:
    enum {
        kQuery = 1001, // 輸入框與查詢按鈕共用，以通知碼區分。
        kLanguage,
        kTopmost,
        kResults,
        kStatus,
        kFirstMode = 1101,
        kLastMode = 1104,
        kRootChart = 1201,
    };

    Lookup lookup_;
    RecommendedCodes recommended_;
    RootChartWindow chart_;
    HWND query_ = nullptr, button_ = nullptr, language_ = nullptr, results_ = nullptr, status_ = nullptr;
    std::vector<std::wstring> rows_; // 各列的文字；分隔列是空字串。
    bool topmost_ = true;

    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) override {
        if (message == WM_COMMAND) command(LOWORD(wparam), HIWORD(wparam));
        else if (message == WM_SIZE) layout(LOWORD(lparam), HIWORD(lparam));
        else return default_handle(message, wparam, lparam);
        return 0;
    }
    void closed() override { PostQuitMessage(0); }

    void command(int id, int notification) {
        if (id == kQuery && notification == BN_CLICKED) submit();
        else if (id == kQuery && notification == EN_CHANGE) search_live();
        else if (id == kLanguage && notification == CBN_SELCHANGE) select_mode(mode());
        else if (id >= kFirstMode && id <= kLastMode) select_mode(id - kFirstMode);
        else if (id == kTopmost) toggle_topmost();
        else if (id == kRootChart && chart_.create(hwnd())) chart_.show();
        else if (id == kResults && (notification == LBN_SELCHANGE || notification == LBN_DBLCLK)) activate();
    }

    void layout(int width, int height) {
        MoveWindow(query_, 12, 12, width - 272, 27, TRUE);
        MoveWindow(button_, width - 210, 12, 72, 27, TRUE);
        MoveWindow(language_, width - 130, 12, 118, 150, TRUE);
        MoveWindow(results_, 12, 50, width - 24, height - 80, TRUE);
        MoveWindow(status_, 12, height - 24, width - 24, 18, TRUE);
    }

    /** 輸入框與結果清單的按鍵：Enter 執行，方向鍵都用來選結果。原本的程序存在控制項的 USERDATA。 */
    static LRESULT CALLBACK key_procedure(HWND control, UINT message, WPARAM wparam, LPARAM lparam) {
        auto& self = static_cast<LookupWindow&>(*from(GetParent(control)));
        const bool in_query = control == self.query_;
        if (message == WM_KEYDOWN) {
            if (wparam == VK_RETURN || (in_query && wparam == VK_SPACE)) {
                in_query ? self.submit() : self.activate();
                return 0;
            }
            const int step = wparam == VK_DOWN ? 1
                : wparam == VK_UP              ? -1
                : wparam == VK_NEXT            ? 10
                : wparam == VK_PRIOR           ? -10
                                               : 0;
            if (step) {
                if (in_query) SetFocus(self.results_);
                self.select(std::max(0, self.selected()) + step, step);
                return 0;
            }
        }
        if (in_query && message == WM_CHAR && (wparam == L' ' || wparam == L'\r' || wparam == L'\n')) return 0;
        const auto original = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(control, GWLP_USERDATA));
        return CallWindowProcW(original, control, message, wparam, lparam);
    }

    void toggle_topmost() {
        topmost_ = !topmost_;
        SetWindowPos(hwnd(), topmost_ ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        CheckMenuItem(GetMenu(hwnd()), kTopmost, topmost_ ? MF_CHECKED : MF_UNCHECKED);
    }
    int mode() const { return static_cast<int>(SendMessageW(language_, CB_GETCURSEL, 0, 0)); }
    void select_mode(int mode) {
        SendMessageW(language_, CB_SETCURSEL, mode, 0);
        CheckMenuRadioItem(GetSubMenu(GetMenu(hwnd()), 1), kFirstMode, kLastMode, kFirstMode + mode, MF_BYCOMMAND);
        search_live();
    }

    int selected() const { return static_cast<int>(SendMessageW(results_, LB_GETCURSEL, 0, 0)); }
    /** 選到分隔列時往 step 的方向多走一格；分隔列前後一定有結果。 */
    void select(int row, int step) {
        if (rows_.empty()) return;
        row = std::clamp(row, 0, static_cast<int>(rows_.size()) - 1);
        if (rows_[row].empty()) row += step < 0 ? -1 : 1;
        SendMessageW(results_, LB_SETCURSEL, row, 0);
    }
    /** 改查選取的文字。 */
    void activate() {
        const int row = selected();
        if (row < 0 || rows_[row].empty()) return;
        const std::wstring text = rows_[row];
        SetWindowTextW(query_, text.c_str());
        search(text, false);
        SetFocus(query_);
        SendMessageW(query_, EM_SETSEL, 0, -1);
    }

    void submit() {
        const std::wstring query = window_text(query_);
        if (!query.empty() || !query_clipboard()) search(query, false);
    }
    /** 剪貼簿有文字就拿來查。 */
    bool query_clipboard() {
        std::wstring text;
        if (!OpenClipboard(nullptr)) return false;
        const HANDLE data = GetClipboardData(CF_UNICODETEXT);
        if (const auto* locked = static_cast<const wchar_t*>(GlobalLock(data))) {
            text = locked;
            GlobalUnlock(data);
        }
        CloseClipboard();
        if (text.empty()) return false;
        SetWindowTextW(query_, text.c_str());
        search(text, false);
        return true;
    }
    void search_live() {
        const std::wstring query = window_text(query_);
        if (query.empty()) clear();
        else search(query, true);
    }

    void clear() {
        rows_.clear();
        SendMessageW(results_, LB_RESETCONTENT, 0, 0);
    }
    void add(std::wstring text, const std::wstring& label) {
        rows_.push_back(std::move(text));
        SendMessageW(results_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    static std::wstring upper(const std::string& code) {
        std::wstring text = win32::to_wide(code);
        for (wchar_t& character : text)
            if (character >= L'a' && character <= L'z') character -= L'a' - L'A';
        return text;
    }
    static bool is_code(const std::wstring& query) {
        constexpr std::wstring_view characters =
            L"0123456789;/-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ,.'[]?*";
        // 數字與 ; / - 只會出現在第一個字根之後。
        const auto first = characters.find(query[0]);
        return first != characters.npos && first >= 13 && query.find_first_not_of(characters) == query.npos;
    }
    void search(const std::wstring& query, bool live) {
        clear();
        if (query.empty()) {
            SetWindowTextW(status_, L"請輸入文字或字根");
            return;
        }
        std::string text = win32::to_utf8(query);
        if (text.empty()) {
            SetWindowTextW(status_, L"無法讀取輸入文字");
            return;
        }
        const auto mode = static_cast<Mode>(this->mode());
        if (is_code(query)) search_code(std::move(text), mode, live);
        else search_text(text, query, mode);
        const auto count = rows_.size() - std::count(rows_.begin(), rows_.end(), L"");
        SetWindowTextW(status_, count ? (std::to_wstring(count) + L" 筆結果").c_str() : L"查無資料");
        select(0, 1);
    }
    void search_code(std::string code, Mode mode, bool live) {
        for (char& character : code)
            if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
        const bool pattern = code.find_first_of("?*") != code.npos;
        std::vector<LookupResult> found;
        if (!pattern && !live) found = lookup_.lookup_code(code, mode);
        if (found.empty()) found = lookup_.match(pattern ? code : code + "*", mode);
        for (const LookupResult& result : found) {
            const std::wstring text = win32::to_wide(result.text);
            add(text, upper(result.code) + L"    " + text);
        }
    }
    void search_text(const std::string& value, const std::wstring& text, Mode mode) {
        const auto codes = lookup_.text(value, mode);
        const auto derived = lookup_.derived_text(value, mode);
        const std::string recommended = recommended_.get(value, mode);
        for (const std::string& code : codes)
            add(text, text + L"    " + upper(code) + (code == recommended ? L" ＊" : L""));
        if (!codes.empty() && !derived.empty()) add(L"", L"── 輔助選字衍生碼 ──");
        for (const LookupResult& result : derived) add(text, L"  " + upper(result.code) + L"    " + text);
    }
};
} // namespace boshiamy
#endif
