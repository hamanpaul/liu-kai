#ifndef BOSHIAMY_TSF_ACTIVATION_DIAGNOSTICS_HPP
#define BOSHIAMY_TSF_ACTIVATION_DIAGNOSTICS_HPP

#include <windows.h>
#include <msctf.h>
#include <oleauto.h>
#include <cstdint>
#include <limits>

#ifndef LIUKAI_TSF_COLD_START_DIAGNOSTICS
#define LIUKAI_TSF_COLD_START_DIAGNOSTICS 0
#endif

// MinGW-w64's msctf.h does not declare ITfTextInputProcessorEx. The interface
// UUID and ABI below match the Windows SDK declaration. Keep this guarded so
// Windows SDK builds use the platform declaration.
#ifndef __ITfTextInputProcessorEx_INTERFACE_DEFINED__
#define __ITfTextInputProcessorEx_INTERFACE_DEFINED__
MIDL_INTERFACE("6e4e2102-f9cd-433d-b496-303ce03a6507")
ITfTextInputProcessorEx : public ITfTextInputProcessor {
    virtual HRESULT STDMETHODCALLTYPE ActivateEx(ITfThreadMgr *thread_manager,
        TfClientId client_id, DWORD flags) = 0;
};
#endif

namespace boshiamy::tsf_activation {

// The MinGW headers used by this repository declare the interface only via
// the fallback above and do not provide __uuidof metadata for it. This IID is
// from Microsoft's Windows SDK msctf.idl declaration.
inline constexpr IID kTextInputProcessorExIid = {
    0x6e4e2102, 0xf9cd, 0x433d, {0xb4, 0x96, 0x30, 0x3c, 0xe0, 0x3a, 0x65, 0x07}
};

enum class EntryPoint { LegacyActivate, ActivateEx };

// ITfTextInputProcessorEx derives from ITfTextInputProcessor in the Windows
// SDK IDL. This helper shares the legacy and extended activation work while
// preserving the entry point and flags received from the host.
// Owner must implement:
//   HRESULT activate_common(ITfThreadMgr*, TfClientId, EntryPoint, DWORD);
//   HRESULT deactivate_common();
// It deliberately forwards exactly the host's flags and invents no capability.
template<class Owner>
class ActivationDispatch {
    Owner *owner_;
public:
    explicit ActivationDispatch(Owner *owner) noexcept : owner_(owner) {}
    HRESULT legacy_activate(ITfThreadMgr *manager, TfClientId client) const {
        return owner_ ? owner_->activate_common(manager, client, EntryPoint::LegacyActivate, 0) : E_UNEXPECTED;
    }
    HRESULT extended_activate(ITfThreadMgr *manager, TfClientId client, DWORD flags) const {
        return owner_ ? owner_->activate_common(manager, client, EntryPoint::ActivateEx, flags) : E_UNEXPECTED;
    }
    HRESULT deactivate() const {
        return owner_ ? owner_->deactivate_common() : E_UNEXPECTED;
    }
};

struct ActiveFlags {
    HRESULT query_result = E_UNEXPECTED;
    HRESULT read_result = E_UNEXPECTED;
    DWORD value = 0;
    bool has_value = false;
};

inline ActiveFlags read_active_flags(ITfThreadMgr *manager) noexcept {
    ActiveFlags result;
    if (!manager) { result.query_result = E_INVALIDARG; return result; }
    ITfThreadMgrEx *extended = nullptr;
    result.query_result = manager->QueryInterface(IID_ITfThreadMgrEx,
        reinterpret_cast<void **>(&extended));
    if (FAILED(result.query_result)) return result;
    result.read_result = extended->GetActiveFlags(&result.value);
    result.has_value = SUCCEEDED(result.read_result);
    extended->Release();
    return result;
}

struct ContextFlag {
    HRESULT enumerate_result = E_UNEXPECTED;
    HRESULT value_result = E_UNEXPECTED;
    bool present = false;
    bool known = false;
    bool value = false;
};

struct ContextGates {
    HRESULT manager_query_result = E_UNEXPECTED;
    HRESULT enumeration_result = E_UNEXPECTED;
    ContextFlag keyboard_disabled;
    ContextFlag empty_context;
};

inline ContextFlag read_existing_context_flag(ITfCompartmentMgr *manager,
    IEnumGUID *enumerator, REFGUID id) noexcept {
    ContextFlag result;
    if (!manager || !enumerator) { result.enumerate_result = E_INVALIDARG; return result; }
    HRESULT hr = enumerator->Reset();
    if (hr != S_OK) { result.enumerate_result = hr; return result; }
    for (;;) {
        GUID current{};
        ULONG fetched = 0;
        hr = enumerator->Next(1, &current, &fetched);
        if (hr == S_FALSE && fetched == 0) { result.enumerate_result = S_FALSE; return result; }
        if (hr != S_OK || fetched != 1) {
            result.enumerate_result = hr == S_OK ? E_UNEXPECTED : hr;
            return result;
        }
        if (IsEqualGUID(current, id)) { result.present = true; result.enumerate_result = S_OK; break; }
    }

    // GetCompartment creates a compartment when it does not exist. Enumerating
    // first makes this a read-only diagnostic for an absent host signal.
    ITfCompartment *compartment = nullptr;
    hr = manager->GetCompartment(id, &compartment);
    if (hr != S_OK || !compartment) {
        result.value_result = hr == S_OK ? E_UNEXPECTED : hr;
        if (compartment) compartment->Release();
        return result;
    }
    VARIANT value;
    VariantInit(&value);
    result.value_result = compartment->GetValue(&value);
    if (result.value_result == S_OK) {
        if (value.vt == VT_I4) {
            result.known = true;
            result.value = value.lVal != 0;
        } else if (value.vt == VT_EMPTY) {
            result.value_result = S_FALSE;
        } else {
            result.value_result = DISP_E_TYPEMISMATCH;
        }
    }
    VariantClear(&value);
    compartment->Release();
    return result;
}

inline ContextGates read_context_gates(ITfContext *context) noexcept {
    ContextGates result;
    if (!context) { result.manager_query_result = E_INVALIDARG; return result; }
    ITfCompartmentMgr *manager = nullptr;
    result.manager_query_result = context->QueryInterface(IID_ITfCompartmentMgr,
        reinterpret_cast<void **>(&manager));
    if (result.manager_query_result != S_OK || !manager) {
        if (result.manager_query_result == S_OK) result.manager_query_result = E_UNEXPECTED;
        if (manager) manager->Release();
        return result;
    }
    IEnumGUID *enumerator = nullptr;
    result.enumeration_result = manager->EnumCompartments(&enumerator);
    if (result.enumeration_result == S_OK && enumerator) {
        result.keyboard_disabled = read_existing_context_flag(manager, enumerator,
            GUID_COMPARTMENT_KEYBOARD_DISABLED);
        result.empty_context = read_existing_context_flag(manager, enumerator,
            GUID_COMPARTMENT_EMPTYCONTEXT);
        enumerator->Release();
    } else {
        if (result.enumeration_result == S_OK) result.enumeration_result = E_UNEXPECTED;
        if (enumerator) enumerator->Release();
    }
    manager->Release();
    return result;
}

enum class ContextDisposition { Blocked, Clear, Unknown };

inline ContextDisposition classify_context(const ContextGates &gates) noexcept {
    if ((gates.keyboard_disabled.known && gates.keyboard_disabled.value) ||
        (gates.empty_context.known && gates.empty_context.value))
        return ContextDisposition::Blocked;
    if (gates.keyboard_disabled.known && gates.empty_context.known)
        return ContextDisposition::Clear;
    return ContextDisposition::Unknown;
}

} // namespace boshiamy::tsf_activation

namespace boshiamy::tsf_activation::cold_start {

inline constexpr bool kEnabled = LIUKAI_TSF_COLD_START_DIAGNOSTICS != 0;
inline constexpr std::int32_t kUnobservedHresult =
    std::numeric_limits<std::int32_t>::max();
inline constexpr wchar_t kSummaryFileStem[] =
    L"tsf-cold-start-summary-v1";

enum class CallbackDisposition : std::uint32_t {
    None = 0,
    Gate = 1,
    English = 2,
    Unhandled = 3,
};

struct Summary {
    std::uint32_t activation_entry_point = 0;
    std::uint32_t activation_argument_flags = 0;
    std::int32_t activation_end_hresult = kUnobservedHresult;
    std::int32_t key_sink_advice_hresult = kUnobservedHresult;
    std::int32_t inherited_open_hresult = kUnobservedHresult;
    std::int32_t inherited_open_value = -1;
    std::int32_t inherited_conversion_hresult = kUnobservedHresult;
    std::int32_t inherited_conversion_value = -1;
    std::int32_t mode_english_initial = -1;
    std::int32_t mode_english_current = -1;
    std::int32_t mode_fullwidth_initial = -1;
    std::int32_t mode_fullwidth_current = -1;
    std::uint32_t mode_english_transition_total = 0;
    std::uint32_t mode_fullwidth_transition_total = 0;
    std::uint32_t callback_total = 0;
    std::uint32_t gate_total = 0;
    std::uint32_t english_total = 0;
    std::uint32_t unhandled_total = 0;
    std::uint32_t edit_requested_total = 0;
    std::uint32_t edit_applied_total = 0;
    std::uint32_t edit_failure_total = 0;
    std::int32_t first_edit_outer_hresult = kUnobservedHresult;
    std::int32_t first_edit_inner_hresult = kUnobservedHresult;
    std::uint32_t activation_begin_order = 0;
    std::uint32_t activation_end_order = 0;
    std::uint32_t key_sink_advice_order = 0;
    std::uint32_t inherited_open_order = 0;
    std::uint32_t inherited_conversion_order = 0;
    std::uint32_t mode_english_transition_order = 0;
    std::uint32_t mode_fullwidth_transition_order = 0;
    std::uint32_t callback_order = 0;
    std::uint32_t gate_order = 0;
    std::uint32_t english_order = 0;
    std::uint32_t unhandled_order = 0;
    std::uint32_t edit_requested_order = 0;
    std::uint32_t edit_applied_order = 0;
    std::uint32_t edit_failure_order = 0;
};

using SummarySink = bool (*)(const Summary &, void *) noexcept;

namespace detail {

inline void increment_bounded(std::uint32_t *counter) noexcept {
    if (counter && *counter != std::numeric_limits<std::uint32_t>::max())
        ++*counter;
}

inline std::uint32_t advance_order(std::uint32_t *next) noexcept {
    if (!next) return 0;
    const auto current = *next;
    if (current != std::numeric_limits<std::uint32_t>::max()) ++*next;
    return current;
}

class ExclusiveLock final {
    SRWLOCK *lock_;
public:
    explicit ExclusiveLock(SRWLOCK &lock) noexcept : lock_(&lock) {
        AcquireSRWLockExclusive(lock_);
    }
    ~ExclusiveLock() { ReleaseSRWLockExclusive(lock_); }
};

} // namespace detail

#if LIUKAI_TSF_COLD_START_DIAGNOSTICS

class Recorder final {
    SummarySink sink_;
    void *sink_context_;
    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    Summary summary_{};
    std::uint32_t next_order_ = 1;

    std::uint32_t take_order_locked(std::uint32_t &target) noexcept {
        if (target == 0)
            target = detail::advance_order(&next_order_);
        return target;
    }

public:
    explicit Recorder(SummarySink sink = nullptr,
        void *sink_context = nullptr) noexcept :
        sink_(sink), sink_context_(sink_context) {}

    Summary snapshot() const noexcept {
        detail::ExclusiveLock lock(lock_);
        return summary_;
    }

    void reset() noexcept {
        detail::ExclusiveLock lock(lock_);
        summary_ = Summary{};
        next_order_ = 1;
    }

    void activation_begin(std::uint32_t entry, std::uint32_t flags) noexcept {
        detail::ExclusiveLock lock(lock_);
        if (summary_.activation_begin_order == 0) {
            summary_.activation_entry_point = entry;
            summary_.activation_argument_flags = flags;
            take_order_locked(summary_.activation_begin_order);
        }
    }

    void activation_end(HRESULT result) noexcept {
        detail::ExclusiveLock lock(lock_);
        if (summary_.activation_end_order == 0) {
            summary_.activation_end_hresult =
                static_cast<std::int32_t>(result);
            take_order_locked(summary_.activation_end_order);
        }
    }

    void key_sink_advice(HRESULT result) noexcept {
        detail::ExclusiveLock lock(lock_);
        if (summary_.key_sink_advice_order == 0) {
            summary_.key_sink_advice_hresult =
                static_cast<std::int32_t>(result);
            take_order_locked(summary_.key_sink_advice_order);
        }
    }

    void inherited_open(HRESULT result, std::int32_t value) noexcept {
        detail::ExclusiveLock lock(lock_);
        if (summary_.inherited_open_order == 0) {
            summary_.inherited_open_hresult =
                static_cast<std::int32_t>(result);
            summary_.inherited_open_value =
                value < 0 ? -1 : (value == 0 ? 0 : 1);
            take_order_locked(summary_.inherited_open_order);
        }
    }

    void inherited_conversion(HRESULT result, std::int32_t value) noexcept {
        detail::ExclusiveLock lock(lock_);
        if (summary_.inherited_conversion_order == 0) {
            summary_.inherited_conversion_hresult =
                static_cast<std::int32_t>(result);
            summary_.inherited_conversion_value =
                value < 0 ? -1 : (value == 0 ? 0 : 1);
            take_order_locked(summary_.inherited_conversion_order);
        }
    }

    void mode_state(bool english, bool fullwidth) noexcept {
        detail::ExclusiveLock lock(lock_);
        const std::int32_t next_english = english ? 1 : 0;
        const std::int32_t next_fullwidth = fullwidth ? 1 : 0;
        if (summary_.mode_english_initial == -1) {
            summary_.mode_english_initial = next_english;
            summary_.mode_english_current = next_english;
        } else if (summary_.mode_english_current != next_english) {
            detail::increment_bounded(
                &summary_.mode_english_transition_total);
            take_order_locked(summary_.mode_english_transition_order);
            summary_.mode_english_current = next_english;
        }
        if (summary_.mode_fullwidth_initial == -1) {
            summary_.mode_fullwidth_initial = next_fullwidth;
            summary_.mode_fullwidth_current = next_fullwidth;
        } else if (summary_.mode_fullwidth_current != next_fullwidth) {
            detail::increment_bounded(
                &summary_.mode_fullwidth_transition_total);
            take_order_locked(summary_.mode_fullwidth_transition_order);
            summary_.mode_fullwidth_current = next_fullwidth;
        }
    }

    void callback_disposition(CallbackDisposition disposition) noexcept {
        if (disposition <= CallbackDisposition::None ||
            disposition > CallbackDisposition::Unhandled)
            return;
        detail::ExclusiveLock lock(lock_);
        std::uint32_t *counter = nullptr;
        std::uint32_t *order = nullptr;
        switch (disposition) {
        case CallbackDisposition::Gate:
            counter = &summary_.gate_total;
            order = &summary_.gate_order;
            break;
        case CallbackDisposition::English:
            counter = &summary_.english_total;
            order = &summary_.english_order;
            break;
        case CallbackDisposition::Unhandled:
            counter = &summary_.unhandled_total;
            order = &summary_.unhandled_order;
            break;
        default:
            return;
        }
        detail::increment_bounded(counter);
        take_order_locked(*order);
    }

    void callback(CallbackDisposition disposition =
        CallbackDisposition::None) noexcept {
        if (disposition < CallbackDisposition::None ||
            disposition > CallbackDisposition::Unhandled)
            return;
        {
            detail::ExclusiveLock lock(lock_);
            detail::increment_bounded(&summary_.callback_total);
            take_order_locked(summary_.callback_order);
        }
        if (disposition != CallbackDisposition::None)
            callback_disposition(disposition);
    }

    void edit_requested() noexcept {
        detail::ExclusiveLock lock(lock_);
        detail::increment_bounded(&summary_.edit_requested_total);
        take_order_locked(summary_.edit_requested_order);
    }

    void edit_applied() noexcept {
        detail::ExclusiveLock lock(lock_);
        detail::increment_bounded(&summary_.edit_applied_total);
        take_order_locked(summary_.edit_applied_order);
    }

    void edit_failed(HRESULT outer, HRESULT inner) noexcept {
        detail::ExclusiveLock lock(lock_);
        detail::increment_bounded(&summary_.edit_failure_total);
        if (summary_.edit_failure_order == 0) {
            summary_.first_edit_outer_hresult =
                static_cast<std::int32_t>(outer);
            summary_.first_edit_inner_hresult =
                static_cast<std::int32_t>(inner);
            take_order_locked(summary_.edit_failure_order);
        }
    }

    bool publish() noexcept {
        Summary summary;
        SummarySink sink = nullptr;
        void *context = nullptr;
        {
            detail::ExclusiveLock lock(lock_);
            summary = summary_;
            sink = sink_;
            context = sink_context_;
        }
        bool written = false;
        if (sink) {
            try {
                written = sink(summary, context);
            } catch (...) {
                written = false;
            }
        }
        return written;
    }
};

#else

class Recorder final {
public:
    explicit Recorder(SummarySink = nullptr, void * = nullptr) noexcept {}
    Summary snapshot() const noexcept { return {}; }
    void reset() noexcept {}
    void activation_begin(std::uint32_t, std::uint32_t) noexcept {}
    void activation_end(HRESULT) noexcept {}
    void key_sink_advice(HRESULT) noexcept {}
    void inherited_open(HRESULT, std::int32_t) noexcept {}
    void inherited_conversion(HRESULT, std::int32_t) noexcept {}
    void mode_state(bool, bool) noexcept {}
    void callback_disposition(CallbackDisposition) noexcept {}
    void callback(CallbackDisposition =
        CallbackDisposition::None) noexcept {}
    void edit_requested() noexcept {}
    void edit_applied() noexcept {}
    void edit_failed(HRESULT, HRESULT) noexcept {}
    bool publish() noexcept { return false; }
};

#endif

} // namespace boshiamy::tsf_activation::cold_start

#endif
