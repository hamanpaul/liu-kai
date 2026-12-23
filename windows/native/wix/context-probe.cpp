#include "../win32.hpp"
#include <msi.h>
#include <msiquery.h>

/** 唯讀的 MSI 自訂動作診斷：不寫登錄，也不更動 TSF。 */
extern "C" __declspec(dllexport) UINT __stdcall ProbeContext(MSIHANDLE install) {
    namespace win32 = boshiamy::win32;
    HANDLE raw = nullptr;
    const bool impersonating = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw);
    if (!impersonating && (GetLastError() != ERROR_NO_TOKEN ||
                           !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))) return ERROR_INSTALL_FAILURE;
    const win32::Handle token(raw);
    const auto user = win32::token_information(raw, TokenUser);
    const auto sid = user.empty() ? L"" : win32::sid_text(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0, token_session = 0, session = 0;
    if (sid.empty() || !GetTokenInformation(raw, TokenElevation, &elevation, sizeof(elevation), &size) ||
        !GetTokenInformation(raw, TokenSessionId, &token_session, sizeof(token_session), &size) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &session)) return ERROR_INSTALL_FAILURE;
    HKEY marker = nullptr;
    const auto path = L"Software\\LiuKai\\Installer\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\Profile";
    const LSTATUS found = RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &marker);
    const win32::Key key(marker);
    if (found != ERROR_SUCCESS && found != ERROR_FILE_NOT_FOUND && found != ERROR_PATH_NOT_FOUND)
        return ERROR_INSTALL_FAILURE;
    const auto line = std::wstring(L"LiuKai MSI context: token=") + (impersonating ? L"thread" : L"process") + L" sid=" +
        sid + L" elevated=" + (elevation.TokenIsElevated ? L"true" : L"false") + L" token_session=" +
        std::to_wstring(token_session) + L" process_session=" + std::to_wstring(session) + L" hkcu_marker=" +
        (found == ERROR_SUCCESS ? L"present" : L"absent");
    PMSIHANDLE record = MsiCreateRecord(1);
    if (!record || MsiRecordSetStringW(record, 0, line.c_str()) != ERROR_SUCCESS) return ERROR_INSTALL_FAILURE;
    MsiProcessMessage(install, INSTALLMESSAGE_INFO, record);
    return ERROR_SUCCESS;
}
