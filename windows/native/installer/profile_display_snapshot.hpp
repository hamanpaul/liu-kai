#pragma once
#include "../tsf/profile_display_update.hpp"

/** 名稱修復用的完整狀態與它的 PDS1 序列化。 */
namespace boshiamy::installer::profile_display_state {
using namespace setup;
using profile_display::DisplayNameBinding;
using profile_display::RawRegistryValue;

struct DisplaySnapshot {
    profile_display::ProfileSnapshot profile;
    DisplayNameBinding descriptions;
    DisplayNameBinding display_binding;
};

/** 兩個具名登錄值，依快照格式與寫入的順序。 */
struct NamedBinding {
    const wchar_t* name;
    DisplayNameBinding DisplaySnapshot::*member;
};
inline constexpr NamedBinding kNamedBindings[] = {
    {L"Description", &DisplaySnapshot::descriptions},
    {L"Display Description", &DisplaySnapshot::display_binding},
};

inline bool same_bindings(const DisplaySnapshot& a, const DisplaySnapshot& b) {
    return a.descriptions == b.descriptions && a.display_binding == b.display_binding;
}
inline bool operator==(const DisplaySnapshot& a, const DisplaySnapshot& b) {
    return a.profile == b.profile && same_bindings(a, b);
}
/** 兩個名稱都只來自 before 或 target，其他執行期欄位與 before 相同。 */
inline bool renamed_between(const DisplaySnapshot& value, const DisplaySnapshot& before,
                            const DisplaySnapshot& target) {
    const auto known = [](const auto& name, const auto& old, const auto& wanted) {
        return name == old || name == wanted;
    };
    return same_except_descriptions(value.profile, before.profile) &&
        known(value.profile.api_description, before.profile.api_description, target.profile.api_description) &&
        known(value.profile.registry.description, before.profile.registry.description,
            target.profile.registry.description);
}
/** 每個值都能歸因於修復前或我們的目標；含任何外來值就不成立。 */
inline bool attributable(const DisplaySnapshot& value, const DisplaySnapshot& before, const DisplaySnapshot& target) {
    if (!renamed_between(value, before, target)) return false;
    for (const auto& binding : kNamedBindings)
        for (const auto view : {&DisplayNameBinding::registry64, &DisplayNameBinding::registry32}) {
            const auto& raw = value.*binding.member.*view;
            if (!(raw == before.*binding.member.*view) && !(raw == target.*binding.member.*view)) return false;
        }
    return true;
}

// Serialization only: these bounds and checks are not an ownership verifier.
inline constexpr DWORD kMaxBytes = 1048576, kMaxStringUnits = 65536, kMaxCategories = 256, kMaxRawBytes = 262144;

inline void transfer(WireCodec& codec, DisplaySnapshot& snapshot) {
    codec.expect(0x31534450); // 'PDS1'
    codec.expect(1);
    const auto field = [&](auto& value) {
        using Field = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Field, std::wstring>) {
            codec.list(value, kMaxStringUnits);
        } else if constexpr (std::is_same_v<Field, std::vector<GUID>>) {
            codec.list(value, kMaxCategories);
        } else if constexpr (std::is_same_v<Field, uintptr_t>) {
            uint64_t wide = value; // 不論行程位元數，格式固定是 64 位元。
            codec.number(wide);
            value = static_cast<uintptr_t>(wide);
        } else {
            codec.number(value);
        }
    };
    auto& profile = snapshot.profile;
    std::apply([&](auto&... value) { (field(value), ...); }, profile_fields(profile));
    for (const auto& [name, binding] : kNamedBindings)
        for (auto* raw : {&(snapshot.*binding).registry64, &(snapshot.*binding).registry32}) {
            codec.number(raw->status);
            codec.number(raw->type);
            codec.list(raw->bytes, kMaxRawBytes);
            demand_that(raw->status == ERROR_SUCCESS || *raw == RawRegistryValue{}, kInvalidData);
        }
    // These are boolean profile fields, not arbitrary DWORD enumerations.
    demand_that((profile.enabled == FALSE || profile.enabled == TRUE) && profile.registry.enabled_by_default <= 1 &&
        profile.registry.hidden_in_settings <= 1 && profile.registry.subitem_in_settings <= 1 &&
        profile.profile_type <= TF_PROFILETYPE_KEYBOARDLAYOUT, kInvalidData);
}

inline HRESULT encode(DisplaySnapshot value, std::vector<BYTE>* out) {
    if (!out) return E_POINTER;
    out->clear();
    return outcome([&] {
        std::vector<BYTE> bytes;
        WireCodec codec(bytes, false);
        transfer(codec, value);
        demand_that(bytes.size() <= kMaxBytes, kInvalidData);
        *out = std::move(bytes);
    });
}
inline HRESULT decode(std::vector<BYTE> bytes, DisplaySnapshot* out) {
    if (!out) return E_POINTER;
    *out = {};
    return outcome([&] {
        demand_that(bytes.size() <= kMaxBytes, kInvalidData);
        DisplaySnapshot value;
        WireCodec codec(bytes, true);
        transfer(codec, value);
        demand_that(codec.position() == bytes.size(), kInvalidData);
        *out = std::move(value);
    });
}

} // namespace boshiamy::installer::profile_display_state
