#include "installer-session-guard.hpp"
#include <commctrl.h>
#include <unknwn.h>
#include <msiquery.h>
#include <cwchar>

// MinGW 沒有定義 WiX 標頭使用的舊式 SAL 名稱。libstdc++ 以相同名稱當參數名，所以只能在其他標頭之後定義。
#define __in _In_
#define __out _Out_
#define __in_z _In_z_
#define __in_z_opt _In_opt_z_
#define __out_ecount_opt(count) _Out_writes_opt_(count)
#include "sdk/BootstrapperApplicationTypes.h"
#include "sdk/IBootstrapperEngine.h"
#include "sdk/BAFunctions.h"
#include "installer-local-report.hpp"
#include <new>

namespace {
// WiX 6.0.2 的 StdBA LoadBAFunctions 要求 MAKEQWORDVERSION(2024,1,1,0)。
constexpr DWORD64 kBaFunctionsApiVersion = (DWORD64{2024} << 48) | (DWORD64{1} << 32) | (DWORD64{1} << 16);
HANDLE gLocalGuard = nullptr;

/** 建立時複製的命令資訊；命令結構的生命週期不保證超過 BAFunctionsCreate。 */
struct ReportContext {
    IBootstrapperEngine* engine;
    BOOTSTRAPPER_ACTION action;
    BOOTSTRAPPER_DISPLAY display;
};
ReportContext* gReportContext = nullptr;

/**
 * 只處理 OnApplyComplete：完整介面下真正失敗時，詢問是否存成本機回報。
 * 其他訊息一律維持 S_OK；回報流程出任何錯誤都不改變回傳值，也不動 results（重新啟動要求）。
 */
HRESULT WINAPI BaFunctionsProc(BA_FUNCTIONS_MESSAGE message, const LPVOID args, LPVOID results,
                               LPVOID context) noexcept {
    if (message != BA_FUNCTIONS_MESSAGE_ONAPPLYCOMPLETE || !args || !results || !context) return S_OK;
    const auto report = static_cast<const ReportContext*>(context);
    const auto complete = static_cast<const BA_ONAPPLYCOMPLETE_ARGS*>(args);
    // 這組結構的第一個欄位依標頭是 dwApiVersion；低於 WiX 5 的版本沒有本處讀取的欄位。
    if (complete->dwApiVersion < WIX_5_BOOTSTRAPPER_APPLICATION_API_VERSION) return S_OK;
    try {
        liukai::installer::report::EngineVariables variables(report->engine);
        std::wstring version;
        variables.Get(liukai::installer::report::kVersionVariable, &version);
        liukai::installer::report::SystemUi ui;
        liukai::installer::report::HandleApplyComplete(complete->hrStatus, report->action, report->display, version,
                                                       &variables, &ui);
    } catch (...) {
    }
    return S_OK;
}

/** 寫進 Burn 記錄；command 不是 nullptr 且為完整介面時，另外告訴使用者為什麼停止。 */
HRESULT Reject(IBootstrapperEngine* engine, const BOOTSTRAPPER_COMMAND* command, const wchar_t* stage,
               HRESULT error) noexcept {
    const bool busy = error == HRESULT_FROM_WIN32(ERROR_INSTALL_ALREADY_RUNNING);
    wchar_t message[256]{};
    std::swprintf(message, std::size(message), L"%ls stage=%ls hr=0x%08lx",
                  busy ? L"LIUKAI_GUARD_BUSY" : L"LIUKAI_GUARD_ERROR", stage, static_cast<unsigned long>(error));
    engine->Log(BOOTSTRAPPER_LOG_LEVEL_STANDARD, message);
    if (command && command->display == BOOTSTRAPPER_DISPLAY_FULL)
        MessageBoxW(nullptr,
                    busy ? L"已有嘸．改安裝或解除安裝正在執行。請等待完成後，再重新開啟本安裝程式。"
                         : L"無法確認安裝保護狀態，本次安裝已停止。",
                    L"嘸．改安裝程式", MB_OK | (busy ? MB_ICONWARNING : MB_ICONERROR));
    return error;
}

/** 升級時由新版 bundle 內嵌執行的舊版：保護已由外層取得，不能再要一次。 */
bool IsEmbeddedUpgradeRestore(const BOOTSTRAPPER_COMMAND& command) noexcept {
    return command.relationType == BOOTSTRAPPER_RELATION_UPGRADE &&
        command.display == BOOTSTRAPPER_DISPLAY_EMBEDDED &&
        (command.action == BOOTSTRAPPER_ACTION_UNINSTALL || command.action == BOOTSTRAPPER_ACTION_INSTALL);
}
}

extern "C" __declspec(dllexport) HRESULT WINAPI BAFunctionsCreate(const BA_FUNCTIONS_CREATE_ARGS* args,
                                                                  BA_FUNCTIONS_CREATE_RESULTS* results) noexcept {
    if (!args || !results) return E_POINTER;
    if (args->cbSize != sizeof(*args) || results->cbSize != sizeof(*results) || !args->pEngine) return E_INVALIDARG;
    const auto engine = args->pEngine;
    const auto command = args->pCommand;
    if (!command || command->cbSize != sizeof(*command)) return Reject(engine, nullptr, L"command", E_INVALIDARG);
    if (args->qwBAFunctionsAPIVersion != kBaFunctionsApiVersion)
        return Reject(engine, nullptr, L"api-version", HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH));
    wchar_t message[128] = L"LIUKAI_GUARD_EMBEDDED_UPGRADE";
    if (!IsEmbeddedUpgradeRestore(*command)) {
        if (gLocalGuard) return Reject(engine, command, L"local-state", HRESULT_FROM_WIN32(ERROR_INVALID_STATE));
        HANDLE raw = nullptr;
        HRESULT hr = liukai::installer::OpenInstallerGuardParent(&raw);
        if (FAILED(hr)) return Reject(engine, command, L"parent", hr);
        const boshiamy::win32::Handle parent(raw);
        hr = liukai::installer::AcquireInstallerSessionGuard(liukai::installer::kInstallerSessionGuardName, raw,
                                                             &gLocalGuard);
        if (FAILED(hr)) return Reject(engine, command, L"acquire", hr);
        std::swprintf(message, std::size(message), L"LIUKAI_GUARD_ACQUIRED keeper_pid=%lu", GetProcessId(raw));
    }
    engine->Log(BOOTSTRAPPER_LOG_LEVEL_STANDARD, message);
    auto* context = new (std::nothrow) ReportContext{engine, command->action, command->display};
    delete gReportContext;
    gReportContext = context;
    results->pfnBAFunctionsProc = BaFunctionsProc;
    // 配置失敗時沒有 context，BaFunctionsProc 會略過回報，安裝照常進行。
    results->pvBAFunctionsProcContext = context;
    return S_OK;
}

extern "C" __declspec(dllexport) void WINAPI BAFunctionsDestroy(const BA_FUNCTIONS_DESTROY_ARGS*,
                                                                BA_FUNCTIONS_DESTROY_RESULTS*) noexcept {
    if (gLocalGuard) CloseHandle(gLocalGuard);
    gLocalGuard = nullptr;
    delete gReportContext;
    gReportContext = nullptr;
}
