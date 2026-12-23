#ifndef BOSHIAMY_TSF_ACTIVATION_DIAGNOSTICS_HPP
#define BOSHIAMY_TSF_ACTIVATION_DIAGNOSTICS_HPP

#include "com_support.hpp"

#include <cstdint>
#include <limits>
#include <mutex>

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

inline ContextFlag read_existing_context_flag(ITfCompartmentMgr* manager, IEnumGUID* enumerator, REFGUID id) noexcept {
    ContextFlag result;
    // GetCompartment creates a compartment when it does not exist. Enumerating
    // first makes this a read-only diagnostic for an absent host signal.
    HRESULT hr = enumerator->Reset();
    for (GUID current{}; hr == S_OK;) {
        ULONG fetched = 0;
        hr = enumerator->Next(1, &current, &fetched);
        if (hr == S_OK && fetched != 1) hr = E_UNEXPECTED;
        if (hr == S_OK && current == id) break;
    }
    result.enumerate_result = hr;
    if (hr != S_OK) return result;
    result.present = true;

    com::Ref<ITfCompartment> compartment;
    LONG value = 0;
    hr = com::require(manager->GetCompartment(id, compartment.out()), compartment);
    if (hr == S_OK) hr = com::read_long(compartment, value);
    result.value_result = hr;
    result.known = hr == S_OK;
    result.value = value != 0;
    return result;
}

inline ContextGates read_context_gates(ITfContext* context) noexcept {
    ContextGates result;
    com::Ref<ITfCompartmentMgr> manager;
    com::Ref<IEnumGUID> enumerator;
    result.manager_query_result =
        context ? com::require(com::query(context, IID_ITfCompartmentMgr, manager), manager) : E_INVALIDARG;
    if (result.manager_query_result != S_OK) return result;
    result.enumeration_result = com::require(manager->EnumCompartments(enumerator.out()), enumerator);
    if (result.enumeration_result != S_OK) return result;
    result.keyboard_disabled = read_existing_context_flag(manager, enumerator, GUID_COMPARTMENT_KEYBOARD_DISABLED);
    result.empty_context = read_existing_context_flag(manager, enumerator, GUID_COMPARTMENT_EMPTYCONTEXT);
    return result;
}

enum class ContextDisposition { Blocked, Clear, Unknown };

inline ContextDisposition classify_context(const ContextGates& gates) noexcept {
    const ContextFlag& disabled = gates.keyboard_disabled;
    const ContextFlag& empty = gates.empty_context;
    if ((disabled.known && disabled.value) || (empty.known && empty.value)) return ContextDisposition::Blocked;
    return disabled.known && empty.known ? ContextDisposition::Clear : ContextDisposition::Unknown;
}

} // namespace boshiamy::tsf_activation

namespace boshiamy::tsf_activation::cold_start {

inline constexpr bool kEnabled = LIUKAI_TSF_COLD_START_DIAGNOSTICS != 0;
inline constexpr std::int32_t kUnobservedHresult = std::numeric_limits<std::int32_t>::max();
inline constexpr wchar_t kSummaryFileStem[] = L"tsf-cold-start-summary-v1";

enum class CallbackDisposition : std::uint32_t { None, Gate, English, Unhandled };

/** 依摘要檔的欄位順序宣告；型別一致，寫檔時可以整塊讀出。 */
struct Summary {
    long long activation_entry_point = 0, activation_argument_flags = 0,
              activation_end_hresult = kUnobservedHresult, key_sink_advice_hresult = kUnobservedHresult,
              inherited_open_hresult = kUnobservedHresult, inherited_open_value = -1,
              inherited_conversion_hresult = kUnobservedHresult, inherited_conversion_value = -1,
              mode_english_initial = -1, mode_english_current = -1,
              mode_fullwidth_initial = -1, mode_fullwidth_current = -1,
              mode_english_transition_total = 0, mode_fullwidth_transition_total = 0,
              callback_total = 0, gate_total = 0, english_total = 0, unhandled_total = 0,
              edit_requested_total = 0, edit_applied_total = 0, edit_failure_total = 0,
              first_edit_outer_hresult = kUnobservedHresult, first_edit_inner_hresult = kUnobservedHresult;
    // 各事件第一次發生的先後順序，由 1 起算；0 表示沒有發生過。
    long long activation_begin_order = 0, activation_end_order = 0, key_sink_advice_order = 0,
              inherited_open_order = 0, inherited_conversion_order = 0,
              mode_english_transition_order = 0, mode_fullwidth_transition_order = 0,
              callback_order = 0, gate_order = 0, english_order = 0, unhandled_order = 0,
              edit_requested_order = 0, edit_applied_order = 0, edit_failure_order = 0;
};

using SummarySink = bool (*)(const Summary&, void*) noexcept;

namespace detail {

template <class Counter>
void increment_bounded(Counter* counter) noexcept {
    if (*counter != std::numeric_limits<std::uint32_t>::max()) ++*counter;
}

inline std::uint32_t advance_order(std::uint32_t* next) noexcept {
    const auto current = *next;
    increment_bounded(next);
    return current;
}

} // namespace detail

/** 關閉診斷的建置裡每個方法都不做事：snapshot() 永遠是空的，也不會呼叫 sink。 */
class Recorder final {
    using Lock = std::lock_guard<std::mutex>;
    using Value = long long;

    SummarySink sink_;
    void* sink_context_;
    mutable std::mutex mutex_;
    Summary summary_;
    std::uint32_t next_order_ = 1;

    /** 關閉診斷的建置在按鍵路徑上不取鎖也不計數。 */
    template <class Update>
    void observe(Update update) noexcept {
        if constexpr (kEnabled) {
            const Lock lock(mutex_);
            update();
        }
    }
    /** 第一次發生時編上順序並回傳 true。呼叫者已持有鎖。 */
    bool first(Value& order) noexcept {
        if (order != 0) return false;
        order = detail::advance_order(&next_order_);
        return true;
    }
    bool count(Value& total, Value& order) noexcept {
        detail::increment_bounded(&total);
        return first(order);
    }
    void observe_mode(bool next, Value& initial, Value& current, Value& total, Value& order) noexcept {
        if (initial == -1) initial = next;
        else if (current != next) count(total, order);
        current = next;
    }
    static int tri_state(std::int32_t value) noexcept { return value < 0 ? -1 : value != 0; }

public:
    explicit Recorder(SummarySink sink = nullptr, void* sink_context = nullptr) noexcept
        : sink_(sink), sink_context_(sink_context) {}

    Summary snapshot() const noexcept {
        const Lock lock(mutex_);
        return summary_;
    }
    void reset() noexcept {
        const Lock lock(mutex_);
        summary_ = {};
        next_order_ = 1;
    }
    void activation_begin(std::uint32_t entry, std::uint32_t flags) noexcept {
        observe([&] {
            if (!first(summary_.activation_begin_order)) return;
            summary_.activation_entry_point = entry;
            summary_.activation_argument_flags = flags;
        });
    }
    void activation_end(HRESULT result) noexcept {
        observe([&] {
            if (first(summary_.activation_end_order)) summary_.activation_end_hresult = result;
        });
    }
    void key_sink_advice(HRESULT result) noexcept {
        observe([&] {
            if (first(summary_.key_sink_advice_order)) summary_.key_sink_advice_hresult = result;
        });
    }
    void inherited_open(HRESULT result, std::int32_t value) noexcept {
        observe([&] {
            if (!first(summary_.inherited_open_order)) return;
            summary_.inherited_open_hresult = result;
            summary_.inherited_open_value = tri_state(value);
        });
    }
    void inherited_conversion(HRESULT result, std::int32_t value) noexcept {
        observe([&] {
            if (!first(summary_.inherited_conversion_order)) return;
            summary_.inherited_conversion_hresult = result;
            summary_.inherited_conversion_value = tri_state(value);
        });
    }
    void mode_state(bool english, bool fullwidth) noexcept {
        observe([&] {
            observe_mode(english, summary_.mode_english_initial, summary_.mode_english_current,
                         summary_.mode_english_transition_total, summary_.mode_english_transition_order);
            observe_mode(fullwidth, summary_.mode_fullwidth_initial, summary_.mode_fullwidth_current,
                         summary_.mode_fullwidth_transition_total, summary_.mode_fullwidth_transition_order);
        });
    }
    void callback_disposition(CallbackDisposition disposition) noexcept {
        observe([&] {
            if (disposition == CallbackDisposition::Gate) count(summary_.gate_total, summary_.gate_order);
            if (disposition == CallbackDisposition::English) count(summary_.english_total, summary_.english_order);
            if (disposition == CallbackDisposition::Unhandled)
                count(summary_.unhandled_total, summary_.unhandled_order);
        });
    }
    void callback(CallbackDisposition disposition = CallbackDisposition::None) noexcept {
        if (disposition > CallbackDisposition::Unhandled) return;
        observe([&] { count(summary_.callback_total, summary_.callback_order); });
        callback_disposition(disposition);
    }
    void edit_requested() noexcept {
        observe([&] { count(summary_.edit_requested_total, summary_.edit_requested_order); });
    }
    void edit_applied() noexcept {
        observe([&] { count(summary_.edit_applied_total, summary_.edit_applied_order); });
    }
    void edit_failed(HRESULT outer, HRESULT inner) noexcept {
        observe([&] {
            if (!count(summary_.edit_failure_total, summary_.edit_failure_order)) return;
            summary_.first_edit_outer_hresult = outer;
            summary_.first_edit_inner_hresult = inner;
        });
    }
    bool publish() noexcept { return kEnabled && sink_ && sink_(snapshot(), sink_context_); }
};

} // namespace boshiamy::tsf_activation::cold_start

#endif
