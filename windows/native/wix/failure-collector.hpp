#pragma once
#include "../win32.hpp"
#include "../installer/file_deployment.hpp"
#include "../installer/durable_cli_session.hpp"

/** 以 Windows PowerShell 執行已驗證的安裝指令碼，並在安裝失敗時收集診斷。 */
namespace liukai::wix_diagnostics {
namespace fs = std::filesystem;
namespace win32 = boshiamy::win32;
using boshiamy::installer::durable_cli::detail::ensure_directory_chain;
using boshiamy::installer::durable_cli::detail::make_token;
using boshiamy::installer::files::detail::absolute_no_reparse;
using boshiamy::installer::files::detail::sha256_file;
using boshiamy::installer::files::detail::widen_ascii;

inline std::vector<std::wstring> split_fields(const std::wstring& data) {
    std::vector<std::wstring> fields(1);
    for (const wchar_t ch : data) {
        if (ch == L'|') fields.emplace_back();
        else fields.back() += ch;
    }
    return fields;
}
inline bool parse_data(const std::wstring& input, std::wstring& sid, std::wstring& root, std::wstring& log) {
    const auto fields = split_fields(input);
    if (fields.size() != 3 || fields[0].empty() || fields[1].empty() || input.find(L'\0') != input.npos) return false;
    sid = fields[0];
    root = fields[1];
    log = fields[2];
    return true;
}

/** Windows 命令列的引號規則；這些引數不經過任何 shell 解讀。 */
inline std::wstring quote_argument(const std::wstring& input) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t ch : input) {
        if (ch == L'"') out.append(slashes + 1, L'\\');
        slashes = ch == L'\\' ? slashes + 1 : 0;
        out += ch;
    }
    return out.append(slashes, L'\\') + L'"';
}

/** 只用 System32 內、沿途沒有 reparse point 的 Windows PowerShell；找不到時為空路徑。 */
inline fs::path system_powershell() {
    wchar_t system[MAX_PATH + 1]{};
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    const auto shell = fs::path(system) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
    return length && length < MAX_PATH && absolute_no_reparse(shell, true) ? shell : fs::path();
}
/** 目前的環境區塊，但優先載入 shell 自己的模組。 */
inline std::wstring powershell_environment(const fs::path& shell) {
    const LPWCH block = GetEnvironmentStringsW();
    if (!block) return {};
    std::vector<std::wstring> entries;
    auto modules = L"PSModulePath=" + (shell.parent_path() / L"Modules").wstring();
    for (const wchar_t* at = block; *at; at += wcslen(at) + 1) {
        if (_wcsnicmp(at, L"PSModulePath=", 13) != 0) entries.push_back(at);
        else if (at[13]) modules += L";" + std::wstring(at + 13);
    }
    FreeEnvironmentStringsW(block);
    entries.push_back(modules);
    std::sort(entries.begin(), entries.end(), [](const std::wstring& left, const std::wstring& right) {
        return _wcsicmp(left.c_str(), right.c_str()) < 0;
    });
    std::wstring result;
    for (const auto& entry : entries) result += entry + L'\0';
    return result + L'\0';
}

using Options = std::vector<std::pair<std::wstring, std::wstring>>;
/** 執行指令碼並等待，回傳結束碼或啟動錯誤。逾時會終止程序，timeout 為 INFINITE 則絕不中斷。 */
inline DWORD run_powershell(const fs::path& shell, const fs::path& script, const Options& options, DWORD timeout,
                            HANDLE input = nullptr, HANDLE output = nullptr) {
    auto command = quote_argument(shell.wstring()) +
        L" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + quote_argument(script.wstring());
    for (const auto& [name, value] : options) command += L" " + name + L" " + quote_argument(value);
    auto environment = powershell_environment(shell);
    if (environment.empty()) return ERROR_NOT_ENOUGH_MEMORY;
    STARTUPINFOW startup{sizeof(startup)};
    if (output) startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input;
    startup.hStdOutput = startup.hStdError = output;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(shell.c_str(), command.data(), nullptr, nullptr, output != nullptr,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(), nullptr, &startup, &process))
        return GetLastError();
    const win32::Handle thread(process.hThread), child(process.hProcess);
    const DWORD waited = WaitForSingleObject(process.hProcess, timeout);
    DWORD code = ERROR_TIMEOUT;
    if (waited == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, ERROR_TIMEOUT);
        WaitForSingleObject(process.hProcess, 5000);
    } else if (waited != WAIT_OBJECT_0 || !GetExitCodeProcess(process.hProcess, &code)) {
        code = GetLastError();
    }
    return code;
}

/**
 * 只供已知的 MSI 產品與已驗證的起始使用者呼叫。指令碼留在 MSI 所有的 Program Files 目錄，不複製到可寫入的暫存執行路徑。
 * 錯誤只回報給 MSI，收集診斷絕不擋住復原。
 */
inline DWORD run_script(const fs::path& root, const fs::path& script, const fs::path& output, const std::wstring& log,
                        const std::string& expected_hash, const std::wstring& stage = L"",
                        const std::wstring& hresult = L"") {
    if (!absolute_no_reparse(script, true) || sha256_file(script) != expected_hash) return ERROR_CRC;
    if (!ensure_directory_chain(output)) return ERROR_ACCESS_DENIED;
    const auto shell = system_powershell();
    if (shell.empty()) return ERROR_PATH_NOT_FOUND;
    Options options{{L"-OutputDirectory", output.wstring()}, {L"-InstallRoot", root.wstring()}};
    if (fs::path(log).is_absolute()) options.push_back({L"-MsiLog", log});
    if (!stage.empty() && !hresult.empty())
        options.insert(options.end(), {{L"-FailureStage", stage}, {L"-FailureHResult", hresult}});
    return run_powershell(shell, script, options, 60000);
}
inline DWORD run(const fs::path& root, const fs::path& output, const std::wstring& log,
                 const std::string& expected_hash) {
    return run_script(root, root / L"support" / L"collect-install-diagnostics.ps1", output, log, expected_hash);
}
}
