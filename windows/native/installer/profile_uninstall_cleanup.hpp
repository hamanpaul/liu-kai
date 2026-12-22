#pragma once
#include "../tsf/registration_support.hpp"

/** 解除註冊後，移除目前使用者殘留的設定檔啟用值。 */
namespace boshiamy::installer::profile_uninstall {
using namespace setup;

struct UserState {
    bool present = false;
    DWORD enabled = 0;
    bool operator==(const UserState& other) const { return present == other.present && enabled == other.enabled; }
};
class Store {
public:
    virtual ~Store() = default;
    virtual HRESULT machine_present(bool*) = 0;
    // Only absence or a leaf containing exactly Enable REG_DWORD 0/1 is valid.
    virtual HRESULT read_user(UserState*) = 0;
    virtual HRESULT remove_user(const UserState& expected) = 0;
};

inline void demand_machine_absent(Store& store) {
    bool machine = true;
    demand(store.machine_present(&machine));
    demand_that(!machine, kConflict);
}
inline HRESULT finish(Store& store, const UserState& before) {
    return outcome([&] {
        demand_machine_absent(store);
        UserState after;
        demand(store.read_user(&after));
        if (!after.present) return;
        demand_that(after == before, kConflict);
        demand(store.remove_user(before));
        demand(store.read_user(&after));
        demand_that(!after.present, kInvalidData);
        demand_machine_absent(store);
    });
}

class WindowsStore final : public Store {
    std::wstring path_;
    /** 不存在時傳回 false。 */
    bool open(HKEY hive, RegistryKey* key) const {
        const LSTATUS status = open_key(hive, path_, KEY_READ | KEY_WOW64_64KEY, key);
        if (missing(status)) return false;
        demand_win32(status);
        return true;
    }
public:
    explicit WindowsStore(std::wstring path) : path_(std::move(path)) {}
    HRESULT machine_present(bool* present) override {
        *present = false;
        return outcome([&] {
            RegistryKey key;
            *present = open(HKEY_LOCAL_MACHINE, &key);
        });
    }
    HRESULT read_user(UserState* state) override {
        *state = {};
        return outcome([&] {
            RegistryKey key;
            if (!open(HKEY_CURRENT_USER, &key)) return;
            DWORD children = 0, values = 0, kind = 0, enabled = 0, size = sizeof(enabled);
            demand_win32(RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, &children, nullptr, nullptr,
                &values, nullptr, nullptr, nullptr, nullptr));
            demand_that(children == 0 && values == 1, kInvalidData);
            demand_win32(RegQueryValueExW(key.get(), L"Enable", nullptr, &kind, reinterpret_cast<BYTE*>(&enabled),
                &size));
            demand_that(kind == REG_DWORD && size == sizeof(DWORD) && enabled <= 1, kInvalidData);
            *state = {true, enabled};
        });
    }
    HRESULT remove_user(const UserState& expected) override {
        return outcome([&] {
            UserState current;
            demand(read_user(&current));
            demand_that(expected.present && current == expected, kConflict);
            demand_machine_absent(*this);
            // No recursive deletion and no parent cleanup: other language profiles
            // and user settings remain outside this one product/profile leaf.
            demand_win32(RegDeleteKeyExW(HKEY_CURRENT_USER, path_.c_str(), KEY_WOW64_64KEY, 0));
        });
    }
};

} // namespace boshiamy::installer::profile_uninstall
