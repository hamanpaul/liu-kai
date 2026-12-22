#ifndef BOSHIAMY_WINDOWS_ANALYSIS_SETTINGS_UI_HPP
#define BOSHIAMY_WINDOWS_ANALYSIS_SETTINGS_UI_HPP
#include "../doctor_host.hpp"
#include "settings_async.hpp"

#include <commdlg.h>
#include <inputscope.h>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace boshiamy {
namespace settings_dialogs {
struct Question { const wchar_t *title, *message; };
/** 預設選「否」，按 Enter 不會誤答。 */
inline bool ask(HWND owner, const Question& question) {
    return MessageBoxW(owner, question.message, question.title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}
inline std::optional<std::filesystem::path> pick_save_path(HWND owner, const wchar_t* filter,
                                                           const wchar_t* extension, const wchar_t* title) {
    std::wstring destination(4096, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = destination.data();
    dialog.nMaxFile = static_cast<DWORD>(destination.size());
    dialog.lpstrDefExt = extension;
    dialog.lpstrTitle = title;
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&dialog) || !destination[0]) return std::nullopt;
    return destination.c_str();
}
} // namespace settings_dialogs

enum class AnalysisSettingsConfirmation { Enable, ConfirmPair, ClearAndDisable };

/** 對外的動作；預設值是正式行為，測試可以逐項替換。 */
struct AnalysisSettingsUiHooks {
    std::function<analysis::AnalysisHostClientResult(const analysis::AnalysisHostRequest&)> request =
        [](const analysis::AnalysisHostRequest& request) {
            return doctor::doctor_host::analysis_request(request, 4'000, true);
        };
    std::function<bool(HWND, AnalysisSettingsConfirmation)> confirm = [](HWND owner,
                                                                         AnalysisSettingsConfirmation kind) {
        static constexpr settings_dialogs::Question questions[] = {
            {L"嘸．改 輸入分析",
             L"啟用後只會在本機保存普通、未提升桌面應用程式中無對應候選的輸入碼，以及您明確確認的錯字→正字配對。"
             L"\n敏感或無法辨識的欄位不保存這些內容；未知狀態會停用收集。"
             L"\n資料可由設定頁刪除或匯出，不會自動上傳或自動修正。確定要啟用輸入分析嗎？"},
            {L"嘸．改 輸入分析",
             L"只會加入您明確確認的這一組錯字→正字配對，不會由周圍文字推論其他修正。確定新增嗎？"},
            {L"清除並停用輸入分析",
             L"確定要清除本機輸入分析文字與觀察資料，並停用後續收集嗎？\n此操作無法復原。"},
        };
        return settings_dialogs::ask(owner, questions[static_cast<int>(kind)]);
    };
    std::function<std::optional<std::filesystem::path>(HWND)> pick_save_path = [](HWND owner) {
        return settings_dialogs::pick_save_path(owner, L"UTF-8 TSV (*.tsv)\0*.tsv\0所有檔案 (*.*)\0*.*\0", L"tsv",
                                                L"儲存輸入分析固定預覽");
    };
    std::function<HRESULT(HWND, InputScope)> set_input_scope = SetInputScope;
};

namespace analysis_settings_ui_detail {
struct AnalysisHost {
    using Request = analysis::AnalysisHostRequest;
    using Result = analysis::AnalysisHostClientResult;
    static constexpr UINT kCompletionMessage = WM_APP + 0x52;

    static bool succeeded(const analysis::AnalysisHostReply& reply) {
        return reply.outcome == analysis::AnalysisControlOutcome::Ack &&
            reply.failure == analysis::AnalysisStoreFailure::None;
    }
    static bool expired(const analysis::AnalysisHostReply& reply) {
        return reply.outcome == analysis::AnalysisControlOutcome::Failure &&
            (reply.failure == analysis::AnalysisStoreFailure::GenerationMismatch ||
             reply.failure == analysis::AnalysisStoreFailure::InvalidSnapshot);
    }
    static bool valid(const analysis::AnalysisControllerSnapshot& snapshot) {
        return snapshot.generation > 0 && snapshot.handle != 0;
    }
};
using AnalysisAsyncState = AsyncState<AnalysisHost>;

/** 同一登入工作階段只允許一個設定視窗確認配對；從詢問使用者到背景程序回覆為止都持有，其他視窗取不到。 */
inline std::shared_ptr<void> acquire_confirm_gate() {
    const HANDLE semaphore = CreateSemaphoreW(nullptr, 1, 1, L"Local\\LiuKaiAnalysisPairConfirmPending");
    if (WaitForSingleObject(semaphore, 0) != WAIT_OBJECT_0) {
        CloseHandle(semaphore);
        return nullptr;
    }
    return {semaphore, [](HANDLE held) {
                ReleaseSemaphore(held, 1, nullptr);
                CloseHandle(held);
            }};
}
} // namespace analysis_settings_ui_detail
} // namespace boshiamy
#endif
