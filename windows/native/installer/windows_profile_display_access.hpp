#pragma once
#include "../tsf/windows_profile_display_update.hpp"
#include "profile_display_backend.hpp"
#include <functional>

namespace boshiamy::installer::profile_display_windows {
using namespace setup;
using profile_display::RawRegistryValue;
using profile_display_state::DisplaySnapshot;
using profile_display_state::kNamedBindings;

inline constexpr size_t kMaximumBytes = 65536;

inline RawRegistryValue read_raw(HKEY key, const wchar_t* name) {
    RawRegistryValue value;
    const LSTATUS status = win32::read_value(key, name, &value.bytes, &value.type);
    if (status == ERROR_FILE_NOT_FOUND) return {};
    demand_win32(status);
    demand_that(value.bytes.size() <= kMaximumBytes, kInvalidData);
    value.status = ERROR_SUCCESS;
    return value;
}
// Per-value compare-before-write only: Windows does not make this CAS atomic.
// Caller must authorize/open the exact hive/view/key, serialize writers and supply
// whole-snapshot ownership checks, durable journal, recovery and rollback ordering.
// HKCU COM ownership grants no authority over HKLM metadata. No pair/view atomicity.
inline void conditional_write(HKEY key, const wchar_t* name, const RawRegistryValue& expected,
                              const RawRegistryValue& desired) {
    const RawRegistryValue current = read_raw(key, name);
    demand_that(current == expected, kConflict);
    if (current == desired) return;
    demand_win32(desired.status == ERROR_FILE_NOT_FOUND
        ? RegDeleteValueW(key, name)
        : RegSetValueExW(key, name, 0, desired.type, desired.bytes.data(), static_cast<DWORD>(desired.bytes.size())));
    demand_that(read_raw(key, name) == desired, kConflict);
}

using Authority = std::function<HRESULT(const DisplaySnapshot&, const DisplaySnapshot&)>;
using Health = std::function<HRESULT(const DisplaySnapshot&)>;
// The profile reader is borrowed. The composition root must bind authority and
// resource health to the same validated profile/package. This adapter opens only
// the fixed HKLM product profile and never infers HKLM authority from a per-user
// COM registration; without an authority it is read-only.
class WindowsDisplayAccess final : public profile_display_backend::DisplayAccess {
    profile_display::WindowsProfileDisplayBackend& profiles_;
    Authority authority_;
    Health health_;
    RegistryKey view64_, view32_;

    DisplaySnapshot capture_once() {
        DisplaySnapshot snapshot;
        demand(profiles_.read(&snapshot.profile));
        for (const auto& [name, binding] : kNamedBindings) {
            (snapshot.*binding).registry64 = read_raw(view64_.get(), name);
            (snapshot.*binding).registry32 = read_raw(view32_.get(), name);
        }
        return snapshot;
    }
    DisplaySnapshot capture_stable() {
        const DisplaySnapshot first = capture_once();
        DisplaySnapshot second = capture_once();
        demand_that(first == second, kConflict);
        return second;
    }
    // CTF TIP keys are shared across WOW64 views. Never infer aliasing from data.
    static bool writable(const DisplaySnapshot& snapshot) {
        for (const auto& [name, binding] : kNamedBindings) {
            const auto& [value, alias] = snapshot.*binding;
            const bool valid = value.status == ERROR_SUCCESS
                ? value.bytes.size() <= kMaximumBytes : value == RawRegistryValue{};
            if (!valid || !(value == alias)) return false;
        }
        return true;
    }
public:
    explicit WindowsDisplayAccess(profile_display::WindowsProfileDisplayBackend& profiles, Authority authority = {},
                                  Health health = {})
        : profiles_(profiles), authority_(std::move(authority)), health_(std::move(health)) {}

    HRESULT open(REGSAM access) {
        const std::wstring path = profile_display::windows_detail::profile_key_path();
        const LSTATUS status = open_key(HKEY_LOCAL_MACHINE, path, access | KEY_WOW64_64KEY, &view64_);
        return from_win32(status ? status :
            open_key(HKEY_LOCAL_MACHINE, path, access | KEY_WOW64_32KEY, &view32_));
    }
    HRESULT capture(DisplaySnapshot* out) override {
        if (!out) return E_POINTER;
        *out = {};
        return outcome([&] { *out = capture_stable(); });
    }
    HRESULT authorize(const DisplaySnapshot& expected, const DisplaySnapshot& target) override {
        return authority_ ? authority_(expected, target) : E_ACCESSDENIED;
    }
    // The lifecycle mutex serializes cooperating writers. Each value uses
    // compare-before-write/readback, not an atomic Windows CAS.
    // This operation never compensates an unknown or foreign state automatically;
    // the outer transaction retains its complete snapshots and durable intent.
    HRESULT exchange(const DisplaySnapshot& expected, const DisplaySnapshot& target) override {
        return outcome([&] {
            RegistrationLifecycleLock lock;
            demand(lock.acquire());
            demand_that(same_except_descriptions(expected.profile, target.profile) && writable(expected) &&
                writable(target), E_INVALIDARG);
            demand_that(capture_stable() == expected, kConflict);
            // Prove both directions before the first write. The permission check
            // describes endpoints; it must not assume the inverse is already live.
            demand(authorize(expected, target));
            demand(authorize(target, expected));
            DisplaySnapshot phase = expected, current;
            const auto in_phase = [&] {
                return renamed_between(current, expected, target) && same_bindings(current, phase);
            };
            bool attempted = false;
            for (const auto& [name, binding] : kNamedBindings) {
                current = capture_stable();
                if (attempted) demand_that(in_phase(), kInvalidData);
                else demand_that(current == expected, kConflict);
                const auto& wanted = (target.*binding).registry64;
                auto& written = (phase.*binding).registry64;
                if (written == wanted) continue;
                demand(authorize(expected, target));
                attempted = true;
                const HRESULT write =
                    outcome([&, name = name] { conditional_write(view64_.get(), name, written, wanted); });
                const HRESULT readback = capture(&current);
                // Preserve even a positive unexpected operation result. A failed
                // getter does not turn that result into success or permit more writes.
                demand(write);
                demand(readback);
                phase.*binding = target.*binding;
                demand_that(in_phase(), kInvalidData);
            }
            demand_that(capture_stable() == target, kInvalidData);
        });
    }
    HRESULT verify_target(const DisplaySnapshot& target) override {
        return outcome([&] {
            DisplaySnapshot observed = capture_stable();
            demand_that(observed == target, kConflict);
            demand(authorize(target, target));
            const HRESULT health = health_(target);
            const HRESULT readback = capture(&observed);
            demand(health);
            demand(readback);
            demand_that(observed == target, kConflict);
        });
    }
};

} // namespace boshiamy::installer::profile_display_windows
