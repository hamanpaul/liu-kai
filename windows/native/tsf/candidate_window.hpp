#ifndef BOSHIAMY_CANDIDATE_WINDOW_HPP
#define BOSHIAMY_CANDIDATE_WINDOW_HPP

#include "../composition_display.hpp"
#include "../engine.hpp"
#include "../win32.hpp"

#include <array>
#include <mutex>
#include <utility>

namespace boshiamy {

// Some MinGW SDK versions expose these only when _WIN32_WINNT is set to
// Windows 8; keep the documented WinEvent values available to this header.
inline constexpr DWORD candidate_ime_show_event = 0x8027;
inline constexpr DWORD candidate_ime_hide_event = 0x8028;
inline constexpr DWORD candidate_ime_change_event = 0x8029;

// A non-activating, owned Win32 popup for TSF composition and candidate UI.
// Coordinates passed to update() are physical screen pixels. The owner should
// be the HWND obtained from ITfContextView::GetWnd (or the focused HWND fallback).
class CandidateWindow {
public:
    static constexpr int viewport_control_id = 0x4201;

    explicit CandidateWindow(HWND owner = nullptr) : owner_(owner), instance_(acquire_class()) {
        if (!instance_) return;
        hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, class_name, L"嘸蝦米候選視窗",
                                WS_POPUP | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1, 1, owner_, nullptr,
                                instance_, this);
        SetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner_));
        // 上層沒有建立成功時，子視窗也會建立失敗。
        composition_label_ = create_child(hwnd_, SS_LEFT);
        viewport_ = create_child(hwnd_, WS_CLIPCHILDREN, viewport_control_id);
        bool complete = composition_label_ && subclass(viewport_);
        for (HWND& label : labels_) {
            label = create_child(viewport_, SS_LEFT);
            complete = subclass(label) && complete;
        }
        if (!complete) destroy();
    }

    CandidateWindow(const CandidateWindow&) = delete;
    CandidateWindow& operator=(const CandidateWindow&) = delete;

    ~CandidateWindow() { destroy(); }

    HWND hwnd() const { return hwnd_; }
    HWND viewport_hwnd() const { return viewport_; }
    bool visible() const { return hwnd_ && IsWindowVisible(hwnd_); }
    HWND owner() const { return owner_; }

    /** 有組字時顯示候選清單；沒有組字而有拆碼提示時只顯示提示文字。 */
    void update(const Outcome& outcome, const RECT& anchor, UINT dpi, const RECT& work) {
        if (!hwnd_) return;
        const bool hint = outcome.composition.empty();
        const int work_width = work.right - work.left;
        const int work_height = work.bottom - work.top;
        if ((hint && outcome.hint.empty()) || dpi == 0 || anchor.right < anchor.left ||
            anchor.bottom <= anchor.top || work_width <= 0 || work_height <= 0) {
            hide();
            return;
        }
        official_ = !hint;
        std::wstring text = win32::to_wide(composition_display(hint ? outcome.hint : outcome.composition));
        if (hint && text.empty()) {
            hide();
            return;
        }
        if (hint) {
            const HintKind kind = outcome.hint_kind;
            text = (kind == HintKind::Recommended ? L"建議碼："
                    : kind == HintKind::All       ? L"所有拆碼："
                                                  : L"最簡碼：") + text;
        }
        dpi_ = static_cast<int>(dpi);
        update_font();
        SetWindowTextW(hwnd_, ((hint ? L"嘸蝦米拆碼提示：" : L"嘸蝦米組字：") + text).c_str());
        SetWindowTextW(composition_label_, text.c_str());
        if (!hint) ShowWindow(composition_label_, SW_HIDE);

        const std::size_t count = hint ? 0 : std::min(outcome.candidates.size(), labels_.size());
        const auto& page_starts = outcome.candidate_page_indices;
        selected_ = outcome.candidate_selection -
            (outcome.page < page_starts.size() ? page_starts[outcome.page] : outcome.page * 10);
        if (selected_ >= count) selected_ = 0;
        // 內容完全相同才保留捲動位置。
        bool same = outcome.page == page_ && text == composition_;
        for (std::size_t i = 0; i < labels_.size(); ++i) {
            std::wstring row;
            if (i < count) row = std::to_wstring(i) + L" " + display_text(outcome.candidates[i]);
            same = same && row == rows_[i];
            rows_[i] = std::move(row);
            SetWindowTextW(labels_[i], rows_[i].c_str());
            if (i >= count) ShowWindow(labels_[i], SW_HIDE);
        }

        // Candidate frame, or one physical pixel at every monitor scale for a hint.
        const int pad = hint ? px(6) + 1 : px(3);
        int header = 0, width, height, bar = 0;
        if (hint) {
            const Ruler ruler(*this);
            const int widest = std::min(px(320), work_width);
            width = std::min(widest, std::max(px(72), ruler.width(text) + pad * 2));
            header = ruler.height(text, width - pad * 2) + px(3) * 2;
            height = std::min(std::max(px(48), pad * 2 + header), work_height);
            heights_.fill(0);
        } else {
            const Ruler ruler(*this);
            int widest = 0;
            for (const Candidate& entry : outcome.layout_candidates ? *outcome.layout_candidates : outcome.candidates)
                widest = std::max(widest, ruler.width(display_text(entry)));
            const bool fast_code_preview =
                outcome.mode == Mode::Fast && outcome.query_preview && outcome.query == QueryStage::None;
            const int slots = std::max(outcome.page > 0 ? 10 : 5, static_cast<int>(count));
            width = std::min(work_width, std::max(px(fast_code_preview ? 72 : 91), std::min(px(320), px(72) + widest)));
            int total = measure_rows(ruler, width - pad * 2);
            height = std::min(work_height, pad * 2 + std::max(slots * px(24), total) - 1);
            if (width <= pad * 2 || height <= pad * 2) {
                hide();
                return;
            }
            // The final one-pixel row tail is blank padding under the official
            // three-pixel frame, so it must not create a scrollbar for ten rows.
            if (total > height - pad * 2 + 1) {
                bar = scrollbar_width();
                total = measure_rows(ruler, width - pad * 2 - bar);
            }
            total_height_ = total;
        }
        composition_ = std::move(text);
        page_ = outcome.page;
        if (!same) scroll_offset_ = 0;
        row_width_ = std::max(1, width - pad * 2 - bar);
        viewport_height_ = std::max(0, height - pad * 2 - header);
        scroll_max_ = bar ? total_height_ - viewport_height_ - 1 : 0;
        scroll_offset_ = std::min(scroll_offset_, scroll_max_);

        const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
        const LONG_PTR wanted = bar ? style | WS_VSCROLL : style & ~static_cast<LONG_PTR>(WS_VSCROLL);
        if (style != wanted) {
            SetWindowLongPtrW(hwnd_, GWL_STYLE, wanted);
            SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
        const SCROLLINFO scroll{sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS, 0, bar ? total_height_ - 1 : 0,
                                static_cast<UINT>(bar ? viewport_height_ : 0), scroll_offset_};
        SetScrollInfo(hwnd_, SB_VERT, &scroll, TRUE);

        const LONG x = anchor.left + (hint ? 0 : px(5));
        LONG y = anchor.bottom + (hint ? 0 : px(8));
        if (y + height > work.bottom) y = anchor.top - height;
        const bool was_visible = visible();
        RECT before{}, after{};
        GetWindowRect(hwnd_, &before);
        if (!SetWindowPos(hwnd_, HWND_TOPMOST, std::clamp(x, work.left, work.right - width),
                          std::clamp(y, work.top, work.bottom - height), width, height,
                          SWP_NOACTIVATE | SWP_NOOWNERZORDER)) return;
        if (hint) {
            MoveWindow(composition_label_, pad, pad, row_width_, header, TRUE);
            ShowWindow(composition_label_, SW_SHOWNOACTIVATE);
        }
        MoveWindow(viewport_, pad, pad + header, row_width_, viewport_height_, TRUE);
        layout_rows();
        // Selection can change while the labels keep identical text and size;
        // invalidating only the parent does not repaint their custom highlights.
        for (std::size_t i = 0; i < count; ++i) InvalidateRect(labels_[i], nullptr, TRUE);
        if (hint)
            SetWindowPos(composition_label_, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        InvalidateRect(hwnd_, nullptr, TRUE);
        if (!was_visible) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        if (!visible()) return;
        GetWindowRect(hwnd_, &after);
        if (!std::exchange(ime_visible_, true)) notify(candidate_ime_show_event, hwnd_);
        else if (was_visible && !EqualRect(&before, &after)) notify(candidate_ime_change_event, hwnd_);
    }

    void hide() {
        if (!hwnd_) return;
        scroll_offset_ = 0;
        wheel_remainder_ = 0;
        SetScrollPos(hwnd_, SB_VERT, 0, TRUE);
        if (visible()) ShowWindow(hwnd_, SW_HIDE);
        if (!visible()) report_hidden(hwnd_);
    }

    // Called by the TSF owner when its context loses focus; popup HWNDs using
    // WS_EX_NOACTIVATE do not receive the owner's focus notifications themselves.
    void on_focus_lost() { hide(); }

    void destroy() {
        if (hwnd_ && IsWindow(hwnd_)) {
            hide();
            DestroyWindow(hwnd_);
        }
        forget_windows();
        if (font_) DeleteObject(std::exchange(font_, nullptr));
        if (std::exchange(instance_, nullptr)) release_class();
    }

private:
    static constexpr const wchar_t* class_name = L"BoshiamyCandidateWindow";

    /** 量測文字用的 DC，期間選用目前的字型。 */
    struct Ruler {
        const CandidateWindow& owner;
        HDC dc = GetDC(owner.hwnd_);
        HGDIOBJ previous = SelectObject(dc, owner.font_);

        explicit Ruler(const CandidateWindow& window) : owner(window) {}
        Ruler(const Ruler&) = delete;
        ~Ruler() {
            SelectObject(dc, previous);
            ReleaseDC(owner.hwnd_, dc);
        }
        int width(std::wstring_view text) const {
            SIZE size{};
            GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &size);
            return size.cx;
        }
        int height(std::wstring_view text, int width) const {
            RECT measured{0, 0, std::max(1, width), 0};
            TEXTMETRICW metrics{owner.px(18)};
            DrawTextW(dc, text.data(), static_cast<int>(text.size()), &measured,
                      DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            GetTextMetricsW(dc, &metrics);
            return std::max(measured.bottom, metrics.tmHeight);
        }
    };

    static std::wstring display_text(const Candidate& candidate) {
        return win32::to_wide(candidate_display_text(candidate));
    }
    static void notify(DWORD event, HWND window) { NotifyWinEvent(event, window, OBJID_CLIENT, CHILDID_SELF); }
    void report_hidden(HWND window) {
        if (std::exchange(ime_visible_, false)) notify(candidate_ime_hide_event, window);
    }
    int px(int dip) const { return std::max(1, MulDiv(dip, dpi_, 96)); }
    int scrollbar_width() const {
        // 舊版 Windows 沒有這個函式。
        const auto address = GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetSystemMetricsForDpi");
        const auto metric = reinterpret_cast<int(WINAPI*)(int, UINT)>(reinterpret_cast<void*>(address));
        return metric ? std::max(1, metric(SM_CXVSCROLL, dpi_)) : px(GetSystemMetrics(SM_CXVSCROLL));
    }

    /** 重算每列高度並回傳總高；一行放不下的候選才換行。 */
    int measure_rows(const Ruler& ruler, int available) {
        const int text_width = std::max(1, available - px(34) - px(1));
        int total = 0;
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto text = std::wstring_view(rows_[i]).substr(rows_[i].empty() ? 0 : 2);
            heights_[i] = rows_[i].empty() ? 0 : px(24);
            if (ruler.width(text) > text_width)
                heights_[i] = std::max(heights_[i], ruler.height(text, text_width) + px(2));
            total += heights_[i];
        }
        return total;
    }

    void layout_rows() {
        int top = -scroll_offset_;
        for (std::size_t i = 0; i < labels_.size(); ++i) {
            const int height = heights_[i];
            const bool shown = height > 0 && top + height > 0 && top < viewport_height_;
            if (shown) MoveWindow(labels_[i], 0, top, row_width_, height, TRUE);
            ShowWindow(labels_[i], shown ? SW_SHOWNOACTIVATE : SW_HIDE);
            top += height;
        }
    }

    void scroll_to(int requested) {
        const int next = std::clamp(requested, 0, scroll_max_);
        if (next == scroll_offset_) return;
        scroll_offset_ = next;
        SetScrollPos(hwnd_, SB_VERT, next, TRUE);
        layout_rows();
        InvalidateRect(hwnd_, nullptr, TRUE);
    }
    void scroll_by_wheel(int delta) {
        if (scroll_max_ <= 0) return;
        wheel_remainder_ += delta;
        const int notches = wheel_remainder_ / WHEEL_DELTA;
        wheel_remainder_ %= WHEEL_DELTA;
        scroll_to(scroll_offset_ - notches * px(48));
    }
    void scroll_by_bar(WORD request) {
        SCROLLINFO info{sizeof(info), SIF_TRACKPOS};
        switch (request) {
        case SB_LINEUP: return scroll_to(scroll_offset_ - px(20));
        case SB_LINEDOWN: return scroll_to(scroll_offset_ + px(20));
        case SB_PAGEUP: return scroll_to(scroll_offset_ - viewport_height_);
        case SB_PAGEDOWN: return scroll_to(scroll_offset_ + viewport_height_);
        case SB_TOP: return scroll_to(0);
        case SB_BOTTOM: return scroll_to(scroll_max_);
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:
            if (GetScrollInfo(hwnd_, SB_VERT, &info)) scroll_to(info.nTrackPos);
        }
    }

    void paint_background(HWND window, HDC dc) const {
        RECT rect{};
        GetClientRect(window, &rect);
        FillRect(dc, &rect, GetSysColorBrush(COLOR_WINDOW));
        const COLORREF previous = SetDCBrushColor(dc, official_ ? RGB(41, 171, 226) : RGB(0, 120, 215));
        for (int left = official_ ? px(3) : 1; left > 0 && !IsRectEmpty(&rect); --left) {
            FrameRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            InflateRect(&rect, -1, -1);
        }
        SetDCBrushColor(dc, previous);
    }

    void paint_row(HWND window, HDC dc, std::size_t index) const {
        RECT bounds{};
        if (!dc || !GetClientRect(window, &bounds)) return;
        FillRect(dc, &bounds, GetSysColorBrush(COLOR_WINDOW));
        const std::wstring& row = rows_[index];
        if (row.empty()) return;
        const int saved = SaveDC(dc);
        SelectObject(dc, font_);
        SetBkMode(dc, TRANSPARENT);
        const bool selected = index == selected_;
        // 文字與選取底色都比列高少一點，對齊原廠畫面。
        const LONG bottom = bounds.bottom - px(2);
        const RECT highlight{px(34), 0, bounds.right, std::max(0L, bottom)};
        if (selected) {
            SetDCBrushColor(dc, RGB(0, 109, 199));
            FillRect(dc, &highlight, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
        RECT number{px(7), -px(2), px(34), bottom};
        SetTextColor(dc, RGB(180, 180, 180));
        DrawTextW(dc, row.data(), 1, &number, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        RECT text{px(34), -px(2), bounds.right, bottom};
        SetTextColor(dc, selected ? RGB(255, 255, 255) : RGB(0, 0, 0));
        DrawTextW(dc, row.data() + 2, static_cast<int>(row.size()) - 2, &text,
                  (heights_[index] > px(24) ? DT_WORDBREAK : DT_SINGLELINE | DT_VCENTER) | DT_NOPREFIX);
        RestoreDC(dc, saved);
    }

    /** 回答 WM_CTLCOLORSTATIC。 */
    static LRESULT control_colors(WPARAM dc, int text, int background) {
        SetTextColor(reinterpret_cast<HDC>(dc), GetSysColor(text));
        SetBkColor(reinterpret_cast<HDC>(dc), GetSysColor(background));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(background));
    }

    static CandidateWindow* from(HWND window) {
        return reinterpret_cast<CandidateWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    }

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        CandidateWindow* const self = from(window);
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        switch (message) {
        case WM_MOUSEWHEEL:
            self->scroll_by_wheel(GET_WHEEL_DELTA_WPARAM(wparam));
            return 0;
        case WM_VSCROLL:
            self->scroll_by_bar(LOWORD(wparam));
            return 0;
        case WM_CTLCOLORSTATIC:
            return control_colors(wparam, COLOR_WINDOWTEXT, COLOR_WINDOW);
        case WM_ACTIVATE:
            if (LOWORD(wparam) != WA_INACTIVE) break;
            self->hide();
            return 0;
        case WM_WINDOWPOSCHANGED:
            // 視窗也可能不經過 hide() 就被系統或擁有者隱藏。
            if (reinterpret_cast<const WINDOWPOS*>(lparam)->flags & SWP_HIDEWINDOW && !IsWindowVisible(window))
                self->report_hidden(window);
            break;
        case WM_ERASEBKGND:
            self->paint_background(window, reinterpret_cast<HDC>(wparam));
            return 1;
        case WM_NCDESTROY:
            self->report_hidden(window);
            self->forget_windows();
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    /** viewport 與各列候選共用；其餘訊息交還 STATIC 原本的處理函式。 */
    static LRESULT CALLBACK child_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        const HWND root = GetAncestor(window, GA_ROOT);
        CandidateWindow* const self = from(root);
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (message == WM_MOUSEWHEEL) return SendMessageW(root, message, wparam, lparam);
        const auto& labels = self->labels_;
        const std::size_t index = std::find(labels.begin(), labels.end(), window) - labels.begin();
        if (index == labels.size()) {
            // STATIC 改文字或字型時會立刻自己畫一次，底色要和第一列原本的樣子一致。
            const HWND control = reinterpret_cast<HWND>(lparam);
            if (message == WM_CTLCOLORSTATIC)
                return control == labels[0] && IsWindowVisible(control)
                    ? control_colors(wparam, COLOR_HIGHLIGHTTEXT, COLOR_HIGHLIGHT)
                    : control_colors(wparam, COLOR_WINDOWTEXT, COLOR_WINDOW);
        } else if (message == WM_PAINT) {
            PAINTSTRUCT paint{};
            self->paint_row(window, BeginPaint(window, &paint), index);
            EndPaint(window, &paint);
            return 0;
        } else if (message == WM_PRINTCLIENT || message == WM_PRINT) {
            self->paint_row(window, reinterpret_cast<HDC>(wparam), index);
            return 0;
        } else if (message == WM_ERASEBKGND) {
            return 1;
        }
        return CallWindowProcW(self->static_proc_, window, message, wparam, lparam);
    }

    HWND create_child(HWND parent, DWORD style, INT_PTR id = 0) const {
        return CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, parent,
                               reinterpret_cast<HMENU>(id), instance_, nullptr);
    }
    bool subclass(HWND child) {
        const auto previous = SetWindowLongPtrW(child, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&child_proc));
        if (previous) static_proc_ = reinterpret_cast<WNDPROC>(previous);
        return previous;
    }
    void forget_windows() {
        hwnd_ = composition_label_ = viewport_ = nullptr;
        labels_.fill(nullptr);
    }

    void update_font() {
        const UINT key = static_cast<UINT>(dpi_) * 2 + official_;
        if (font_key_ == key) return;
        const HFONT next = CreateFontW(-MulDiv(official_ ? 14 : 10, dpi_, 72), 0, 0, 0,
            official_ ? FW_MEDIUM : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
            official_ ? L"Microsoft JhengHei" : L"Microsoft JhengHei UI");
        if (!next) return;
        SendMessageW(composition_label_, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        for (HWND label : labels_) SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        if (const HFONT previous = std::exchange(font_, next)) DeleteObject(previous);
        font_key_ = key;
    }

    /** 視窗類別由所有候選視窗共用，最後一個釋放時才取消註冊，DLL 才能安全卸載。 */
    struct Registration {
        std::mutex mutex;
        HINSTANCE instance = nullptr;
        std::size_t references = 0;
    };
    static Registration& registration() {
        static Registration shared;
        return shared;
    }
    static HINSTANCE acquire_class() {
        Registration& shared = registration();
        const std::lock_guard<std::mutex> lock(shared.mutex);
        if (shared.references == 0) {
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(&window_proc), &module)) return nullptr;
            WNDCLASSEXW cls{sizeof(cls)}, existing{sizeof(existing)};
            cls.lpfnWndProc = window_proc;
            cls.hInstance = module;
            cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
            cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
            cls.lpszClassName = class_name;
            // 同名類別已存在時，確定是同一份程式註冊的才沿用。
            if (!RegisterClassExW(&cls) &&
                (GetLastError() != ERROR_CLASS_ALREADY_EXISTS || !GetClassInfoExW(module, class_name, &existing) ||
                 existing.lpfnWndProc != window_proc || existing.hInstance != module)) return nullptr;
            shared.instance = module;
        }
        ++shared.references;
        return shared.instance;
    }
    static void release_class() {
        Registration& shared = registration();
        const std::lock_guard<std::mutex> lock(shared.mutex);
        if (--shared.references == 0) UnregisterClassW(class_name, shared.instance);
    }

    HWND owner_;
    HINSTANCE instance_;
    HWND hwnd_ = nullptr;
    HWND composition_label_ = nullptr;
    HWND viewport_ = nullptr;
    std::array<HWND, 10> labels_{};
    WNDPROC static_proc_ = nullptr;
    HFONT font_ = nullptr;
    UINT font_key_ = 0;
    int dpi_ = 96;
    // 候選清單用原廠樣式，拆碼提示用細框。
    bool official_ = false;
    bool ime_visible_ = false;

    // 目前顯示的內容；每列是「編號 候選」，沒有用到的列為空字串、高度 0。
    std::wstring composition_;
    std::size_t page_ = 0;
    std::array<std::wstring, 10> rows_;
    std::array<int, 10> heights_{};
    std::size_t selected_ = 0;
    int row_width_ = 0;
    int viewport_height_ = 0;
    int total_height_ = 0;
    int scroll_max_ = 0;
    int scroll_offset_ = 0;
    int wheel_remainder_ = 0;
};

} // namespace boshiamy
#endif
