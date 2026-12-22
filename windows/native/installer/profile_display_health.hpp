#pragma once
#include "profile_display_plan.hpp"
#include "file_deployment.hpp"
#include <shlwapi.h>

namespace boshiamy::installer::profile_display_health {
using namespace setup;

inline void demand_branding_module(const std::filesystem::path& module) {
    std::error_code error;
    demand_that(files::detail::absolute_no_reparse(module, true), E_ACCESSDENIED);
    demand_that(std::filesystem::is_regular_file(module, error) && !error, HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    demand_that(files::detail::resource_only_branding(module) && files::detail::architecture(module, true, true),
        kInvalidData);
}

// Read-only health, not an ownership/migration permit. The caller binds this
// expected path/hash to its validated durable package and separately authorizes
// the exact profile hive/view/key. Never derive this configuration from live raw values.
inline HRESULT verify(const profile_display_state::DisplaySnapshot& snapshot, const std::wstring& stable_module,
                      const std::string& expected_sha256) {
    return contained_outcome(kInvalidData, [&] {
        demand_that(files::detail::valid_hash(expected_sha256), E_INVALIDARG);
        // Includes exact API/registry name and both raw Description and binding values.
        profile_display_state::DisplaySnapshot planned;
        demand(profile_display_plan::make_target(snapshot, stable_module, &planned));
        demand_that(snapshot == planned, kConflict);
        const std::filesystem::path module(stable_module);
        const auto demand_hash = [&] {
            const std::string hash = files::detail::sha256_file(module);
            demand_that(files::detail::valid_hash(hash), HRESULT_FROM_WIN32(ERROR_READ_FAULT));
            demand_that(hash == expected_sha256, kConflict);
        };
        demand_branding_module(module);
        // Hold the published file against writers/deletion while resolving by path.
        const auto lock = win32::open_file(stable_module, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
        if (!lock) demand(win32::last_hresult());
        demand_branding_module(module);
        demand_hash();
        // No code execution or DllMain: this is exclusively a resource mapping.
        const Owned<HMODULE> resources(LoadLibraryExW(stable_module.c_str(), nullptr,
            LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE));
        if (!resources.get()) demand(win32::last_hresult());
        wchar_t text[512]{};
        const int length = LoadStringW(resources.get(), profile_display_plan::kDisplayNameResourceId, text, 64);
        // 依長度比對；資源字串可以夾帶 NUL，只看到第一個 NUL 會漏掉後面的內容。
        demand_that(std::wstring(text, length) == kDisplayDescription,
            HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND));
        demand(SHLoadIndirectString(profile_display_plan::display_binding(stable_module).c_str(), text,
            static_cast<UINT>(std::size(text)), nullptr));
        demand_that(text == std::wstring(kDisplayDescription), kConflict);
        demand_hash();
        demand_branding_module(module);
    });
}

} // namespace boshiamy::installer::profile_display_health
