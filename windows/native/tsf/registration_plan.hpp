#ifndef LIUKAI_REGISTRATION_PLAN_HPP
#define LIUKAI_REGISTRATION_PLAN_HPP
#include <windows.h>
#include <iterator>
#include <vector>

namespace boshiamy {

// Each add operation returns S_OK only for newly owned state and S_FALSE for
// existing matching state. A failed operation must undo its own partial writes.
struct RegistrationBackend {
    virtual ~RegistrationBackend() = default;
    virtual HRESULT register_com() = 0;
    virtual HRESULT register_profile() = 0;
    virtual HRESULT register_keyboard_category() = 0;
    virtual HRESULT register_ui_element_category() { return S_FALSE; }
    virtual HRESULT register_system_tray_category() = 0;
    virtual HRESULT register_immersive_category() { return S_FALSE; }
    virtual HRESULT register_input_mode_category() { return S_FALSE; }
    virtual HRESULT unregister_com() = 0;
    virtual HRESULT unregister_profile() = 0;
    virtual HRESULT unregister_keyboard_category() = 0;
    virtual HRESULT unregister_ui_element_category() { return S_FALSE; }
    virtual HRESULT unregister_system_tray_category() = 0;
    virtual HRESULT unregister_immersive_category() { return S_FALSE; }
    virtual HRESULT unregister_input_mode_category() { return S_FALSE; }
};

/** 註冊順序；移除與回復一律反向進行。 */
struct RegistrationStep {
    using Call = HRESULT (RegistrationBackend::*)();
    Call add;
    Call remove;
};
inline constexpr RegistrationStep kRegistrationSteps[] = {
    {&RegistrationBackend::register_com, &RegistrationBackend::unregister_com},
    {&RegistrationBackend::register_profile, &RegistrationBackend::unregister_profile},
    {&RegistrationBackend::register_keyboard_category, &RegistrationBackend::unregister_keyboard_category},
    {&RegistrationBackend::register_ui_element_category, &RegistrationBackend::unregister_ui_element_category},
    {&RegistrationBackend::register_system_tray_category, &RegistrationBackend::unregister_system_tray_category},
    {&RegistrationBackend::register_immersive_category, &RegistrationBackend::unregister_immersive_category},
    {&RegistrationBackend::register_input_mode_category, &RegistrationBackend::unregister_input_mode_category},
};

inline HRESULT register_text_service(RegistrationBackend& backend, HRESULT* cleanup_status = nullptr) {
    HRESULT cleanup = S_OK, result = S_FALSE;
    std::vector<RegistrationStep::Call> undo;
    for (const auto& step : kRegistrationSteps) {
        const HRESULT status = (backend.*step.add)();
        if (status == S_OK) undo.push_back(step.remove);
        if (status != S_FALSE) result = S_OK;
        if (SUCCEEDED(status)) continue;
        result = status;
        // 只收回這次新增的項目；原本就在的不屬於這次註冊。
        for (auto remove = undo.rbegin(); remove != undo.rend(); ++remove) {
            const HRESULT undone = (backend.*(*remove))();
            if (SUCCEEDED(cleanup)) cleanup = undone;
        }
        break;
    }
    if (cleanup_status) *cleanup_status = FAILED(cleanup) ? cleanup : S_OK;
    return result;
}

inline HRESULT unregister_text_service(RegistrationBackend& backend) {
    HRESULT result = S_FALSE;
    for (auto step = std::rbegin(kRegistrationSteps); step != std::rend(kRegistrationSteps); ++step) {
        const HRESULT status = (backend.*step->remove)();
        if (FAILED(status)) return status;
        if (status == S_OK) result = S_OK;
    }
    return result;
}

} // namespace boshiamy
#endif
