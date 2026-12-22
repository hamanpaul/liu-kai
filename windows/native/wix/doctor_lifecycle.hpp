#ifndef BOSHIAMY_WINDOWS_WIX_DOCTOR_LIFECYCLE_HPP
#define BOSHIAMY_WINDOWS_WIX_DOCTOR_LIFECYCLE_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "../doctor_host.hpp"
#include "../installer/file_deployment.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace boshiamy::doctor::installer {

enum class DoctorLifecycleAction : std::uint32_t {
    StopForUpgrade = 1,
    StopForRemoval = 2,
    ResumeAfterUpgrade = 3,
};

enum class DoctorLifecycleDisposition : std::uint32_t {
    Failed = 0,
    HelperCompleted = 1,
    StopNotNeeded = 2,
};

inline constexpr DWORD kNoHelperExitCode = 0xffffffffUL;

/** 一般使用者權杖應有的完整性等級；其他組合（例如未提升卻是高完整性）都不接受。 */
constexpr bool ordinary_integrity(bool elevated, std::uint32_t integrity_rid) noexcept {
    return integrity_rid == static_cast<std::uint32_t>(
        elevated ? SECURITY_MANDATORY_HIGH_RID : SECURITY_MANDATORY_MEDIUM_RID);
}

struct DoctorLifecycleResult {
    HRESULT result = E_UNEXPECTED;
    DWORD helper_exit_code = kNoHelperExitCode;
    bool same_user = false;
    bool used_linked_token = false;
    bool used_shell_token = false;
    bool elevated = true;
    std::uint32_t integrity_rid = 0;
    DoctorLifecycleDisposition disposition = DoctorLifecycleDisposition::Failed;

    bool ok() const noexcept {
        if (FAILED(result) || !same_user || !ordinary_integrity(elevated, integrity_rid)) return false;
        if (disposition == DoctorLifecycleDisposition::HelperCompleted) return !helper_exit_code && !elevated;
        return disposition == DoctorLifecycleDisposition::StopNotNeeded && helper_exit_code == kNoHelperExitCode &&
            !used_linked_token && !used_shell_token;
    }
};

struct DoctorLifecycleTarget {
    std::filesystem::path product_root;
    std::filesystem::path settings_exe_path;
    std::string settings_sha256;
    std::wstring expected_user_sid;
    DWORD timeout_ms = 0;
};

namespace doctor_lifecycle_detail {

namespace files = boshiamy::installer::files::detail;
using doctor_host_detail::TokenContext;
using doctor_host_detail::normal_same_user;
using doctor_host_detail::token_context;

/** 可以直接把 value 的位址交給 API 填入的控制代碼。 */
struct UniqueHandle {
    HANDLE value = nullptr;

    UniqueHandle() = default;
    UniqueHandle(const UniqueHandle &) = delete;
    ~UniqueHandle() { reset(); }

    void reset() noexcept {
        if (value) CloseHandle(value);
        value = nullptr;
    }
};

/** 指定使用者的環境區塊；userenv.dll 只從 System32 載入。 */
class UserEnvironment {
public:
    explicit UserEnvironment(HANDLE token)
        : module_(LoadLibraryExW(L"userenv.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        if (!module_) return;
        const auto create = reinterpret_cast<BOOL(WINAPI *)(LPVOID *, HANDLE, BOOL)>(
            GetProcAddress(module_, "CreateEnvironmentBlock"));
        destroy_ = reinterpret_cast<BOOL(WINAPI *)(LPVOID)>(GetProcAddress(module_, "DestroyEnvironmentBlock"));
        if (!create || !destroy_ || !create(&block_, token, FALSE)) block_ = nullptr;
    }
    UserEnvironment(const UserEnvironment &) = delete;
    ~UserEnvironment() {
        if (block_) destroy_(block_);
        if (module_) FreeLibrary(module_);
    }

    void *block() const noexcept { return block_; }

private:
    HMODULE module_;
    BOOL(WINAPI *destroy_)(LPVOID) = nullptr;
    LPVOID block_ = nullptr;
};

inline HRESULT last_hresult() noexcept {
    const HRESULT result = detail::hresult_from_last_error();
    return FAILED(result) ? result : E_FAIL;
}

inline HRESULT duplicate_verified_primary_token(
    HANDLE selected, const std::wstring &expected_sid, DWORD expected_session, UniqueHandle *primary) {
    // The observed CreateProcessWithTokenW guest path requires both adjustment
    // rights on the fresh primary handle.
    if (!DuplicateTokenEx(selected,
                          TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT |
                              TOKEN_ADJUST_SESSIONID,
                          nullptr, SecurityImpersonation, TokenPrimary, &primary->value))
        return last_hresult();
    TOKEN_TYPE type{};
    HRESULT result = detail::token_value(primary->value, TokenType, &type);
    if (SUCCEEDED(result) &&
        (type != TokenPrimary || !normal_same_user(token_context(primary->value), expected_sid, expected_session)))
        result = E_ACCESSDENIED;
    if (FAILED(result)) primary->reset();
    return result;
}

/** 取得可用來建立程序的一般使用者權杖；連結權杖只能識別時，改用同一工作階段的檔案總管權杖。 */
inline HRESULT medium_primary_token(HANDLE selected, const std::wstring &expected_sid, DWORD expected_session,
                                    UniqueHandle *primary, bool *used_shell_token) {
    *used_shell_token = false;
    primary->reset();
    if (!normal_same_user(token_context(selected), expected_sid, expected_session)) return E_ACCESSDENIED;
    TOKEN_TYPE type{};
    SECURITY_IMPERSONATION_LEVEL level = SecurityImpersonation;
    HRESULT result = detail::token_value(selected, TokenType, &type);
    if (SUCCEEDED(result) && type != TokenPrimary)
        result = detail::token_value(selected, TokenImpersonationLevel, &level);
    if (FAILED(result)) return result;
    if (level >= SecurityImpersonation)
        return duplicate_verified_primary_token(selected, expected_sid, expected_session, primary);
    if (level != SecurityIdentification) return E_ACCESSDENIED;

    const HWND shell_window = GetShellWindow();
    DWORD shell_pid = 0;
    if (!shell_window || !GetWindowThreadProcessId(shell_window, &shell_pid) || !shell_pid) return last_hresult();
    DWORD shell_session = 0;
    if (!ProcessIdToSessionId(shell_pid, &shell_session) || shell_session != expected_session) return E_ACCESSDENIED;
    const win32::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shell_pid));
    if (!process) return last_hresult();
    const auto image = doctor_host_detail::process_image(process.get());
    if (image.empty()) return last_hresult();
    std::wstring windows(doctor_host_detail::kMaximumImagePath, L'\0');
    windows.resize(GetWindowsDirectoryW(windows.data(), doctor_host_detail::kMaximumImagePath));
    const auto explorer = std::filesystem::path(windows) / L"explorer.exe";
    if (!files::absolute_no_reparse(explorer, true) || !files::absolute_no_reparse(image, true) ||
        !doctor_host_detail::same_path(image, explorer))
        return E_ACCESSDENIED;

    const auto token = detail::process_token(process.get(), TOKEN_QUERY | TOKEN_DUPLICATE);
    if (!token) return last_hresult();
    if (!normal_same_user(token_context(token.get()), expected_sid, expected_session)) return E_ACCESSDENIED;
    result = duplicate_verified_primary_token(token.get(), expected_sid, expected_session, primary);
    *used_shell_token = SUCCEEDED(result);
    return result;
}

inline bool trusted_original_caller(
    const TokenContext &context, const std::wstring &expected_sid, bool for_stop_preflight) {
    return SUCCEEDED(context.result) && !context.user_sid.empty() && context.user_sid == expected_sid &&
        context.session_id && !context.app_container && !doctor_host_detail::service_account(context.user_sid) &&
        (!for_stop_preflight || ordinary_integrity(context.elevated, context.integrity_rid));
}

/** S_OK：沒有收集程序也沒有自動啟動值，不需要停止。S_FALSE：要執行停止程式。 */
inline HRESULT stop_preflight(
    const std::wstring &user_sid, const std::wstring &run_key_path, const std::wstring &writer_scope) {
    const auto mutex_name = DoctorRuntimeOwnership::mutex_name(user_sid, writer_scope);
    const win32::Handle writer(OpenMutexW(SYNCHRONIZE | READ_CONTROL, FALSE, mutex_name.c_str()));
    if (writer) {
        const auto security = UserSecurity::create_mutex();
        if (FAILED(security.result)) return security.result;
        if (!doctor_runtime_detail::last_dacl_matches(writer.get(), security.descriptor)) return E_ACCESSDENIED;
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
        return detail::hresult_from_last_error();
    }
    if (run_key_path.empty() || run_key_path.front() == L'\\') return E_INVALIDARG;
    HKEY key = nullptr;
    LSTATUS status = RegOpenKeyExW(HKEY_USERS, (user_sid + L"\\" + run_key_path).c_str(), 0, KEY_QUERY_VALUE, &key);
    const win32::Key owned(key);
    if (status == ERROR_SUCCESS)
        status = RegQueryValueExW(key, kDoctorHostRunValueName, nullptr, nullptr, nullptr, nullptr);
    const bool absent = status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
    if (status != ERROR_SUCCESS && !absent) return HRESULT_FROM_WIN32(status);
    return absent && !writer ? S_OK : S_FALSE;
}

inline const wchar_t *action_argument(DoctorLifecycleAction action) {
    switch (action) {
    case DoctorLifecycleAction::StopForUpgrade:
        return kDoctorMaintenanceStopUpgradeArgument;
    case DoctorLifecycleAction::StopForRemoval:
        return kDoctorMaintenanceStopRemovalArgument;
    case DoctorLifecycleAction::ResumeAfterUpgrade:
        return kDoctorMaintenanceResumeArgument;
    }
    return nullptr;
}

/** 位置正確（正式安裝另外要求版本目錄與雜湊相符）的設定程式；任何一項不符時回傳空路徑。 */
inline std::filesystem::path verified_settings_exe(const DoctorLifecycleTarget &target, bool verify_hash) {
    if (!files::absolute_no_reparse(target.product_root, true) ||
        !files::absolute_no_reparse(target.settings_exe_path, true))
        return {};
    const auto root = doctor_host_detail::canonical_path(target.product_root);
    const auto executable = doctor_host_detail::canonical_path(target.settings_exe_path);
    std::error_code error;
    if (!std::filesystem::is_directory(root, error) || !std::filesystem::is_regular_file(executable, error) ||
        !files::is_within(root, executable) || executable.filename() != L"LiuKaiSettings.exe")
        return {};
    if (!verify_hash) return executable;
    const auto version = executable.parent_path().parent_path().filename();
    const bool verified = executable == root / L"versions" / version / L"x64" / L"LiuKaiSettings.exe" &&
        files::valid_hash(target.settings_sha256) && files::sha256_file(executable) == target.settings_sha256;
    return verified ? executable : std::filesystem::path();
}

/** environment 只供測試使用；提升權限的安裝程序一律改用目標使用者自己的環境。 */
inline DoctorLifecycleResult launch_impl(
    const DoctorLifecycleTarget &target, DoctorLifecycleAction action, bool verify_hash,
    const std::wstring &run_key_path, const std::wstring &writer_scope, std::vector<wchar_t> *environment) {
    DoctorLifecycleResult result;
    const auto fail = [&result](HRESULT failure) {
        result.result = failure;
        return result;
    };
    const auto &expected_sid = target.expected_user_sid;
    const wchar_t *argument = action_argument(action);
    if (!argument || expected_sid.empty() || !target.timeout_ms) return fail(E_INVALIDARG);
    const auto settings_exe = verified_settings_exe(target, verify_hash);
    if (settings_exe.empty()) return fail(HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH));
    auto command = L"\"" + settings_exe.wstring() + L"\" " + argument;

    const auto process_token = detail::process_token(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE);
    if (!process_token) return fail(last_hresult());
    const auto original = token_context(process_token.get());
    const bool stopping = action != DoctorLifecycleAction::ResumeAfterUpgrade;
    if (!trusted_original_caller(original, expected_sid, stopping)) return fail(E_ACCESSDENIED);
    result.same_user = true;
    result.elevated = original.elevated;
    result.integrity_rid = original.integrity_rid;
    if (stopping) {
        const HRESULT preflight = stop_preflight(expected_sid, run_key_path, writer_scope);
        if (preflight == S_OK) result.disposition = DoctorLifecycleDisposition::StopNotNeeded;
        if (preflight != S_FALSE) return fail(preflight);
    }

    win32::Handle linked_token;
    if (original.elevated) {
        TOKEN_LINKED_TOKEN linked{};
        const HRESULT queried = detail::token_value(process_token.get(), TokenLinkedToken, &linked);
        if (FAILED(queried)) return fail(queried);
        linked_token.reset(linked.LinkedToken);
    }
    const HANDLE selected = original.elevated ? linked_token.get() : process_token.get();
    if (!normal_same_user(token_context(selected), expected_sid, original.session_id)) return fail(E_ACCESSDENIED);
    result.used_linked_token = original.elevated;
    result.elevated = false;
    result.integrity_rid = SECURITY_MANDATORY_MEDIUM_RID;

    constexpr DWORD kCreationFlags = CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    auto startup = doctor_host_detail::hidden_startup();
    PROCESS_INFORMATION process{};
    BOOL created = FALSE;
    if (original.elevated) {
        UniqueHandle primary;
        const HRESULT converted =
            medium_primary_token(selected, expected_sid, original.session_id, &primary, &result.used_shell_token);
        if (FAILED(converted)) return fail(converted);
        const UserEnvironment user_environment(primary.value);
        if (!user_environment.block()) return fail(last_hresult());
        created = CreateProcessAsUserW(primary.value, settings_exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                                       kCreationFlags, user_environment.block(), nullptr, &startup, &process);
        if (!created && (GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_PRIVILEGE_NOT_HELD))
            created = CreateProcessWithTokenW(primary.value, 0, settings_exe.c_str(), command.data(), kCreationFlags,
                                              user_environment.block(), nullptr, &startup, &process);
    } else {
        created = CreateProcessW(settings_exe.c_str(), command.data(), nullptr, nullptr, FALSE, kCreationFlags,
                                 environment ? environment->data() : nullptr, nullptr, &startup, &process);
    }
    if (!created) return fail(last_hresult());
    const win32::Handle child(process.hProcess);
    const win32::Handle thread(process.hThread);

    const auto image = doctor_host_detail::process_image(child.get());
    if (image.empty()) return fail(last_hresult());
    if (!doctor_host_detail::same_path(image, settings_exe)) return fail(HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH));
    const auto child_token = detail::process_token(child.get());
    if (!child_token) return fail(last_hresult());
    const auto context = token_context(child_token.get());
    result.same_user = normal_same_user(context, expected_sid, original.session_id);
    result.elevated = context.elevated;
    result.integrity_rid = context.integrity_rid;
    if (!result.same_user) return fail(E_ACCESSDENIED);

    const DWORD wait = WaitForSingleObject(child.get(), target.timeout_ms);
    if (wait == WAIT_TIMEOUT) return fail(HRESULT_FROM_WIN32(WAIT_TIMEOUT));
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(child.get(), &result.helper_exit_code))
        return fail(last_hresult());
    if (result.helper_exit_code) return fail(E_FAIL);
    result.disposition = DoctorLifecycleDisposition::HelperCompleted;
    return fail(S_OK);
}

} // namespace doctor_lifecycle_detail

inline DoctorLifecycleResult launch_as_same_user_medium(
    const DoctorLifecycleTarget &target, DoctorLifecycleAction action) {
    return doctor_lifecycle_detail::launch_impl(target, action, true, kDoctorHostProductRunKey, {}, nullptr);
}

#ifdef BOSHIAMY_DOCTOR_INSTALLER_TESTING
namespace test {

struct Options {
    std::filesystem::path product_root;
    std::filesystem::path settings_exe_path;
    std::filesystem::path doctor_root;
    DoctorBuildMetadata build;
    std::wstring run_key_path;
    DWORD timeout_ms = 0;
};

inline DoctorLifecycleResult launch(const Options &options, DoctorLifecycleAction action) {
    std::wstring user_sid;
    detail::own_user_sid(&user_sid);
    doctor_host_test::Options host;
    host.root = options.doctor_root;
    host.build = options.build;
    host.settings_exe_path = options.settings_exe_path;
    host.run_key_path = options.run_key_path;
    auto environment = doctor_host_detail::test_environment_block(host);
    return doctor_lifecycle_detail::launch_impl(
        {options.product_root, options.settings_exe_path, {}, user_sid, options.timeout_ms}, action, false,
        options.run_key_path, doctor_host_detail::test_writer_scope(host), &environment);
}

} // namespace test
#endif

} // namespace boshiamy::doctor::installer

#endif
