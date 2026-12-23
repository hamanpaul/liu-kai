#ifndef LIUKAI_REGISTRATION_SUPPORT_HPP
#define LIUKAI_REGISTRATION_SUPPORT_HPP
#include "../win32.hpp"
#include <msctf.h>
#include <objbase.h>
#include <algorithm>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <new>
#include <utility>

namespace boshiamy {

inline const CLSID kServiceClsid = {0x5d7c4291, 0x2b34, 0x4ce8, {0x8a, 0x11, 0x39, 0x62, 0x71, 0x05, 0xc4, 0x2e}};
inline const GUID kProfileGuid = {0x7254a21f, 0x6eb1, 0x4217, {0xa4, 0x2c, 0xc2, 0x73, 0x01, 0x17, 0x5d, 0x90}};
// MinGW's bundled msctf.h omits this SDK symbol. Microsoft documents the
// symbolic category and declares it in Msctf.h; this GUID value is mirrored
// from Mozc's TSF registrar compatibility definition.
inline const GUID kTipCapabilitySysTray =
    {0x25504fb4, 0x7bab, 0x4bc1, {0x9c, 0x69, 0xcf, 0x81, 0x89, 0x0f, 0x0e, 0xf5}};
// Microsoft SDK GUID_TFCAT_TIPCAP_UIELEMENTENABLED; absent from bundled MinGW.
inline const GUID kTipCapabilityUiElement =
    {0x49d2f9cf, 0x1f5e, 0x11d7, {0xa6, 0xd3, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c}};
// TF_IPP_CAPS_SYSTRAYSUPPORT is omitted from the bundled MinGW msctf.h.
inline constexpr DWORD kProfileCapsSysTraySupport = 0x00020000;
inline constexpr DWORD kProfileCapsUiElementEnabled = 0x00000004;
inline constexpr LANGID kProfileLanguage = 0x0404;
inline constexpr wchar_t kLifecycleOwner[] = L"LiuKai-TSF-v1";
inline constexpr wchar_t kDisplayDescription[] = L"嘸．改";
inline constexpr wchar_t kLifecycleMutex[] = L"Global\\LiuKai-7254A21F-ProfileDisplayMetadata";

/** 註冊工具、安裝程式與設定檔顯示名稱共用的登錄、COM、鎖與流程包裝。 */
namespace setup {

inline constexpr HRESULT kConflict = __HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
inline constexpr HRESULT kInvalidData = __HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
inline constexpr HRESULT kForeignOwner = __HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
inline constexpr HRESULT kUncertain = __HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
inline constexpr HRESULT kUnsupported = __HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);

/** HRESULT_FROM_WIN32 是會重複求值的巨集，直接包住 API 呼叫會執行兩次。 */
inline HRESULT from_win32(LSTATUS status) { return HRESULT_FROM_WIN32(status); }

/** 步驟沒有得到 S_OK 就中止；只在 outcome() 裡丟出，不會離開對外介面。 */
struct Refusal {
    HRESULT status;
};
inline void demand(HRESULT status) {
    if (status != S_OK) throw Refusal{status};
}
inline void demand_that(bool holds, HRESULT otherwise) {
    if (!holds) throw Refusal{otherwise};
}
/** 只擋失敗碼；S_FALSE 等成功碼照常往下走。 */
inline void demand_success(HRESULT status) {
    if (FAILED(status)) throw Refusal{status};
}
inline void demand_win32(LSTATUS status) { demand(from_win32(status)); }

/** 執行 body；中止時換回原本的 HRESULT，S_FALSE 之類的成功碼也照原樣傳回。 */
template <class Body> HRESULT outcome(Body&& body) {
    try {
        body();
        return S_OK;
    } catch (const Refusal& refusal) {
        return refusal.status;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}
/** 連檔案系統等標準程式庫的例外也不外漏，一律換成 otherwise。 */
template <class Body> HRESULT contained_outcome(HRESULT otherwise, Body&& body) {
    try {
        return outcome(body);
    } catch (...) {
        return otherwise;
    }
}

inline void close(HKEY key) { RegCloseKey(key); }
inline void close(HANDLE handle) { CloseHandle(handle); }
inline void close(HMODULE module) { FreeLibrary(module); }
inline void close(IUnknown* object) { object->Release(); }

/** 離開範圍就釋放的資源；put() 給 API 填值，只能在還沒取得時使用。 */
template <class T> class Owned {
    T value_ = nullptr;
public:
    Owned() = default;
    explicit Owned(T value) : value_(value) {}
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() {
        if (value_) close(value_);
    }
    T get() const { return value_; }
    T* put() { return &value_; }
    T operator->() const { return value_; }
};
template <class T> using ComPtr = Owned<T*>;
using RegistryKey = Owned<HKEY>;

inline std::wstring guid_text(REFGUID guid) {
    wchar_t text[40]{};
    StringFromGUID2(guid, text, 40);
    return text;
}

inline bool absolute_path(const std::wstring& path, size_t limit) {
    if (path.empty() || path.size() > limit || path.find(L'\0') != std::wstring::npos) return false;
    try {
        return std::filesystem::path(path).is_absolute();
    } catch (...) {
        return false;
    }
}
/** 絕對、已正規化而且不是磁碟機根目錄的路徑。 */
inline bool canonical_path(const std::wstring& value) {
    if (!absolute_path(value, SIZE_MAX)) return false;
    const std::filesystem::path path(value);
    return !path.filename().empty() && path == path.lexically_normal() &&
        std::none_of(path.begin(), path.end(), [](const auto& part) { return part == L"." || part == L".."; });
}
inline bool exact_path_equal(const std::wstring& a, const std::wstring& b) {
    return !a.empty() && !b.empty() && CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

inline bool missing(LSTATUS status) { return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND; }

inline LSTATUS open_key(HKEY parent, const std::wstring& path, REGSAM access, RegistryKey* key) {
    return RegOpenKeyExW(parent, path.c_str(), 0, access, key->put());
}
inline LSTATUS create_key(HKEY parent, const std::wstring& path, RegistryKey* key, DWORD* disposition = nullptr) {
    return RegCreateKeyExW(parent, path.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, key->put(), disposition);
}

/** 含結尾 NUL 的 REG_SZ 內容。 */
inline std::vector<BYTE> string_bytes(const std::wstring& text) {
    const auto* bytes = reinterpret_cast<const BYTE*>(text.c_str());
    return {bytes, bytes + (text.size() + 1) * sizeof(wchar_t)};
}
/** 只接受結尾恰有一個 NUL 的 REG_SZ；截斷或夾帶 NUL 的值都不算數。 */
inline bool decode_string(DWORD type, const std::vector<BYTE>& bytes, std::wstring* text) {
    if (type != REG_SZ || bytes.empty() || bytes.size() % sizeof(wchar_t)) return false;
    std::wstring units(bytes.size() / sizeof(wchar_t), L'\0');
    std::memcpy(units.data(), bytes.data(), bytes.size());
    if (units.find(L'\0') != units.size() - 1) return false;
    units.pop_back();
    *text = std::move(units);
    return true;
}
inline HRESULT read_string(HKEY key, const wchar_t* name, std::wstring* text) {
    std::vector<BYTE> bytes;
    DWORD type = 0;
    const LSTATUS status = win32::read_value(key, name, &bytes, &type);
    if (status != ERROR_SUCCESS) return HRESULT_FROM_WIN32(status);
    return bytes.size() <= 65536 && decode_string(type, bytes, text) ? S_OK : kInvalidData;
}
inline DWORD read_dword(HKEY key, const wchar_t* name) {
    DWORD type = 0, value = 0, bytes = sizeof(value);
    demand_win32(RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &bytes));
    demand_that(type == REG_DWORD && bytes == sizeof(value), kInvalidData);
    return value;
}
inline LSTATUS write_string(HKEY key, const wchar_t* name, const std::wstring& text) {
    const auto bytes = string_bytes(text);
    return RegSetValueExW(key, name, 0, REG_SZ, bytes.data(), static_cast<DWORD>(bytes.size()));
}

/** 快照、擁有者標記與日誌投影共用的二進位格式：原生小端序數字，陣列前有 32 位元的元素個數。讀與寫走同一份描述。 */
class WireCodec {
    std::vector<BYTE>& bytes_;
    const bool reading_;
    size_t position_ = 0;

    void raw(void* data, size_t size) {
        auto* target = static_cast<BYTE*>(data);
        if (!reading_) {
            bytes_.insert(bytes_.end(), target, target + size);
            return;
        }
        demand_that(size <= bytes_.size() - position_, kInvalidData);
        std::copy_n(bytes_.begin() + position_, size, target);
        position_ += size;
    }
public:
    WireCodec(std::vector<BYTE>& bytes, bool reading) : bytes_(bytes), reading_(reading) {}
    size_t position() const { return position_; }
    template <class Number> void number(Number& value) { raw(&value, sizeof(value)); }
    void expect(DWORD wanted) {
        DWORD value = wanted;
        number(value);
        demand_that(value == wanted, kInvalidData);
    }
    template <class List> void list(List& items, DWORD maximum) {
        DWORD count = static_cast<DWORD>(items.size());
        number(count);
        demand_that(count <= maximum, kInvalidData);
        items.resize(count);
        raw(items.data(), count * sizeof(items[0]));
    }
};

/** 目前執行緒的 COM；初始化成功才需要收回。 */
struct Apartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() {
        if (SUCCEEDED(status)) CoUninitialize();
    }
};
template <class T> HRESULT create_instance(REFCLSID service, ComPtr<T>* object) {
    return CoCreateInstance(service, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(object->put()));
}

/** 逐列交給 visit，回傳 true 就停；讀完或提前停止都是 S_OK。 */
template <class Row, class Rows, class Visit> HRESULT enumerate(const ComPtr<Rows>& rows, Visit visit) {
    if (!rows.get()) return E_UNEXPECTED;
    for (;;) {
        Row row{};
        ULONG count = 0;
        const HRESULT status = rows->Next(1, &row, &count);
        if (status == S_FALSE && !count) return S_OK;
        if (status != S_OK) return status;
        if (count != 1) return E_UNEXPECTED;
        if (visit(row)) return S_OK;
    }
}

inline bool own_profile(DWORD type, LANGID language, REFCLSID service, REFGUID profile) {
    return type == TF_PROFILETYPE_INPUTPROCESSOR && language == kProfileLanguage &&
        IsEqualCLSID(service, kServiceClsid) && IsEqualGUID(profile, kProfileGuid);
}
inline bool own_profile(const TF_INPUTPROCESSORPROFILE& row) {
    return own_profile(row.dwProfileType, row.langid, row.clsid, row.guidProfile);
}
inline HRESULT find_profile(const ComPtr<ITfInputProcessorProfileMgr>& manager, bool* present) {
    ComPtr<IEnumTfInputProcessorProfiles> rows;
    const HRESULT status = manager->EnumProfiles(kProfileLanguage, rows.put());
    if (status != S_OK) return status;
    return enumerate<TF_INPUTPROCESSORPROFILE>(rows, [&](const auto& row) { return *present = own_profile(row); });
}
inline HRESULT read_categories(const ComPtr<ITfCategoryMgr>& manager, size_t limit, std::vector<GUID>* categories) {
    ComPtr<IEnumGUID> rows;
    HRESULT status = manager->EnumCategoriesInItem(kServiceClsid, rows.put());
    if (status != S_OK) return status;
    status = enumerate<GUID>(rows, [&](const GUID& category) {
        categories->push_back(category);
        return categories->size() > limit;
    });
    return categories->size() > limit ? kInvalidData : status;
}
inline HRESULT register_profile(const ComPtr<ITfInputProcessorProfileMgr>& manager, const std::wstring& description,
                                const std::wstring& icon, BOOL enabled_by_default) {
    return manager->RegisterProfile(kServiceClsid, kProfileLanguage, kProfileGuid,
        description.c_str(), static_cast<ULONG>(description.size()), icon.c_str(), static_cast<ULONG>(icon.size()),
        0, nullptr, 0, enabled_by_default, 0);
}

} // namespace setup

using setup::RegistryKey;

// Standalone helper mutations share the lifecycle writer lock with package
// deployment, recovery and profile metadata repair. A presence guard alone is
// insufficient: migration could otherwise create machine COM before a legacy
// command changes the user half. The Windows mutex is reentrant on one thread.
class RegistrationLifecycleLock {
    setup::Owned<HANDLE> handle_;
    bool owned_ = false;
public:
    ~RegistrationLifecycleLock() {
        if (owned_) ReleaseMutex(handle_.get());
    }
    HRESULT acquire(const std::wstring& name = kLifecycleMutex) {
        if (handle_.get()) return setup::kUncertain;
        *handle_.put() = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!handle_.get()) return win32::last_hresult();
        const DWORD waited = WaitForSingleObject(handle_.get(), 0);
        owned_ = waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED;
        if (waited == WAIT_OBJECT_0) return S_OK;
        // 前一個持有者沒有正常結束，要先檢查復原狀態才能再寫。
        if (waited == WAIT_ABANDONED) return setup::kUncertain;
        return waited == WAIT_TIMEOUT ? HRESULT_FROM_WIN32(ERROR_BUSY) : win32::last_hresult();
    }
};

} // namespace boshiamy
#endif
