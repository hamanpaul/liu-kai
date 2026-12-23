#pragma once
#include "../tsf/registration_support.hpp"

namespace liukai::wix_registration {
/** 只是登錄路徑的提示，不代表擁有權或可信檔案；不要開啟 DLL、追蹤路徑，也不要把路徑寫進安裝訊息。 */
inline bool points_to_r60(HKEY machine) {
    namespace setup = boshiamy::setup;
    setup::RegistryKey server;
    std::wstring path;
    if (setup::open_key(machine, L"Software\\Classes\\CLSID\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\InprocServer32",
                        KEY_QUERY_VALUE | KEY_WOW64_64KEY, &server) != ERROR_SUCCESS ||
        setup::read_string(server.get(), nullptr, &path) != S_OK) return false;
    const std::wstring suffix = L"\\versions\\0.0.0-dev.20261026.r60.machine-com-x64\\x64\\BoshiamyTsf.dll";
    // 必須是「磁碟機:\…」加上這個後綴。
    if (path.size() < suffix.size() + 4 || path.size() >= 1024) return false;
    const wchar_t drive = path[0] | 0x20;
    return drive >= L'a' && drive <= L'z' && path[1] == L':' && path[2] == L'\\' &&
        setup::exact_path_equal(path.substr(path.size() - suffix.size()), suffix);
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
