#pragma once
#include "com_registration.hpp"
#include "profile_display_update.hpp"
#include <algorithm>

namespace boshiamy::profile_display {

inline constexpr WORD kBrandingIconResourceId = 101;

namespace windows_detail {

inline std::wstring profile_key_path() {
    return L"SOFTWARE\\Microsoft\\CTF\\TIP\\" + guid_text(kServiceClsid) + L"\\LanguageProfile\\0x00000404\\" +
        guid_text(kProfileGuid);
}

// Lifecycle installation needs the icon binding, not a complete display-edit
// snapshot. A freshly registered Windows profile can omit the settings UI
// DWORDs; requiring them here makes successful RegisterProfile look like a
// failed installation. Keep the full metadata reader below strict for edits.
inline HRESULT read_profile_icon_path(HKEY hive, const std::wstring& key_path, std::wstring* path) {
    if (!path) return E_POINTER;
    path->clear();
    RegistryKey key;
    const LSTATUS status = open_key(hive, key_path, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key);
    if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
    const HRESULT read = read_string(key.get(), L"IconFile", path);
    return read == S_OK && path->empty() ? kInvalidData : read;
}

inline DWORD read_dword(HKEY key, const wchar_t* name) {
    DWORD type = 0, value = 0, bytes = sizeof(value);
    demand_win32(RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &bytes));
    demand_that(type == REG_DWORD && bytes == sizeof(value), kInvalidData);
    return value;
}
inline void read_profile_metadata(ProfileMetadata* metadata) {
    RegistryKey key;
    demand_win32(open_key(HKEY_LOCAL_MACHINE, profile_key_path(), KEY_QUERY_VALUE, &key));
    demand(read_string(key.get(), L"Description", &metadata->description));
    demand(read_string(key.get(), L"IconFile", &metadata->icon_file));
    metadata->icon_index = read_dword(key.get(), L"IconIndex");
    metadata->enabled_by_default = read_dword(key.get(), L"Enable");
    metadata->hidden_in_settings = read_dword(key.get(), L"HiddenInSettingUI");
    metadata->subitem_in_settings = read_dword(key.get(), L"SubItemInSettingUI");
}

/** 目前使用者的 COM 註冊確實屬於本產品時的 DLL 路徑，否則為空。 */
inline std::wstring owned_com_server_path() {
    const auto registration = [](const std::wstring& dll) {
        return ComServerRegistration(HKEY_CURRENT_USER, kServiceClsid, dll);
    };
    RegistryKey server;
    std::wstring path;
    if (open_key(HKEY_CURRENT_USER, registration({}).key_path() + L"\\InprocServer32", KEY_QUERY_VALUE, &server) ||
        read_string(server.get(), nullptr, &path) != S_OK || registration(path).matches() != S_OK) return {};
    return path;
}

inline bool validate_brand_resource(const std::wstring& icon_file) {
    if (!usable_icon_path(icon_file)) return false;
    const DWORD attributes = GetFileAttributesW(icon_file.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    const Owned<HMODULE> module(LoadLibraryExW(icon_file.c_str(), nullptr,
        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE));
    // RT_GROUP_ICON can expand to an ANSI pointer in non-UNICODE builds even
    // when FindResourceW is selected. Keep both resource arguments wide.
    return module.get() &&
        FindResourceW(module.get(), MAKEINTRESOURCEW(kBrandingIconResourceId), MAKEINTRESOURCEW(14));
}

// RegisterProfile exposes bEnabledByDefault and TF_RP flags, but no
// parameters for the separate SubItemInSettingUI metadata. Fail closed
// unless the owned profile's current registration uses the known default
// values so this call cannot silently discard an unrepresented setting.
inline bool default_registration(const ProfileSnapshot& snapshot) {
    const auto& registry = snapshot.registry;
    return own_profile(snapshot.profile_type, snapshot.language, snapshot.service, snapshot.profile) &&
        snapshot.category != GUID_NULL && known_description(snapshot.api_description) &&
        snapshot.api_description == registry.description && registry.icon_index == 0 &&
        registry.enabled_by_default == 1 && registry.hidden_in_settings == 0 && registry.subitem_in_settings == 0 &&
        snapshot.substitute_hkl == 0 && snapshot.hkl == 0 && usable_icon_path(registry.icon_file);
}

} // namespace windows_detail

class WindowsProfileDisplayBackend {
    ComPtr<ITfInputProcessorProfileMgr> manager_;
    ComPtr<ITfInputProcessorProfiles> profiles_;
    ComPtr<ITfCategoryMgr> categories_;
    const std::wstring initial_owned_com_path_ = windows_detail::owned_com_server_path();
    const HRESULT ready_ = outcome([this] {
        demand(create_instance(CLSID_TF_InputProcessorProfiles, &manager_));
        demand(manager_->QueryInterface(IID_PPV_ARGS(profiles_.put())));
        demand(create_instance(CLSID_TF_CategoryMgr, &categories_));
    });

    // Full runtime and metadata readback belongs to relocate_icon; this write
    // itself repeats the complete expected-state and owned-COM checks.
    HRESULT write_icon_path(const ProfileSnapshot& captured, const std::wstring& icon_path) {
        return outcome([&] {
            demand(ready_);
            demand_that(exact_path_equal(initial_owned_com_path_, windows_detail::owned_com_server_path()), E_PENDING);
            ProfileSnapshot current;
            demand(read(&current));
            demand_that(current == captured, kConflict);
            demand_that(windows_detail::validate_brand_resource(captured.registry.icon_file) &&
                windows_detail::validate_brand_resource(icon_path), kInvalidData);
            demand_that(windows_detail::default_registration(captured), E_INVALIDARG);
            demand(register_profile(manager_, captured.api_description, icon_path, TRUE));
        });
    }
public:
    HRESULT ready() const noexcept { return ready_; }

    HRESULT read(ProfileSnapshot* out) {
        return outcome([&] {
            demand(ready_);
            ProfileSnapshot snapshot;
            BSTR description = nullptr;
            const HRESULT described = profiles_->GetLanguageProfileDescription(kServiceClsid, kProfileLanguage,
                kProfileGuid, &description);
            if (description) snapshot.api_description.assign(description, SysStringLen(description));
            SysFreeString(description);
            demand(described);
            demand_that(description, E_FAIL);

            TF_INPUTPROCESSORPROFILE profile{};
            demand(manager_->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR, kProfileLanguage, kServiceClsid, kProfileGuid,
                nullptr, &profile));
            snapshot.profile_type = profile.dwProfileType;
            snapshot.language = profile.langid;
            snapshot.service = profile.clsid;
            snapshot.profile = profile.guidProfile;
            snapshot.category = profile.catid;
            snapshot.capabilities = profile.dwCaps;
            snapshot.flags = profile.dwFlags;
            snapshot.substitute_hkl = reinterpret_cast<uintptr_t>(profile.hklSubstitute);
            snapshot.hkl = reinterpret_cast<uintptr_t>(profile.hkl);

            demand(profiles_->IsEnabledLanguageProfile(kServiceClsid, kProfileLanguage, kProfileGuid,
                &snapshot.enabled));
            // 沒有使用中或預設設定檔時是 S_FALSE，這也是要保存的狀態。
            const auto optional = [](HRESULT status) {
                if (status != S_FALSE) demand(status);
                return status;
            };
            snapshot.active_result = optional(profiles_->GetActiveLanguageProfile(kServiceClsid,
                &snapshot.active_language, &snapshot.active_profile));
            snapshot.default_result = optional(profiles_->GetDefaultLanguageProfile(kProfileLanguage,
                GUID_TFCAT_TIP_KEYBOARD, &snapshot.default_service, &snapshot.default_profile));
            demand(read_categories(categories_, SIZE_MAX, &snapshot.categories));
            // GUID 文字是固定寬度的大寫十六進位，字串順序就是各欄位的數值順序。
            std::sort(snapshot.categories.begin(), snapshot.categories.end(),
                [](const GUID& a, const GUID& b) { return guid_text(a) < guid_text(b); });
            windows_detail::read_profile_metadata(&snapshot.registry);
            *out = std::move(snapshot);
        });
    }

    struct Relocation {
        HRESULT operation;
        bool uncertain = false;
    };
    // Only the icon-file field changes. Capabilities/categories remain the separate
    // category transaction's responsibility and are never synthesized here.
    Relocation relocate_icon(const std::wstring& expected_icon, const std::wstring& target_icon) {
        ProfileSnapshot before, check, after, restored;
        const HRESULT status = outcome([&] {
            demand_that(usable_icon_path(expected_icon) && usable_icon_path(target_icon), E_INVALIDARG);
            demand(read(&before));
            demand(read(&check));
            demand_that(before == check && before.registry.icon_file == expected_icon, kConflict);
            demand_that(windows_detail::default_registration(before), E_INVALIDARG);
        });
        if (status != S_OK || expected_icon == target_icon) return {status};
        ProfileSnapshot target = before;
        target.registry.icon_file = target_icon;
        const HRESULT written = write_icon_path(before, target_icon);
        const HRESULT observed = read(&after);
        if (observed != S_OK) return {written != S_OK ? written : observed, true};
        if (written == S_OK && after == target) return {S_OK};
        const HRESULT operation = written != S_OK ? written : kConflict;
        if (after == before) return {operation};
        // A complete exact target is attributable. Unknown or partial metadata
        // changes are retained for recovery rather than overwritten by an inverse.
        if (!(after == target)) return {operation, true};
        write_icon_path(after, expected_icon);
        return {operation, read(&restored) != S_OK || !(restored == before)};
    }
};

} // namespace boshiamy::profile_display
