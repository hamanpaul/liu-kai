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

struct Result {
    std::wstring expected_sid;
    std::wstring actual_sid;
    DWORD token_status = ERROR_GEN_FAILURE;
    bool identity_match = false;
    bool category_checked = false;
    std::wstring category_probed_path;
    DWORD category_open_status = ERROR_GEN_FAILURE;
    bool item_checked = false;
    std::wstring item_probed_path;
    DWORD item_open_status = ERROR_GEN_FAILURE;
    bool passed() const {
        return token_status == ERROR_SUCCESS && identity_match && category_checked &&
            category_open_status == ERROR_SUCCESS && item_checked && item_open_status == ERROR_SUCCESS;
    }
};

class Api {
public:
    virtual ~Api() = default;
    virtual DWORD process_user_sid(std::wstring* sid) = 0;
    virtual DWORD open_existing_hklm64(const wchar_t* path, REGSAM requested) = 0;
};

/** 從 path 往上找第一個存在的機碼，最遠到 kStopAncestor；回傳開啟結果。 */
inline DWORD probe_existing_ancestor(std::wstring* path, Api& api) {
    const std::wstring stop = kStopAncestor;
    for (;; path->resize(path->rfind(L'\\'))) {
        const DWORD status = api.open_existing_hklm64(path->c_str(), kRequestedAccess);
        if ((status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND) || *path == stop) return status;
        if (path->rfind(stop + L'\\', 0)) return ERROR_INVALID_DATA;
    }
}

inline Result check(const std::wstring& expected, Api& api) {
    Result result;
    result.expected_sid = expected;
    result.token_status = ERROR_INVALID_SID;
    if (!canonical_sid(expected)) return result;
    result.token_status = api.process_user_sid(&result.actual_sid);
    if (result.token_status == ERROR_SUCCESS && !canonical_sid(result.actual_sid))
        result.token_status = ERROR_INVALID_SID;
    // 權杖屬於其他使用者時絕不探測 HKLM。
    result.identity_match = result.token_status == ERROR_SUCCESS && result.actual_sid == expected;
    if (!result.identity_match) return result;
    result.category_checked = true;
    result.category_probed_path = kCategoryParent;
    result.category_open_status = probe_existing_ancestor(&result.category_probed_path, api);
    result.item_checked = true;
    result.item_probed_path = kItemParent;
    result.item_open_status = probe_existing_ancestor(&result.item_probed_path, api);
    return result;
}

class WindowsApi final : public Api {
public:
    DWORD process_user_sid(std::wstring* sid) override {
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
    DWORD open_existing_hklm64(const wchar_t* path, REGSAM requested) override {
        HKEY key = nullptr;
        const LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, requested, &key);
        const win32::Key owned(key);
        return static_cast<DWORD>(status);
    }
};
} // namespace boshiamy::installer::deployment_access
#endif
