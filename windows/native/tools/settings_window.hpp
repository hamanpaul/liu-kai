#ifndef BOSHIAMY_SETTINGS_WINDOW_HPP
#define BOSHIAMY_SETTINGS_WINDOW_HPP
#include "settings_analysis_page.hpp"
#include "settings_doctor_page.hpp"

namespace boshiamy {
struct SettingsWindowOptions {
    SettingsWindowPage initial_page = SettingsWindowPage::General;
    DoctorSettingsUiHooks doctor{};
    AnalysisSettingsUiHooks analysis{};
};

/** 設定視窗。控制項全部列在 settings_controls::kControls；「診斷」與「輸入分析」兩頁另有自己的物件。 */
class SettingsWindow : public WindowBase, public SettingsControlIds {
public:
    using CloseCallback = std::function<void()>;

    SettingsWindow(HINSTANCE instance, std::filesystem::path path, CloseCallback closed = {},
                   SettingsWindowOptions options = {})
        : WindowBase(instance), path_(std::move(path)), closed_(std::move(closed)), options_(std::move(options)) {}
    ~SettingsWindow() {
        destroy();
        DeleteObject(font_);
    }

    HWND control(int id) const { return GetDlgItem(hwnd(), id); }

    bool create() {
        if (hwnd()) return true;
        const INITCOMMONCONTROLSEX common{sizeof(common), ICC_TAB_CLASSES | ICC_DATE_CLASSES | ICC_LISTVIEW_CLASSES};
        if (!InitCommonControlsEx(&common)) return false;
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (!font_ && SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0))
            font_ = CreateFontIndirectW(&metrics.lfMessageFont);
        return open(L"LiuKaiSettingsWindow", L"嘸蝦米輸入法 設定", WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
                    WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 720, 760);
    }
    void show(int command = SW_SHOWNORMAL) {
        if (create()) WindowBase::show(command);
    }

private:
    std::filesystem::path path_;
    CloseCallback closed_;
    SettingsWindowOptions options_;
    HFONT font_ = nullptr;
    HWND controls_[std::size(settings_controls::kControls)]{};
    Settings settings_;
    bool valid_ = false; // 設定檔讀不懂時不能儲存，以免蓋掉使用者的內容。
    std::optional<DoctorPage> doctor_;
    std::optional<AnalysisPage> analysis_;

    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) override {
        switch (message) {
        case WM_CREATE: return initialize() ? 0 : -1;
        case DM_GETDEFID: return MAKELONG(ID_OK, DC_HASDEFID);
        case WM_TIMER:
            doctor_->tick(wparam);
            analysis_->tick(wparam);
            return 0;
        case DoctorHost::kCompletionMessage: doctor_->complete(); return 0;
        case analysis_settings_ui_detail::AnalysisHost::kCompletionMessage: analysis_->complete(); return 0;
        case WM_COMMAND: command(LOWORD(wparam)); return 0;
        case WM_NOTIFY: notify(*reinterpret_cast<const NMHDR*>(lparam)); return 0;
        case WM_KEYDOWN:
            if (wparam != VK_ESCAPE && wparam != VK_RETURN) break;
            wparam == VK_ESCAPE ? destroy() : save();
            return 0;
        case WM_CLOSE: destroy(); return 0;
        case WM_NCDESTROY:
            doctor_->close();
            analysis_->close();
        }
        return default_handle(message, wparam, lparam);
    }
    void closed() override {
        try {
            if (closed_) closed_();
        } catch (...) {
        }
    }

    bool initialize() {
        settings_ = {};
        try {
            settings_ = Settings::load(path_);
            valid_ = true;
        } catch (...) {
            valid_ = false;
        }
        doctor_.emplace(hwnd(), options_.doctor);
        analysis_.emplace(hwnd(), options_.analysis);
        bool created = true;
        HWND* created_control = controls_;
        for (const auto& [page, kind, text, x, y, width, height, id, field] : settings_controls::kControls) {
            const HWND control = add_child(kind.window_class, text, kind.style, x, y, width, height, id);
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            if (field) CheckDlgButton(hwnd(), id, settings_.*field);
            created = created && control;
            *created_control++ = control;
        }
        for (const wchar_t* title : {L"一般", L"輔助/查詢", L"診斷", L"輸入分析"}) {
            TCITEMW item{};
            item.mask = TCIF_TEXT;
            item.pszText = const_cast<wchar_t*>(title);
            SendMessageW(controls_[0], TCM_INSERTITEMW, TabCtrl_GetItemCount(controls_[0]),
                         reinterpret_cast<LPARAM>(&item));
        }
        choices(ID_DEFAULT_ENGLISH, {L"中文模式", L"英數模式"}, settings_.default_english);
        choices(ID_LANGUAGE, {L"繁體中文模式", L"簡體中文模式", L"簡繁轉換模式", L"日文模式"},
                static_cast<int>(settings_.default_language));
        choices(ID_ANALYSIS_CATEGORY,
                {kPairCategories[0], kPairCategories[1], kPairCategories[2], kPairCategories[3]}, 0);
        // 「相關字詞」沒有選項，顯示成預設的建議碼。
        const int reverse = settings_.reverse_mode == ReverseMode::Shortest ? ID_SHORTEST
            : settings_.reverse_mode == ReverseMode::All                    ? ID_ALL
                                                                            : ID_RECOMMENDED;
        CheckRadioButton(hwnd(), ID_RECOMMENDED, ID_ALL, reverse);
        CheckDlgButton(hwnd(), ID_HINT_OUTPUT, !settings_.speed_hint_only);
        doctor_->initialize();
        analysis_->initialize();

        TabCtrl_SetCurSel(controls_[0], static_cast<int>(options_.initial_page));
        show_page(options_.initial_page);
        update_general();
        doctor_->update();
        analysis_->update();
        if (!valid_) SetWindowTextW(control(ID_STATUS), L"無法讀取設定檔；請修復後重新開啟。");
        return created;
    }
    void choices(int id, std::initializer_list<const wchar_t*> items, int selected) const {
        for (const wchar_t* item : items) SendMessageW(control(id), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        SendMessageW(control(id), CB_SETCURSEL, selected, 0);
    }

    void show_page(SettingsWindowPage page) {
        if (page < SettingsWindowPage::General || page > SettingsWindowPage::Analysis)
            page = SettingsWindowPage::General;
        const HWND* control = controls_;
        for (const auto& description : settings_controls::kControls) {
            if (description.page != SettingsWindowPage::Always)
                ShowWindow(*control, description.page == page ? SW_SHOW : SW_HIDE);
            ++control;
        }
        doctor_->show(page == SettingsWindowPage::Doctor);
        analysis_->show(page == SettingsWindowPage::Analysis);
    }
    bool checked(int id) const { return IsDlgButtonChecked(hwnd(), id) == BST_CHECKED; }
    void update_general() const {
        EnableWindow(control(ID_DEFAULT_ENGLISH), !checked(ID_INHERIT));
        EnableWindow(control(ID_LANGUAGE), !checked(ID_INHERIT));
        EnableWindow(control(ID_OK), valid_);
    }

    void command(int id) {
        if (!IsWindowEnabled(control(id))) return;
        if (id == ID_OK) save();
        else if (id == ID_CANCEL) destroy();
        else if (id == ID_INHERIT) update_general();
        else if (id >= ID_ANALYSIS_TOGGLE) analysis_->press(id);
        else if (id >= ID_DOCTOR_TOGGLE) doctor_->press(id);
    }
    void notify(const NMHDR& header) {
        if (header.idFrom == ID_TAB && header.code == TCN_SELCHANGE)
            show_page(static_cast<SettingsWindowPage>(TabCtrl_GetCurSel(controls_[0])));
        else if (header.code == DTN_DATETIMECHANGE)
            doctor_->mark_changed();
        else if (header.code == LVN_ITEMCHANGED || header.code == LVN_DELETEALLITEMS)
            analysis_->update();
    }

    void save() {
        if (!valid_) return;
        settings_.default_english = SendMessageW(control(ID_DEFAULT_ENGLISH), CB_GETCURSEL, 0, 0) == 1;
        settings_.default_language = static_cast<Mode>(SendMessageW(control(ID_LANGUAGE), CB_GETCURSEL, 0, 0));
        for (const auto& control : settings_controls::kControls)
            if (control.field) settings_.*control.field = checked(control.id);
        settings_.reverse_mode = checked(ID_SHORTEST) ? ReverseMode::Shortest
            : checked(ID_ALL)                         ? ReverseMode::All
                                                      : ReverseMode::Recommended;
        // 畫面上沒有這個選項；鍵仍留在檔案裡，一律寫回關閉。
        settings_.related_enter_space = false;
        try {
            settings_.save(path_);
            destroy();
        } catch (...) {
            SetWindowTextW(control(ID_STATUS), L"無法儲存設定檔，請檢查檔案或資料夾。");
        }
    }
};
} // namespace boshiamy
#endif
