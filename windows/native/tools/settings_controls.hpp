#ifndef BOSHIAMY_SETTINGS_CONTROLS_HPP
#define BOSHIAMY_SETTINGS_CONTROLS_HPP
#include "../settings.hpp"
#include "window_base.hpp"

#include <commctrl.h>

namespace boshiamy {
struct ControlKind { const wchar_t* window_class; DWORD style; };
inline constexpr DWORD kEditStyle = ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP;
inline constexpr ControlKind kTabs{WC_TABCONTROLW, WS_TABSTOP};
inline constexpr ControlKind kLabel{L"STATIC", SS_LEFT | SS_NOPREFIX};
inline constexpr ControlKind kButton{L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP};
inline constexpr ControlKind kDefaultButton{L"BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP};
inline constexpr ControlKind kCheck{L"BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP};
inline constexpr ControlKind kRadio{L"BUTTON", BS_AUTORADIOBUTTON | WS_TABSTOP};
inline constexpr ControlKind kFirstRadio{L"BUTTON", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP};
inline constexpr ControlKind kCombo{L"COMBOBOX", CBS_DROPDOWNLIST | WS_TABSTOP};
inline constexpr ControlKind kDate{DATETIMEPICK_CLASSW, DTS_SHORTDATEFORMAT | WS_TABSTOP};
inline constexpr ControlKind kTime{DATETIMEPICK_CLASSW, DTS_TIMEFORMAT | WS_TABSTOP};
inline constexpr ControlKind kEdit{L"EDIT", kEditStyle};
inline constexpr ControlKind kNumber{L"EDIT", kEditStyle | ES_NUMBER};
inline constexpr ControlKind kReadOnly{
    L"EDIT",
    ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_BORDER | WS_TABSTOP};
/** 內容由頁面在畫出來時才提供，幾千列也不必逐格填入。 */
inline constexpr ControlKind kList{
    WC_LISTVIEWW, LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP};

/** field 是核取狀態直接對應的設定。 */
struct SettingsControl {
    int page;
    const ControlKind& kind;
    const wchar_t* text;
    Box box;
    int id = 0;
    bool Settings::*field = nullptr;
};

struct SettingsControls {
    /** 分頁；數值就是分頁籤的位置。 */
    enum Page { Always = -1, General, Auxiliary, Doctor, Analysis, RuleReport };
    enum {
        ID_OK = 1,
        ID_CANCEL,
        ID_TAB = 1001,
        ID_DEFAULT_ENGLISH = 1005,
        ID_LANGUAGE = 1007,
        ID_SHIFT,
        ID_INHERIT,
        ID_RECOMMENDED = 1014,
        ID_SHORTEST,
        ID_ALL = 1017,
        ID_HINT_OUTPUT,
        ID_HINT_ONLY,
        ID_EXTENSIONS = 1021,
        ID_UPPER = 1023,
        ID_LOWER_SYMBOLS,
        ID_STATUS = 1100,
        ID_GENERAL_DESCRIPTION = 2001,
        ID_REVERSE_LABEL = 2101,
        ID_DOCTOR_TOGGLE = 3001,
        ID_DOCTOR_STATUS,
        ID_DOCTOR_MARK_RECENT,
        ID_DOCTOR_MARK_SPECIFIC,
        ID_DOCTOR_ISSUE_DATE,
        ID_DOCTOR_ISSUE_TIME,
        ID_DOCTOR_BEFORE_SECONDS,
        ID_DOCTOR_AFTER_SECONDS,
        ID_DOCTOR_MARK,
        ID_DOCTOR_EXPORT,
        ID_DOCTOR_EXPORT_CANCEL,
        ID_DOCTOR_CLEAR,
        ID_DOCTOR_PREVIEW,
        ID_DOCTOR_RESULT,
        ID_DOCTOR_REPORT_SAVE,
        ID_DOCTOR_REPORT_DISCARD,
        ID_DOCTOR_REPORT_SUMMARY,
        ID_DOCTOR_STATUS_TIMER = 3100,
        ID_ANALYSIS_STATUS_TIMER = 3200,
        ID_ANALYSIS_TOGGLE,
        ID_ANALYSIS_STATUS,
        ID_ANALYSIS_WRONG,
        ID_ANALYSIS_CORRECT,
        ID_ANALYSIS_CONFIRM,
        ID_ANALYSIS_PAIR_LIST,
        ID_ANALYSIS_CATEGORY,
        ID_ANALYSIS_CATEGORY_EDIT,
        ID_ANALYSIS_PAIR_DELETE,
        ID_ANALYSIS_OBSERVATION_LIST,
        ID_ANALYSIS_OBSERVATION_DELETE,
        ID_ANALYSIS_REFRESH,
        ID_ANALYSIS_EXPORT,
        ID_ANALYSIS_EXPORT_CANCEL,
        ID_ANALYSIS_CLEAR,
        ID_ANALYSIS_PREVIEW,
        ID_ANALYSIS_RESULT,
        ID_RULE_TITLE = 3300,
        ID_RULE_LINE_1,
        ID_RULE_LINE_2,
        ID_RULE_LINE_3,
        ID_RULE_LINE_4,
        ID_RULE_LINE_5,
        ID_RULE_NOTE,
        ID_RULE_EXPORT,
        ID_RULE_RESULT,
    };

    /** 依建立順序排列，也就是 Tab 鍵的順序。 */
    static constexpr SettingsControl kControls[] = {
        {Always, kTabs, L"", 12, 10, 696, 640, ID_TAB},

        {General, kLabel, L"選擇應用程式開啟時，輸入法的預設輸入模式。", 24, 48, 560, 24, ID_GENERAL_DESCRIPTION},
        {General, kLabel, L"預設輸入模式(D):", 32, 78, 440, 24},
        {General, kCombo, L"", 180, 76, 250, 120, ID_DEFAULT_ENGLISH},
        {General, kLabel, L"預設多國語言模式(L):", 32, 112, 440, 24},
        {General, kCombo, L"", 180, 108, 250, 150, ID_LANGUAGE},
        {General, kCheck, L"繼承系統輸入法狀態（忽略上方預設狀態設定）", 30, 146, 550, 24, ID_INHERIT,
         &Settings::inherit_system},
        {General, kCheck, L"使用 Shift 切換「中文/英文」模式", 30, 176, 550, 24, ID_SHIFT,
         &Settings::shift_toggle},
        {General, kCheck, L"顯示罕見字", 30, 206, 550, 24, ID_EXTENSIONS, &Settings::show_extensions},
        {General, kCheck, L"Shift + 字母鍵改為輸入大寫字母", 30, 236, 550, 24, ID_UPPER,
         &Settings::shift_uppercase},
        {General, kCheck, L"Shift + ,.'[] 改為輸入下排符號", 30, 266, 550, 24, ID_LOWER_SYMBOLS,
         &Settings::shift_lower_symbols},

        {Auxiliary, kLabel, L"注音/同音字反查", 32, 48, 440, 24, ID_REVERSE_LABEL},
        {Auxiliary, kFirstRadio, L"提示建議碼", 40, 78, 215, 24, ID_RECOMMENDED},
        {Auxiliary, kRadio, L"提示最簡碼", 250, 78, 215, 24, ID_SHORTEST},
        {Auxiliary, kRadio, L"提示所有拆碼", 40, 108, 215, 24, ID_ALL},
        {Auxiliary, kLabel, L"快打模式", 32, 144, 440, 24},
        {Auxiliary, kFirstRadio, L"提示最簡碼並輸出文字", 40, 174, 215, 24, ID_HINT_OUTPUT},
        {Auxiliary, kRadio, L"只提示拆碼", 250, 174, 215, 24, ID_HINT_ONLY, &Settings::speed_hint_only},

        {Doctor, kCheck, L"啟用 Doctor 資料收集", 24, 44, 570, 24, ID_DOCTOR_TOGGLE},
        {Doctor, kLabel, L"尚未讀取 Doctor 狀態。", 24, 76, 570, 58, ID_DOCTOR_STATUS},
        {Doctor, kFirstRadio, L"剛才", 24, 144, 170, 24, ID_DOCTOR_MARK_RECENT},
        {Doctor, kRadio, L"指定本機日期時間", 220, 144, 210, 24, ID_DOCTOR_MARK_SPECIFIC},
        {Doctor, kDate, L"", 220, 176, 155, 24, ID_DOCTOR_ISSUE_DATE},
        {Doctor, kTime, L"", 385, 176, 125, 24, ID_DOCTOR_ISSUE_TIME},
        {Doctor, kLabel, L"前", 24, 178, 24, 24},
        {Doctor, kNumber, L"300", 52, 176, 52, 24, ID_DOCTOR_BEFORE_SECONDS},
        {Doctor, kLabel, L"秒", 108, 178, 24, 24},
        {Doctor, kLabel, L"後", 136, 178, 24, 24},
        {Doctor, kNumber, L"30", 164, 176, 44, 24, ID_DOCTOR_AFTER_SECONDS},
        {Doctor, kLabel, L"秒", 210, 178, 24, 24},
        {Doctor, kButton, L"標記問題", 24, 214, 140, 28, ID_DOCTOR_MARK},
        {Doctor, kButton, L"匯出", 24, 256, 110, 28, ID_DOCTOR_EXPORT},
        {Doctor, kButton, L"取消預覽", 144, 256, 110, 28, ID_DOCTOR_EXPORT_CANCEL},
        {Doctor, kButton, L"清除資料", 420, 256, 110, 28, ID_DOCTOR_CLEAR},
        {Doctor, kLabel, L"尚未建立匯出預覽。", 24, 294, 570, 78, ID_DOCTOR_PREVIEW},
        {Doctor, kLabel, L"", 24, 380, 570, 58, ID_DOCTOR_RESULT},
        {Doctor, kLabel,
         L"一般欄位保留輸入階段的匿名診斷；敏感或未知欄位僅保留健康與生命週期。部分應用程式不提供欄位種類。",
         24, 448, 570, 44},
        {Doctor, kButton, L"另存回報", 24, 496, 110, 28, ID_DOCTOR_REPORT_SAVE},
        {Doctor, kButton, L"捨棄回報", 144, 496, 110, 28, ID_DOCTOR_REPORT_DISCARD},
        {Doctor, kReadOnly, L"尚無本機錯誤回報草稿。", 24, 530, 570, 108, ID_DOCTOR_REPORT_SUMMARY},

        {Analysis, kCheck, L"啟用本機輸入分析", 24, 42, 650, 24, ID_ANALYSIS_TOGGLE},
        {Analysis, kLabel, L"尚未讀取輸入分析狀態。", 24, 72, 650, 58, ID_ANALYSIS_STATUS},
        {Analysis, kLabel, L"已確認的錯字→正字配對", 24, 132, 250, 20},
        {Analysis, kLabel, L"錯字", 24, 160, 40, 20},
        {Analysis, kEdit, L"", 68, 156, 170, 26, ID_ANALYSIS_WRONG},
        {Analysis, kLabel, L"正字", 250, 160, 40, 20},
        {Analysis, kEdit, L"", 294, 156, 170, 26, ID_ANALYSIS_CORRECT},
        {Analysis, kButton, L"確認配對", 480, 155, 150, 28, ID_ANALYSIS_CONFIRM},
        {Analysis, kList, L"", 24, 190, 650, 116, ID_ANALYSIS_PAIR_LIST},
        {Analysis, kCombo, L"", 24, 312, 180, 160, ID_ANALYSIS_CATEGORY},
        {Analysis, kButton, L"變更分類", 214, 311, 120, 28, ID_ANALYSIS_CATEGORY_EDIT},
        {Analysis, kButton, L"刪除配對", 344, 311, 120, 28, ID_ANALYSIS_PAIR_DELETE},
        {Analysis, kLabel, L"未對應輸入碼觀察", 24, 350, 250, 20},
        {Analysis, kList, L"", 24, 374, 650, 116, ID_ANALYSIS_OBSERVATION_LIST},
        {Analysis, kButton, L"刪除觀察", 24, 496, 110, 28, ID_ANALYSIS_OBSERVATION_DELETE},
        {Analysis, kButton, L"重新整理", 144, 496, 110, 28, ID_ANALYSIS_REFRESH},
        {Analysis, kButton, L"預覽匯出", 264, 496, 110, 28, ID_ANALYSIS_EXPORT},
        {Analysis, kButton, L"取消預覽", 384, 496, 110, 28, ID_ANALYSIS_EXPORT_CANCEL},
        {Analysis, kButton, L"清除並停用", 504, 496, 130, 28, ID_ANALYSIS_CLEAR},
        {Analysis, kReadOnly, L"尚未建立固定 TSV 預覽。", 24, 532, 650, 72, ID_ANALYSIS_PREVIEW},
        {Analysis, kLabel, L"", 24, 610, 650, 32, ID_ANALYSIS_RESULT},

        {RuleReport, kLabel, L"拆字規則與字表差異", 24, 44, 650, 24, ID_RULE_TITLE},
        {RuleReport, kLabel, L"", 24, 80, 650, 40, ID_RULE_LINE_1},
        {RuleReport, kLabel, L"", 24, 124, 650, 40, ID_RULE_LINE_2},
        {RuleReport, kLabel, L"", 24, 168, 650, 40, ID_RULE_LINE_3},
        {RuleReport, kLabel, L"", 24, 212, 650, 40, ID_RULE_LINE_4},
        {RuleReport, kLabel, L"", 24, 256, 650, 40, ID_RULE_LINE_5},
        {RuleReport, kLabel, L"差異清單只供查閱，不含你的輸入內容", 24, 306, 650, 24, ID_RULE_NOTE},
        {RuleReport, kButton, L"匯出差異清單", 24, 340, 150, 28, ID_RULE_EXPORT},
        {RuleReport, kLabel, L"", 24, 380, 650, 60, ID_RULE_RESULT},

        {Always, kLabel, L"", 16, 660, 380, 38, ID_STATUS},
        {Always, kDefaultButton, L"確定", 430, 666, 82, 28, ID_OK},
        {Always, kButton, L"取消", 522, 666, 82, 28, ID_CANCEL},
    };
};
using SettingsWindowPage = SettingsControls::Page;
} // namespace boshiamy
#endif
