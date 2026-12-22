#pragma once
#include "../win32.hpp"

namespace liukai::wix_registration {
/** 只是登錄路徑的提示，不代表擁有權或可信檔案；不要開啟 DLL、追蹤路徑，也不要把路徑寫進安裝訊息。 */
inline bool points_to_r60(HKEY machine) noexcept {
    HKEY raw = nullptr;
    if (RegOpenKeyExW(machine, L"Software\\Classes\\CLSID\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\InprocServer32", 0,
                      KEY_QUERY_VALUE | KEY_WOW64_64KEY, &raw) != ERROR_SUCCESS) return false;
    const boshiamy::win32::Key server(raw);
    wchar_t value[1024];
    DWORD type = 0, bytes = sizeof(value);
    if (RegQueryValueExW(raw, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(value), &bytes) != ERROR_SUCCESS ||
        type != REG_SZ || bytes % sizeof(wchar_t)) return false;
    const std::wstring_view path(value, bytes / sizeof(wchar_t));
    constexpr std::wstring_view suffix = L"\\versions\\0.0.0-dev.20261026.r60.machine-com-x64\\x64\\BoshiamyTsf.dll";
    // 唯一的 NUL 必須是結尾，而且結尾前是「磁碟機:\…」加上這個後綴。
    if (path.size() <= suffix.size() + 4 || path.find(L'\0') != path.size() - 1) return false;
    const wchar_t drive = path[0] | 0x20;
    return drive >= L'a' && drive <= L'z' && path[1] == L':' && path[2] == L'\\' &&
        CompareStringOrdinal(&path[path.size() - suffix.size() - 1], -1, suffix.data(), -1, TRUE) == CSTR_EQUAL;
}

inline std::wstring failure_message(const std::wstring& stage, HRESULT result, bool machine_profile, HKEY machine) {
    // collect-install-diagnostics.ps1 會解析階段與十進位 HRESULT，格式不可改。
    const auto code =
        L"LiuKai registration: " + stage + L" HRESULT=" + std::to_wstring(static_cast<unsigned long>(result));
    if (result != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) return code;
    if (stage == L"modern-categories")
        return L"輸入法的 TSF 能力類別已存在。請保留診斷 ZIP，依 Windows 安裝說明 #35 檢查舊版註冊。 " + code;
    if (stage != L"legacy-profile") return code;
    if (machine_profile && points_to_r60(machine))
        return L"已有 TSF 語言設定，HKLM 登錄指向 R60 開發版。"
               L"請依 Windows 安裝說明 #35 處理，沒有卸載入口請保留診斷 ZIP。 " + code;
    return (machine_profile ? L"HKLM" : L"HKCU") +
        (L" 已有這個輸入法的 TSF 語言設定。請先確認並解除安裝舊版，"
         L"來源不明請保留診斷 ZIP，參閱 Windows 安裝說明 #35。 " + code);
}
}
