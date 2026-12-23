#ifndef LIUKAI_WINDOWS_TSF_PRESERVED_KEYS_HPP
#define LIUKAI_WINDOWS_TSF_PRESERVED_KEYS_HPP

#include <windows.h>
#include <msctf.h>
#include <olectl.h>

namespace boshiamy::preserved_keys {

// Service-owned command identifiers. They are passed back by TSF to
// ITfKeyEventSink::OnPreservedKey when the corresponding shortcut is pressed.
inline const GUID kLanguageToggleCommand =
    {0x3d5b8ec1,0xa710,0x4f26,{0x9a,0x32,0x51,0x6c,0xb3,0x6f,0x12,0x01}};
inline const GUID kShapeToggleCommand =
    {0x3d5b8ec1,0xa710,0x4f26,{0x9a,0x32,0x51,0x6c,0xb3,0x6f,0x12,0x02}};

enum class Key { language_toggle, shape_toggle };

struct OperationResult {
    HRESULT operation = S_OK;
    // Used by register_all when a later PreserveKey call fails and rollback
    // of an earlier key also fails. The failed key remains owned and retryable.
    HRESULT cleanup = S_OK;
};

class PreservedKeys final {
    struct Entry {
        const GUID& command;
        TF_PRESERVEDKEY key;
        const wchar_t* description;
    };
    // 依 Key 的順序。
    static inline const Entry entries_[] = {
        {kLanguageToggleCommand, {VK_SPACE, TF_MOD_CONTROL}, L"切換中英文"},
        {kShapeToggleCommand, {VK_SPACE, TF_MOD_SHIFT}, L"切換全半形"},
    };
    bool owned_[2]{};

    template <class KeyApi>
    HRESULT remove(KeyApi& api, int index) {
        const HRESULT hr = api.UnpreserveKey(entries_[index].command, &entries_[index].key);
        owned_[index] = hr != S_OK && hr != CONNECT_E_NOCONNECTION;
        if (!owned_[index]) return S_OK;
        return FAILED(hr) ? hr : E_UNEXPECTED;
    }

public:
    template <class KeyApi>
    OperationResult register_all(KeyApi& api, TfClientId client) {
        OperationResult result{S_FALSE};
        bool added_first = false;
        for (int index = 0; index < 2; ++index) {
            if (owned_[index]) continue;
            const Entry& entry = entries_[index];
            const HRESULT hr = api.PreserveKey(client, entry.command, &entry.key, entry.description, 5);
            if (hr != S_OK) {
                result.operation = FAILED(hr) ? hr : E_UNEXPECTED;
                if (added_first) result.cleanup = remove(api, 0);
                break;
            }
            owned_[index] = true;
            added_first = index == 0;
            result.operation = S_OK;
        }
        return result;
    }

    template <class KeyApi>
    OperationResult clear(KeyApi& api) {
        OperationResult result{S_FALSE};
        for (int index = 1; index >= 0; --index) {
            if (!owned_[index]) continue;
            const HRESULT hr = remove(api, index);
            if (SUCCEEDED(result.operation)) result.operation = hr;
        }
        return result;
    }

    bool owns(Key key) const { return owned_[static_cast<int>(key)]; }
};

} // namespace boshiamy::preserved_keys

#endif
