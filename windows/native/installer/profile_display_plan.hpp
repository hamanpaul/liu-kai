#pragma once
#include "profile_display_snapshot.hpp"

namespace boshiamy::installer::profile_display_plan {
using namespace setup;
using profile_display_state::DisplaySnapshot;

namespace detail {
inline bool exact_identity(const DisplaySnapshot& snapshot) {
    const auto& profile = snapshot.profile;
    return own_profile(profile.profile_type, profile.language, profile.service, profile.profile);
}
inline bool valid_stable_module(const std::wstring& module) { return setup::absolute_path(module, 32760); }
inline profile_display::RawRegistryValue terminated_reg_sz(const std::wstring& value) {
    return {ERROR_SUCCESS, REG_SZ, string_bytes(value)};
}
} // namespace detail

inline constexpr UINT kDisplayNameResourceId = 201;
/** 間接字串：由 module 的字串資源提供名稱。 */
inline std::wstring display_binding(const std::wstring& module) {
    return L"@" + module + L",-" + std::to_wstring(kDisplayNameResourceId);
}

// This is a pure target projection. It neither establishes ownership nor
// authorizes registry writes. The caller must provide same-hive/view authority
// and maintain the stable module and resource 201 lifetime. Keep `before` intact
// as the inverse snapshot; its raw capture values are not validated or repaired.
inline HRESULT make_target(const DisplaySnapshot& before, const std::wstring& stable_module, DisplaySnapshot* target) {
    if (!target) return E_POINTER;
    *target = {};
    return contained_outcome(E_INVALIDARG, [&] {
        demand_that(detail::exact_identity(before) && detail::valid_stable_module(stable_module) &&
            profile_display::known_description(before.profile.api_description) &&
            profile_display::known_description(before.profile.registry.description), E_INVALIDARG);
        auto planned = before;
        planned.profile.api_description = planned.profile.registry.description = kDisplayDescription;
        planned.descriptions.registry64 = planned.descriptions.registry32 =
            detail::terminated_reg_sz(kDisplayDescription);
        planned.display_binding.registry64 = planned.display_binding.registry32 =
            detail::terminated_reg_sz(display_binding(stable_module));
        *target = std::move(planned);
    });
}

} // namespace boshiamy::installer::profile_display_plan
