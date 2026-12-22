#ifndef BOSHIAMY_WINDOW_BASE_HPP
#define BOSHIAMY_WINDOW_BASE_HPP
#include "../win32.hpp"

#include <string>

namespace boshiamy {
struct Box { int x, y, width, height; };

/** 一個最上層視窗：註冊類別、把訊息轉給物件，視窗消失後可以再建立一次。衍生類別的解構子要呼叫 destroy()。 */
class WindowBase {
public:
    WindowBase(const WindowBase&) = delete;
    WindowBase& operator=(const WindowBase&) = delete;

    HWND hwnd() const { return hwnd_; }
    void show(int command = SW_SHOWNORMAL) {
        ShowWindow(hwnd_, command);
        UpdateWindow(hwnd_);
    }

protected:
    explicit WindowBase(HINSTANCE instance) : instance_(instance) {}
    ~WindowBase() = default;

    virtual LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) = 0;
    /** 視窗已經消失。 */
    virtual void closed() {}

    bool open(const wchar_t* class_name, const wchar_t* title, DWORD extended_style, DWORD style, int x, int y,
              int width, int height, HWND owner = nullptr) {
        WNDCLASSEXW window_class{sizeof(window_class)};
        window_class.lpfnWndProc = procedure;
        window_class.hInstance = instance_;
        window_class.hIcon = window_class.hIconSm = LoadIconW(instance_, MAKEINTRESOURCEW(101));
        window_class.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        window_class.lpszClassName = class_name;
        if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        return CreateWindowExW(extended_style, class_name, title, style, x, y, width, height, owner, nullptr,
                               instance_, this) != nullptr;
    }
    HWND add_child(const wchar_t* class_name, const wchar_t* text, DWORD style, int id, DWORD extended_style = 0,
                   const Box& box = {}) {
        return CreateWindowExW(extended_style, class_name, text, WS_CHILD | WS_VISIBLE | style, box.x, box.y,
                               box.width, box.height, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                               instance_, nullptr);
    }
    void destroy() {
        if (hwnd_) DestroyWindow(hwnd_);
    }
    LRESULT default_handle(UINT message, WPARAM wparam, LPARAM lparam) {
        return DefWindowProcW(hwnd_, message, wparam, lparam);
    }
    static WindowBase* from(HWND window) {
        return reinterpret_cast<WindowBase*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    }

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* created = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created->lpCreateParams));
            from(window)->hwnd_ = window;
        }
        WindowBase* const self = from(window);
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        const LRESULT result = self->handle(message, wparam, lparam);
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
            self->closed();
        }
        return result;
    }

    HINSTANCE instance_;
    HWND hwnd_ = nullptr;
};

/** lparam 可以是數值或指標。 */
template <class Value = LPARAM> int send_message(HWND window, UINT message, WPARAM wparam = 0, Value lparam = 0) {
    return SendMessageW(window, message, wparam, (LPARAM)lparam);
}
inline std::wstring window_text(HWND window) {
    std::wstring text(GetWindowTextLengthW(window) + 1, L'\0');
    text.resize(GetWindowTextW(window, text.data(), text.size()));
    return text;
}

/** dialog 不為空時由它處理 Tab、Enter 等對話框按鍵。 */
inline int run_message_loop(const WindowBase* dialog = nullptr) {
    MSG message{};
    BOOL received;
    while ((received = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (dialog && dialog->hwnd() && IsDialogMessageW(dialog->hwnd(), &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return received < 0 ? 1 : message.wParam;
}
} // namespace boshiamy
#endif
