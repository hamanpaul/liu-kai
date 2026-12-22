#ifndef LIUKAI_COM_REGISTRATION_HPP
#define LIUKAI_COM_REGISTRATION_HPP
#include "registration_support.hpp"

namespace boshiamy {
namespace setup {

/** 升級時讀寫 DLL 路徑的入口；測試覆寫它來模擬中途失敗。 */
class RegistryValueOperations {
public:
    virtual ~RegistryValueOperations() = default;
    virtual LONG query(HKEY key, const wchar_t* name, DWORD* type, BYTE* data, DWORD* bytes) {
        return RegQueryValueExW(key, name, nullptr, type, data, bytes);
    }
    virtual LONG set(HKEY key, const wchar_t* name, DWORD type, const BYTE* data, DWORD bytes) {
        return RegSetValueExW(key, name, 0, type, data, bytes);
    }
};

class ComServerRegistration {
    using RawValue = std::pair<DWORD, std::vector<BYTE>>;
    HKEY root_;
    std::wstring dll_, path_;

    static bool same_path(const std::wstring& a, const std::wstring& b) {
        return a.size() == b.size() && _wcsicmp(a.c_str(), b.c_str()) == 0;
    }
    static std::wstring text(HKEY key, const wchar_t* name) {
        std::wstring value;
        read_string(key, name, &value);
        return value;
    }
    static bool absolute(const std::wstring& path) {
        return absolute_path(path, MAXDWORD / sizeof(wchar_t) - 1);
    }
    bool matches_key(HKEY key) const {
        RegistryKey server;
        return text(key, L"LiuKaiOwner") == kLifecycleOwner &&
            open_key(key, L"InprocServer32", KEY_READ, &server) == ERROR_SUCCESS &&
            same_path(text(server.get(), nullptr), dll_) && text(server.get(), L"ThreadingModel") == L"Apartment";
    }
    static RawValue read_raw(HKEY key, RegistryValueOperations& operations) {
        RawValue value;
        DWORD bytes = 0;
        demand_win32(operations.query(key, nullptr, &value.first, nullptr, &bytes));
        demand_that(bytes && bytes <= 65536, kInvalidData);
        value.second.resize(bytes);
        demand_win32(operations.query(key, nullptr, &value.first, value.second.data(), &bytes));
        value.second.resize(bytes);
        return value;
    }
    /** 寫入後立即讀回；是否符合由呼叫端判斷。 */
    static RawValue write_raw(HKEY key, const RawValue& value, RegistryValueOperations& operations) {
        demand_win32(operations.set(key, nullptr, value.first, value.second.data(),
            static_cast<DWORD>(value.second.size())));
        return read_raw(key, operations);
    }
    static bool names(const RawValue& value, const std::wstring& dll) {
        std::wstring path;
        return decode_string(value.first, value.second, &path) && same_path(path, dll);
    }
public:
    struct UpgradeResult {
        HRESULT operation = S_OK;
        HRESULT cleanup = S_OK;
    };
    ComServerRegistration(HKEY root, REFCLSID clsid, std::wstring dll)
        : root_(root), dll_(std::move(dll)), path_(L"Software\\Classes\\CLSID\\" + guid_text(clsid)) {}
    const std::wstring& key_path() const { return path_; }

    HRESULT matches() const {
        if (dll_.empty()) return E_INVALIDARG;
        RegistryKey key;
        const LSTATUS status = open_key(root_, path_, KEY_READ, &key);
        if (missing(status)) return S_FALSE;
        if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
        return matches_key(key.get()) ? S_OK : kForeignOwner;
    }
    // Machine COM is a separate lifecycle resource. An independent reader must
    // bind its ownership to the installing SID and exact managed root as well as
    // the usual class owner, DLL and Apartment values.
    HRESULT matches_machine_identity(const std::wstring& sid, const std::wstring& managed_root) const {
        return outcome([&] {
            demand_that(!sid.empty() && sid.find(L'\0') == std::wstring::npos && absolute(managed_root), E_INVALIDARG);
            demand(matches());
            RegistryKey key;
            demand_win32(open_key(root_, path_, KEY_READ, &key));
            demand_that(text(key.get(), L"LiuKaiInstallSid") == sid &&
                same_path(text(key.get(), L"LiuKaiInstallRoot"), managed_root), kInvalidData);
        });
    }
    HRESULT add() {
        if (dll_.empty()) return E_INVALIDARG;
        bool created = false;
        const HRESULT status = outcome([&] {
            RegistryKey key, server;
            DWORD disposition = 0;
            demand_win32(create_key(root_, path_, &key, &disposition));
            created = disposition == REG_CREATED_NEW_KEY;
            if (!created) demand(matches_key(key.get()) ? S_FALSE : kForeignOwner);
            demand_win32(write_string(key.get(), L"LiuKaiOwner", kLifecycleOwner));
            demand_win32(write_string(key.get(), nullptr, kDisplayDescription));
            demand_win32(create_key(key.get(), L"InprocServer32", &server));
            demand_win32(write_string(server.get(), nullptr, dll_));
            demand_win32(write_string(server.get(), L"ThreadingModel", L"Apartment"));
        });
        if (created && status != S_OK) RegDeleteTreeW(root_, path_.c_str());
        return status;
    }
    HRESULT remove() {
        const HRESULT status = matches();
        return status != S_OK ? status : HRESULT_FROM_WIN32(RegDeleteTreeW(root_, path_.c_str()));
    }
    UpgradeResult upgrade_to(const std::wstring& new_dll) const {
        RegistryValueOperations operations;
        return upgrade_to(new_dll, operations);
    }
    UpgradeResult upgrade_to(const std::wstring& new_dll, RegistryValueOperations& operations) const {
        RegistryKey key, server;
        RawValue original;
        HRESULT status = outcome([&] {
            demand_that(!dll_.empty() && absolute(new_dll), E_INVALIDARG);
            demand_win32(open_key(root_, path_, KEY_READ | KEY_WRITE, &key));
            demand_that(matches_key(key.get()), kForeignOwner);
            demand_win32(open_key(key.get(), L"InprocServer32", KEY_QUERY_VALUE | KEY_SET_VALUE, &server));
            original = read_raw(server.get(), operations);
            demand_that(names(original, dll_), kForeignOwner);
            demand_that(!names(original, new_dll), S_FALSE);
        });
        if (status != S_OK) return {status, S_OK};
        const RawValue replacement{REG_SZ, string_bytes(new_dll)};
        status = outcome([&] {
            demand_that(names(write_raw(server.get(), replacement, operations), new_dll), kInvalidData);
        });
        if (status == S_OK) return {S_OK, S_OK};
        return {status, outcome([&] {
            demand_that(write_raw(server.get(), original, operations) == original, kInvalidData);
        })};
    }
};

} // namespace setup

using setup::ComServerRegistration;
using setup::RegistryValueOperations;

} // namespace boshiamy
#endif
