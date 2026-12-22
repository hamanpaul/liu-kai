#ifndef LIUKAI_REGISTRATION_DIAGNOSTICS_HPP
#define LIUKAI_REGISTRATION_DIAGNOSTICS_HPP
#include <windows.h>
#include <string>
#include <vector>

namespace boshiamy {

/** 依序記下每次 TSF／COM 呼叫的結果，供 register 工具輸出成 JSON。 */
class RegistrationDiagnostics {
    struct Event {
        std::string stage;
        HRESULT status;
    };
    std::vector<Event> events_;
    std::string failure_stage_;
public:
    HRESULT record(const std::string& stage, HRESULT status) {
        events_.push_back({stage, status});
        if (FAILED(status) && failure_stage_.empty()) failure_stage_ = stage;
        return status;
    }
    const std::vector<Event>& events() const { return events_; }
    const std::string& failure_stage() const { return failure_stage_; }
};

} // namespace boshiamy
#endif
