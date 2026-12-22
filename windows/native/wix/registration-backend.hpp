#pragma once
#include "../installer/tsf_shared_store.hpp"

namespace boshiamy::installer::msi_registration {
/** 含機器層級 COM 的正式登記後端；status 不是 S_OK 時 backend 不可使用。 */
struct RegistrationBackend {
    WindowsTsfSharedApi api;
    RegistryOwnerMarkerStore markers{HKEY_CURRENT_USER, L"Software\\LiuKai\\Installer", kInstallerTsfClsid,
                                     L"LiuKai-TSF-v1"};
    WindowsTsfSharedStore shared{api, markers, L"LiuKai-TSF-v1"};
    std::unique_ptr<WindowsInstallerBackend> backend;
    HRESULT status;
    explicit RegistrationBackend(const std::wstring& root, REGSAM access = KEY_READ | KEY_WRITE)
        : status(WindowsInstallerBackend::open_scope(kInstallerTsfClsid, L"LiuKai-TSF-v1", shared, &backend, true, root,
                                                     access)) {}
};
}
