#include "../win32.hpp"
#include <msi.h>
#include <msiquery.h>
#include <wtsapi32.h>

namespace win32 = boshiamy::win32;

static std::wstring session_text(DWORD session, WTS_INFO_CLASS kind) {
    LPWSTR raw = nullptr;
    DWORD size = 0;
    std::wstring text;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, kind, &raw, &size) && raw) text = raw;
    if (raw) WTSFreeMemory(raw);
    return text;
}
/** 拒絕以他人帳號提權：提權後的帳號必須就是登入這個桌面工作階段的帳號。 */
static bool desktop_session_matches(PSID process_sid) {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || session == 0) return false;
    const auto user = session_text(session, WTSUserName), domain = session_text(session, WTSDomainName);
    if (user.empty() || domain.empty()) return false;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    wchar_t resolved_domain[1024];
    DWORD sid_size = sizeof(sid), domain_size = 1024;
    SID_NAME_USE use{};
    return LookupAccountNameW(nullptr, (domain + L"\\" + user).c_str(), sid, &sid_size, resolved_domain, &domain_size,
                              &use) && IsValidSid(sid) && EqualSid(process_sid, sid);
}

/**
 * 整部電腦的安裝絕不能把輸入法登記到 SYSTEM 的 HKCU，也不能在 MSI 動作之間悄悄換了身分。
 * 這只是登記交易的其中一項前提。
 */
bool elevated_process_user(std::wstring& sid) {
    HANDLE raw = nullptr;
    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw)) {
        CloseHandle(raw);
        return false; // HKCU 與舊版登記後端使用的是程序身分。
    }
    if (GetLastError() != ERROR_NO_TOKEN || !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    const win32::Handle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(raw, TokenElevation, &elevation, sizeof(elevation), &size) || !elevation.TokenIsElevated)
        return false;
    const auto storage = win32::token_information(raw, TokenUser);
    if (storage.empty()) return false;
    const PSID user = reinterpret_cast<const TOKEN_USER*>(storage.data())->User.Sid;
    if (!IsValidSid(user)) return false;
    for (const auto service : {WinLocalSystemSid, WinLocalServiceSid, WinNetworkServiceSid})
        if (IsWellKnownSid(user, service)) return false;
    if (!desktop_session_matches(user)) return false;
    sid = win32::sid_text(user);
    return !sid.empty();
}
bool property(MSIHANDLE install, const wchar_t* name, std::wstring& value) {
    wchar_t empty[1]{};
    DWORD size = 0;
    const UINT status = MsiGetPropertyW(install, name, empty, &size);
    if (status != ERROR_MORE_DATA && status != ERROR_SUCCESS) return false;
    value.resize(++size);
    if (MsiGetPropertyW(install, name, value.data(), &size) != ERROR_SUCCESS) return false;
    value.resize(size);
    return true;
}
extern "C" __declspec(dllexport) UINT __stdcall CaptureUserContext(MSIHANDLE install) {
    std::wstring sid;
    return elevated_process_user(sid) && MsiSetPropertyW(install, L"ValidateUserContext", sid.c_str()) == ERROR_SUCCESS
        ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}
extern "C" __declspec(dllexport) UINT __stdcall ValidateUserContext(MSIHANDLE install) {
    std::wstring current, expected;
    return property(install, L"CustomActionData", expected) && elevated_process_user(current) && expected == current
        ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}
