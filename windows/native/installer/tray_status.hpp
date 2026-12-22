#ifndef LIUKAI_INSTALLER_TRAY_STATUS_HPP
#define LIUKAI_INSTALLER_TRAY_STATUS_HPP

#include "tsf_shared_store.hpp"

namespace boshiamy::installer {

struct SystemTrayObservation {
    HRESULT profile_status = E_UNEXPECTED;
    bool profile_present = false;
    HRESULT profile_caps_status = E_UNEXPECTED;
    DWORD profile_caps = 0;
    HRESULT category_status = E_UNEXPECTED;
    bool category_present = false;
    std::optional<bool> supported;
};

inline SystemTrayObservation observe_system_tray(TsfSharedApi& api) {
    SystemTrayObservation result;
    result.profile_status = api.profile_present(&result.profile_present);
    result.category_status = api.category_present(Resource::system_tray_category, &result.category_present);
    if (result.profile_status != S_OK) return result;
    // profile 不存在就是已知的不支援；此時不查詢能力，S_FALSE 是預期狀態而不是失敗。
    result.profile_caps_status = result.profile_present ? api.profile_capabilities(&result.profile_caps) : S_FALSE;
    const bool known = !result.profile_present ||
        (result.profile_caps_status == S_OK && result.category_status == S_OK);
    if (known)
        result.supported = result.profile_present && result.category_present &&
            (result.profile_caps & kInstallerProfileCapsSysTraySupport);
    return result;
}
} // namespace boshiamy::installer
#endif
