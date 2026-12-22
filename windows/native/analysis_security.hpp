#ifndef LIUKAI_WINDOWS_ANALYSIS_SECURITY_HPP
#define LIUKAI_WINDOWS_ANALYSIS_SECURITY_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "win32.hpp"

#include <cstddef>

/** 輸入分析的共享記憶體、管線與資料夾都只給目前使用者；這裡負責建立與逐項核對安全描述元。 */
namespace boshiamy::analysis {

/** 由 SDDL 建立的安全屬性；descriptor 的壽命跟著這個物件。 */
struct AnalysisSecurity {
    SECURITY_ATTRIBUTES attributes{};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    HRESULT result = E_UNEXPECTED;

    bool build(const std::wstring& sddl) noexcept {
        const bool built = ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr);
        result = built ? S_OK : win32::last_hresult();
        owned_.reset(descriptor);
        attributes = {sizeof(attributes), descriptor, FALSE};
        return SUCCEEDED(result);
    }

private:
    win32::Local<void> owned_;
};

inline std::wstring analysis_token_sid(HANDLE token) {
    const auto user = win32::token_information(token, TokenUser);
    return user.empty() ? std::wstring() : win32::sid_text(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid);
}

/** ACL 恰好只有一筆指定型別、對象是 sid 的項目時回傳它。標籤 ACE 與允許 ACE 的版面相同，可以共用。 */
inline const ACCESS_ALLOWED_ACE* analysis_sole_ace(PACL acl, BYTE type, const std::wstring& sid) {
    void* raw = nullptr;
    if (!acl || acl->AceCount != 1 || !GetAce(acl, 0, &raw)) return nullptr;
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    const bool matches = ace->Header.AceType == type && ace->Header.AceSize >= sizeof(ACCESS_ALLOWED_ACE) &&
        win32::sid_text(&ace->SidStart) == sid &&
        ace->Header.AceSize >= offsetof(ACCESS_ALLOWED_ACE, SidStart) + GetLengthSid(&ace->SidStart);
    return matches ? ace : nullptr;
}

/** 擁有者是 sid，且 DACL 只有一筆給 sid 的允許項目時回傳該項目。 */
inline const ACCESS_ALLOWED_ACE* analysis_owner_ace(
    PSECURITY_DESCRIPTOR descriptor, const std::wstring& sid, bool require_protected) {
    PSID owner = nullptr;
    PACL dacl = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!descriptor || sid.empty() || !GetSecurityDescriptorOwner(descriptor, &owner, &defaulted) ||
        win32::sid_text(owner) != sid || !GetSecurityDescriptorControl(descriptor, &control, &revision) ||
        (require_protected && !(control & SE_DACL_PROTECTED)) ||
        !GetSecurityDescriptorDacl(descriptor, &present, &dacl, &defaulted) || !present)
        return nullptr;
    return analysis_sole_ace(dacl, ACCESS_ALLOWED_ACE_TYPE, sid);
}

/** 描述元只給 sid 恰好 access 的權限，而且標示中完整性、不准較低完整性寫入。 */
inline bool analysis_exclusive_security(PSECURITY_DESCRIPTOR descriptor, const std::wstring& sid, ACCESS_MASK access) {
    const auto* ace = analysis_owner_ace(descriptor, sid, true);
    PACL labels = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    if (!ace || (ace->Header.AceFlags & INHERITED_ACE) || ace->Mask != access ||
        !GetSecurityDescriptorSacl(descriptor, &present, &labels, &defaulted) || !present)
        return false;
    const auto* label = analysis_sole_ace(labels, SYSTEM_MANDATORY_LABEL_ACE_TYPE, L"S-1-16-8192");
    return label && (label->Mask & SYSTEM_MANDATORY_LABEL_NO_WRITE_UP);
}

inline bool analysis_exclusive_object(HANDLE object, const std::wstring& sid, ACCESS_MASK access) {
    constexpr SECURITY_INFORMATION requested =
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION;
    DWORD size = 0;
    GetKernelObjectSecurity(object, requested, nullptr, 0, &size);
    std::vector<BYTE> descriptor(size);
    return size && GetKernelObjectSecurity(object, requested, descriptor.data(), size, &size) &&
        analysis_exclusive_security(descriptor.data(), sid, access);
}

}  // namespace boshiamy::analysis

#endif
