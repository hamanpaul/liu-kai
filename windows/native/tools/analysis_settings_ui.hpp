#ifndef BOSHIAMY_WINDOWS_ANALYSIS_SETTINGS_UI_HPP
#define BOSHIAMY_WINDOWS_ANALYSIS_SETTINGS_UI_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <inputscope.h>

#include "../doctor_host.hpp"

#include <cwchar>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace boshiamy {

enum class AnalysisSettingsConfirmation {
    Enable,
    ConfirmPair,
    ClearAndDisable,
};

using AnalysisSettingsRequest =
    std::function<analysis::AnalysisHostClientResult(
        const analysis::AnalysisHostRequest &)>;
using AnalysisSettingsConfirm =
    std::function<bool(
        HWND,
        AnalysisSettingsConfirmation)>;
using AnalysisSettingsSavePicker =
    std::function<std::optional<std::filesystem::path>(
        HWND)>;
using AnalysisSettingsSetInputScope =
    std::function<HRESULT(HWND, InputScope)>;

struct AnalysisSettingsUiHooks {
    AnalysisSettingsRequest request;
    AnalysisSettingsConfirm confirm;
    AnalysisSettingsSavePicker pick_save_path;
    AnalysisSettingsSetInputScope set_input_scope;

    static AnalysisSettingsUiHooks product();
};

namespace analysis_settings_ui_detail {

inline bool valid_snapshot(
    const analysis::AnalysisControllerSnapshot &snapshot) {
    return snapshot.generation > 0 &&
        snapshot.handle != 0;
}

inline bool host_result_ok(
    const analysis::AnalysisHostClientResult &result) {
    return result.failure ==
            analysis::AnalysisHostClientFailure::None &&
        result.reply.protocol_failure ==
            analysis::AnalysisHostProtocolFailure::None &&
        result.reply.outcome ==
            analysis::AnalysisControlOutcome::Ack &&
        result.reply.failure ==
            analysis::AnalysisStoreFailure::None;
}

inline bool authoritative_stale_snapshot(
    const analysis::AnalysisHostClientResult &result) {
    return result.failure ==
            analysis::AnalysisHostClientFailure::None &&
        result.reply.protocol_failure ==
            analysis::AnalysisHostProtocolFailure::None &&
        result.reply.outcome ==
            analysis::AnalysisControlOutcome::Failure &&
        (result.reply.failure ==
                analysis::AnalysisStoreFailure::
                    GenerationMismatch ||
            result.reply.failure ==
                analysis::AnalysisStoreFailure::
                    InvalidSnapshot);
}

class AnalysisConfirmGate {
public:
    AnalysisConfirmGate(
        const AnalysisConfirmGate &) = delete;
    AnalysisConfirmGate &operator=(
        const AnalysisConfirmGate &) = delete;

    ~AnalysisConfirmGate() {
        if (!semaphore_) return;
        if (held_) {
            ReleaseSemaphore(
                semaphore_, 1, nullptr);
        }
        CloseHandle(semaphore_);
    }

    static std::unique_ptr<AnalysisConfirmGate> try_acquire() {
        HANDLE semaphore = CreateSemaphoreW(
            nullptr,
            1,
            1,
            L"Local\\LiuKaiAnalysisPairConfirmPending");
        if (!semaphore) return nullptr;
        const DWORD acquired = WaitForSingleObject(
            semaphore, 0);
        if (acquired != WAIT_OBJECT_0) {
            CloseHandle(semaphore);
            return nullptr;
        }
        return std::unique_ptr<AnalysisConfirmGate>(
            new AnalysisConfirmGate(semaphore));
    }

private:
    explicit AnalysisConfirmGate(HANDLE semaphore)
        : semaphore_(semaphore),
          held_(true) {}

    HANDLE semaphore_ = nullptr;
    bool held_ = false;
};

class AnalysisAsyncState {
public:
    struct Completion {
        analysis::AnalysisHostRequest request;
        analysis::AnalysisHostClientResult result;
    };

    static constexpr UINT kCompletionMessage =
        WM_APP + 0x52;

    void attach(HWND hwnd, std::uint32_t token) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (closing_) return;
        hwnd_ = hwnd;
        token_ = token;
        accepting_ = hwnd != nullptr;
    }

    bool begin(
        const std::shared_ptr<AnalysisAsyncState> &self,
        AnalysisSettingsRequest callback,
        const analysis::AnalysisHostRequest &request,
        std::uint32_t *completion_id,
        std::unique_ptr<AnalysisConfirmGate> confirm_gate =
            {}) {
        if (!callback || !completion_id) return false;
        std::uint32_t id = 0;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (closing_ || busy_) return false;
            busy_ = true;
            id = ++next_completion_id_;
            *completion_id = id;
        }
        try {
            std::thread(
                [self,
                 callback = std::move(callback),
                 request,
                 id,
                 confirm_gate =
                     std::move(confirm_gate)]() mutable {
                    self->run(
                        callback,
                        request,
                        id,
                        std::move(confirm_gate));
                })
                .detach();
            return true;
        } catch (const std::system_error &) {
            std::lock_guard<std::mutex> guard(mutex_);
            busy_ = false;
            return false;
        }
    }

    bool take(
        std::uint32_t id,
        Completion *completion) {
        if (!completion) return false;
        std::lock_guard<std::mutex> guard(mutex_);
        const auto found =
            completions_.find(id);
        if (found == completions_.end()) {
            return false;
        }
        *completion = std::move(found->second);
        completions_.erase(found);
        return true;
    }

    void close(
        const std::shared_ptr<
            AnalysisAsyncState> &self,
        const AnalysisSettingsRequest &callback) {
        std::optional<
            analysis::AnalysisHostRequest> cleanup;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (closing_) return;
            closing_ = true;
            accepting_ = false;
            hwnd_ = nullptr;
            if (!busy_ &&
                cleanup_snapshot_ &&
                callback) {
                cleanup = cancel_request(
                    *cleanup_snapshot_);
                cleanup_snapshot_.reset();
                busy_ = true;
            }
        }
        if (!cleanup) return;
        try {
            std::thread(
                [self](
                    const AnalysisSettingsRequest
                        &request_callback,
                    const analysis::AnalysisHostRequest
                        &cancel) {
                    self->run_cleanup(
                        request_callback, cancel);
                },
                callback,
                *cleanup)
                .detach();
        } catch (const std::system_error &) {
            std::lock_guard<std::mutex> guard(mutex_);
            busy_ = false;
        }
    }

private:
    AnalysisAsyncState() = default;

    static analysis::AnalysisHostClientResult invoke(
        const AnalysisSettingsRequest &callback,
        const analysis::AnalysisHostRequest &request) {
        try {
            return callback(request);
        } catch (...) {
            analysis::AnalysisHostClientResult result;
            result.failure =
                analysis::AnalysisHostClientFailure::
                    Disconnect;
            result.platform_result_code =
                static_cast<std::int32_t>(
                    E_UNEXPECTED);
            return result;
        }
    }

    static analysis::AnalysisHostRequest cancel_request(
        const analysis::AnalysisControllerSnapshot
            &snapshot) {
        analysis::AnalysisHostRequest request;
        request.command =
            analysis::AnalysisHostCommand::Cancel;
        request.snapshot = snapshot;
        return request;
    }

    void run(
        const AnalysisSettingsRequest &callback,
        const analysis::AnalysisHostRequest &request,
        std::uint32_t id,
        std::unique_ptr<AnalysisConfirmGate>
            confirm_gate) {
        auto result = invoke(callback, request);
        confirm_gate.reset();
        std::optional<
            analysis::AnalysisHostRequest> cleanup;
        bool post = false;
        HWND hwnd = nullptr;
        std::uint32_t token = 0;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (request.command ==
                    analysis::AnalysisHostCommand::
                        Prepare &&
                host_result_ok(result) &&
                valid_snapshot(
                    result.reply.snapshot)) {
                cleanup_snapshot_ =
                    result.reply.snapshot;
            } else if (
                request.command ==
                    analysis::AnalysisHostCommand::
                        Save &&
                (host_result_ok(result) ||
                    authoritative_stale_snapshot(
                        result))) {
                cleanup_snapshot_.reset();
            } else if (
                request.command ==
                    analysis::AnalysisHostCommand::
                        Preview &&
                authoritative_stale_snapshot(
                    result)) {
                cleanup_snapshot_.reset();
            } else if (
                request.command ==
                    analysis::AnalysisHostCommand::
                        Cancel &&
                (host_result_ok(result) ||
                    authoritative_stale_snapshot(
                        result))) {
                cleanup_snapshot_.reset();
            }

            if (closing_ &&
                cleanup_snapshot_ &&
                request.command !=
                    analysis::AnalysisHostCommand::
                        Cancel) {
                cleanup = cancel_request(
                    *cleanup_snapshot_);
                cleanup_snapshot_.reset();
            } else {
                busy_ = false;
            }

            if (accepting_ &&
                !closing_ &&
                hwnd_) {
                completions_.emplace(
                    id,
                    Completion{
                        request,
                        std::move(result),
                    });
                hwnd = hwnd_;
                token = token_;
                post = true;
            }
        }

        if (post &&
            !PostMessageW(
                hwnd,
                kCompletionMessage,
                static_cast<WPARAM>(token),
                static_cast<LPARAM>(id))) {
            std::lock_guard<std::mutex> guard(
                mutex_);
            completions_.erase(id);
        }
        if (cleanup) {
            run_cleanup(callback, *cleanup);
        }
    }

    void run_cleanup(
        const AnalysisSettingsRequest &callback,
        const analysis::AnalysisHostRequest &request) {
        invoke(callback, request);
        std::lock_guard<std::mutex> guard(mutex_);
        busy_ = false;
    }

    std::mutex mutex_;
    std::map<std::uint32_t, Completion>
        completions_;
    bool accepting_ = false;
    bool closing_ = false;
    bool busy_ = false;
    HWND hwnd_ = nullptr;
    std::uint32_t token_ = 0;
    std::uint32_t next_completion_id_ = 0;
    std::optional<
        analysis::AnalysisControllerSnapshot>
        cleanup_snapshot_;

    friend struct AnalysisAsyncStateFactory;
};

struct AnalysisAsyncStateFactory {
    static std::shared_ptr<
        AnalysisAsyncState> create() {
        return std::shared_ptr<AnalysisAsyncState>(
            new AnalysisAsyncState());
    }
};

} // namespace analysis_settings_ui_detail

inline AnalysisSettingsUiHooks
AnalysisSettingsUiHooks::product() {
    AnalysisSettingsUiHooks hooks;
    hooks.request =
        [](const analysis::AnalysisHostRequest
               &request) {
            return doctor::doctor_host::
                analysis_request(
                    request, 4'000, true);
        };
    hooks.confirm =
        [](HWND owner,
           AnalysisSettingsConfirmation kind) {
            const wchar_t *message = L"";
            const wchar_t *title =
                L"嘸．改 輸入分析";
            switch (kind) {
            case AnalysisSettingsConfirmation::
                Enable:
                message =
                    L"啟用後只會在本機保存普通、未提升桌面應用程式中"
                    L"無對應候選的輸入碼，以及您明確確認的錯字→正字配對。"
                    L"\n敏感或無法辨識的欄位不保存這些內容；未知狀態會停用收集。"
                    L"\n資料可由設定頁刪除或匯出，不會自動上傳或自動修正。"
                    L"確定要啟用輸入分析嗎？";
                break;
            case AnalysisSettingsConfirmation::
                ConfirmPair:
                message =
                    L"只會加入您明確確認的這一組錯字→正字配對，"
                    L"不會由周圍文字推論其他修正。確定新增嗎？";
                break;
            case AnalysisSettingsConfirmation::
                ClearAndDisable:
                message =
                    L"確定要清除本機輸入分析文字與觀察資料，"
                    L"並停用後續收集嗎？\n此操作無法復原。";
                title =
                    L"清除並停用輸入分析";
                break;
            }
            return MessageBoxW(
                owner,
                message,
                title,
                MB_YESNO |
                    MB_ICONQUESTION |
                    MB_DEFBUTTON2) == IDYES;
        };
    hooks.pick_save_path =
        [](HWND owner)
        -> std::optional<std::filesystem::path> {
            std::wstring destination(
                4096, L'\0');
            OPENFILENAMEW dialog{};
            dialog.lStructSize =
                sizeof(dialog);
            dialog.hwndOwner = owner;
            dialog.lpstrFilter =
                L"UTF-8 TSV (*.tsv)\0*.tsv\0"
                L"所有檔案 (*.*)\0*.*\0\0";
            dialog.lpstrFile =
                destination.data();
            dialog.nMaxFile =
                static_cast<DWORD>(
                    destination.size());
            dialog.lpstrDefExt = L"tsv";
            dialog.lpstrTitle =
                L"儲存輸入分析固定預覽";
            dialog.Flags =
                OFN_EXPLORER |
                OFN_NOCHANGEDIR |
                OFN_OVERWRITEPROMPT |
                OFN_PATHMUSTEXIST;
            if (!GetSaveFileNameW(&dialog)) {
                return std::nullopt;
            }
            destination.resize(
                static_cast<std::size_t>(
                    std::wcslen(
                        destination.data())));
            if (destination.empty()) {
                return std::nullopt;
            }
            return std::filesystem::path(
                destination);
        };
    hooks.set_input_scope =
        [](HWND control, InputScope scope) {
            return SetInputScope(
                control, scope);
        };
    return hooks;
}

} // namespace boshiamy

#endif
