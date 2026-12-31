#include <windows.h>
#include <initguid.h>

#include "../build_info.hpp"
#include "../engine_loader.hpp"
#include "../tsf/candidate_window.hpp"
#include "../tsf/language_bar.hpp"
#include "focus.hpp"
#include "paths.hpp"
#include "session.hpp"

#include <shellapi.h>

#include <atomic>
#include <mutex>

namespace {
using namespace boshiamy;
using portable::Target;

constexpr const wchar_t* kTitle = L"嘸．改 免安裝版";
constexpr ULONG_PTR kOwnInput = 0x4c69754b; // 自己送出的字，攔截時要放行。
constexpr UINT kRefresh = WM_APP + 1, kTray = WM_APP + 2, kFocus = WM_APP + 3, kExit = 0x7ff0;
constexpr UINT_PTR kRelocate = 1;

int fail(const std::wstring& message) {
    MessageBoxW(nullptr, message.c_str(), kTitle, MB_OK | MB_ICONERROR);
    return 1;
}
bool pressed(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }

/** 以 Unicode 送字，不受對方的鍵盤配置影響。 */
void send_text(const std::wstring& text) {
    std::vector<INPUT> input;
    input.reserve(text.size() * 2);
    for (const wchar_t unit : text) {
        INPUT key{};
        key.type = INPUT_KEYBOARD;
        key.ki = {0, unit, KEYEVENTF_UNICODE, 0, kOwnInput};
        input.push_back(key);
        key.ki.dwFlags |= KEYEVENTF_KEYUP;
        input.push_back(key);
    }
    if (!input.empty()) SendInput(static_cast<UINT>(input.size()), input.data(), sizeof(INPUT));
}

/**
 * 兩個執行緒：攔截鍵盤的執行緒只查表與送字，系統規定要很快回應；
 * 畫面、圖示與詢問其他程式的工作都在視窗執行緒，就算對方沒有回應也不會卡住打字。
 */
class App {
public:
    App(HINSTANCE instance, std::filesystem::path directory, Engine engine, const Settings& settings)
        : instance_(instance), directory_(std::move(directory)), session_(std::move(engine), settings) {}

    int run(bool first_time) {
        self_ = this;
        taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
        WNDCLASSW type{};
        type.lpfnWndProc = window_proc;
        type.hInstance = instance_;
        type.lpszClassName = L"LiuKaiPortable";
        RegisterClassW(&type);
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW, type.lpszClassName, kTitle, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                  instance_, nullptr);
        if (!window_) return fail(L"無法建立視窗。");
        menu_ = com::adopt(new LanguageBarItem(
            GUID{}, [this](MenuCommand command) { return menu_command(command); }, {}, {},
            [this](HMENU menu, POINT point, const RECT*) { return show_menu(menu, point); }));
        stamp_ = written(directory_ / L"settings.conf");
        add_icon(first_time);

        // 等攔截真的裝好才算啟動成功。
        std::unique_ptr<void, decltype(&CloseHandle)> ready(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
        DWORD thread_id = 0;
        const auto start = [](void* event) -> DWORD { return self_->keyboard_thread(event); };
        const win32::Handle thread(CreateThread(nullptr, 0, start, ready.get(), 0, &thread_id));
        if (!thread || !ready) return fail(L"無法啟動鍵盤處理。");
        WaitForSingleObject(ready.get(), INFINITE);
        const bool hooked = hook_ != nullptr;
        if (hooked) {
            const portable::FocusListener listener(window_, kFocus);
            const HWINEVENTHOOK foreground =
                SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, foreground_changed, 0, 0,
                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (foreground) UnhookWinEvent(foreground);
            PostThreadMessageW(thread_id, WM_QUIT, 0, 0);
        }
        WaitForSingleObject(thread.get(), INFINITE);
        candidates_.reset();
        auto icon = icon_data(0);
        Shell_NotifyIconW(NIM_DELETE, &icon);
        return hooked ? 0 : fail(L"Windows 不允許攔截鍵盤，無法使用免安裝版。");
    }

private:
    static inline App* self_ = nullptr;

    const HINSTANCE instance_;
    const std::filesystem::path directory_;

    std::mutex mutex_; // 保護以下三項；持有期間不可呼叫會等待其他程式的函式。
    portable::Session session_;
    Target target_;          // 目前的組字或提示屬於哪個輸入位置。
    bool protected_ = false; // 焦點在密碼欄，按鍵一律原樣放行。

    HHOOK hook_ = nullptr;

    // 以下只在視窗執行緒使用。
    HWND window_ = nullptr;
    UINT taskbar_created_ = 0;
    com::Ref<LanguageBarItem> menu_;
    portable::FocusProbe probe_;
    std::unique_ptr<CandidateWindow> candidates_;
    std::uint64_t stamp_ = 0;

    // ---- 鍵盤執行緒 ----

    DWORD keyboard_thread(HANDLE ready) {
        MSG message{};
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE); // 先有訊息佇列，結束訊息才不會遺失。
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_proc, instance_, 0);
        const HHOOK installed = hook_;
        SetEvent(ready);
        while (installed && GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
        if (installed) UnhookWindowsHookEx(installed);
        return 0;
    }
    static LRESULT CALLBACK keyboard_proc(int code, WPARAM message, LPARAM data) {
        const auto& event = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        if (code == HC_ACTION && event.dwExtraInfo != kOwnInput) {
            try {
                if (self_->on_key(event)) return 1;
            } catch (...) {
                // 記憶體不足時把按鍵留給應用程式。
            }
        }
        return CallNextHookEx(nullptr, code, message, data);
    }
    bool on_key(const KBDLLHOOKSTRUCT& raw) {
        portable::KeyEvent event;
        event.key = raw.vkCode;
        event.down = !(raw.flags & LLKHF_UP);
        event.shift = pressed(VK_SHIFT);
        event.control = pressed(VK_CONTROL);
        event.alt = pressed(VK_MENU) || (raw.flags & LLKHF_ALTDOWN);
        event.windows = pressed(VK_LWIN) || pressed(VK_RWIN);
        event.caps = GetKeyState(VK_CAPITAL) & 1;
        if (raw.vkCode == VK_LSHIFT || raw.vkCode == VK_RSHIFT) {
            // 這裡讀到的是事件發生前的狀態：已經按著就是重複。
            event.repeated = event.down && pressed(static_cast<int>(raw.vkCode));
            event.other_shift_down = pressed(raw.vkCode == VK_LSHIFT ? VK_RSHIFT : VK_LSHIFT);
        }
        const Target target = portable::current_target();
        DWORD process = 0;
        GetWindowThreadProcessId(target.window, &process);

        portable::Reaction reaction;
        bool left = false;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (target != target_) {
                left = active();
                if (left) session_.leave();
                protected_ = false;
                target_ = target;
            }
            const bool blocked =
                !target.window || process == GetCurrentProcessId() || protected_ || portable::is_password_edit(target.focus);
            if (!blocked || !event.down) reaction = session_.handle(event);
        }
        // 在放行這個按鍵之前送字，順序才會和打字順序相同。
        send_text(win32::to_wide(reaction.commit));
        if (left || reaction.changed) PostMessageW(window_, kRefresh, !reaction.commit.empty(), 0);
        return reaction.eaten;
    }
    bool active() const { return session_.composing() || !session_.outcome().hint.empty(); }

    // ---- 視窗執行緒 ----

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        try {
            if (self_ && self_->window_ == window && self_->handle(message, wparam, lparam)) return 0;
        } catch (...) {
            // 畫面更新失敗不影響打字，下一個按鍵會重畫。
        }
        if (message == WM_DESTROY) PostQuitMessage(0);
        return DefWindowProcW(window, message, wparam, lparam);
    }
    bool handle(UINT message, WPARAM, LPARAM lparam) {
        if (message == taskbar_created_) {
            add_icon(false); // 檔案總管重新啟動後圖示要重放。
            return true;
        }
        switch (message) {
        case kRefresh: refresh(); return true;
        case kFocus:
            drain(kFocus);
            on_focus();
            return true;
        case WM_TIMER:
            KillTimer(window_, kRelocate);
            draw();
            return true;
        case kTray: {
            POINT point{};
            GetCursorPos(&point);
            if (LOWORD(lparam) == WM_LBUTTONUP) menu_->OnClick(TF_LBI_CLK_LEFT, point, nullptr);
            else if (LOWORD(lparam) == WM_RBUTTONUP) menu_->OnClick(TF_LBI_CLK_RIGHT, point, nullptr);
            return true;
        }
        }
        return false;
    }
    /** 這裡還在 GetMessage 裡面：若直接詢問其他程式，等待時會吃掉新訊息的旗標，之後的訊息就叫不醒主迴圈。 */
    static void CALLBACK foreground_changed(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
        PostMessageW(self_->window_, kFocus, 0, 0);
    }
    void on_focus() {
        reload_settings();
        const Target target = portable::current_target();
        bool left = false;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (target != target_) {
                left = active();
                session_.leave();
                protected_ = false;
                target_ = target;
            }
        }
        guard_password();
        if (left) refresh();
    }
    /** 自繪的密碼欄只能問輔助功能，而且會花時間；只在中文模式才需要知道。 */
    void guard_password() {
        Target target;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (session_.modes().english()) return;
            target = target_;
        }
        const bool password = probe_.password();
        bool left = false;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (target != target_) return;
            protected_ = password;
            // 答案回來之前打的字根只能捨棄：也可能是上一欄還沒選字就按了 Tab，補送會讓它們跑進密碼。
            left = password && active();
            if (left) session_.leave();
        }
        if (left) draw();
    }

    /** 同一種通知積了很多則時，處理一次就夠。 */
    void drain(UINT message) const {
        MSG queued{};
        while (PeekMessageW(&queued, window_, message, message, PM_REMOVE)) {}
    }
    void refresh() {
        drain(kRefresh);
        update_icon();
        draw();
        // 剛送出的字要等對方處理完，游標才會移動；稍後再對一次位置。
        if (candidates_ && candidates_->visible()) SetTimer(window_, kRelocate, 80, nullptr);
    }
    void draw() {
        Outcome out;
        Target target;
        bool shown = false;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            shown = active();
            target = target_;
            if (shown) out = session_.outcome();
        }
        if (!shown) {
            if (candidates_) candidates_->hide();
            return;
        }
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        RECT anchor{};
        if (const auto caret = probe_.caret(target)) {
            anchor = *caret;
            GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor);
        } else {
            // 對方沒有回報游標：固定放在該螢幕工作區的左下角。
            GetMonitorInfoW(MonitorFromWindow(target.window, MONITOR_DEFAULTTONEAREST), &monitor);
            anchor = {monitor.rcWork.left, monitor.rcWork.bottom - 1, monitor.rcWork.left, monitor.rcWork.bottom};
        }
        if (!candidates_ || !candidates_->hwnd()) candidates_ = std::make_unique<CandidateWindow>();
        // 先移到同一個螢幕，才拿得到那個螢幕的縮放比例。
        SetWindowPos(window_, nullptr, monitor.rcWork.left, monitor.rcWork.top, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        candidates_->update(out, anchor, GetDpiForWindow(window_), monitor.rcWork, true);
    }

    NOTIFYICONDATAW icon_data(UINT flags) const {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window_;
        data.uID = 1;
        data.uFlags = flags;
        data.uCallbackMessage = kTray;
        return data;
    }
    /** 圖示與說明跟著模式走；內容由選單物件提供，與安裝版的語言列一致。 */
    void show_icon(DWORD action, NOTIFYICONDATAW data) {
        BSTR text = nullptr;
        menu_->GetTooltipString(&text);
        const std::wstring tip = kTitle + std::wstring(L"\n") + (text ? text : L"");
        SysFreeString(text);
        lstrcpynW(data.szTip, tip.c_str(), static_cast<int>(std::size(data.szTip)));
        menu_->GetIcon(&data.hIcon);
        Shell_NotifyIconW(action, &data);
        if (data.hIcon) DestroyIcon(data.hIcon);
    }
    bool sync_menu() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return menu_->update_display(session_.outcome().mode, session_.modes()) == S_OK;
    }
    void add_icon(bool introduce) {
        sync_menu();
        auto data = icon_data(NIF_ICON | NIF_TIP | NIF_MESSAGE | (introduce ? NIF_INFO : 0));
        if (introduce) {
            lstrcpynW(data.szInfoTitle, kTitle, static_cast<int>(std::size(data.szInfoTitle)));
            lstrcpynW(data.szInfo, L"按一下 Shift 切換中文／英文。系統輸入法請先切到英文鍵盤。"
                                   L"圖示可能收在工作列的「^」裡，按右鍵可以開啟設定或結束。", static_cast<int>(std::size(data.szInfo)));
            data.dwInfoFlags = NIIF_INFO;
        }
        show_icon(NIM_ADD, data);
    }
    void update_icon() {
        if (!sync_menu()) return;
        show_icon(NIM_MODIFY, icon_data(NIF_ICON | NIF_TIP));
        guard_password();
    }

    UINT show_menu(HMENU menu, POINT point) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | MF_GRAYED, kExit + 1,
                    (L"版本：" + win32::to_wide(build_info::product_version)).c_str());
        AppendMenuW(menu, MF_STRING, kExit, L"結束");
        SetForegroundWindow(window_); // 不在前景時，點別處選單不會關閉。
        const UINT chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, point.x, point.y,
                                             window_, nullptr);
        PostMessageW(window_, WM_NULL, 0, 0);
        if (chosen != kExit) return chosen;
        DestroyWindow(window_);
        return 0;
    }
    HRESULT menu_command(MenuCommand command) {
        if (command == MenuCommand::Settings) return launch(L"LiuKaiSettings.exe", portable::kSettingsArgument);
        if (command == MenuCommand::Lookup) return launch(L"LiuKaiLookup.exe", L"");
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            session_.leave();
            switch (command) {
            case MenuCommand::English: session_.set_english(true); break;
            case MenuCommand::Chinese: session_.set_english(false); break;
            case MenuCommand::Fullwidth: session_.set_fullwidth(true); break;
            case MenuCommand::Halfwidth: session_.set_fullwidth(false); break;
            default: session_.set_mode(language_bar_detail::mode_of(command)); break;
            }
        }
        refresh();
        return S_OK;
    }
    HRESULT launch(const wchar_t* name, const wchar_t* arguments) const {
        const auto opened = ShellExecuteW(nullptr, L"open", (directory_ / name).c_str(), arguments, directory_.c_str(),
                                          SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(opened) > 32) return S_OK;
        fail(L"無法開啟 " + std::wstring(name) + L"。請確認免安裝版的檔案都在同一個資料夾。");
        return E_FAIL;
    }

    // ---- 設定 ----

    static std::uint64_t written(const std::filesystem::path& path) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
        return std::uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32 | data.ftLastWriteTime.dwLowDateTime;
    }
    /** 設定視窗關閉時焦點一定會換，這時檢查一次就夠，不必監看檔案。 */
    void reload_settings() {
        const auto path = directory_ / L"settings.conf";
        const auto stamp = written(path);
        if (stamp == stamp_) return;
        const auto settings = Settings::load(path);
        stamp_ = stamp;
        const std::lock_guard<std::mutex> lock(mutex_);
        session_.apply(settings);
    }
};

/** 先把延後載入的讀音與簡體表都讀進來；從隨身碟讀檔很慢，不能等到攔截鍵盤時才讀。 */
void warm_up(Engine engine) {
    for (const Mode mode : {Mode::Simplified, Mode::TradToSimplified, Mode::Japanese, Mode::Traditional}) {
        engine.set_mode(mode);
        for (const std::string_view keys : {"a", "'a"}) {
            for (const char key : keys) engine.key(key);
            engine.key(Key::Space);
            engine.key(Key::Escape);
        }
    }
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const win32::Handle running(CreateMutexW(nullptr, FALSE, L"Local\\LiuKaiPortable"));
    if (GetLastError() == ERROR_ALREADY_EXISTS) return fail(L"免安裝版已經在執行，請看工作列右下角的圖示。");
    try {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return fail(L"無法初始化 COM。");
        const auto directory = portable::directory();
        const auto engine = load_engine_from(directory, [] { return std::filesystem::path{}; });
        if (!engine) return fail(L"找不到字表。請先把整個壓縮檔解壓縮，再執行資料夾裡的程式。");
        warm_up(*engine);
        const auto path = portable::settings_path();
        const bool first_time = !std::filesystem::exists(path);
        Settings settings;
        settings.inherit_system = false;
        if (!first_time) {
            try {
                settings = Settings::load(path);
            } catch (const std::exception&) {
                fail(L"設定檔讀不懂，這次先用預設值，原檔不會被改動：\n" + path.wstring());
            }
        } else {
            try {
                settings.save(path);
            } catch (const std::exception&) {
                // 唯讀的隨身碟也能使用，只是記不住設定。
            }
        }
        int result = 1;
        {
            const auto app = std::make_unique<App>(instance, directory, *engine, settings);
            result = app->run(first_time);
        }
        CoUninitialize();
        return result;
    } catch (const std::exception& error) {
        return fail(L"無法啟動：" + win32::to_wide(error.what()));
    }
}
