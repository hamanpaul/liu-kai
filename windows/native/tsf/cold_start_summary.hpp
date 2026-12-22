#ifndef LIUKAI_TSF_COLD_START_SUMMARY_HPP
#define LIUKAI_TSF_COLD_START_SUMMARY_HPP
#include "../settings.hpp"
#include "../win32.hpp"
#include "activation_diagnostics.hpp"
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>

/** 冷啟動診斷：LIUKAI_TSF_COLD_START_DIAGNOSTICS 為 0 時 Recorder 的每個方法都是空的。 */
namespace boshiamy::text_service {
namespace cold_start = tsf_activation::cold_start;

// 依 Summary 的宣告順序；名稱與順序屬於檔案格式。
inline constexpr std::string_view kSummaryFields[] = {
    "activationEntryPoint", "activationArgumentFlags", "activationEndHresult", "keySinkAdviceHresult",
    "inheritedOpenHresult", "inheritedOpenValue", "inheritedConversionHresult", "inheritedConversionValue",
    "modeEnglishInitial", "modeEnglishCurrent", "modeFullwidthInitial", "modeFullwidthCurrent",
    "modeEnglishTransitionTotal", "modeFullwidthTransitionTotal", "callbackTotal", "gateTotal", "englishTotal",
    "unhandledTotal", "editRequestedTotal", "editAppliedTotal", "editFailureTotal", "firstEditOuterHresult",
    "firstEditInnerHresult", "activationBeginOrder", "activationEndOrder", "keySinkAdviceOrder",
    "inheritedOpenOrder", "inheritedConversionOrder", "modeEnglishTransitionOrder", "modeFullwidthTransitionOrder",
    "callbackOrder", "gateOrder", "englishOrder", "unhandledOrder", "editRequestedOrder", "editAppliedOrder",
    "editFailureOrder"};

/** 把摘要寫成一行 JSON。 */
inline bool write_cold_start_summary(const cold_start::Summary& summary, void*) noexcept {
    try {
        std::string json = "{\"schema\":\"liukai-tsf-cold-start-summary-v1\"";
        long long values[std::size(kSummaryFields)];
        static_assert(sizeof(values) == sizeof(summary));
        std::memcpy(values, &summary, sizeof(values));
        for (std::size_t at = 0; at < std::size(values); ++at)
            json.append(",\"").append(kSummaryFields[at]).append("\":").append(std::to_string(values[at]));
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
