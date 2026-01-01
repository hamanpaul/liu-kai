#ifndef BOSHIAMY_WINDOWS_RULE_REPORT_UI_HPP
#define BOSHIAMY_WINDOWS_RULE_REPORT_UI_HPP
#include "../doctor_local_report.hpp"
#include "../doctor_store.hpp"
#include "../win32.hpp"
#include "settings_controls.hpp"

#include <commdlg.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace boshiamy {
/** 內嵌報告的資源名稱；內容是 shared/decoder/rule-report.tsv 的原始位元組。 */
inline constexpr const wchar_t* kRuleReportResourceName = L"LIUKAI_RULE_REPORT";
inline constexpr const wchar_t* kRuleReportFileName = L"liu-kai-rule-report.tsv";

/** 讀出執行檔內嵌的報告；找不到時回傳空值。 */
inline std::optional<std::string> load_embedded_rule_report() {
    const HRSRC found = FindResourceW(nullptr, kRuleReportResourceName, MAKEINTRESOURCEW(10));  // 10 即 RT_RCDATA；不依賴 UNICODE 巨集
    if (!found) return std::nullopt;
    const HGLOBAL loaded = LoadResource(nullptr, found);
    const DWORD size = SizeofResource(nullptr, found);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data || !size) return std::nullopt;
    return std::string(static_cast<const char*>(data), size);
}

/** 頁面對外的動作；預設值是正式行為，測試可以逐項替換。 */
struct RuleReportHooks {
    std::function<std::optional<std::string>()> load = load_embedded_rule_report;
    std::function<std::optional<std::filesystem::path>(HWND)> pick_save_path =
        [](HWND owner) -> std::optional<std::filesystem::path> {
        std::wstring destination(4096, L'\0');
        destination.replace(0, std::wcslen(kRuleReportFileName), kRuleReportFileName);
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = owner;
        dialog.lpstrFilter = L"TSV 檔案 (*.tsv)\0*.tsv\0所有檔案 (*.*)\0*.*\0";
        dialog.lpstrFile = destination.data();
        dialog.nMaxFile = static_cast<DWORD>(destination.size());
        dialog.lpstrDefExt = L"tsv";
        dialog.lpstrTitle = L"匯出規則差異清單";
        dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameW(&dialog) || !destination[0]) return std::nullopt;
        return destination.c_str();
    };
    std::function<doctor::DoctorStoreActionResult(const std::filesystem::path&, std::string_view)> write =
        [](const std::filesystem::path& path, std::string_view bytes) {
            return doctor::doctor_store_detail::replace_file_atomic(path, bytes);
        };
};

/**
 * 「規則對照」頁：只查閱與匯出。畫面上的數字逐字取自報告檔頭，程式不重算；
 * 不需要背景程序，也不依賴 Doctor 是否啟用。
 */
class RuleReportPage : private SettingsControls {
public:
    static constexpr int kSummaryLines = 5;

    RuleReportPage(HWND window, RuleReportHooks hooks) : window_(window), hooks_(std::move(hooks)) {}

    /** 讀入報告並填入檔頭五行；讀不到或檔頭不合時停用匯出。 */
    void initialize() {
        try {
            if (auto bytes = hooks_.load()) report_ = std::move(*bytes);
        } catch (...) {
            report_.clear();
        }
        const auto lines = summary_lines(report_);
        if (lines.size() != kSummaryLines) {
            report_.clear();
            SetWindowTextW(GetDlgItem(window_, ID_RULE_LINE_1), L"找不到內建的規則對照報告。");
            EnableWindow(GetDlgItem(window_, ID_RULE_EXPORT), FALSE);
            return;
        }
        for (int index = 0; index < kSummaryLines; ++index)
            SetWindowTextW(GetDlgItem(window_, ID_RULE_LINE_1 + index), win32::to_wide(lines[index]).c_str());
    }

    void press(int id) {
        if (id == ID_RULE_EXPORT) save();
    }

    /** 取檔頭第 2 到第 6 行（四個模式與合計），去掉開頭的「# 」；不合格式時回傳空清單。 */
    static std::vector<std::string> summary_lines(std::string_view report) {
        std::vector<std::string> lines;
        std::size_t position = 0;
        for (int row = 0; row < 1 + kSummaryLines; ++row) {
            const std::size_t end = report.find('\n', position);
            if (end == std::string_view::npos) return {};
            std::string_view line = report.substr(position, end - position);
            position = end + 1;
            if (line.substr(0, 2) != "# ") return {};
            if (row > 0) lines.emplace_back(line.substr(2));
        }
        return lines;
    }

private:
    void show_result(const std::wstring& text) const { SetWindowTextW(GetDlgItem(window_, ID_RULE_RESULT), text.c_str()); }

    void save() {
        if (report_.empty()) return;
        const auto destination = hooks_.pick_save_path(window_);
        if (!destination) return show_result(L"已取消匯出，沒有寫入任何檔案。");
        doctor::DoctorStoreActionResult stored{doctor::DoctorStoreFailure::IoError, E_FAIL};
        try {
            stored = hooks_.write(*destination, report_);
        } catch (...) {
        }
        if (!stored) {
            std::wstring text = L"匯出差異清單失敗，沒有寫入完整的檔案";
            if (stored.platform_result_code) text += L" (" + doctor::format_result_code(stored.platform_result_code) + L")";
            return show_result(text + L"。請換個位置再試。");
        }
        show_result(L"差異清單已匯出；內容沒有上傳。");
    }

    const HWND window_;
    const RuleReportHooks hooks_;
    std::string report_;
};
} // namespace boshiamy
#endif
