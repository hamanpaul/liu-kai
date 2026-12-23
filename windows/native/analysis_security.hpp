#ifndef LIUKAI_WINDOWS_ANALYSIS_SECURITY_HPP
#define LIUKAI_WINDOWS_ANALYSIS_SECURITY_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "win32.hpp"

/** 輸入分析的共享記憶體、管線與資料夾都只給目前使用者；這裡逐項核對安全描述元。 */
namespace boshiamy::analysis {

/** 擁有者是 sid，且 DACL 只有一筆給 sid 的允許項目時回傳該項目。 */
inline const ACCESS_ALLOWED_ACE* analysis_owner_ace(
    const win32::SecurityParts& parts, const std::wstring& sid, bool require_protected) {
    auto* ace = win32::sole_ace(parts.dacl, ACCESS_ALLOWED_ACE_TYPE);
    const bool exclusive = ace && !sid.empty() && win32::sid_text(parts.owner) == sid &&
        win32::sid_text(&ace->SidStart) == sid && (parts.is_protected || !require_protected);
    return exclusive ? ace : nullptr;
}

/** 描述元只給 sid 恰好 access 的權限，而且標示中完整性、不准較低完整性寫入。 */
inline bool analysis_exclusive_security(PSECURITY_DESCRIPTOR descriptor, const std::wstring& sid, ACCESS_MASK access) {
    const win32::SecurityParts parts(descriptor);
    const auto* ace = analysis_owner_ace(parts, sid, true);
    return ace && !(ace->Header.AceFlags & INHERITED_ACE) && ace->Mask == access &&
        win32::no_write_up_level(parts.labels) == SECURITY_MANDATORY_MEDIUM_RID;
}

inline bool analysis_exclusive_object(HANDLE object, const std::wstring& sid, ACCESS_MASK access) {
    auto descriptor = win32::object_security(
        object, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION);
    return !descriptor.empty() && analysis_exclusive_security(descriptor.data(), sid, access);
}

}  // namespace boshiamy::analysis

#endif
