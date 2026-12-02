#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <msctf.h>

#include "input_host_oracle.hpp"

#include <cstdint>
#include <cstring>
#include <string_view>

namespace {

struct NativeGuid {
    std::uint32_t data1;
    std::uint16_t data2;
    std::uint16_t data3;
    std::uint8_t data4[8];
};

struct ManagerObservation {
    std::int32_t get_manager_result;
    std::int32_t manager_present;
    std::int32_t manager_was_null;
    std::int32_t active_flags_query_result;
    std::int32_t active_flags_read_result;
    std::int32_t active_flags_known;
    std::uint32_t active_flags;
};

struct ForegroundObservation {
    std::int32_t get_manager_result;
    std::int32_t manager_present;
    std::int32_t manager_was_null;
    std::int32_t query_result;
    std::int32_t read_result;
    std::int32_t has_value;
    std::int32_t product_module_present;
    NativeGuid clsid;
};

struct ProfileObservation {
    std::int32_t create_result;
    std::int32_t query_result;
    std::int32_t read_result;
    std::int32_t has_value;
    std::uint32_t profile_type;
    std::uint16_t language;
    std::uint16_t reserved;
    NativeGuid service_clsid;
    NativeGuid profile_guid;
};

struct TeardownObservation {
    std::int32_t get_manager_result;
    std::int32_t manager_present;
    std::int32_t manager_was_null;
    std::int32_t deactivate_called;
    std::int32_t deactivate_result;
};

GUID as_guid(const NativeGuid &source) noexcept {
    GUID result{
        source.data1,
        source.data2,
        source.data3,
        {
            source.data4[0],
            source.data4[1],
            source.data4[2],
            source.data4[3],
            source.data4[4],
            source.data4[5],
            source.data4[6],
            source.data4[7],
        },
    };
    return result;
}

NativeGuid as_native_guid(const GUID &source) noexcept {
    NativeGuid result{};
    result.data1 = source.Data1;
    result.data2 = source.Data2;
    result.data3 = source.Data3;
    for (std::size_t index = 0; index != 8; ++index) {
        result.data4[index] = source.Data4[index];
    }
    return result;
}

std::wstring_view as_wide(const wchar_t *value) noexcept {
    return value ? std::wstring_view(value) : std::wstring_view();
}

std::wstring as_string(const wchar_t *value) {
    const std::wstring_view view = as_wide(value);
    return std::wstring(view);
}

using GetThreadManagerFunction = HRESULT (WINAPI *)(ITfThreadMgr **);
using CreateInputProfilesFunction = HRESULT (WINAPI *)(ITfInputProcessorProfiles **);

struct TextServicesLibrary {
    HMODULE module = nullptr;
    HRESULT result = E_UNEXPECTED;

    TextServicesLibrary() {
        module = LoadLibraryW(L"msctf.dll");
        if (!module) result = HRESULT_FROM_WIN32(GetLastError());
        else result = S_OK;
    }

    ~TextServicesLibrary() {
        if (module) FreeLibrary(module);
    }
};

GetThreadManagerFunction get_thread_manager(HMODULE module) noexcept {
    FARPROC symbol = GetProcAddress(module, "TF_GetThreadMgr");
    GetThreadManagerFunction result = nullptr;
    static_assert(sizeof(result) == sizeof(symbol));
    std::memcpy(&result, &symbol, sizeof(result));
    return result;
}

CreateInputProfilesFunction create_input_profiles(HMODULE module) noexcept {
    FARPROC symbol = GetProcAddress(module, "TF_CreateInputProcessorProfiles");
    CreateInputProfilesFunction result = nullptr;
    static_assert(sizeof(result) == sizeof(symbol));
    std::memcpy(&result, &symbol, sizeof(result));
    return result;
}

} // namespace

extern "C" __declspec(dllexport) HRESULT WINAPI
LkhObserveExistingThreadManager(ManagerObservation *observation) noexcept {
    if (!observation) return E_POINTER;
    *observation = {};
    observation->get_manager_result = E_UNEXPECTED;
    observation->active_flags_query_result = E_UNEXPECTED;
    observation->active_flags_read_result = E_UNEXPECTED;

    TextServicesLibrary library;
    if (library.result != S_OK) {
        observation->get_manager_result = library.result;
        return library.result;
    }
    const GetThreadManagerFunction get = get_thread_manager(library.module);
    if (!get) {
        HRESULT result = HRESULT_FROM_WIN32(GetLastError());
        observation->get_manager_result = result;
        return result;
    }

    ITfThreadMgr *manager = nullptr;
    HRESULT result = get(&manager);
    observation->get_manager_result = result;
    if (result != S_OK) return result;
    if (!manager) {
        observation->manager_was_null = 1;
        return S_OK;
    }
    observation->manager_present = 1;

    ITfThreadMgrEx *extended = nullptr;
    HRESULT query = manager->QueryInterface(
        IID_ITfThreadMgrEx, reinterpret_cast<void **>(&extended));
    observation->active_flags_query_result = query;
    if (query == S_OK && extended) {
        DWORD flags = 0;
        HRESULT read = extended->GetActiveFlags(&flags);
        observation->active_flags_read_result = read;
        if (SUCCEEDED(read)) {
            observation->active_flags_known = 1;
            observation->active_flags = flags;
        }
        extended->Release();
    }
    manager->Release();
    return result;
}

extern "C" __declspec(dllexport) HRESULT WINAPI
LkhObserveForeground(ForegroundObservation *observation) noexcept {
    if (!observation) return E_POINTER;
    *observation = {};
    observation->get_manager_result =
        static_cast<std::int32_t>(E_UNEXPECTED);
    observation->query_result =
        static_cast<std::int32_t>(E_UNEXPECTED);
    observation->read_result =
        static_cast<std::int32_t>(E_UNEXPECTED);
    observation->product_module_present =
        GetModuleHandleW(L"BoshiamyTsf.dll") ? 1 : 0;

    TextServicesLibrary library;
    if (library.result != S_OK) {
        observation->get_manager_result =
            static_cast<std::int32_t>(library.result);
        return library.result;
    }
    const GetThreadManagerFunction get = get_thread_manager(library.module);
    if (!get) {
        HRESULT result = HRESULT_FROM_WIN32(GetLastError());
        observation->get_manager_result =
            static_cast<std::int32_t>(result);
        return result;
    }

    ITfThreadMgr *manager = nullptr;
    HRESULT result = get(&manager);
    observation->get_manager_result =
        static_cast<std::int32_t>(result);
    if (result != S_OK) {
        if (manager) manager->Release();
        return result;
    }
    if (!manager) {
        observation->manager_was_null = 1;
        return S_OK;
    }
    observation->manager_present = 1;

    ITfKeystrokeMgr *keystroke_manager = nullptr;
    HRESULT query = manager->QueryInterface(
        IID_ITfKeystrokeMgr,
        reinterpret_cast<void **>(&keystroke_manager));
    observation->query_result = static_cast<std::int32_t>(query);
    if (query != S_OK || !keystroke_manager) {
        HRESULT completion = query == S_OK ? E_POINTER : query;
        if (keystroke_manager) keystroke_manager->Release();
        manager->Release();
        return completion;
    }

    GUID clsid = {};
    HRESULT read = keystroke_manager->GetForeground(&clsid);
    observation->read_result = static_cast<std::int32_t>(read);
    if (read == S_OK) {
        observation->has_value = 1;
        observation->clsid = as_native_guid(clsid);
    }
    keystroke_manager->Release();
    manager->Release();
    return read;
}

extern "C" __declspec(dllexport) HRESULT WINAPI
LkhDeactivateExistingThreadManager(
    TeardownObservation *observation) noexcept {
    if (!observation) return E_POINTER;
    *observation = {};
    observation->get_manager_result = E_UNEXPECTED;
    observation->deactivate_result = E_UNEXPECTED;

    TextServicesLibrary library;
    if (library.result != S_OK) {
        observation->get_manager_result = library.result;
        return library.result;
    }
    const GetThreadManagerFunction get = get_thread_manager(library.module);
    if (!get) {
        HRESULT result = HRESULT_FROM_WIN32(GetLastError());
        observation->get_manager_result = result;
        return result;
    }

    ITfThreadMgr *manager = nullptr;
    HRESULT result = get(&manager);
    observation->get_manager_result = result;
    if (result != S_OK) return result;
    if (!manager) {
        observation->manager_was_null = 1;
        return S_OK;
    }
    observation->manager_present = 1;
    observation->deactivate_called = 1;
    result = manager->Deactivate();
    observation->deactivate_result = result;
    manager->Release();
    return result;
}

extern "C" __declspec(dllexport) HRESULT WINAPI
LkhReadActiveProfile(ProfileObservation *observation) noexcept {
    if (!observation) return E_POINTER;
    *observation = {};
    observation->create_result = E_UNEXPECTED;
    observation->query_result = E_UNEXPECTED;
    observation->read_result = E_UNEXPECTED;

    TextServicesLibrary library;
    if (library.result != S_OK) {
        observation->create_result = library.result;
        return library.result;
    }
    const CreateInputProfilesFunction create =
        create_input_profiles(library.module);
    if (!create) {
        HRESULT result = HRESULT_FROM_WIN32(GetLastError());
        observation->create_result = result;
        return result;
    }

    ITfInputProcessorProfiles *profiles = nullptr;
    HRESULT result = create(&profiles);
    observation->create_result = result;
    if (result != S_OK || !profiles) {
        if (profiles) profiles->Release();
        return result == S_OK ? E_UNEXPECTED : result;
    }

    ITfInputProcessorProfileMgr *manager = nullptr;
    result = profiles->QueryInterface(
        IID_ITfInputProcessorProfileMgr,
        reinterpret_cast<void **>(&manager));
    observation->query_result = result;
    profiles->Release();
    if (result != S_OK || !manager) {
        if (manager) manager->Release();
        return result == S_OK ? E_UNEXPECTED : result;
    }

    TF_INPUTPROCESSORPROFILE profile{};
    result = manager->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &profile);
    observation->read_result = result;
    if (result == S_OK) {
        observation->has_value = 1;
        observation->profile_type = profile.dwProfileType;
        observation->language = profile.langid;
        observation->service_clsid = as_native_guid(profile.clsid);
        observation->profile_guid = as_native_guid(profile.guidProfile);
    }
    manager->Release();
    return result;
}

extern "C" __declspec(dllexport) HRESULT WINAPI
LkhActivateProfile(
    const NativeGuid *service_clsid,
    std::uint16_t language,
    const NativeGuid *profile_guid,
    std::uint32_t flags) noexcept {
    if (!service_clsid || !profile_guid) return E_POINTER;

    TextServicesLibrary library;
    if (library.result != S_OK) return library.result;
    const CreateInputProfilesFunction create =
        create_input_profiles(library.module);
    if (!create) return HRESULT_FROM_WIN32(GetLastError());

    ITfInputProcessorProfiles *profiles = nullptr;
    HRESULT result = create(&profiles);
    if (result != S_OK || !profiles) {
        if (profiles) profiles->Release();
        return result == S_OK ? E_UNEXPECTED : result;
    }

    ITfInputProcessorProfileMgr *manager = nullptr;
    result = profiles->QueryInterface(
        IID_ITfInputProcessorProfileMgr,
        reinterpret_cast<void **>(&manager));
    profiles->Release();
    if (result != S_OK || !manager) {
        if (manager) manager->Release();
        return result == S_OK ? E_UNEXPECTED : result;
    }

    const GUID service = as_guid(*service_clsid);
    const GUID profile = as_guid(*profile_guid);
    result = manager->ActivateProfile(
        TF_PROFILETYPE_INPUTPROCESSOR,
        language,
        service,
        profile,
        nullptr,
        flags);
    manager->Release();
    return result;
}

extern "C" __declspec(dllexport) std::int32_t WINAPI
LkhAcceptRun(
    const wchar_t *expected_text,
    const wchar_t *actual_text,
    const wchar_t *expected_dll_sha256,
    const wchar_t *actual_dll_sha256,
    const wchar_t *expected_service_clsid,
    const wchar_t *actual_service_clsid,
    const wchar_t *expected_profile_guid,
    const wchar_t *actual_profile_guid,
    std::uint16_t expected_language,
    std::uint16_t actual_language,
    std::int32_t editor_focused,
    std::int32_t foreground_is_editor,
    std::uint32_t expected_send_count,
    std::uint32_t actual_send_count) noexcept {
    try {
        boshiamy::input_host_oracle::Identity identity{
            as_string(expected_dll_sha256),
            as_string(actual_dll_sha256),
            as_string(expected_service_clsid),
            as_string(actual_service_clsid),
            as_string(expected_profile_guid),
            as_string(actual_profile_guid),
            expected_language,
            actual_language,
            editor_focused != 0,
            foreground_is_editor != 0,
            expected_send_count,
            actual_send_count,
        };
        return boshiamy::input_host_oracle::accept_run(
            as_wide(expected_text), as_wide(actual_text), identity) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

struct FocusedViewObservation {
    std::int32_t get_manager_result;
    std::int32_t manager_present;
    std::int32_t get_focus_result;
    std::int32_t focus_document_present;
    std::int32_t get_top_result;
    std::int32_t top_context_present;
    std::int32_t get_active_view_result;
    std::int32_t active_view_present;
    std::int32_t get_window_result;
    std::uint64_t window_handle;
    std::uint64_t document_identity;
    std::uint64_t context_identity;
};

// Observe only the current thread's TSF focus chain. No document text is read.
extern "C" __declspec(dllexport) HRESULT WINAPI
LkhObserveFocusedViewWindow(FocusedViewObservation *observation) noexcept {
    if (!observation) return E_POINTER;
    *observation = {};
    observation->get_manager_result = E_UNEXPECTED;
    observation->get_focus_result = E_UNEXPECTED;
    observation->get_top_result = E_UNEXPECTED;
    observation->get_active_view_result = E_UNEXPECTED;
    observation->get_window_result = E_UNEXPECTED;
    TextServicesLibrary library;
    if (library.result != S_OK) {
        observation->get_manager_result = library.result;
        return library.result;
    }
    const auto get = get_thread_manager(library.module);
    if (!get) {
        const HRESULT error = HRESULT_FROM_WIN32(GetLastError());
        observation->get_manager_result = error;
        return error;
    }
    ITfThreadMgr *manager = nullptr;
    HRESULT result = get(&manager);
    observation->get_manager_result = result;
    if (FAILED(result) || !manager) {
        if (manager) manager->Release();
        return result;
    }
    observation->manager_present = 1;
    ITfDocumentMgr *document = nullptr;
    result = manager->GetFocus(&document);
    observation->get_focus_result = result;
    if (SUCCEEDED(result) && document) {
        observation->focus_document_present = 1;
        IUnknown *identity = nullptr;
        if (SUCCEEDED(document->QueryInterface(
                IID_IUnknown, reinterpret_cast<void **>(&identity))) && identity) {
            observation->document_identity = static_cast<std::uint64_t>(
                reinterpret_cast<std::uintptr_t>(identity));
        }
        if (identity) identity->Release();
        ITfContext *context = nullptr;
        result = document->GetTop(&context);
        observation->get_top_result = result;
        if (SUCCEEDED(result) && context) {
            observation->top_context_present = 1;
            identity = nullptr;
            if (SUCCEEDED(context->QueryInterface(
                    IID_IUnknown, reinterpret_cast<void **>(&identity))) && identity) {
                observation->context_identity = static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(identity));
            }
            if (identity) identity->Release();
            ITfContextView *view = nullptr;
            result = context->GetActiveView(&view);
            observation->get_active_view_result = result;
            if (SUCCEEDED(result) && view) {
                observation->active_view_present = 1;
                HWND window = nullptr;
                result = view->GetWnd(&window);
                observation->get_window_result = result;
                observation->window_handle = static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(window));
            }
            if (view) view->Release();
        }
        if (context) context->Release();
    }
    if (document) document->Release();
    manager->Release();
    return result;
}
