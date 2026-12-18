#pragma once
#include <windows.h>
#include <string>
#include <string_view>

namespace liukai::wix_registration {
// This is a hint about the registered path, not ownership or a trusted file.
// Do not open the DLL, follow its path or include it in the installer message.
inline bool points_to_r60(HKEY machine) noexcept {
    HKEY server=nullptr;
    if(RegOpenKeyExW(machine,L"Software\\Classes\\CLSID\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\InprocServer32",
                     0,KEY_QUERY_VALUE|KEY_WOW64_64KEY,&server)!=ERROR_SUCCESS)return false;
    wchar_t value[1024];
    DWORD type=0,bytes=sizeof(value);
    const auto status=RegQueryValueExW(server,nullptr,nullptr,&type,reinterpret_cast<BYTE*>(value),&bytes);
    RegCloseKey(server);
    if(status!=ERROR_SUCCESS||type!=REG_SZ||bytes<sizeof(wchar_t)||bytes%sizeof(wchar_t)!=0||
       value[bytes/sizeof(wchar_t)-1]!=L'\0')return false;
    const std::wstring_view path(value,bytes/sizeof(wchar_t)-1);
    constexpr std::wstring_view suffix=L"\\versions\\0.0.0-dev.20261026.r60.machine-com-x64\\x64\\BoshiamyTsf.dll";
    return path.size()>suffix.size()+3&&path.find(L'\0')==path.npos&&
        ((path[0]>=L'A'&&path[0]<=L'Z')||(path[0]>=L'a'&&path[0]<=L'z'))&&
        path[1]==L':'&&path[2]==L'\\'&&
        CompareStringOrdinal(value+path.size()-suffix.size(),-1,suffix.data(),-1,TRUE)==CSTR_EQUAL;
}

inline std::wstring failure_message(const wchar_t* stage,HRESULT result,bool machine_profile,HKEY machine) {
    // Keep the stage and decimal HRESULT intact for collect-install-diagnostics.ps1.
    const auto code=std::wstring(L"LiuKai registration: ")+stage+L" HRESULT="+std::to_wstring(static_cast<unsigned long>(result));
    if(result!=HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))return code;
    if(std::wstring_view(stage)==L"legacy-profile"){
        if(machine_profile&&points_to_r60(machine))
            return L"已有 TSF 語言設定，HKLM 登錄指向 R60 開發版。請依 Windows 安裝說明 #35 處理，沒有卸載入口請保留診斷 ZIP。 "+code;
        const auto scope=machine_profile?L"HKLM":L"HKCU";
        return std::wstring(scope)+L" 已有這個輸入法的 TSF 語言設定。請先確認並解除安裝舊版，來源不明請保留診斷 ZIP，參閱 Windows 安裝說明 #35。 "+code;
    }
    if(std::wstring_view(stage)==L"modern-categories")
        return L"輸入法的 TSF 能力類別已存在。請保留診斷 ZIP，依 Windows 安裝說明 #35 檢查舊版註冊。 "+code;
    return code;
}
}
