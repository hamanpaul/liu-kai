#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <iostream>
#include <limits>

#include "../tsf/activation_diagnostics.hpp"

#define CHECK(x) do { if (!(x)) { std::cerr << #x << " line " << __LINE__ << '\n'; return 1; } } while (0)

using namespace boshiamy::tsf_activation::cold_start;

struct SinkState {
    Summary captured{};
    unsigned writes = 0;
    bool fail = false;
};

static bool capture_summary(const Summary& summary, void* opaque) noexcept {
    auto* state = static_cast<SinkState*>(opaque);
    if (!state) return false;
    if (state->fail) return false;
    state->captured = summary;
    ++state->writes;
    return true;
}

int main() {
#if LIUKAI_TSF_COLD_START_DIAGNOSTICS
    CHECK(kEnabled);
    SinkState sink;
    Recorder recorder(capture_summary, &sink);

    recorder.activation_begin(2, 0x10);
    recorder.mode_state(false, false);
    recorder.inherited_open(S_OK, true);
    recorder.mode_state(true, false);
    recorder.key_sink_advice(E_INVALIDARG);
    recorder.inherited_conversion(S_FALSE, -1);
    recorder.mode_state(true, true);
    recorder.activation_end(S_OK);
    recorder.callback(CallbackDisposition::Gate);
    recorder.callback(CallbackDisposition::English);
    recorder.callback(CallbackDisposition::Unhandled);
    recorder.edit_requested();
    recorder.edit_failed(S_OK, E_FAIL);
    recorder.edit_failed(E_OUTOFMEMORY, kUnobservedHresult);
    recorder.edit_applied();

    auto summary = recorder.snapshot();
    CHECK(summary.activation_entry_point == 2);
    CHECK(summary.activation_argument_flags == 0x10);
    CHECK(summary.activation_end_hresult == S_OK);
    CHECK(summary.key_sink_advice_hresult == E_INVALIDARG);
    CHECK(summary.inherited_open_hresult == S_OK);
    CHECK(summary.inherited_open_value == 1);
    CHECK(summary.inherited_conversion_hresult == S_FALSE);
    CHECK(summary.inherited_conversion_value == -1);
    CHECK(summary.mode_english_initial == 0);
    CHECK(summary.mode_english_current == 1);
    CHECK(summary.mode_fullwidth_initial == 0);
    CHECK(summary.mode_fullwidth_current == 1);
    CHECK(summary.mode_english_transition_total == 1);
    CHECK(summary.mode_fullwidth_transition_total == 1);
    CHECK(summary.callback_total == 3);
    CHECK(summary.gate_total == 1);
    CHECK(summary.english_total == 1);
    CHECK(summary.unhandled_total == 1);
    CHECK(summary.edit_requested_total == 1);
    CHECK(summary.edit_applied_total == 1);
    CHECK(summary.edit_failure_total == 2);
    CHECK(summary.first_edit_outer_hresult == S_OK);
    CHECK(summary.first_edit_inner_hresult == E_FAIL);
    CHECK(summary.activation_begin_order != 0);
    CHECK(summary.inherited_open_order > summary.activation_begin_order);
    CHECK(summary.mode_english_transition_order > summary.inherited_open_order);
    CHECK(summary.key_sink_advice_order > summary.mode_english_transition_order);
    CHECK(summary.inherited_conversion_order > summary.key_sink_advice_order);
    CHECK(summary.mode_fullwidth_transition_order > summary.inherited_conversion_order);
    CHECK(summary.activation_end_order > summary.mode_fullwidth_transition_order);
    CHECK(summary.callback_order > summary.activation_end_order);
    CHECK(summary.gate_order > summary.callback_order);
    CHECK(summary.english_order > summary.gate_order);
    CHECK(summary.unhandled_order > summary.english_order);
    CHECK(summary.edit_requested_order > summary.unhandled_order);
    CHECK(summary.edit_failure_order > summary.edit_requested_order);
    CHECK(summary.edit_applied_order > summary.edit_failure_order);

    CHECK(recorder.publish());
    CHECK(sink.writes == 1);
    CHECK(sink.captured.callback_total == 3);
    sink.fail = true;
    CHECK(!recorder.publish());
    CHECK(sink.writes == 1);
    CHECK(recorder.snapshot().callback_total == 3);

    std::uint32_t bounded = std::numeric_limits<std::uint32_t>::max() - 1;
    detail::increment_bounded(&bounded);
    CHECK(bounded == std::numeric_limits<std::uint32_t>::max());
    detail::increment_bounded(&bounded);
    CHECK(bounded == std::numeric_limits<std::uint32_t>::max());
    std::uint32_t next_order = std::numeric_limits<std::uint32_t>::max() - 1;
    CHECK(detail::advance_order(&next_order) == std::numeric_limits<std::uint32_t>::max() - 1);
    CHECK(next_order == std::numeric_limits<std::uint32_t>::max());
    CHECK(detail::advance_order(&next_order) == std::numeric_limits<std::uint32_t>::max());

    boshiamy::tsf_activation::ContextGates unknown;
    CHECK(boshiamy::tsf_activation::classify_context(unknown) ==
        boshiamy::tsf_activation::ContextDisposition::Unknown);
    recorder.callback(static_cast<CallbackDisposition>(99));
    CHECK(recorder.snapshot().callback_total == 3);

    recorder.reset();
    summary = recorder.snapshot();
    CHECK(summary.callback_total == 0);
    CHECK(summary.edit_failure_total == 0);
    CHECK(summary.activation_begin_order == 0);
    CHECK(summary.edit_failure_order == 0);
    CHECK(summary.activation_end_hresult == kUnobservedHresult);
    CHECK(summary.first_edit_outer_hresult == kUnobservedHresult);
    CHECK(summary.mode_english_initial == -1);

    std::cout << "Diagnostic summary records bounded scalar status, first failure, order, and reset\n";
#else
    CHECK(!kEnabled);
    SinkState sink;
    Recorder recorder(capture_summary, &sink);
    recorder.activation_begin(2, 0);
    recorder.key_sink_advice(S_OK);
    recorder.mode_state(false, false);
    recorder.callback(CallbackDisposition::Unhandled);
    recorder.edit_requested();
    recorder.edit_applied();
    recorder.activation_end(S_OK);
    CHECK(!recorder.publish());
    CHECK(sink.writes == 0);
    const auto summary = recorder.snapshot();
    CHECK(summary.activation_begin_order == 0);
    CHECK(summary.callback_total == 0);
    CHECK(summary.edit_requested_total == 0);
    std::cout << "Release-disabled activation diagnostics perform zero external writes\n";
#endif
    return 0;
}
