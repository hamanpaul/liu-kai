#ifndef BOSHIAMY_TSF_LANGUAGE_BAR_HPP
#define BOSHIAMY_TSF_LANGUAGE_BAR_HPP

#include "../keyboard_modes.hpp"
#include "../modes.hpp"
#include "com_support.hpp"
#include "mode_icon.hpp"

#include <ctfutb.h>

#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

// MinGW-w64's ctfutb.h currently omits these SDK interfaces. Keep the ABI
// declarations guarded so Windows SDK builds use their own declarations.
#ifndef __ITfMenu_INTERFACE_DEFINED__
#define __ITfMenu_INTERFACE_DEFINED__
MIDL_INTERFACE("6f8a98e4-aaa0-4f15-8c5b-07e0df0a3dd8")
ITfMenu : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AddMenuItem(UINT uId, DWORD dwFlags,
        HBITMAP hbmp, HBITMAP hbmpMask, const WCHAR *pch, ULONG cch,
        ITfMenu **ppMenu) = 0;
};
#endif

#ifdef __MINGW32__
enum TfLBIClick { TF_LBI_CLK_RIGHT = 1, TF_LBI_CLK_LEFT = 2 };
#endif

#ifndef __ITfLangBarItemButton_INTERFACE_DEFINED__
#define __ITfLangBarItemButton_INTERFACE_DEFINED__
MIDL_INTERFACE("28c7f1d0-de25-11d2-afdd-00105a2799b5")
ITfLangBarItemButton : public ITfLangBarItem {
    virtual HRESULT STDMETHODCALLTYPE OnClick(TfLBIClick click, POINT pt, const RECT *prcArea) = 0;
    virtual HRESULT STDMETHODCALLTYPE InitMenu(ITfMenu *pMenu) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnMenuSelect(UINT wID) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetIcon(HICON *phIcon) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetText(BSTR *pbstrText) = 0;
};
#endif

#ifndef TF_LBI_ICON
enum : DWORD {
    TF_LBI_ICON = 0x00000001,
    TF_LBI_TEXT = 0x00000002,
    TF_LBI_TOOLTIP = 0x00000004,
    TF_LBI_STATUS = 0x00010000,
    TF_LBI_BTNALL = TF_LBI_ICON | TF_LBI_TEXT | TF_LBI_TOOLTIP,
    TF_LBI_STYLE_SHOWNINTRAY = 0x00000002,
    TF_LBI_STYLE_BTN_BUTTON = 0x00010000,
    TF_LBI_STYLE_BTN_MENU = 0x00020000,
    TF_LBI_STATUS_HIDDEN = 0x00000001,
    TF_LBMENUF_CHECKED = 0x00000001,
    TF_LBMENUF_RADIOCHECKED = 0x00000008,
    TF_LBMENUF_GRAYED = 0x00000010
};
#endif

namespace boshiamy {

using LanguageBarMode = Mode;
// 前五項依 Mode 的順序。
enum class MenuCommand : UINT {
    Traditional = 0x5101, Simplified, TradToSimplified, Japanese, Fast,
    English, Chinese, Fullwidth, Halfwidth, Lookup, Settings = 0x5120,
    DoctorSettings, DoctorFolder
};

struct LanguageBarDisplay {
    LanguageBarMode mode = LanguageBarMode::Traditional;
    bool english = false;
    bool fullwidth = false;
};

/** 圖示已改由 mode_icon 依中英狀態繪製；來源參數只為既有呼叫端保留，內容不使用。 */
struct IconSource {
    static IconSource from_resource(HINSTANCE, WORD) { return {}; }
    static IconSource from_path(const std::wstring&) { return {}; }
};

namespace language_bar_detail {
inline const GUID kIidLangBarItemButton = {0x28c7f1d0, 0xde25, 0x11d2, {0xaf, 0xdd, 0x00, 0x10, 0x5a, 0x27, 0x99, 0xb5}};
inline const GUID kGuidLbiInputMode =
    {0x2c77a81e, 0x41cc, 0x4178, {0xa3, 0xa7, 0x5f, 0x8a, 0x98, 0x75, 0x68, 0xe6}};
inline constexpr HRESULT kConnectCannotConnect = static_cast<HRESULT>(0x80040202L);
inline constexpr HRESULT kConnectNoConnection = static_cast<HRESULT>(0x80040200L);
inline constexpr const wchar_t* kModeNames[] = {
    L"繁體 / Traditional", L"簡體 / Simplified", L"打繁出簡 / Traditional input, Simplified output",
    L"日文 / Japanese", L"快打 / Fast"};
} // namespace language_bar_detail

static_assert(std::is_base_of<ITfLangBarItem, ITfLangBarItemButton>::value, "ITfLangBarItemButton must preserve the ITfLangBarItem vtable");

class LanguageBarItem final : public com::Object<ITfLangBarItemButton, ITfSource> {
public:
    using MenuAction = std::function<HRESULT(MenuCommand)>;
    using MenuPresenter = std::function<UINT(HMENU, POINT, const RECT*)>;

    explicit LanguageBarItem(const CLSID& service_clsid, MenuAction action, IconSource = {},
                             std::shared_ptr<void> module_lifetime = {}, MenuPresenter presenter = {})
        : module_lifetime_(std::move(module_lifetime)), service_clsid_(service_clsid), action_(std::move(action)),
          menu_presenter_(std::move(presenter)) {}

    HRESULT STDMETHODCALLTYPE GetInfo(TF_LANGBARITEMINFO* info) override {
        if (!info) return E_INVALIDARG;
        *info = {service_clsid_, language_bar_detail::kGuidLbiInputMode,
                 TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_BTN_MENU | TF_LBI_STYLE_SHOWNINTRAY, 0, L"嘸．改"};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(DWORD* status) override {
        if (!status) return E_INVALIDARG;
        *status = hidden_ ? TF_LBI_STATUS_HIDDEN : 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Show(BOOL show) override {
        const bool changed = hidden_ != (show == FALSE);
        hidden_ = show == FALSE;
        if (changed) notify(TF_LBI_STATUS);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTooltipString(BSTR* tooltip) override {
        if (!tooltip) return E_INVALIDARG;
        std::wstring text = display_.english ? L"English input" : L"中文輸入 / Chinese input";
        text += L" · ";
        text += language_bar_detail::kModeNames[static_cast<int>(display_.mode)];
        text += display_.fullwidth ? L" · 全形 / Full-width" : L" · 半形 / Half-width";
        if (doctor_metadata_available_) text = text + L" · Doctor：" + doctor_status_text();
        return com::copy_bstr(text, tooltip);
    }

    HRESULT STDMETHODCALLTYPE OnClick(TfLBIClick click, POINT point, const RECT* area) override {
        if (click == TF_LBI_CLK_LEFT) return run(display_.english ? MenuCommand::Chinese : MenuCommand::English);
        if (click != TF_LBI_CLK_RIGHT) return S_OK;
        // The tray can deliver OnClick without invoking TSF's InitMenu.
        // Pin this item while the native menu's modal loop dispatches messages.
        const com::Ref<LanguageBarItem> pin(this);
        return com::guarded(E_FAIL, [&] { return show_popup(point, area); });
    }
    HRESULT STDMETHODCALLTYPE InitMenu(ITfMenu* menu) override {
        if (!menu) return E_INVALIDARG;
        return build_menu([menu](UINT id, DWORD flags, const std::wstring& text) {
            return menu->AddMenuItem(id, flags, nullptr, nullptr, text.c_str(), static_cast<ULONG>(text.size()), nullptr);
        });
    }
    HRESULT STDMETHODCALLTYPE OnMenuSelect(UINT id) override {
        const auto command = static_cast<MenuCommand>(id);
        const bool known = (command >= MenuCommand::Traditional && command <= MenuCommand::Lookup) ||
            (command >= MenuCommand::Settings && command <= MenuCommand::DoctorFolder);
        return known ? run(command) : E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetIcon(HICON* icon) override {
        if (!icon) return E_INVALIDARG;
        *icon = mode_icon::create(icon_state());
        return *icon ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE GetText(BSTR* text) override {
        return text ? com::copy_bstr(mode_icon::glyph(icon_state()), text) : E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE AdviseSink(REFIID iid, IUnknown* unknown, DWORD* cookie) override {
        if (!cookie) return E_INVALIDARG;
        *cookie = 0;
        com::Ref<ITfLangBarItemSink> sink;
        if (!unknown || iid != IID_ITfLangBarItemSink || FAILED(sink.query(unknown, iid)))
            return language_bar_detail::kConnectCannotConnect;
        return com::guarded(E_OUTOFMEMORY, [&] {
            sinks_.push_back({next_cookie_, sink});
            *cookie = next_cookie_++;
            return S_OK;
        });
    }
    HRESULT STDMETHODCALLTYPE UnadviseSink(DWORD cookie) override {
        for (auto entry = sinks_.begin(); entry != sinks_.end(); ++entry) {
            if (entry->cookie != cookie) continue;
            sinks_.erase(entry);
            return S_OK;
        }
        return language_bar_detail::kConnectNoConnection;
    }

    HRESULT update_display(Mode mode, const KeyboardModes& keyboard_modes) {
        return update_display(mode, keyboard_modes.english(), keyboard_modes.fullwidth());
    }
    HRESULT update_display(LanguageBarMode mode, bool english, bool fullwidth) {
        if (display_.mode == mode && display_.english == english && display_.fullwidth == fullwidth) return S_FALSE;
        display_ = {mode, english, fullwidth};
        notify(TF_LBI_BTNALL | TF_LBI_STATUS);
        return S_OK;
    }
    const LanguageBarDisplay& display_state() const noexcept { return display_; }
    void set_doctor_metadata(std::wstring version, std::wstring directory) {
        doctor_version_ = std::move(version);
        doctor_directory_ = std::move(directory);
        doctor_metadata_available_ = true;
    }
    void set_doctor_status_reader(std::function<bool()> reader) { doctor_status_reader_ = std::move(reader); }

private:
    // Declared first so the module guard is destroyed after callback and sink state.
    std::shared_ptr<void> module_lifetime_;
    struct SinkEntry {
        DWORD cookie;
        com::Ref<ITfLangBarItemSink> sink;
    };
    CLSID service_clsid_;
    MenuAction action_;
    MenuPresenter menu_presenter_;
    LanguageBarDisplay display_;
    std::vector<SinkEntry> sinks_;
    DWORD next_cookie_ = 1;
    bool hidden_ = false;
    bool doctor_metadata_available_ = false;
    std::wstring doctor_version_;
    std::wstring doctor_directory_;
    std::function<bool()> doctor_status_reader_;

    void* find_interface(REFIID iid) noexcept override {
        if (iid == IID_ITfSource) return static_cast<ITfSource*>(this);
        const bool found =
            iid == IID_IUnknown || iid == IID_ITfLangBarItem || iid == language_bar_detail::kIidLangBarItemButton;
        return found ? static_cast<ITfLangBarItemButton*>(this) : nullptr;
    }
    mode_icon::State icon_state() const noexcept {
        return display_.english ? mode_icon::State::English : mode_icon::State::Chinese;
    }
    HRESULT run(MenuCommand command) {
        return action_ ? com::guarded(E_FAIL, [&] { return action_(command); }) : E_UNEXPECTED;
    }

    /** 依序交出每個選單項目；add 失敗就停止並回傳它的錯誤。 */
    template <class Add>
    HRESULT build_menu(Add add) const {
        HRESULT hr = S_OK;
        const auto item = [&](MenuCommand command, const std::wstring& text, DWORD flags = 0) {
            if (SUCCEEDED(hr)) hr = add(static_cast<UINT>(command), flags, text);
        };
        const auto toggle = [&](MenuCommand command, const wchar_t* text, bool checked) {
            item(command, text, checked ? TF_LBMENUF_CHECKED : 0);
        };
        for (UINT mode = 0; mode < std::size(language_bar_detail::kModeNames); ++mode) {
            const auto command = static_cast<MenuCommand>(static_cast<UINT>(MenuCommand::Traditional) + mode);
            item(command, command == MenuCommand::TradToSimplified ? L"打繁出簡 / Traditional to Simplified"
                                                                   : language_bar_detail::kModeNames[mode],
                 mode == static_cast<UINT>(display_.mode) ? TF_LBMENUF_RADIOCHECKED : 0);
        }
        toggle(MenuCommand::English, L"English input", display_.english);
        toggle(MenuCommand::Chinese, L"中文輸入 / Chinese input", !display_.english);
        toggle(MenuCommand::Fullwidth, L"全形 / Full-width", display_.fullwidth);
        toggle(MenuCommand::Halfwidth, L"半形 / Half-width", !display_.fullwidth);
        item(MenuCommand::Lookup, L"查碼程式");
        item(MenuCommand::Settings, L"設定");
        if (doctor_metadata_available_) {
            // 版本只供閱讀，不是可以執行的命令。
            item(static_cast<MenuCommand>(0x5123), L"版本：" + doctor_version_, TF_LBMENUF_GRAYED);
            item(MenuCommand::DoctorFolder, L"Doctor 記錄：" + doctor_directory_);
            item(MenuCommand::DoctorSettings, std::wstring(L"Doctor 設定（") + doctor_status_text() + L"）");
        }
        return FAILED(hr) ? hr : S_OK;
    }

    HRESULT show_popup(POINT point, const RECT* area) {
        const std::unique_ptr<HMENU__, BOOL(WINAPI*)(HMENU)> menu(CreatePopupMenu(), DestroyMenu);
        if (!menu) return E_OUTOFMEMORY;
        const HRESULT built = build_menu([&](UINT id, DWORD flags, std::wstring text) {
            MENUITEMINFOW info{sizeof(info), MIIM_ID | MIIM_STATE | MIIM_FTYPE | MIIM_STRING};
            info.wID = id;
            info.fType = flags & TF_LBMENUF_RADIOCHECKED ? MFT_RADIOCHECK : MFT_STRING;
            info.fState = flags & TF_LBMENUF_GRAYED ? MFS_DISABLED : flags ? MFS_CHECKED : MFS_ENABLED;
            info.dwTypeData = text.data();
            return InsertMenuItemW(menu.get(), GetMenuItemCount(menu.get()), TRUE, &info)
                ? S_OK : HRESULT_FROM_WIN32(GetLastError());
        });
        if (FAILED(built)) return built;
        UINT chosen = 0;
        if (menu_presenter_) {
            chosen = menu_presenter_(menu.get(), point, area);
        } else {
            // 選單需要前景擁有者才會在點擊別處時關閉；沒有自己的視窗時暫時建立一個。
            HWND temporary = nullptr;
            HWND owner = GetActiveWindow();
            if (!owner)
                owner = temporary = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr,
                                                    nullptr, GetModuleHandleW(nullptr), nullptr);
            if (!owner) return E_FAIL;
            const HWND previous = GetForegroundWindow();
            SetForegroundWindow(owner);
            TPMPARAMS exclude{sizeof(exclude)};
            if (area) exclude.rcExclude = *area;
            chosen = TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, point.x, point.y,
                                      owner, area ? &exclude : nullptr);
            PostMessageW(owner, WM_NULL, 0, 0);
            if (temporary) {
                if (GetForegroundWindow() == temporary && previous) SetForegroundWindow(previous);
                DestroyWindow(temporary);
            }
        }
        return chosen ? OnMenuSelect(chosen) : S_OK;
    }

    const wchar_t* doctor_status_text() const noexcept {
        try {
            if (doctor_status_reader_) return doctor_status_reader_() ? L"收集中" : L"未收集";
        } catch (...) {
        }
        return L"狀態未知";
    }

    void notify(DWORD flags) noexcept {
        // Hold references across callbacks because a sink may unadvise itself.
        com::guarded(S_OK, [&] {
            const auto snapshot = sinks_;
            for (const auto& entry : snapshot) entry.sink->OnUpdate(flags);
            return S_OK;
        });
    }
};

} // namespace boshiamy

#endif
