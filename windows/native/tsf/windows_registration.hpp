#ifndef LIUKAI_WINDOWS_REGISTRATION_HPP
#define LIUKAI_WINDOWS_REGISTRATION_HPP
#include "registration_plan.hpp"
#include "com_registration.hpp"
#include "registration_diagnostics.hpp"

namespace boshiamy {
namespace setup {

/** TSF 類別與它在診斷輸出裡的階段名稱。 */
struct TipCategory {
    GUID id;
    const char* stage_suffix;
    const char* name;
};
inline const TipCategory kKeyboard{GUID_TFCAT_TIP_KEYBOARD, "", "category"};
inline const TipCategory kSystemTray{kTipCapabilitySysTray, ".systray", "systray_category"};
inline const TipCategory kUiElement{kTipCapabilityUiElement, ".ui_element", "ui_element_category"};
// GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT, required for Windows Store app hosts.
inline const TipCategory kImmersive{
    {0x13a016df, 0x560b, 0x46cd, {0x94, 0x7a, 0x4c, 0x3a, 0xf1, 0xe0, 0xe3, 0x5d}}, ".immersive", "immersive_category"};
// SDK GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT (Microsoft windows-rs 0.58.0).
inline const TipCategory kInputMode{
    {0xccf05dd7, 0x4a87, 0x11d7, {0xa6, 0xe2, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c}}, ".input_mode", "input_mode_category"};

class WindowsRegistration final : public RegistrationBackend {
    std::filesystem::path dll_;
    ComServerRegistration com_;
    ComPtr<ITfInputProcessorProfileMgr> profiles_;
    ComPtr<ITfCategoryMgr> categories_;
    HRESULT ready_;
    RegistrationDiagnostics diagnostics_;

    /** 有列出是 S_OK，沒有是 S_FALSE；只有列舉失敗才留下診斷。 */
    template <class Row, class Rows, class Match>
    HRESULT listed(const ComPtr<Rows>& rows, const std::string& name, Match match) {
        bool found = false;
        const HRESULT status = enumerate<Row>(rows, [&](const Row& row) { return found = match(row); });
        if (FAILED(status)) return diagnostics_.record(name + ".Next", status);
        return found ? S_OK : S_FALSE;
    }
    HRESULT status_of(const TipCategory& category) {
        if (FAILED(ready_)) return ready_;
        ComPtr<IEnumGUID> rows;
        const HRESULT status = diagnostics_.record(std::string("EnumCategoriesInItem") + category.stage_suffix,
            categories_->EnumCategoriesInItem(kServiceClsid, rows.put()));
        if (FAILED(status)) return status;
        return listed<GUID>(rows, category.name, [&](const GUID& id) { return IsEqualGUID(id, category.id); });
    }
    HRESULT add(const TipCategory& category) {
        const HRESULT present = status_of(category);
        if (present != S_FALSE) return present == S_OK ? S_FALSE : present;
        return diagnostics_.record(std::string("RegisterCategory") + category.stage_suffix,
            categories_->RegisterCategory(kServiceClsid, category.id, kServiceClsid));
    }
    HRESULT ownership(const std::string& resource) {
        return diagnostics_.record("unregister_" + resource + ".ownership", com_.matches());
    }
    HRESULT drop(const TipCategory& category) {
        return diagnostics_.record(std::string("UnregisterCategory") + category.stage_suffix,
            categories_->UnregisterCategory(kServiceClsid, category.id, kServiceClsid));
    }
    HRESULT remove_capability(const TipCategory& category) {
        const HRESULT present = status_of(category);
        if (present != S_OK) return present;
        const HRESULT owned = ownership(category.name);
        if (owned != S_OK) return FAILED(owned) ? owned : E_PENDING;
        return drop(category);
    }
    HRESULT open_user_profiles(ComPtr<ITfInputProcessorProfiles>* manager) {
        return diagnostics_.record("query.legacy_profiles", profiles_->QueryInterface(IID_PPV_ARGS(manager->put())));
    }
    HRESULT query_enabled(const ComPtr<ITfInputProcessorProfiles>& manager, BOOL* enabled) {
        return diagnostics_.record("IsEnabledLanguageProfile",
            manager->IsEnabledLanguageProfile(kServiceClsid, kProfileLanguage, kProfileGuid, enabled));
    }
public:
    explicit WindowsRegistration(std::filesystem::path dll)
        : dll_(std::move(dll)), com_(HKEY_CURRENT_USER, kServiceClsid, dll_.wstring()) {
        ready_ = diagnostics_.record("create.profile_manager",
            create_instance(CLSID_TF_InputProcessorProfiles, &profiles_));
        if (SUCCEEDED(ready_))
            ready_ = diagnostics_.record("create.category_manager",
                create_instance(CLSID_TF_CategoryMgr, &categories_));
    }
    const RegistrationDiagnostics& diagnostics() const { return diagnostics_; }
    HRESULT ready() const { return ready_; }

    // Presence is intentionally independent of ownership: a legacy command
    // may not erase or diverge a machine registration belonging to any account.
    HRESULT machine_com_presence() const {
        RegistryKey key;
        const LSTATUS status = open_key(HKEY_LOCAL_MACHINE, com_.key_path(), KEY_READ | KEY_WOW64_64KEY, &key);
        return missing(status) ? S_FALSE : HRESULT_FROM_WIN32(status);
    }
    HRESULT machine_com_status() const {
        const HRESULT present = machine_com_presence();
        if (present != S_OK) return present;
        const auto architecture = dll_.parent_path();
        const auto versions = architecture.parent_path().parent_path();
        if (_wcsicmp(dll_.filename().c_str(), L"BoshiamyTsf.dll") != 0 ||
            _wcsicmp(architecture.filename().c_str(), L"x64") != 0 ||
            _wcsicmp(versions.filename().c_str(), L"versions") != 0) return E_INVALIDARG;
        Owned<HANDLE> token;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) return win32::last_hresult();
        auto user = win32::token_information(token.get(), TokenUser);
        if (user.empty()) return win32::last_hresult();
        const std::wstring sid = win32::sid_text(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid);
        if (sid.empty()) return win32::last_hresult();
        return ComServerRegistration(HKEY_LOCAL_MACHINE, kServiceClsid, dll_.wstring())
            .matches_machine_identity(sid, versions.parent_path().lexically_normal().make_preferred().wstring());
    }
    ComServerRegistration::UpgradeResult upgrade_com(const std::filesystem::path& replacement) {
        RegistrationLifecycleLock lock;
        const HRESULT locked = lock.acquire();
        if (locked != S_OK) return {locked, S_OK};
        const HRESULT machine = machine_com_presence();
        if (machine != S_FALSE) return {machine == S_OK ? E_PENDING : machine, S_OK};
        const auto result = com_.upgrade_to(replacement.wstring());
        diagnostics_.record("com.upgrade", result.operation);
        diagnostics_.record("com.upgrade.cleanup", result.cleanup);
        if (SUCCEEDED(result.operation) && SUCCEEDED(result.cleanup)) {
            dll_ = replacement;
            com_ = ComServerRegistration(HKEY_CURRENT_USER, kServiceClsid, dll_.wstring());
        }
        return result;
    }
    HRESULT user_enabled_status(BOOL* enabled) {
        if (!enabled) return E_POINTER;
        *enabled = FALSE;
        if (FAILED(ready_)) return ready_;
        ComPtr<ITfInputProcessorProfiles> manager;
        const HRESULT status = open_user_profiles(&manager);
        return FAILED(status) ? status : query_enabled(manager, enabled);
    }
    // Enables a registered TSF profile for the current user, without selecting it
    // as the active/default profile.
    HRESULT enable_for_current_user() {
        HRESULT status = com_status();
        if (status == S_OK) status = profile_status();
        if (status != S_OK) return FAILED(status) ? status : E_PENDING;
        ComPtr<ITfInputProcessorProfiles> manager;
        status = open_user_profiles(&manager);
        if (FAILED(status)) return status;
        BOOL enabled = FALSE;
        status = query_enabled(manager, &enabled);
        if (FAILED(status)) return status;
        if (enabled) return S_FALSE;
        status = diagnostics_.record("EnableLanguageProfile",
            manager->EnableLanguageProfile(kServiceClsid, kProfileLanguage, kProfileGuid, TRUE));
        if (FAILED(status)) return status;
        status = query_enabled(manager, &enabled);
        if (FAILED(status)) return status;
        return enabled ? S_OK : E_FAIL;
    }
    HRESULT com_status() { return diagnostics_.record("com.status", com_.matches()); }
    HRESULT profile_status() {
        if (FAILED(ready_)) return ready_;
        ComPtr<IEnumTfInputProcessorProfiles> rows;
        const HRESULT status = diagnostics_.record("EnumProfiles", profiles_->EnumProfiles(0, rows.put()));
        if (FAILED(status)) return status;
        return listed<TF_INPUTPROCESSORPROFILE>(rows, "profile", [](const auto& row) { return own_profile(row); });
    }
    HRESULT profile_caps(DWORD* caps) {
        if (!caps) return E_POINTER;
        *caps = 0;
        if (FAILED(ready_)) return ready_;
        TF_INPUTPROCESSORPROFILE profile{};
        const HRESULT status = diagnostics_.record("GetProfile", profiles_->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR,
            kProfileLanguage, kServiceClsid, kProfileGuid, nullptr, &profile));
        if (SUCCEEDED(status)) *caps = profile.dwCaps;
        return status;
    }
    HRESULT category_status() { return status_of(kKeyboard); }
    HRESULT system_tray_category_status() { return status_of(kSystemTray); }
    HRESULT immersive_category_status() { return status_of(kImmersive); }
    HRESULT input_mode_category_status() { return status_of(kInputMode); }
    HRESULT system_tray_supported(BOOL* supported) {
        if (!supported) return E_POINTER;
        *supported = FALSE;
        DWORD caps = 0;
        HRESULT status = profile_caps(&caps);
        if (FAILED(status)) return status;
        status = system_tray_category_status();
        *supported = status == S_OK && (caps & kProfileCapsSysTraySupport);
        return status;
    }

    HRESULT register_com() override {
        return FAILED(ready_) ? ready_ : diagnostics_.record("com.add", com_.add());
    }
    HRESULT register_profile() override {
        const HRESULT present = profile_status();
        if (present != S_FALSE) return present == S_OK ? S_FALSE : present;
        return diagnostics_.record("RegisterProfile",
            setup::register_profile(profiles_, kDisplayDescription, dll_.wstring(), TRUE));
    }
    HRESULT register_keyboard_category() override { return add(kKeyboard); }
    HRESULT register_ui_element_category() override { return add(kUiElement); }
    HRESULT register_system_tray_category() override { return add(kSystemTray); }
    HRESULT register_immersive_category() override { return add(kImmersive); }
    HRESULT register_input_mode_category() override { return add(kInputMode); }

    HRESULT unregister_com() override {
        const HRESULT profile = profile_status();
        if (profile == S_OK) return E_PENDING;
        return FAILED(profile) ? profile : diagnostics_.record("com.remove", com_.remove());
    }
    HRESULT unregister_profile() override {
        HRESULT status = ownership("profile");
        if (FAILED(status)) return status;
        status = profile_status();
        if (status != S_OK) return status;
        return diagnostics_.record("UnregisterProfile",
            profiles_->UnregisterProfile(kServiceClsid, kProfileLanguage, kProfileGuid, 0));
    }
    HRESULT unregister_keyboard_category() override {
        HRESULT status = ownership(kKeyboard.name);
        if (FAILED(status)) return status;
        status = category_status();
        return status != S_OK ? status : drop(kKeyboard);
    }
    HRESULT unregister_ui_element_category() override { return remove_capability(kUiElement); }
    HRESULT unregister_system_tray_category() override { return remove_capability(kSystemTray); }
    HRESULT unregister_immersive_category() override { return remove_capability(kImmersive); }
    HRESULT unregister_input_mode_category() override { return remove_capability(kInputMode); }
};

} // namespace setup

using setup::WindowsRegistration;

} // namespace boshiamy
#endif
