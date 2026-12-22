#include "../tsf/windows_registration.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>
using namespace boshiamy;

struct Apartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() {
        if (SUCCEEDED(status)) CoUninitialize();
    }
};

/** 確認 DLL 真的是本輸入法，才把它的路徑寫進登錄。 */
static HRESULT validate_service(const std::filesystem::path& dll) {
    const HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) return HRESULT_FROM_WIN32(GetLastError());
    const auto exports = [module](const char* name, const GUID& expected) {
        const auto get = reinterpret_cast<const GUID*(WINAPI*)()>(GetProcAddress(module, name));
        return get && IsEqualGUID(*get(), expected);
    };
    const bool valid = exports("BoshiamyTsf_GetClsid", kServiceClsid) &&
        exports("BoshiamyTsf_GetProfileGuid", kProfileGuid);
    FreeLibrary(module);
    return valid ? S_OK : E_INVALIDARG;
}

static std::filesystem::path absolute_dll(const wchar_t* text, const char* error) {
    const std::filesystem::path path(text);
    if (!path.is_absolute()) throw std::runtime_error(error);
    return path.lexically_normal();
}

static int run(const std::wstring& action, wchar_t** paths) {
    const bool upgrade = action == L"--upgrade-com", registering = action == L"--register";
    const auto dll = absolute_dll(paths[0], "DLL path must be absolute");
    std::filesystem::path replacement;
    if (upgrade) replacement = absolute_dll(paths[1], "New DLL path must be absolute");
    const Apartment apartment;
    if (FAILED(apartment.status)) throw std::runtime_error("COM initialization failed");
    RegistrationLifecycleLock mutation_lock;
    const DWORD locked = action == L"--status" ? S_OK : mutation_lock.acquire();
    if (locked != S_OK)
        throw std::runtime_error("Shared registration lifecycle lock unavailable: " + std::to_string(locked));

    WindowsRegistration backend(dll);
    HRESULT result = backend.ready(), cleanup = S_OK;
    const char* rejected = nullptr;
    const HRESULT machine_presence = backend.machine_com_presence();
    const DWORD machine_com = backend.machine_com_status();
    // 機器層級的 COM 登錄由安裝程式管理；這裡只能在它完全一致時補使用者的部分。
    if (SUCCEEDED(result) && machine_presence != S_FALSE) {
        if (upgrade || action == L"--unregister") {
            result = machine_presence == S_OK ? E_PENDING : machine_presence;
            rejected = "machine_com_lifecycle_required";
        } else if (registering && (machine_com != S_OK || backend.com_status() != S_OK)) {
            result = FAILED(machine_com) ? machine_com : E_PENDING;
            rejected = "machine_com_lifecycle_required";
        }
    }
    if (SUCCEEDED(result) && (registering || upgrade)) {
        result = validate_service(upgrade ? replacement : dll);
        if (FAILED(result)) rejected = "validate_service";
    }
    if (SUCCEEDED(result)) {
        if (registering) {
            result = register_text_service(backend, &cleanup);
        } else if (action == L"--unregister") {
            result = unregister_text_service(backend);
        } else if (action == L"--enable-user") {
            result = backend.enable_for_current_user();
        } else if (upgrade) {
            const auto updated = backend.upgrade_com(replacement);
            result = updated.operation;
            cleanup = updated.cleanup;
        }
    }

    const DWORD com = backend.com_status(), profile = backend.profile_status(), keyboard = backend.category_status();
    const DWORD tray = backend.system_tray_category_status();
    DWORD caps = 0;
    const DWORD caps_result = backend.profile_caps(&caps);
    BOOL tray_supported = FALSE;
    const DWORD tray_supported_result = backend.system_tray_supported(&tray_supported);
    BOOL user_enabled = FALSE;
    const DWORD user_result = profile == S_OK ? backend.user_enabled_status(&user_enabled) : S_FALSE;
    const DWORD immersive = backend.immersive_category_status(), input_mode = backend.input_mode_category_status();

    // HRESULT 以無號數輸出，所以狀態都用 DWORD 存。
    const auto field = [](const char* name, auto value) { std::cout << "\"" << name << "\":" << value << ","; };
    std::cout << std::boolalpha << "{";
    field("machine_com", machine_com);
    field("machine_com_registered", machine_com == S_OK);
    field("input_mode_category", input_mode);
    field("input_mode_supported", input_mode == S_OK);
    field("immersive_category", immersive);
    field("immersive_supported", immersive == S_OK);
    field("result", DWORD(result));
    field("cleanup_result", DWORD(cleanup));
    field("com", com);
    field("profile", profile);
    field("keyboard_category", keyboard);
    field("registered", com == S_OK && profile == S_OK && keyboard == S_OK);
    field("system_tray_category", tray);
    field("profile_caps_result", caps_result);
    field("profile_dw_caps", caps);
    field("system_tray_supported", tray_supported != FALSE);
    field("system_tray_supported_result", tray_supported_result);
    field("user_enabled", user_result == S_OK && user_enabled);
    field("user_enabled_result", user_result);
    const auto& diagnostics = backend.diagnostics();
    std::cout << "\"failure_stage\":\"" << (rejected ? rejected : diagnostics.failure_stage()) << "\",\"events\":[";
    const char* separator = "";
    for (const auto& event : diagnostics.events()) {
        std::cout << separator << "{\"stage\":\"" << event.stage << "\",\"result\":" << DWORD(event.status) << "}";
        separator = ",";
    }
    std::cout << "]}\n";
    for (const DWORD status : {DWORD(result), DWORD(cleanup), machine_com, com, profile, keyboard, tray, input_mode,
                               caps_result, tray_supported_result, user_result})
        if (FAILED(status)) return 1;
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    const std::wstring action = argc > 1 ? argv[1] : L"";
    const std::wstring_view actions[] = {L"--status", L"--register", L"--unregister", L"--enable-user",
                                         L"--upgrade-com"};
    const auto known = std::find(std::begin(actions), std::end(actions), action);
    if (known == std::end(actions) || argc != (action == L"--upgrade-com" ? 4 : 3)) {
        std::cerr << "Usage: LiuKaiRegister --status|--register|--unregister|--enable-user <absolute DLL path> "
                     "OR --upgrade-com <absolute old DLL> <absolute new DLL>\n";
        return 2;
    }
    try {
        return run(action, argv + 2);
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
