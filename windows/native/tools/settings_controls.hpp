#ifndef BOSHIAMY_SETTINGS_CONTROLS_HPP
#define BOSHIAMY_SETTINGS_CONTROLS_HPP
#include "../settings.hpp"

#include <commctrl.h>

namespace boshiamy {
enum class SettingsWindowPage : int { Always = -1, General, Auxiliary, Doctor, Analysis };

struct SettingsControlIds {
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
    };
};

namespace settings_controls {
struct Kind { const wchar_t* window_class; DWORD style; };
inline constexpr DWORD kEditStyle = ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP;
inline constexpr Kind kTabs{WC_TABCONTROLW, WS_TABSTOP};
inline constexpr Kind kLabel{L"STATIC", SS_LEFT};
inline constexpr Kind kButton{L"BUTTON", BS_PUSHBUTTON | WS_TABSTOP};
inline constexpr Kind kDefaultButton{L"BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP};
inline constexpr Kind kCheck{L"BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP};
inline constexpr Kind kRadio{L"BUTTON", BS_AUTORADIOBUTTON | WS_TABSTOP};
inline constexpr Kind kFirstRadio{L"BUTTON", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP};
inline constexpr Kind kCombo{L"COMBOBOX", CBS_DROPDOWNLIST | WS_TABSTOP};
inline constexpr Kind kDate{DATETIMEPICK_CLASSW, DTS_SHORTDATEFORMAT | WS_TABSTOP};
inline constexpr Kind kTime{DATETIMEPICK_CLASSW, DTS_TIMEFORMAT | WS_TABSTOP};
inline constexpr Kind kEdit{L"EDIT", kEditStyle};
inline constexpr Kind kNumber{L"EDIT", kEditStyle | ES_NUMBER};
inline constexpr Kind kReadOnly{
    L"EDIT",
    ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_BORDER | WS_TABSTOP};
inline constexpr Kind kList{
    WC_LISTVIEWW, LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP};

/** field 是核取狀態直接對應的設定。 */
struct Control {
    SettingsWindowPage page;
    const Kind& kind;
    const wchar_t* text;
    int x, y, width, height, id = 0;
    bool Settings::*field = nullptr;
};

using Ids = SettingsControlIds;
using Page = SettingsWindowPage;
/** 依建立順序排列，也就是 Tab 鍵的順序。 */
inline constexpr Control kControls[] = {
    {Page::Always, kTabs, L"", 12, 10, 696, 640, Ids::ID_TAB},

    {Page::General, kLabel, L"選擇應用程式開啟時，輸入法的預設輸入模式。", 24, 48, 560, 24, Ids::ID_GENERAL_DESCRIPTION},
    {Page::General, kLabel, L"預設輸入模式(D):", 32, 78, 440, 24},
    {Page::General, kCombo, L"", 180, 76, 250, 120, Ids::ID_DEFAULT_ENGLISH},
    {Page::General, kLabel, L"預設多國語言模式(L):", 32, 112, 440, 24},
    {Page::General, kCombo, L"", 180, 108, 250, 150, Ids::ID_LANGUAGE},
    {Page::General, kCheck, L"繼承系統輸入法狀態（忽略上方預設狀態設定）", 30, 146, 550, 24, Ids::ID_INHERIT,
     &Settings::inherit_system},
    {Page::General, kCheck, L"使用 Shift 切換「中文/英文」模式", 30, 176, 550, 24, Ids::ID_SHIFT,
     &Settings::shift_toggle},
    {Page::General, kCheck, L"顯示罕見字", 30, 206, 550, 24, Ids::ID_EXTENSIONS, &Settings::show_extensions},
    {Page::General, kCheck, L"Shift + 字母鍵改為輸入大寫字母", 30, 236, 550, 24, Ids::ID_UPPER,
     &Settings::shift_uppercase},
    {Page::General, kCheck, L"Shift + ,.'[] 改為輸入下排符號", 30, 266, 550, 24, Ids::ID_LOWER_SYMBOLS,
     &Settings::shift_lower_symbols},

    {Page::Auxiliary, kLabel, L"注音/同音字反查", 32, 48, 440, 24, Ids::ID_REVERSE_LABEL},
    {Page::Auxiliary, kFirstRadio, L"提示建議碼", 40, 78, 215, 24, Ids::ID_RECOMMENDED},
    {Page::Auxiliary, kRadio, L"提示最簡碼", 250, 78, 215, 24, Ids::ID_SHORTEST},
    {Page::Auxiliary, kRadio, L"提示所有拆碼", 40, 108, 215, 24, Ids::ID_ALL},
    {Page::Auxiliary, kLabel, L"快打模式", 32, 144, 440, 24},
    {Page::Auxiliary, kFirstRadio, L"提示最簡碼並輸出文字", 40, 174, 215, 24, Ids::ID_HINT_OUTPUT},
    {Page::Auxiliary, kRadio, L"只提示拆碼", 250, 174, 215, 24, Ids::ID_HINT_ONLY, &Settings::speed_hint_only},

    {Page::Doctor, kCheck, L"啟用 Doctor 資料收集", 24, 44, 570, 24, Ids::ID_DOCTOR_TOGGLE},
    {Page::Doctor, kLabel, L"尚未讀取 Doctor 狀態。", 24, 76, 570, 58, Ids::ID_DOCTOR_STATUS},
    {Page::Doctor, kFirstRadio, L"剛才", 24, 144, 170, 24, Ids::ID_DOCTOR_MARK_RECENT},
    {Page::Doctor, kRadio, L"指定本機日期時間", 220, 144, 210, 24, Ids::ID_DOCTOR_MARK_SPECIFIC},
    {Page::Doctor, kDate, L"", 220, 176, 155, 24, Ids::ID_DOCTOR_ISSUE_DATE},
    {Page::Doctor, kTime, L"", 385, 176, 125, 24, Ids::ID_DOCTOR_ISSUE_TIME},
    {Page::Doctor, kLabel, L"前", 24, 178, 24, 24},
    {Page::Doctor, kNumber, L"300", 52, 176, 52, 24, Ids::ID_DOCTOR_BEFORE_SECONDS},
    {Page::Doctor, kLabel, L"秒", 108, 178, 24, 24},
    {Page::Doctor, kLabel, L"後", 136, 178, 24, 24},
    {Page::Doctor, kNumber, L"30", 164, 176, 44, 24, Ids::ID_DOCTOR_AFTER_SECONDS},
    {Page::Doctor, kLabel, L"秒", 210, 178, 24, 24},
    {Page::Doctor, kButton, L"標記問題", 24, 214, 140, 28, Ids::ID_DOCTOR_MARK},
    {Page::Doctor, kButton, L"匯出", 24, 256, 110, 28, Ids::ID_DOCTOR_EXPORT},
    {Page::Doctor, kButton, L"取消預覽", 144, 256, 110, 28, Ids::ID_DOCTOR_EXPORT_CANCEL},
    {Page::Doctor, kButton, L"清除資料", 420, 256, 110, 28, Ids::ID_DOCTOR_CLEAR},
    {Page::Doctor, kLabel, L"尚未建立匯出預覽。", 24, 294, 570, 78, Ids::ID_DOCTOR_PREVIEW},
    {Page::Doctor, kLabel, L"", 24, 380, 570, 58, Ids::ID_DOCTOR_RESULT},
    {Page::Doctor, kLabel,
     L"一般欄位保留輸入階段的匿名診斷；敏感或未知欄位僅保留健康與生命週期。部分應用程式不提供欄位種類。",
     24, 448, 570, 44},

    {Page::Analysis, kCheck, L"啟用本機輸入分析", 24, 42, 650, 24, Ids::ID_ANALYSIS_TOGGLE},
    {Page::Analysis, kLabel, L"尚未讀取輸入分析狀態。", 24, 72, 650, 58, Ids::ID_ANALYSIS_STATUS},
    {Page::Analysis, kLabel, L"已確認的錯字→正字配對", 24, 132, 250, 20},
    {Page::Analysis, kLabel, L"錯字", 24, 160, 40, 20},
    {Page::Analysis, kEdit, L"", 68, 156, 170, 26, Ids::ID_ANALYSIS_WRONG},
    {Page::Analysis, kLabel, L"正字", 250, 160, 40, 20},
    {Page::Analysis, kEdit, L"", 294, 156, 170, 26, Ids::ID_ANALYSIS_CORRECT},
    {Page::Analysis, kButton, L"確認配對", 480, 155, 150, 28, Ids::ID_ANALYSIS_CONFIRM},
    {Page::Analysis, kList, L"", 24, 190, 650, 116, Ids::ID_ANALYSIS_PAIR_LIST},
    {Page::Analysis, kCombo, L"", 24, 312, 180, 160, Ids::ID_ANALYSIS_CATEGORY},
    {Page::Analysis, kButton, L"變更分類", 214, 311, 120, 28, Ids::ID_ANALYSIS_CATEGORY_EDIT},
    {Page::Analysis, kButton, L"刪除配對", 344, 311, 120, 28, Ids::ID_ANALYSIS_PAIR_DELETE},
    {Page::Analysis, kLabel, L"未對應輸入碼觀察", 24, 350, 250, 20},
    {Page::Analysis, kList, L"", 24, 374, 650, 116, Ids::ID_ANALYSIS_OBSERVATION_LIST},
    {Page::Analysis, kButton, L"刪除觀察", 24, 496, 110, 28, Ids::ID_ANALYSIS_OBSERVATION_DELETE},
    {Page::Analysis, kButton, L"重新整理", 144, 496, 110, 28, Ids::ID_ANALYSIS_REFRESH},
    {Page::Analysis, kButton, L"預覽匯出", 264, 496, 110, 28, Ids::ID_ANALYSIS_EXPORT},
    {Page::Analysis, kButton, L"取消預覽", 384, 496, 110, 28, Ids::ID_ANALYSIS_EXPORT_CANCEL},
    {Page::Analysis, kButton, L"清除並停用", 504, 496, 130, 28, Ids::ID_ANALYSIS_CLEAR},
    {Page::Analysis, kReadOnly, L"尚未建立固定 TSV 預覽。", 24, 532, 650, 72, Ids::ID_ANALYSIS_PREVIEW},
    {Page::Analysis, kLabel, L"", 24, 610, 650, 32, Ids::ID_ANALYSIS_RESULT},

    {Page::Always, kLabel, L"", 16, 660, 380, 38, Ids::ID_STATUS},
    {Page::Always, kDefaultButton, L"確定", 430, 666, 82, 28, Ids::ID_OK},
    {Page::Always, kButton, L"取消", 522, 666, 82, 28, Ids::ID_CANCEL},
};
} // namespace settings_controls
} // namespace boshiamy
#endif
