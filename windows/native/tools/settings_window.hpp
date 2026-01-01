#ifndef BOSHIAMY_SETTINGS_WINDOW_HPP
#define BOSHIAMY_SETTINGS_WINDOW_HPP
#include "analysis_settings_ui.hpp"
#include "doctor_settings_ui.hpp"
#include "rule_report_ui.hpp"

namespace boshiamy {
struct SettingsWindowOptions {
    SettingsWindowPage initial_page = SettingsWindowPage::General;
    DoctorSettingsUiHooks doctor{};
    AnalysisSettingsUiHooks analysis{};
    RuleReportHooks rule_report{};
    bool portable = false; // 免安裝版沒有診斷、輸入分析與系統狀態可繼承，這些項目不出現也不執行；規則對照不需要它們，兩種版本都保留。
};

/** 設定視窗。控制項全部列在 kControls；「診斷」、「輸入分析」與「規則對照」三頁另有自己的物件。 */
class SettingsWindow : public WindowBase, public SettingsControls {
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
        const INITCOMMONCONTROLSEX common{sizeof(common), ICC_TAB_CLASSES | ICC_DATE_CLASSES | ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&common);
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0))
            font_ = CreateFontIndirectW(&metrics.lfMessageFont);
        return open(L"LiuKaiSettingsWindow", L"嘸蝦米輸入法 設定", WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT,
                    WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 720, 760);
    }

private:
    std::filesystem::path path_;
    CloseCallback closed_;
    SettingsWindowOptions options_;
    HFONT font_ = nullptr;
    HWND controls_[std::size(kControls)]{};
    Settings settings_;
    bool valid_ = false; // 設定檔讀不懂時不能儲存，以免蓋掉使用者的內容。
    std::optional<DoctorPage> doctor_;
    std::optional<AnalysisPage> analysis_;
    std::optional<RuleReportPage> rule_report_;

    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam) override {
        switch (message) {
        case WM_CREATE: return initialize() ? 0 : -1;
        case DM_GETDEFID: return MAKELONG(ID_OK, DC_HASDEFID);
        case WM_TIMER:
            doctor_->tick(wparam);
            analysis_->tick(wparam);
            return 0;
        case DoctorPageTraits::kCompletionMessage: doctor_->complete(); return 0;
        case AnalysisPageTraits::kCompletionMessage: analysis_->complete(); return 0;
        case AnalysisPage::kHintsMessage: analysis_->use_hints(); return 0;
        case WM_COMMAND: command(LOWORD(wparam)); return 0;
        case WM_NOTIFY: return notify(*reinterpret_cast<NMHDR*>(lparam));
        case WM_CLOSE: destroy(); return 0;
        case WM_NCDESTROY:
            // 視窗可能在頁面建好之前就建立失敗。
            if (doctor_) doctor_->close();
            if (analysis_) analysis_->close();
        }
        return default_handle(message, wparam, lparam);
    }
    void closed() override {
        if (closed_) closed_();
    }

    bool initialize() {
        try {
            settings_ = Settings::load(path_);
            if (options_.portable) settings_.inherit_system = false;
            valid_ = true;
        } catch (...) {
        }
        doctor_.emplace(hwnd(), options_.doctor);
        analysis_.emplace(hwnd(), options_.analysis);
        rule_report_.emplace(hwnd(), options_.rule_report);
        bool created = true;
        HWND* created_control = controls_;
        for (const auto& [page, kind, text, box, id, field] : kControls) {
            const HWND control = add_child(kind.window_class, text, kind.style, id, 0, box);
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
            if (field) CheckDlgButton(hwnd(), id, settings_.*field);
            created = created && control;
            *created_control++ = control;
        }
        for (const Page page : {General, Auxiliary, Doctor, Analysis, RuleReport}) {
            if (options_.portable && (page == Doctor || page == Analysis)) continue;
            TCITEMW item{};
            item.mask = TCIF_TEXT;
            item.pszText = const_cast<wchar_t*>(kPageTitles[page]);
            send_message(controls_[0], TCM_INSERTITEMW, TabCtrl_GetItemCount(controls_[0]), &item);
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
        if (options_.portable) {
            SetWindowTextW(control(ID_GENERAL_DESCRIPTION), L"選擇免安裝版啟動時的預設輸入模式。");
        } else {
            doctor_->initialize();
            analysis_->initialize();
        }

        rule_report_->initialize();
        TabCtrl_SetCurSel(controls_[0], tab_of(options_.initial_page));
        show_page(options_.initial_page);
        update_general();
        if (!options_.portable) {
            doctor_->update();
            analysis_->update();
        }
        if (!valid_) SetWindowTextW(control(ID_STATUS), L"無法讀取設定檔；請修復後重新開啟。");
        return created;
    }
    void choices(int id, std::initializer_list<const wchar_t*> items, int selected) const {
        for (const wchar_t* item : items) send_message(control(id), CB_ADDSTRING, 0, item);
        send_message(control(id), CB_SETCURSEL, selected);
    }

    static constexpr const wchar_t* kPageTitles[] = {L"一般", L"輔助/查詢", L"診斷", L"輸入分析", L"規則對照"};
    /** 免安裝版沒有診斷與輸入分析，分頁籤位置因此和 Page 的數值不同。 */
    int tab_of(Page page) const { return options_.portable && page == RuleReport ? Doctor : page; }
    Page page_of(int tab) const { return options_.portable && tab == Doctor ? RuleReport : static_cast<Page>(tab); }

    void show_page(Page page) {
        if (page < General || page > RuleReport) page = General;
        if (options_.portable && (page == Doctor || page == Analysis)) page = General;
        const HWND* control = controls_;
        for (const auto& description : kControls) {
            if (description.page != Always)
                ShowWindow(*control, description.page == page && !(options_.portable && description.id == ID_INHERIT)
                                         ? SW_SHOW : SW_HIDE);
            ++control;
        }
        doctor_->show(page == Doctor);
        analysis_->show(page == Analysis);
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
        else if (id >= ID_RULE_TITLE) rule_report_->press(id);
        else if (id >= ID_ANALYSIS_TOGGLE) analysis_->press(id);
        else if (id >= ID_DOCTOR_TOGGLE) doctor_->press(id);
    }
    LRESULT notify(NMHDR& header) {
        if (header.idFrom == ID_TAB && header.code == TCN_SELCHANGE)
            show_page(page_of(TabCtrl_GetCurSel(controls_[0])));
        else if (header.code == DTN_DATETIMECHANGE)
            doctor_->mark_changed();
        else
            return analysis_->notify(header);
        return 0;
    }

    void save() {
        if (!valid_) return;
        settings_.default_english = send_message(control(ID_DEFAULT_ENGLISH), CB_GETCURSEL);
        settings_.default_language = static_cast<Mode>(send_message(control(ID_LANGUAGE), CB_GETCURSEL));
        for (const auto& control : kControls)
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
