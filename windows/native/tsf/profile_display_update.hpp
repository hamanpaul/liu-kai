#pragma once
#include "registration_support.hpp"
#include <cstdint>
#include <tuple>

/** 設定檔顯示名稱的資料：TSF 執行期欄位、設定檔登錄值，以及兩個登錄檢視裡的原始名稱值。 */
namespace boshiamy::profile_display {
using namespace setup;

inline constexpr wchar_t kKnownOldDescription[] = L"嘸＋改 Liu-Kai";

struct ProfileMetadata {
    std::wstring description;
    std::wstring icon_file;
    DWORD icon_index = 0;
    DWORD enabled_by_default = 0;
    DWORD hidden_in_settings = 0;
    DWORD subitem_in_settings = 0;
};

// Captures both display strings and every profile/runtime field that a
// description-only update must leave unchanged.
struct ProfileSnapshot {
    DWORD profile_type = 0;
    LANGID language = 0;
    CLSID service = GUID_NULL;
    GUID profile = GUID_NULL;
    GUID category = GUID_NULL;
    DWORD capabilities = 0;
    DWORD flags = 0;
    uintptr_t substitute_hkl = 0;
    uintptr_t hkl = 0;
    std::wstring api_description;
    ProfileMetadata registry;
    BOOL enabled = FALSE;
    HRESULT active_result = E_UNEXPECTED;
    LANGID active_language = 0;
    GUID active_profile = GUID_NULL;
    HRESULT default_result = E_UNEXPECTED;
    CLSID default_service = CLSID_NULL;
    GUID default_profile = GUID_NULL;
    std::vector<GUID> categories;
};

/** 所有欄位，依 PDS1 快照的寫入順序；順序是格式的一部分，不能調換。 */
template <class Snapshot> auto profile_fields(Snapshot& snapshot) {
    auto& registry = snapshot.registry;
    return std::tie(snapshot.profile_type, snapshot.language, snapshot.service, snapshot.profile, snapshot.category,
        snapshot.capabilities, snapshot.flags, snapshot.substitute_hkl, snapshot.hkl, snapshot.api_description,
        registry.description, registry.icon_file, registry.icon_index, registry.enabled_by_default,
        registry.hidden_in_settings, registry.subitem_in_settings, snapshot.enabled, snapshot.active_result,
        snapshot.active_language, snapshot.active_profile, snapshot.default_result, snapshot.default_service,
        snapshot.default_profile, snapshot.categories);
}
inline bool operator==(const ProfileSnapshot& a, const ProfileSnapshot& b) {
    return profile_fields(a) == profile_fields(b);
}
inline bool same_except_descriptions(const ProfileSnapshot& a, ProfileSnapshot b) {
    b.api_description = a.api_description;
    b.registry.description = a.registry.description;
    return a == b;
}

inline bool known_description(const std::wstring& value) {
    return value == kKnownOldDescription || value == kDisplayDescription;
}
inline bool usable_icon_path(const std::wstring& path) { return absolute_path(path, MAX_PATH - 1); }

struct RawRegistryValue {
    LONG status = ERROR_FILE_NOT_FOUND;
    DWORD type = 0;
    std::vector<BYTE> bytes;
    bool operator==(const RawRegistryValue& other) const {
        return status == other.status && type == other.type && bytes == other.bytes;
    }
};
struct DisplayNameBinding {
    RawRegistryValue registry64;
    RawRegistryValue registry32;
    bool operator==(const DisplayNameBinding& other) const {
        return registry64 == other.registry64 && registry32 == other.registry32;
    }
};

namespace resource_name {
using setup::exact_path_equal;
}

} // namespace boshiamy::profile_display
