#ifndef BOSHIAMY_WIN32_HPP
#define BOSHIAMY_WIN32_HPP
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

/** 各模組共用的 Win32 包裝：資源自動釋放、錯誤碼轉換、檔案讀寫、登錄值與權杖查詢。 */
namespace boshiamy::win32 {

/** 上一個錯誤碼；API 失敗卻沒有設定錯誤時用 fallback。 */
inline DWORD last_error(DWORD fallback = ERROR_GEN_FAILURE) noexcept {
    const DWORD error = GetLastError();
    return error == ERROR_SUCCESS ? fallback : error;
}
inline HRESULT last_hresult(DWORD fallback = ERROR_GEN_FAILURE) noexcept { return HRESULT_FROM_WIN32(last_error(fallback)); }

struct HandleCloser {
    using pointer = HANDLE;
    void operator()(HANDLE value) const noexcept { CloseHandle(value); }
};
struct KeyCloser {
    using pointer = HKEY;
    void operator()(HKEY value) const noexcept { RegCloseKey(value); }
};
struct LocalFreer {
    void operator()(void* value) const noexcept { LocalFree(value); }
};
struct ViewUnmapper {
    void operator()(void* view) const noexcept { UnmapViewOfFile(view); }
};
using Handle = std::unique_ptr<void, HandleCloser>;
using Key = std::unique_ptr<HKEY__, KeyCloser>;
using View = std::unique_ptr<void, ViewUnmapper>;
template <typename T> using Local = std::unique_ptr<T, LocalFreer>;

/** INVALID_HANDLE_VALUE 與 nullptr 都視為沒有取得。 */
inline Handle own(HANDLE value) noexcept { return Handle(value == INVALID_HANDLE_VALUE ? nullptr : value); }

inline Handle open_file(const std::wstring& path, DWORD access, DWORD share, DWORD disposition,
                        DWORD flags = FILE_ATTRIBUTE_NORMAL) noexcept {
    return own(CreateFileW(path.c_str(), access, share, nullptr, disposition, flags, nullptr));
}

/** 存在、不是 reparse point，而且是（或不是）目錄。 */
inline bool plain_path(const std::wstring& path, bool directory) noexcept {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        !(attributes & FILE_ATTRIBUTE_DIRECTORY) == !directory;
}
inline bool plain_file(const std::wstring& path) noexcept { return plain_path(path, false); }
inline bool plain_directory(const std::wstring& path) noexcept { return plain_path(path, true); }

/** 從目前位置讀滿 size 位元組；不足視為讀取失敗。成功回傳 ERROR_SUCCESS。 */
inline DWORD read_exact(HANDLE file, void* target, std::uint64_t size) noexcept {
    for (auto* at = static_cast<char*>(target); size;) {
        DWORD copied = 0;
        if (!ReadFile(file, at, static_cast<DWORD>(std::min<std::uint64_t>(size, 1u << 30)), &copied, nullptr) || !copied)
            return last_error(ERROR_READ_FAULT);
        at += copied;
        size -= copied;
    }
    return ERROR_SUCCESS;
}

inline DWORD write_all(HANDLE file, std::string_view bytes) noexcept {
    while (!bytes.empty()) {
        DWORD written = 0;
        if (!WriteFile(file, bytes.data(), static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 1u << 30)), &written, nullptr) || !written)
            return last_error(ERROR_WRITE_FAULT);
        bytes.remove_prefix(written);
    }
    return ERROR_SUCCESS;
}

/** 讀整個檔案；超過 maximum 時回傳 ERROR_FILE_TOO_LARGE，配置失敗回傳 ERROR_OUTOFMEMORY。 */
inline DWORD read_file(const std::wstring& path, std::uint64_t maximum, std::string* bytes,
                       DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE) noexcept {
    bytes->clear();
    const Handle file = open_file(path, GENERIC_READ, share, OPEN_EXISTING);
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.get(), &size)) return last_error();
    if (static_cast<std::uint64_t>(size.QuadPart) > maximum) return ERROR_FILE_TOO_LARGE;
    try {
        bytes->resize(static_cast<std::size_t>(size.QuadPart));
    } catch (...) {
        return ERROR_OUTOFMEMORY;
    }
    return read_exact(file.get(), bytes->data(), bytes->size());
}

/** 登錄值的原始內容；type 可為 nullptr。成功回傳 ERROR_SUCCESS。 */
inline LSTATUS read_value(HKEY key, const wchar_t* name, std::vector<BYTE>* data, DWORD* type = nullptr) {
    for (DWORD size = 256;;) {
        data->resize(size);
        const LSTATUS status = RegQueryValueExW(key, name, nullptr, type, data->data(), &size);
        if (status == ERROR_MORE_DATA) continue;
        data->resize(status == ERROR_SUCCESS ? size : 0);
        return status;
    }
}

/** 權杖資訊；失敗時為空，錯誤碼在 GetLastError。 */
inline std::vector<BYTE> token_information(HANDLE token, TOKEN_INFORMATION_CLASS kind) {
    DWORD size = 0;
    GetTokenInformation(token, kind, nullptr, 0, &size);
    std::vector<BYTE> data(size);
    if (!size || !GetTokenInformation(token, kind, data.data(), size, &size)) data.clear();
    return data;
}

inline std::wstring sid_text(PSID sid) {
    LPWSTR raw = nullptr;
    if (!sid || !ConvertSidToStringSidW(sid, &raw)) return {};
    return Local<wchar_t>(raw).get();
}

/** 由 SDDL 建立的安全屬性；descriptor 的壽命跟著這個物件。 */
struct Security {
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    HRESULT result;

    explicit Security(HRESULT failure = E_UNEXPECTED) noexcept : result(failure) {}
    explicit Security(const std::wstring& sddl) noexcept { build(sddl); }

    bool build(const std::wstring& sddl) noexcept {
        descriptor = nullptr;
        result = ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr) ? S_OK : last_hresult();
        owned_.reset(descriptor);
        attributes.lpSecurityDescriptor = descriptor;
        return SUCCEEDED(result);
    }

private:
    Local<void> owned_;
};

/** 核心物件的安全描述元；失敗時為空，錯誤碼在 GetLastError。 */
inline std::vector<BYTE> object_security(HANDLE object, SECURITY_INFORMATION kind) {
    DWORD size = 0;
    GetKernelObjectSecurity(object, kind, nullptr, 0, &size);
    std::vector<BYTE> descriptor(size);
    if (!size || !GetKernelObjectSecurity(object, kind, descriptor.data(), size, &size)) descriptor.clear();
    return descriptor;
}

/** 描述元裡需要核對的部分，指標指向描述元內部；沒有的部分是空指標。 */
struct SecurityParts {
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PACL labels = nullptr;
    bool is_protected = false;

    explicit SecurityParts(PSECURITY_DESCRIPTOR descriptor) noexcept {
        SECURITY_DESCRIPTOR_CONTROL control = 0;
        DWORD revision = 0;
        BOOL present = FALSE;
        BOOL defaulted = FALSE;
        const bool readable = descriptor && GetSecurityDescriptorControl(descriptor, &control, &revision) &&
            GetSecurityDescriptorOwner(descriptor, &owner, &defaulted) &&
            GetSecurityDescriptorDacl(descriptor, &present, &dacl, &defaulted) &&
            GetSecurityDescriptorSacl(descriptor, &present, &labels, &defaulted);
        is_protected = control & SE_DACL_PROTECTED;
        if (readable) return;
        // 有一部分讀不出來就當作擁有者與 DACL 都沒有，讓核對失敗。
        owner = nullptr;
        dacl = nullptr;
    }
};

/** ACL 恰好只有一筆指定型別、內容完整的項目時回傳它。標籤 ACE 與允許 ACE 的版面相同，可以共用。 */
inline ACCESS_ALLOWED_ACE* sole_ace(PACL acl, BYTE type) noexcept {
    void* raw = nullptr;
    if (!acl || acl->AceCount != 1 || !GetAce(acl, 0, &raw)) return nullptr;
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    const bool complete = ace->Header.AceType == type && ace->Header.AceSize >= sizeof(*ace) &&
        IsValidSid(&ace->SidStart) &&
        ace->Header.AceSize >= offsetof(ACCESS_ALLOWED_ACE, SidStart) + GetLengthSid(&ace->SidStart);
    return complete ? ace : nullptr;
}

/** 唯一的標籤禁止較低完整性寫入時，回傳它的完整性等級；其他情況一律是 0（不受信任）。 */
inline DWORD no_write_up_level(PACL labels) noexcept {
    const SID_IDENTIFIER_AUTHORITY authority = SECURITY_MANDATORY_LABEL_AUTHORITY;
    auto* label = sole_ace(labels, SYSTEM_MANDATORY_LABEL_ACE_TYPE);
    if (!label || !(label->Mask & SYSTEM_MANDATORY_LABEL_NO_WRITE_UP)) return 0;
    const PSID sid = &label->SidStart;
    const bool mandatory = *GetSidSubAuthorityCount(sid) == 1 &&
        !std::memcmp(GetSidIdentifierAuthority(sid), &authority, sizeof(authority));
    return mandatory ? *GetSidSubAuthority(sid, 0) : 0;
}

/** 轉換失敗（例如不合法的 UTF-8）時回傳空字串。 */
inline std::wstring to_wide(std::string_view text, UINT code_page = CP_UTF8) {
    const int source = static_cast<int>(text.size());
    std::wstring wide(MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, text.data(), source, nullptr, 0), L'\0');
    MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, text.data(), source, wide.data(), static_cast<int>(wide.size()));
    return wide;
}
inline std::string to_utf8(std::wstring_view text) {
    const int source = static_cast<int>(text.size());
    std::string bytes(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), source, nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), source, bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr);
    return bytes;
}

} // namespace boshiamy::win32
#endif
