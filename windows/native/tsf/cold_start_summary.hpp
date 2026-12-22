#ifndef LIUKAI_TSF_COLD_START_SUMMARY_HPP
#define LIUKAI_TSF_COLD_START_SUMMARY_HPP
#include "../settings.hpp"
#include "../win32.hpp"
#include "activation_diagnostics.hpp"
#include <string>

/** 冷啟動診斷：LIUKAI_TSF_COLD_START_DIAGNOSTICS 為 0 時 Recorder 的每個方法都是空的。 */
namespace boshiamy::text_service {
namespace cold_start = tsf_activation::cold_start;

/** 把摘要寫成一行 JSON，欄位順序屬於檔案格式。 */
inline bool write_cold_start_summary(const cold_start::Summary& summary, void*) noexcept {
    const struct {
        const char* name;
        long long value;
    } fields[] = {
        {"activationEntryPoint", summary.activation_entry_point},
        {"activationArgumentFlags", summary.activation_argument_flags},
        {"activationEndHresult", summary.activation_end_hresult},
        {"keySinkAdviceHresult", summary.key_sink_advice_hresult},
        {"inheritedOpenHresult", summary.inherited_open_hresult},
        {"inheritedOpenValue", summary.inherited_open_value},
        {"inheritedConversionHresult", summary.inherited_conversion_hresult},
        {"inheritedConversionValue", summary.inherited_conversion_value},
        {"modeEnglishInitial", summary.mode_english_initial},
        {"modeEnglishCurrent", summary.mode_english_current},
        {"modeFullwidthInitial", summary.mode_fullwidth_initial},
        {"modeFullwidthCurrent", summary.mode_fullwidth_current},
        {"modeEnglishTransitionTotal", summary.mode_english_transition_total},
        {"modeFullwidthTransitionTotal", summary.mode_fullwidth_transition_total},
        {"callbackTotal", summary.callback_total},
        {"gateTotal", summary.gate_total},
        {"englishTotal", summary.english_total},
        {"unhandledTotal", summary.unhandled_total},
        {"editRequestedTotal", summary.edit_requested_total},
        {"editAppliedTotal", summary.edit_applied_total},
        {"editFailureTotal", summary.edit_failure_total},
        {"firstEditOuterHresult", summary.first_edit_outer_hresult},
        {"firstEditInnerHresult", summary.first_edit_inner_hresult},
        {"activationBeginOrder", summary.activation_begin_order},
        {"activationEndOrder", summary.activation_end_order},
        {"keySinkAdviceOrder", summary.key_sink_advice_order},
        {"inheritedOpenOrder", summary.inherited_open_order},
        {"inheritedConversionOrder", summary.inherited_conversion_order},
        {"modeEnglishTransitionOrder", summary.mode_english_transition_order},
        {"modeFullwidthTransitionOrder", summary.mode_fullwidth_transition_order},
        {"callbackOrder", summary.callback_order},
        {"gateOrder", summary.gate_order},
        {"englishOrder", summary.english_order},
        {"unhandledOrder", summary.unhandled_order},
        {"editRequestedOrder", summary.edit_requested_order},
        {"editAppliedOrder", summary.edit_applied_order},
        {"editFailureOrder", summary.edit_failure_order},
    };
    try {
        std::string json = "{\"schema\":\"liukai-tsf-cold-start-summary-v1\"";
        for (const auto& field : fields) json += ",\"" + std::string(field.name) + "\":" + std::to_string(field.value);
        const auto directory = settings_file_path().parent_path();
        CreateDirectoryW(directory.c_str(), nullptr);
        const auto name = L"\\" + std::wstring(cold_start::kSummaryFileStem) + L"-";
        const auto path = directory.native() + name + std::to_wstring(GetCurrentProcessId()) + L".json";
        const auto file = win32::open_file(path, GENERIC_WRITE, FILE_SHARE_READ, CREATE_ALWAYS);
        return file && win32::write_all(file.get(), json + "}\n") == ERROR_SUCCESS;
    } catch (...) {
        return false;
    }
}

inline cold_start::Recorder cold_recorder(write_cold_start_summary);

} // namespace boshiamy::text_service
#endif
