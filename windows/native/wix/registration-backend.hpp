#pragma once
#include "../installer/tsf_shared_store.hpp"

namespace boshiamy::installer::msi_registration {
/** 含機器層級 COM 的正式登記後端；status 不是 S_OK 時 backend 不可使用。 */
struct RegistrationBackend {
    WindowsTsfSharedApi api;
    RegistryOwnerMarkerStore markers{HKEY_CURRENT_USER, kMarkerRoot, kInstallerTsfClsid, kLifecycleOwner};
    WindowsTsfSharedStore shared{api, markers, kLifecycleOwner};
    std::unique_ptr<WindowsInstallerBackend> backend;
    HRESULT status;
    explicit RegistrationBackend(const std::wstring& root, REGSAM access = KEY_READ | KEY_WRITE)
        : status(WindowsInstallerBackend::open_scope(kInstallerTsfClsid, kLifecycleOwner, shared, &backend, true, root,
                                                     access)) {}
};
}
