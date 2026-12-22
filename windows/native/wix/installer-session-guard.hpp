#pragma once
#include "../win32.hpp"
#include <tlhelp32.h>

/** 同一部電腦同時只能有一個安裝程式：以具名 mutex 的存在為準，並由上層的 Burn 程序持有，直到它結束。 */
namespace liukai::installer {
namespace win32 = boshiamy::win32;

inline constexpr wchar_t kInstallerSessionGuardName[] =
    L"Global\\LiuKai-Burn-94C1F608-8C0F-424C-A572-E0F4BCB10327-v1";

namespace detail {
/** 程序擁有者的 SID，不配置記憶體。 */
struct ProcessUser {
    alignas(TOKEN_USER) BYTE storage[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    PSID sid = nullptr;
    HRESULT load(HANDLE process) noexcept {
        HANDLE raw = nullptr;
        if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return win32::last_hresult();
        const win32::Handle token(raw);
        DWORD written = 0;
        if (!GetTokenInformation(raw, TokenUser, storage, sizeof(storage), &written)) return win32::last_hresult();
        sid = reinterpret_cast<TOKEN_USER*>(storage)->User.Sid;
        return sid && IsValidSid(sid) ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_SID);
    }
};
inline HRESULT process_live(HANDLE process) noexcept {
    const DWORD result = WaitForSingleObject(process, 0);
    if (result == WAIT_FAILED) return win32::last_hresult();
    return result == WAIT_TIMEOUT ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}
}

/** 開啟上層程序；PID 可能已被重複使用，所以還要確認它仍在執行、比目前程序早建立，而且屬於同一個使用者。 */
inline HRESULT OpenInstallerGuardParent(HANDLE* parent) noexcept {
    if (!parent) return E_POINTER;
    *parent = nullptr;
    const auto snapshot = win32::own(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot) return win32::last_hresult();
    DWORD parent_pid = 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
        if (entry.th32ProcessID != GetCurrentProcessId()) continue;
        if (parent_pid) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        parent_pid = entry.th32ParentProcessID;
    }
    if (GetLastError() != ERROR_NO_MORE_FILES) return win32::last_hresult();
    if (!parent_pid || parent_pid == GetCurrentProcessId()) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    win32::Handle candidate(
        OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, parent_pid));
    if (!candidate) return win32::last_hresult();
    HRESULT result = detail::process_live(candidate.get());
    if (FAILED(result)) return result;
    FILETIME own_created, parent_created, ignored;
    if (!GetProcessTimes(GetCurrentProcess(), &own_created, &ignored, &ignored, &ignored) ||
        !GetProcessTimes(candidate.get(), &parent_created, &ignored, &ignored, &ignored)) return win32::last_hresult();
    if (CompareFileTime(&parent_created, &own_created) > 0) return HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
    detail::ProcessUser own_user, parent_user;
    result = own_user.load(GetCurrentProcess());
    if (SUCCEEDED(result)) result = parent_user.load(candidate.get());
    if (FAILED(result)) return result;
    if (!EqualSid(own_user.sid, parent_user.sid)) return E_ACCESSDENIED;
    result = detail::process_live(candidate.get());
    if (SUCCEEDED(result)) *parent = candidate.release();
    return result;
}

/** 建立 mutex，並把控制代碼複製到 keeper_process，讓保護持續到那個程序結束。 */
inline HRESULT AcquireInstallerSessionGuard(const wchar_t* name, HANDLE keeper_process, HANDLE* local_handle) noexcept {
    if (!local_handle) return E_POINTER;
    *local_handle = nullptr;
    if (!name || !*name || !keeper_process) return E_INVALIDARG;
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100000;;;AU)",
                                                              SDDL_REVISION_1, &raw, nullptr))
        return win32::last_hresult();
    const win32::Local<void> descriptor(raw);
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), raw, FALSE};
    SetLastError(ERROR_SUCCESS);
    win32::Handle mutex(CreateMutexExW(&attributes, name, 0, SYNCHRONIZE));
    if (!mutex) return win32::last_hresult();
    // 存在就代表忙碌；這個 mutex 沒有執行緒擁有權。
    const DWORD error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS) return HRESULT_FROM_WIN32(ERROR_INSTALL_ALREADY_RUNNING);
    if (error != ERROR_SUCCESS) return HRESULT_FROM_WIN32(error);
    HANDLE remote = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), mutex.get(), keeper_process, &remote, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return win32::last_hresult();
    *local_handle = mutex.release();
    return S_OK;
}
}
