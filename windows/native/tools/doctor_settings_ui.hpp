#ifndef BOSHIAMY_WINDOWS_DOCTOR_SETTINGS_UI_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_SETTINGS_UI_HPP
#include "analysis_settings_ui.hpp"

namespace boshiamy {
enum class DoctorSettingsConfirmation { Enable, SaveExport, Clear };

/** 對外的動作；預設值是正式行為，測試可以逐項替換。 */
struct DoctorSettingsUiHooks {
    std::function<doctor::DoctorHostClientResult(const doctor::DoctorHostRequest&)> request =
        [](const doctor::DoctorHostRequest& request) { return doctor::doctor_host::request(request, 4'000, true); };
    std::function<bool(HWND, DoctorSettingsConfirmation)> confirm = [](HWND owner, DoctorSettingsConfirmation kind) {
        static constexpr settings_dialogs::Question questions[] = {
            {L"嘸．改 Doctor",
             L"啟用後會在本機記錄一般欄位的輸入流程狀態與耗時，不記錄輸入文字、按鍵內容或座標。\n"
             L"敏感或無法辨識的欄位只保留健康與生命週期事件。\n"
             L"資料最多保留 32 MiB 或 7 天；此選擇會保留，下次登入時繼續收集。確定要啟用 Doctor 嗎？"},
            {L"嘸．改 Doctor", L"預覽已固定。要選擇位置並儲存這份 Doctor ZIP 嗎？"},
            {L"清除 Doctor 資料", L"確定要清除目前可用的 Doctor 資料嗎？\n此操作無法復原。"},
        };
        return settings_dialogs::ask(owner, questions[static_cast<int>(kind)]);
    };
    std::function<std::optional<std::filesystem::path>(HWND)> pick_save_path = [](HWND owner) {
        return settings_dialogs::pick_save_path(owner, L"ZIP 壓縮檔 (*.zip)\0*.zip\0所有檔案 (*.*)\0*.*\0", L"zip",
                                                L"儲存 Doctor 匯出");
    };
};

struct DoctorHost {
    using Request = doctor::DoctorHostRequest;
    using Result = doctor::DoctorHostClientResult;
    static constexpr UINT kCompletionMessage = WM_APP + 0x51;

    static bool succeeded(const doctor::DoctorHostReply& reply) {
        return reply.failure == doctor::DoctorStoreFailure::None;
    }
    static bool expired(const doctor::DoctorHostReply& reply) {
        return reply.failure == doctor::DoctorStoreFailure::ExportExpired ||
            reply.failure == doctor::DoctorStoreFailure::EpochMismatch;
    }
    static bool valid(const doctor::DoctorHostSnapshot& snapshot) { return snapshot.handle != 0; }
};
} // namespace boshiamy
#endif
