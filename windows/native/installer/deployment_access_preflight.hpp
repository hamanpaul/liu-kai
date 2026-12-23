#ifndef LIUKAI_INSTALLER_DEPLOYMENT_ACCESS_PREFLIGHT_HPP
#define LIUKAI_INSTALLER_DEPLOYMENT_ACCESS_PREFLIGHT_HPP

#include "../win32.hpp"
#include <sddl.h>

namespace boshiamy::installer::deployment_access {

inline constexpr const wchar_t* kCategoryParent =
    L"SOFTWARE\\Microsoft\\CTF\\TIP\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\Category\\Category";
inline constexpr const wchar_t* kItemParent =
    L"SOFTWARE\\Microsoft\\CTF\\TIP\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\Category\\Item\\"
    L"{5D7C4291-2B34-4CE8-8A11-39627105C42E}";
inline constexpr const wchar_t* kStopAncestor = L"SOFTWARE\\Microsoft\\CTF\\TIP";
inline constexpr REGSAM kRequestedAccess = KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_WOW64_64KEY;

inline bool canonical_sid(const std::wstring& text) {
    if (text.empty() || text.size() > 184 || text.find(L'\0') != text.npos) return false;
    PSID raw = nullptr;
    if (!ConvertStringSidToSidW(text.c_str(), &raw)) return false;
    const win32::Local<void> sid(raw);
    return IsValidSid(sid.get()) && win32::sid_text(sid.get()) == text;
}

class WindowsApi {
public:
    DWORD process_user_sid(std::wstring* sid) {
        sid->clear();
        HANDLE raw = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return GetLastError();
        const win32::Handle token(raw);
        const std::vector<BYTE> data = win32::token_information(token.get(), TokenUser);
        if (data.size() < sizeof(TOKEN_USER) || data.size() > 65536) return win32::last_error(ERROR_INVALID_DATA);
        const PSID user = reinterpret_cast<const TOKEN_USER*>(data.data())->User.Sid;
        if (!user || !IsValidSid(user)) return ERROR_INVALID_SID;
        *sid = win32::sid_text(user);
        return sid->empty() ? win32::last_error(ERROR_INVALID_SID) : ERROR_SUCCESS;
    }
};

/** 一個父機碼的探測結果；path 是最後嘗試開啟的位置。 */
struct Probe {
    bool checked = false;
    std::wstring path;
    DWORD status = ERROR_GEN_FAILURE;
    bool passed() const { return checked && status == ERROR_SUCCESS; }
};
struct Result {
    std::wstring expected_sid;
    std::wstring actual_sid;
    DWORD token_status = ERROR_INVALID_SID;
    bool identity_match = false;
    Probe category;
    Probe item;
    bool passed() const { return identity_match && category.passed() && item.passed(); }
};

/** 從 path 往上找第一個存在的機碼，最遠到 kStopAncestor，並以建立子機碼需要的權限開啟。 */
inline Probe probe_existing_ancestor(std::wstring path) {
    const std::wstring stop = kStopAncestor;
    for (;; path.resize(path.rfind(L'\\'))) {
        HKEY key = nullptr;
        const LSTATUS opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, kRequestedAccess, &key);
        const win32::Key owned(key);
        const auto status = static_cast<DWORD>(opened);
        if ((status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND) || path == stop)
            return {true, path, status};
        if (path.rfind(stop + L'\\', 0)) return {true, path, ERROR_INVALID_DATA};
    }
}

inline Result check(const std::wstring& expected) {
    Result result;
    result.expected_sid = expected;
    if (!canonical_sid(expected)) return result;
    result.token_status = WindowsApi().process_user_sid(&result.actual_sid);
    if (result.token_status == ERROR_SUCCESS && !canonical_sid(result.actual_sid))
        result.token_status = ERROR_INVALID_SID;
    // 權杖屬於其他使用者時絕不探測 HKLM。
    result.identity_match = result.token_status == ERROR_SUCCESS && result.actual_sid == expected;
    if (!result.identity_match) return result;
    result.category = probe_existing_ancestor(kCategoryParent);
    result.item = probe_existing_ancestor(kItemParent);
    return result;
}
} // namespace boshiamy::installer::deployment_access
#endif
