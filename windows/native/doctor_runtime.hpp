#ifndef BOSHIAMY_WINDOWS_DOCTOR_RUNTIME_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_RUNTIME_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>

#include "doctor_store.hpp"
#include "analysis_host.hpp"
#include "tsf/doctor_transport.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace boshiamy::doctor {

class DoctorRuntimeHolder;

struct ProcessFacts {
    bool exited = false;
    bool cpu_ok = false;
    bool priv_ok = false;
    bool ws_ok = false;
    std::uint64_t cpu_100ns = 0;
    std::uint64_t priv = 0;
    std::uint64_t ws = 0;
};

struct DoctorRuntimeOpenResult {
    std::unique_ptr<DoctorRuntimeHolder> holder;
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;
    bool recovered_abandoned = false;

    bool ok() const noexcept {
        return holder != nullptr && failure == DoctorStoreFailure::None;
    }
};

namespace doctor_runtime_detail {

inline constexpr std::uint32_t kFocusFlag = 1U << 0;
inline constexpr std::uint32_t kEngineFlag = 1U << 1;
inline constexpr std::uint32_t kEnglishFlag = 1U << 2;
inline constexpr std::uint32_t kComposingFlag = 1U << 3;
inline constexpr std::uint32_t kHandledFlag = 1U << 4;
inline constexpr std::uint32_t kKnownFlags =
    kFocusFlag | kEngineFlag | kEnglishFlag | kComposingFlag | kHandledFlag;
inline constexpr std::uint64_t kSigned63Max =
    static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
inline constexpr std::int64_t kPerformanceIntervalNs = 250'000'000;

inline ProcessFacts read_process_facts(HANDLE process) noexcept {
    ProcessFacts result;
    result.exited =
        WaitForSingleObject(process, 0) == WAIT_OBJECT_0;

    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(
            process, &created, &exited, &kernel, &user)) {
        ULARGE_INTEGER kernel_time{};
        kernel_time.LowPart = kernel.dwLowDateTime;
        kernel_time.HighPart = kernel.dwHighDateTime;
        ULARGE_INTEGER user_time{};
        user_time.LowPart = user.dwLowDateTime;
        user_time.HighPart = user.dwHighDateTime;
        if (user_time.QuadPart <=
                std::numeric_limits<std::uint64_t>::max() -
                    kernel_time.QuadPart) {
            result.cpu_100ns =
                kernel_time.QuadPart + user_time.QuadPart;
            result.cpu_ok = true;
        }
    }

    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = static_cast<DWORD>(sizeof(counters));
    if (K32GetProcessMemoryInfo(
            process,
            reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&counters),
            counters.cb)) {
        const auto private_bytes =
            static_cast<std::uint64_t>(counters.PrivateUsage);
        const auto working_set_bytes =
            static_cast<std::uint64_t>(counters.WorkingSetSize);
        if (private_bytes <= kSigned63Max) {
            result.priv = private_bytes;
            result.priv_ok = true;
        }
        if (working_set_bytes <= kSigned63Max) {
            result.ws = working_set_bytes;
            result.ws_ok = true;
        }
    }
    return result;
}

class DoctorAnalysisClock final
    : public analysis::AnalysisClock {
public:
    explicit DoctorAnalysisClock(
        const DoctorClock& clock)
        : clock_(clock) {}

    std::int64_t wall_utc_ms() const override {
        return clock_.wall_utc_ms();
    }

private:
    const DoctorClock& clock_;
};

inline DoctorStoreActionResult action_result(
    DoctorStoreFailure failure,
    std::int32_t platform_result_code = 0) {
    return DoctorStoreActionResult{failure, platform_result_code};
}

inline DoctorStoreFailure failure_from_hresult(HRESULT result) noexcept {
    const auto raw = static_cast<LONG>(result);
    if (result == E_ACCESSDENIED ||
        raw == static_cast<LONG>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)) ||
        raw == static_cast<LONG>(
            HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION)) ||
        raw == static_cast<LONG>(
            HRESULT_FROM_WIN32(ERROR_LOCK_VIOLATION)) ||
        raw == static_cast<LONG>(
            HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))) {
        return DoctorStoreFailure::PermissionDenied;
    }
    return DoctorStoreFailure::IoError;
}

inline DoctorStoreActionResult action_result(HRESULT result) {
    return action_result(
        failure_from_hresult(result), static_cast<std::int32_t>(result));
}

inline bool last_dacl_matches(
    HANDLE object,
    PSECURITY_DESCRIPTOR expected) {
    if (!object || !expected) return false;

    DWORD needed = 0;
    const SECURITY_INFORMATION requested =
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION;
    if (!GetKernelObjectSecurity(object, requested, nullptr, 0, &needed)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0)
            return false;
    }
    std::vector<unsigned char> bytes(needed);
    if (!GetKernelObjectSecurity(
            object, requested, bytes.data(), needed, &needed))
        return false;

    PSECURITY_DESCRIPTOR actual =
        reinterpret_cast<PSECURITY_DESCRIPTOR>(bytes.data());
    PSID expected_owner = nullptr;
    PSID actual_owner = nullptr;
    BOOL owner_defaulted = FALSE;
    HANDLE token = nullptr;
    std::vector<unsigned char> own_sid;
    const bool token_read =
        OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token);
    const HRESULT owner_result = token_read
        ? detail::token_sid_copy(token, &own_sid)
        : detail::hresult_from_last_error();
    if (token) CloseHandle(token);
    if (FAILED(owner_result) ||
        !GetSecurityDescriptorOwner(
            actual, &actual_owner, &owner_defaulted) ||
        !actual_owner ||
        !GetSecurityDescriptorOwner(
            expected, &expected_owner, &owner_defaulted) ||
        (expected_owner &&
            !EqualSid(actual_owner, expected_owner)) ||
        !EqualSid(actual_owner, own_sid.data()))
        return false;

    PACL expected_dacl = nullptr;
    PACL actual_dacl = nullptr;
    BOOL expected_present = FALSE;
    BOOL actual_present = FALSE;
    BOOL defaulted = FALSE;
    if (!GetSecurityDescriptorDacl(
            expected, &expected_present, &expected_dacl, &defaulted) ||
        !GetSecurityDescriptorDacl(
            actual, &actual_present, &actual_dacl, &defaulted) ||
        !expected_present || !actual_present ||
        !expected_dacl || !actual_dacl ||
        expected_dacl->AclSize != actual_dacl->AclSize ||
        std::memcmp(
            expected_dacl,
            actual_dacl,
            expected_dacl->AclSize) != 0)
        return false;

    SECURITY_DESCRIPTOR_CONTROL expected_control = 0;
    SECURITY_DESCRIPTOR_CONTROL actual_control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(
            expected, &expected_control, &revision) ||
        !GetSecurityDescriptorControl(
            actual, &actual_control, &revision))
        return false;
    if ((expected_control & SE_DACL_PROTECTED) != (actual_control & SE_DACL_PROTECTED))
        return false;
    PACL labels = nullptr;
    BOOL labels_present = FALSE;
    if (!GetSecurityDescriptorSacl(actual, &labels_present, &labels, &defaulted)) return false;
    // Windows treats an unlabeled object as medium integrity. Explicit low
    // labels must be rejected even when the owner and protected DACL match.
    bool seen_label = false;
    if (labels_present && labels) for (DWORD index = 0; index < labels->AceCount; ++index) {
        void* raw = nullptr;
        if (!GetAce(labels, index, &raw)) return false;
        const auto* header = static_cast<ACE_HEADER*>(raw);
        if (header->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE) continue;
        if (seen_label || header->AceSize < sizeof(SYSTEM_MANDATORY_LABEL_ACE)) return false;
        seen_label = true;
        const auto* label = static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(raw);
        PSID sid = const_cast<DWORD*>(&label->SidStart);
        const SID_IDENTIFIER_AUTHORITY authority = SECURITY_MANDATORY_LABEL_AUTHORITY;
        if (!IsValidSid(sid) || *GetSidSubAuthorityCount(sid) != 1 ||
            std::memcmp(GetSidIdentifierAuthority(sid), &authority, sizeof(authority)) != 0 ||
            *GetSidSubAuthority(sid, 0) < SECURITY_MANDATORY_MEDIUM_RID ||
            !(label->Mask & SYSTEM_MANDATORY_LABEL_NO_WRITE_UP)) return false;
    }
    return true;
}

inline std::int64_t positive_id(std::uint64_t value) noexcept {
    const auto positive = value & kSigned63Max;
    return positive == 0 ? 0 : static_cast<std::int64_t>(positive);
}

inline bool signed_id(std::uint64_t value, std::int64_t *output) noexcept {
    if (!output || value > kSigned63Max) return false;
    *output = static_cast<std::int64_t>(value);
    return true;
}

inline bool lifecycle_event(Event event) noexcept {
    switch (event) {
    case Event::Created:
    case Event::ActivateBegin:
    case Event::ActivateEnd:
    case Event::Focus:
    case Event::Deactivate:
        return true;
    default:
        return false;
    }
}

inline DoctorCallbackSource callback_source(const EventRecord &record) noexcept {
    const auto event = static_cast<Event>(record.event_code);
    if (lifecycle_event(event)) return DoctorCallbackSource::None;
    if (record.callback_source >=
            static_cast<std::uint32_t>(DoctorCallbackSource::Dispatch) &&
        record.callback_source <=
            static_cast<std::uint32_t>(DoctorCallbackSource::KeyAction))
        return static_cast<DoctorCallbackSource>(record.callback_source);
    switch (event) {
    case Event::KeySinkAdvice:
    case Event::ExtendedInterfaceQuery:
    case Event::CandidatePublish:
        return DoctorCallbackSource::Dispatch;
    case Event::TestDown:
    case Event::KeyDown:
    case Event::ShiftTestUp:
    case Event::ShiftUp:
    case Event::EngineAction:
        return DoctorCallbackSource::KeyAction;
    case Event::EditRequest:
    case Event::EditApplied:
    case Event::CandidateUpdate:
        return DoctorCallbackSource::SlotForward;
    case Event::SettingsReload:
    case Event::DictionaryLoad:
        return DoctorCallbackSource::None;
    default:
        return DoctorCallbackSource::None;
    }
}

inline DoctorEventPhase phase(const EventRecord &record) noexcept {
    if (lifecycle_event(static_cast<Event>(record.event_code)))
        return DoctorEventPhase::Lifecycle;
    switch (static_cast<Event>(record.event_code)) {
    case Event::KeySinkAdvice:
    case Event::SettingsReload:
        return DoctorEventPhase::Lifecycle;
    case Event::DictionaryLoad:
        return DoctorEventPhase::Health;
    case Event::TestDown:
    case Event::KeyDown:
    case Event::EditRequest:
    case Event::EngineAction:
        return DoctorEventPhase::Composition;
    case Event::EditApplied:
        return (record.flags & kComposingFlag) != 0
            ? DoctorEventPhase::Composition
            : DoctorEventPhase::Commit;
    case Event::ExtendedInterfaceQuery:
    case Event::CandidateUpdate:
    case Event::CandidatePublish:
        return DoctorEventPhase::Candidate;
    case Event::ShiftTestUp:
    case Event::ShiftUp:
        return (record.flags & kComposingFlag) != 0
            ? DoctorEventPhase::Composition
            : DoctorEventPhase::Candidate;
    default:
        return DoctorEventPhase::None;
    }
}

inline DoctorResultCode fixed_result(std::int32_t platform_result) noexcept {
    const HRESULT result = static_cast<HRESULT>(platform_result);
    if (SUCCEEDED(result)) return DoctorResultCode::Ok;
    if (result == E_ABORT ||
        result == E_ACCESSDENIED ||
        result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return DoctorResultCode::Rejected;
    if (result == E_PENDING ||
        result == E_NOTIMPL ||
        result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED))
        return DoctorResultCode::Unavailable;
    return DoctorResultCode::Failed;
}

inline std::int32_t timezone_offset_minutes() noexcept {
    TIME_ZONE_INFORMATION zone{};
    const DWORD state = GetTimeZoneInformation(&zone);
    LONG bias = zone.Bias;
    if (state == TIME_ZONE_ID_STANDARD)
        bias += zone.StandardBias;
    else if (state == TIME_ZONE_ID_DAYLIGHT)
        bias += zone.DaylightBias;
    const LONG offset = -bias;
    if (offset < -12 * 60) return -12 * 60;
    if (offset > 14 * 60) return 14 * 60;
    return static_cast<std::int32_t>(offset);
}

} // namespace doctor_runtime_detail

class DoctorRuntimeOwnership {
public:
    DoctorRuntimeOwnership() = default;
    DoctorRuntimeOwnership(const DoctorRuntimeOwnership &) = delete;
    DoctorRuntimeOwnership &operator=(
        const DoctorRuntimeOwnership &) = delete;

    DoctorRuntimeOwnership(DoctorRuntimeOwnership &&other) noexcept
        : mutex_(other.mutex_),
          owned_(other.owned_),
          recovered_abandoned_(other.recovered_abandoned_),
          owner_thread_id_(other.owner_thread_id_),
          result_(other.result_) {
        other.mutex_ = nullptr;
        other.owned_ = false;
        other.recovered_abandoned_ = false;
        other.owner_thread_id_ = 0;
        other.result_ = static_cast<HRESULT>(E_UNEXPECTED);
    }

    ~DoctorRuntimeOwnership() {
        if (owned_ && mutex_ &&
            owner_thread_id_ == GetCurrentThreadId())
            ReleaseMutex(mutex_);
        if (mutex_) CloseHandle(mutex_);
    }

    static std::wstring mutex_name(const std::wstring &user_sid) {
        return detail::mutex_name(user_sid);
    }

    static std::wstring mutex_name(
        const std::wstring &user_sid,
        const std::wstring &scope) {
        const auto base = mutex_name(user_sid);
        return base.empty() || scope.empty()
            ? base
            : base + L"-" + scope;
    }

    bool try_acquire(
        const std::wstring &scope = std::wstring()) {
        auto security = UserSecurity::create_mutex();
        if (FAILED(security.result)) {
            result_ = security.result;
            return false;
        }

        std::wstring user_sid;
        if (!detail::own_user_sid(&user_sid)) {
            result_ = static_cast<HRESULT>(E_ACCESSDENIED);
            return false;
        }
        const auto name = mutex_name(
            user_sid, scope);
        if (name.empty()) {
            result_ = static_cast<HRESULT>(E_OUTOFMEMORY);
            return false;
        }

        mutex_ = CreateMutexW(
            &security.attributes, FALSE, name.c_str());
        if (!mutex_) {
            result_ = detail::hresult_from_last_error();
            return false;
        }
        if (!doctor_runtime_detail::last_dacl_matches(
                mutex_, security.descriptor)) {
            result_ = static_cast<HRESULT>(E_ACCESSDENIED);
            CloseHandle(mutex_);
            mutex_ = nullptr;
            return false;
        }

        const DWORD wait = WaitForSingleObject(mutex_, 0);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
            owned_ = true;
            recovered_abandoned_ = wait == WAIT_ABANDONED;
            owner_thread_id_ = GetCurrentThreadId();
            result_ = S_OK;
            return true;
        }
        if (wait == WAIT_TIMEOUT) {
            result_ = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        } else {
            result_ = detail::hresult_from_last_error();
        }
        CloseHandle(mutex_);
        mutex_ = nullptr;
        return false;
    }

    bool recovered_abandoned() const noexcept {
        return recovered_abandoned_;
    }

    HRESULT result() const noexcept { return result_; }

private:
    HANDLE mutex_ = nullptr;
    bool owned_ = false;
    bool recovered_abandoned_ = false;
    DWORD owner_thread_id_ = 0;
    HRESULT result_ = static_cast<HRESULT>(E_UNEXPECTED);
};

class DoctorRuntimeHolder {
public:
    static constexpr std::size_t kMaximumAttachments = 64;
    DoctorRuntimeHolder(const DoctorRuntimeHolder &) = delete;
    DoctorRuntimeHolder &operator=(
        const DoctorRuntimeHolder &) = delete;
    DoctorRuntimeHolder(DoctorRuntimeHolder &&) = delete;
    DoctorRuntimeHolder &operator=(DoctorRuntimeHolder &&) = delete;

    ~DoctorRuntimeHolder() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        stop_queues_locked();
    }

    static DoctorRuntimeOpenResult open(
        const std::filesystem::path &root,
        const DoctorBuildMetadata &build,
        const DoctorClock &clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(),
        DoctorIoFaults *io_faults = nullptr,
        std::size_t maximum_attachments = kMaximumAttachments,
        ProcessFacts (*read_facts)(HANDLE) =
            doctor_runtime_detail::read_process_facts) {
        return open_with_analysis(
            root,
            {},
            build,
            clock,
            limits,
            io_faults,
            maximum_attachments,
            std::wstring(),
            read_facts);
    }

    static DoctorRuntimeOpenResult open_with_analysis(
        const std::filesystem::path &root,
        const std::filesystem::path &analysis_root,
        const DoctorBuildMetadata &build,
        const DoctorClock &clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(),
        DoctorIoFaults *io_faults = nullptr,
        std::size_t maximum_attachments = kMaximumAttachments,
        std::wstring writer_scope = std::wstring(),
        ProcessFacts (*read_facts)(HANDLE) =
            doctor_runtime_detail::read_process_facts) {
        if (maximum_attachments == 0 || maximum_attachments > kMaximumAttachments)
            return {nullptr, DoctorStoreFailure::InvalidSchema,
                static_cast<std::int32_t>(E_INVALIDARG), false};
        DoctorRuntimeOwnership ownership;
        try {
            if (!ownership.try_acquire(
                    writer_scope)) {
                return DoctorRuntimeOpenResult{
                    nullptr,
                    doctor_runtime_detail::failure_from_hresult(
                        ownership.result()),
                    static_cast<std::int32_t>(ownership.result()),
                    false,
                };
            }
            auto store = DoctorStore::open(
                root, build, clock, limits, io_faults);
            if (!store) {
                return DoctorRuntimeOpenResult{
                    nullptr,
                    DoctorStoreFailure::IoError,
                    static_cast<std::int32_t>(E_UNEXPECTED),
                    ownership.recovered_abandoned(),
                };
            }
            const bool recovered = ownership.recovered_abandoned();
            return DoctorRuntimeOpenResult{
                std::unique_ptr<DoctorRuntimeHolder>(
                    new DoctorRuntimeHolder(
                        std::move(ownership),
                        std::move(store),
                        analysis_root,
                        clock,
                        maximum_attachments,
                        read_facts)),
                DoctorStoreFailure::None,
                0,
                recovered,
            };
        } catch (const std::bad_alloc &) {
            return DoctorRuntimeOpenResult{
                nullptr,
                DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(E_OUTOFMEMORY),
                ownership.recovered_abandoned(),
            };
        }
    }

    DoctorStoreState status() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        return status_locked();
    }

    analysis::AnalysisControllerStatus analysis_status() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        return analysis_status_locked();
    }

    analysis::AnalysisControllerReply analysis_execute(
        const analysis::AnalysisControllerRequest &request) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        if (!analysis_) {
            analysis::AnalysisControllerReply reply;
            reply.failure =
                analysis::AnalysisStoreFailure::IoError;
            reply.platform_result_code =
                static_cast<std::int32_t>(E_UNEXPECTED);
            reply.outcome =
                analysis::AnalysisControlOutcome::Failure;
            reply.status = analysis_status_locked();
            return reply;
        }
        return analysis_->execute(request);
    }

    bool analysis_attach(
        DWORD process_id,
        std::uint64_t process_creation) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        return analysis_ &&
            analysis_->attach(
                process_id, process_creation);
    }

    analysis::AnalysisStoreActionResult analysis_drain() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        return analysis_
            ? analysis_->drain(GetTickCount64())
            : analysis::AnalysisStoreActionResult{};
    }

    bool any_enabled() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        return status_locked().enabled ||
            analysis_status_locked().enabled;
    }

    DoctorStoreActionResult enable() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const bool was_collecting = status_locked().collecting;
        const auto persisted = store_->enable();
        if (!persisted.ok()) {
            fail_closed_locked(persisted);
            return persisted;
        }
        runtime_failure_ = DoctorStoreFailure::None;
        runtime_platform_result_ = 0;
        const auto activation_ns = clock_.monotonic_ns();
        last_health_ns_ = activation_ns;
        const auto activated = activate_queues_locked();
        if (activated.ok() && !was_collecting &&
            status_locked().collecting)
            cold_load_epoch_start_ns_ =
                activation_ns < 0 ? -1 : activation_ns;
        return activated;
    }

    DoctorStoreActionResult disable() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        auto stopped = stop_queues_locked();
        const auto persisted = store_->disable();
        if (!persisted.ok()) {
            remember_failure_locked(persisted);
            return persisted;
        }
        if (!stopped.ok()) {
            remember_failure_locked(stopped);
            return stopped;
        }
        runtime_failure_ = DoctorStoreFailure::None;
        runtime_platform_result_ = 0;
        return {};
    }

    DoctorStoreResult<DoctorExportSnapshot> prepare(
        std::int64_t selected_time_ms,
        std::int64_t before_ms,
        std::int64_t after_ms) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto drained = drain_locked();
        if (!drained.ok()) {
            return DoctorStoreResult<DoctorExportSnapshot>{
                {}, drained.failure, drained.platform_result_code};
        }
        const auto mark = store_->mark_issue(
            selected_time_ms, DoctorExportWindow{before_ms, after_ms});
        if (!mark.ok()) {
            observe_store_failure_locked();
            return DoctorStoreResult<DoctorExportSnapshot>{
                {}, mark.failure, mark.platform_result_code};
        }
        const auto snapshot = store_->prepare_export(mark.value);
        if (!snapshot.ok()) observe_store_failure_locked();
        return snapshot;
    }

    DoctorStoreResult<DoctorIssueMark> mark(
        std::int64_t selected_time_ms,
        std::int64_t before_ms,
        std::int64_t after_ms) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto mark = store_->mark_issue(
            selected_time_ms, DoctorExportWindow{before_ms, after_ms});
        if (!mark.ok()) observe_store_failure_locked();
        return mark;
    }

    DoctorStoreResult<DoctorExportSnapshot> prepare(
        const DoctorIssueMark &mark) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto drained = drain_locked();
        if (!drained.ok()) {
            return DoctorStoreResult<DoctorExportSnapshot>{
                {}, drained.failure, drained.platform_result_code};
        }
        const auto snapshot = store_->prepare_export(mark);
        if (!snapshot.ok()) observe_store_failure_locked();
        return snapshot;
    }

    DoctorStoreResult<DoctorExportPreview> preview(
        const DoctorExportSnapshot &snapshot) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto result = store_->preview_export(snapshot);
        if (!result.ok()) observe_store_failure_locked();
        return result;
    }

    DoctorStoreActionResult save(
        const DoctorExportSnapshot &snapshot,
        const std::filesystem::path &destination) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        if (snapshot.epoch != store_->status().epoch)
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::EpochMismatch);
        const auto result = store_->save_export(snapshot, destination);
        if (!result.ok()) observe_store_failure_locked();
        return result;
    }

    DoctorStoreActionResult cancel(
        const DoctorExportSnapshot &snapshot) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto result = store_->cancel_export(snapshot);
        if (!result.ok()) observe_store_failure_locked();
        return result;
    }

    DoctorStoreActionResult recover_pending_export() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto result = store_->cancel_active_export();
        if (!result.ok()) observe_store_failure_locked();
        return result;
    }

    DoctorStoreActionResult clear() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto stopped = stop_queues_locked();
        if (!stopped.ok()) {
            remember_failure_locked(stopped);
            return stopped;
        }
        const auto cleared = store_->clear();
        if (!cleared.ok()) {
            remember_failure_locked(cleared);
            return cleared;
        }
        runtime_failure_ = DoctorStoreFailure::None;
        runtime_platform_result_ = 0;
        const auto activation_ns = clock_.monotonic_ns();
        const auto activated = activate_queues_locked();
        if (activated.ok() && status_locked().collecting)
            cold_load_epoch_start_ns_ =
                activation_ns < 0 ? -1 : activation_ns;
        return activated;
    }

    DoctorStoreActionResult attach(
        DWORD process_id,
        std::uint64_t process_creation) {
        std::lock_guard<std::mutex> lock(command_mutex_);
        if (process_id == 0 || process_creation == 0)
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::InvalidSchema,
                static_cast<std::int32_t>(E_INVALIDARG));

        const auto reaped = reap_finished_attachments_locked();
        if (!reaped.ok()) return reaped;
        for (const auto &attachment : attachments_)
            if (attachment.process_id == process_id &&
                attachment.process_creation == process_creation) return {};

        DWORD session_id = 0;
        if (!ProcessIdToSessionId(process_id, &session_id))
            return doctor_runtime_detail::action_result(
                detail::hresult_from_last_error());
        if (session_id == 0)
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::InvalidSchema,
                static_cast<std::int32_t>(E_INVALIDARG));

        std::unique_ptr<void, CloseProcessHandle> process(OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION |
                SYNCHRONIZE,
            FALSE,
            process_id));
        if (!process) return doctor_runtime_detail::action_result(detail::hresult_from_last_error());
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user))
            return doctor_runtime_detail::action_result(detail::hresult_from_last_error());
        ULARGE_INTEGER stamp{};
        stamp.LowPart = created.dwLowDateTime;
        stamp.HighPart = created.dwHighDateTime;
        if (stamp.QuadPart != process_creation ||
            WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            return doctor_runtime_detail::action_result(DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_INVALID_STATE)));

        auto view = std::make_unique<ProcessCollectorView>(
            process_id, process_creation);
        if (!view->open())
            return doctor_runtime_detail::action_result(view->last_hr());
        if (attachments_.size() >= maximum_attachments_) {
            producer_limit_reached_ = true;
            return doctor_runtime_detail::action_result(DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_TOO_MANY_OPEN_FILES)));
        }
        const auto state = store_->status();
        const bool enabled = state.enabled &&
            !state.pending_clear &&
            state.failure == DoctorStoreFailure::None &&
            runtime_failure_ == DoctorStoreFailure::None;
        if (!view->initialize(
                static_cast<std::uint64_t>(state.epoch), enabled))
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(E_UNEXPECTED));

        const auto snapshot = view->snapshot();
        std::int64_t producer_id = 0;
        if (!snapshot.valid ||
            snapshot.process_id != process_id ||
            snapshot.process_creation != process_creation ||
            !doctor_runtime_detail::signed_id(
                snapshot.producer_id, &producer_id) ||
            producer_id <= 0 ||
            snapshot.epoch != static_cast<std::uint64_t>(state.epoch)) {
            view->disable();
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(E_UNEXPECTED));
        }

        Attachment attachment{
            process_id,
            process_creation,
            session_id,
            std::move(view),
            std::move(process),
            PerfBaseline{},
        };
        if (!enabled) {
            const auto discarded =
                discard_attachment_locked(&attachment);
            if (!discarded.ok()) return discarded;
            attachments_.push_back(std::move(attachment));
            return {};
        }

        const auto persisted =
            store_->read_performance_samples(state.epoch);
        if (!persisted.ok()) {
            attachment.view->disable();
            const auto failure =
                doctor_runtime_detail::action_result(
                    persisted.failure,
                    persisted.platform_result_code);
            fail_closed_locked(failure);
            return failure;
        }
        const auto initialized =
            initialize_perf_baseline_locked(
                &attachment, state, persisted.value,
                clock_.monotonic_ns());
        if (!initialized.ok()) {
            attachment.view->disable();
            fail_closed_locked(initialized);
            return initialized;
        }
        attachments_.push_back(std::move(attachment));
        return {};
    }

    DoctorStoreActionResult drain() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto result = drain_locked();
        const auto reaped =
            reap_finished_attachments_locked(true);
        if (!result.ok()) return result;
        return reaped;
    }

    DoctorStoreActionResult sample_resources() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto state = status_locked();
        if (!state.collecting) {
            invalidate_performance_baselines_locked();
            return {};
        }
        const auto now = clock_.monotonic_ns();
        if (now < 0) {
            const auto failure =
                doctor_runtime_detail::action_result(
                    DoctorStoreFailure::InvalidSchema,
                    static_cast<std::int32_t>(E_BOUNDS));
            fail_closed_locked(failure);
            return failure;
        }

        for (auto &attachment : attachments_) {
            const auto &baseline = attachment.perf;
            if (baseline.epoch != state.epoch ||
                baseline.monotonic_end_ns < 0 ||
                now < baseline.monotonic_end_ns ||
                now - baseline.monotonic_end_ns <
                    doctor_runtime_detail::kPerformanceIntervalNs)
                continue;
            const auto sampled =
                sample_attachment_resources_locked(
                    attachment, state, now);
            if (!sampled.ok()) {
                fail_closed_locked(sampled);
                return sampled;
            }
        }
        return {};
    }

    std::size_t attachment_count() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        return attachments_.size();
    }

    DoctorStoreActionResult heartbeat() {
        std::lock_guard<std::mutex> lock(command_mutex_);
        const auto state = status_locked();
        const auto now = clock_.monotonic_ns();
        if (!state.collecting || now < last_health_ns_ ||
            now - last_health_ns_ < 10'000'000'000LL ||
            health_sequence_ == std::numeric_limits<std::int64_t>::max()) return {};
        last_health_ns_ = now;
        DoctorEventRecord event{};
        event.producer_id = health_producer_id_;
        event.session_id = health_session_id_;
        event.epoch = state.epoch;
        event.sequence = ++health_sequence_;
        event.monotonic_ns = now;
        event.wall_utc_ms = clock_.wall_utc_ms();
        event.timezone_offset_minutes = doctor_runtime_detail::timezone_offset_minutes();
        event.event_code = DoctorEventCode::Health;
        event.callback_source = DoctorCallbackSource::None;
        event.scope = DoctorInputScope::Unknown;
        event.mode = DoctorEventMode::None;
        event.phase = DoctorEventPhase::Health;
        event.handled = true;
        const auto appended = store_->append(event);
        if (!appended.ok()) fail_closed_locked(appended);
        return appended;
    }

private:
    struct CloseProcessHandle {
        void operator()(void *handle) const noexcept { if (handle) CloseHandle(handle); }
    };
    struct PerfBaseline {
        bool cpu_valid = false;
        std::uint64_t cpu_100ns = 0;
        std::int64_t monotonic_end_ns = -1;
        std::int64_t epoch = -1;
        std::int64_t next_sequence = 1;
    };
    struct Attachment {
        DWORD process_id = 0;
        std::uint64_t process_creation = 0;
        DWORD session_id = 0;
        std::unique_ptr<ProcessCollectorView> view;
        std::unique_ptr<void, CloseProcessHandle> process;
        PerfBaseline perf{};
    };

    DoctorStoreActionResult reap_finished_attachments_locked(
        bool drained = false) {
        const auto state = status_locked();
        for (auto current = attachments_.begin();
                current != attachments_.end();) {
            const bool exited =
                current->process &&
                WaitForSingleObject(
                    current->process.get(), 0) ==
                    WAIT_OBJECT_0;
            const auto snapshot =
                current->view ? current->view->snapshot()
                    : QueueSnapshot{};
            const bool ready =
                exited && current->view &&
                (drained ||
                    (snapshot.valid && snapshot.queued == 0));
            if (!ready) {
                ++current;
                continue;
            }
            if (state.collecting) {
                const auto persisted =
                    append_exited_tail_locked(
                        *current, state);
                if (!persisted.ok()) {
                    fail_closed_locked(persisted);
                    if (attachments_.size() <
                            maximum_attachments_)
                        producer_limit_reached_ = false;
                    return persisted;
                }
            }
            current = attachments_.erase(current);
        }
        if (attachments_.size() < maximum_attachments_) producer_limit_reached_ = false;
        return {};
    }

    DoctorRuntimeHolder(
        DoctorRuntimeOwnership ownership,
        std::unique_ptr<DoctorStore> store,
        const std::filesystem::path &analysis_root,
        const DoctorClock &clock,
        std::size_t maximum_attachments,
        ProcessFacts (*read_facts)(HANDLE))
        : ownership_(std::move(ownership)),
          store_(std::move(store)),
          clock_(clock), maximum_attachments_(maximum_attachments),
          last_health_ns_(clock.monotonic_ns()),
          health_producer_id_(static_cast<std::int64_t>(detail::random_producer_id(
              static_cast<std::uint64_t>(clock.monotonic_ns()), GetCurrentProcessId()))),
          analysis_clock_(clock),
          read_facts_(
              read_facts
                  ? read_facts
                  : doctor_runtime_detail::
                      read_process_facts) {
        if (!analysis_root.empty()) {
            analysis_ =
                analysis::AnalysisController::open(
                    analysis_root, analysis_clock_);
        }
        if (store_->status().collecting) {
            const auto now = clock_.monotonic_ns();
            cold_load_epoch_start_ns_ = now < 0 ? -1 : now;
        }
        DWORD session = 0;
        if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && session)
            health_session_id_ = session;
    }

    DoctorStoreState status_locked() const {
        auto result = store_->status();
        result.producer_limit_reached = producer_limit_reached_;
        if (runtime_failure_ != DoctorStoreFailure::None) {
            result.failure = runtime_failure_;
            result.platform_result_code = runtime_platform_result_;
            result.collecting = false;
            if (runtime_failure_ == DoctorStoreFailure::EpochCommitFailed) {
                result.has_retained_range = false;
                result.oldest_retained_ms = result.newest_retained_ms = 0;
            }
        }
        return result;
    }

    analysis::AnalysisControllerStatus
    analysis_status_locked() const {
        if (analysis_) {
            return analysis_->status();
        }
        analysis::AnalysisControllerStatus result{};
        result.generation = 1;
        result.failure =
            analysis::AnalysisStoreFailure::IoError;
        result.platform_result_code =
            static_cast<std::int32_t>(
                E_UNEXPECTED);
        return result;
    }

    void remember_failure_locked(
        const DoctorStoreActionResult &failure) noexcept {
        if (!failure.ok()) {
            runtime_failure_ = failure.failure;
            runtime_platform_result_ = failure.platform_result_code;
        }
    }

    void fail_closed_locked(
        const DoctorStoreActionResult &failure) {
        remember_failure_locked(failure);
        stop_queues_locked();
    }

    void observe_store_failure_locked() {
        const auto state = store_->status();
        if (state.failure != DoctorStoreFailure::None ||
            state.pending_clear)
            stop_queues_locked();
    }

    DoctorStoreActionResult activate_queues_locked() {
        const auto state = status_locked();
        const bool enabled = state.collecting;
        for (auto &attachment : attachments_) {
            if (!attachment.view ||
                !attachment.view->initialize(
                    static_cast<std::uint64_t>(state.epoch), enabled)) {
                const auto failure =
                    doctor_runtime_detail::action_result(
                        DoctorStoreFailure::IoError,
                        static_cast<std::int32_t>(E_UNEXPECTED));
                fail_closed_locked(failure);
                return failure;
            }
        }
        if (!enabled) {
            invalidate_performance_baselines_locked();
            if (state.enabled &&
                !state.pending_clear &&
                !attachments_.empty()) {
                const auto persisted =
                    store_->read_performance_samples(
                        state.epoch);
                const auto failure =
                    persisted.ok()
                        ? doctor_runtime_detail::action_result(
                            state.failure,
                            state.platform_result_code)
                        : doctor_runtime_detail::action_result(
                            persisted.failure,
                            persisted.platform_result_code);
                if (!failure.ok()) {
                    fail_closed_locked(failure);
                    return failure;
                }
            }
            return {};
        }

        bool needs_initialization = false;
        for (const auto &attachment : attachments_)
            if (attachment.perf.epoch != state.epoch ||
                attachment.perf.monotonic_end_ns < 0) {
                needs_initialization = true;
                break;
            }
        if (!needs_initialization) return {};

        const auto persisted =
            store_->read_performance_samples(state.epoch);
        if (!persisted.ok()) {
            const auto failure =
                doctor_runtime_detail::action_result(
                    persisted.failure,
                    persisted.platform_result_code);
            fail_closed_locked(failure);
            return failure;
        }
        const auto now = clock_.monotonic_ns();
        for (auto &attachment : attachments_) {
            if (attachment.perf.epoch == state.epoch &&
                attachment.perf.monotonic_end_ns >= 0)
                continue;
            const auto initialized =
                initialize_perf_baseline_locked(
                    &attachment, state, persisted.value, now);
            if (!initialized.ok()) {
                fail_closed_locked(initialized);
                return initialized;
            }
        }
        return {};
    }

    DoctorStoreActionResult discard_attachment_locked(
        Attachment *attachment) const {
        if (!attachment || !attachment->view)
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(E_UNEXPECTED));
        for (std::size_t count = 0;
                count < ProcessCollectorView::Queue::capacity() * 2;
                ++count) {
            EventRecord record{};
            const auto result = attachment->view->read(&record);
            if (result == ReadResult::Empty) return {};
            if (result != ReadResult::Read)
                return doctor_runtime_detail::action_result(
                    DoctorStoreFailure::IoError,
                    static_cast<std::int32_t>(E_UNEXPECTED));
        }
        return doctor_runtime_detail::action_result(
            DoctorStoreFailure::IoError,
            static_cast<std::int32_t>(E_UNEXPECTED));
    }

    DoctorStoreActionResult stop_queues_locked() {
        cold_load_epoch_start_ns_ = -1;
        invalidate_performance_baselines_locked();
        bool gated = true;
        for (auto &attachment : attachments_) {
            if (!attachment.view || !attachment.view->disable())
                gated = false;
        }
        DoctorStoreActionResult discarded{};
        for (auto &attachment : attachments_) {
            const auto result =
                discard_attachment_locked(&attachment);
            if (!result.ok() && discarded.ok()) discarded = result;
        }
        if (!gated) {
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(E_UNEXPECTED));
        }
        return discarded;
    }

    void invalidate_performance_baselines_locked() noexcept {
        for (auto &attachment : attachments_) {
            attachment.perf.cpu_valid = false;
            attachment.perf.cpu_100ns = 0;
            attachment.perf.monotonic_end_ns = -1;
        }
    }

    DoctorStoreActionResult resource_identity_valid_locked(
        const Attachment &attachment,
        const DoctorStoreState &state,
        std::int64_t *producer_id) const {
        if (!attachment.view || !attachment.process ||
            state.epoch < 0 ||
            attachment.session_id == 0 ||
            !producer_id)
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(E_UNEXPECTED));
        const auto snapshot = attachment.view->snapshot();
        if (!snapshot.valid ||
            snapshot.process_id != attachment.process_id ||
            snapshot.process_creation !=
                attachment.process_creation ||
            snapshot.epoch !=
                static_cast<std::uint64_t>(state.epoch) ||
            !doctor_runtime_detail::signed_id(
                snapshot.producer_id, producer_id) ||
            *producer_id <= 0)
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::IoError,
                static_cast<std::int32_t>(E_UNEXPECTED));
        return {};
    }

    DoctorStoreActionResult initialize_perf_baseline_locked(
        Attachment *attachment,
        const DoctorStoreState &state,
        const std::vector<DoctorPerformanceSample> &persisted,
        std::int64_t now) {
        if (!attachment || now < 0)
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::InvalidSchema,
                static_cast<std::int32_t>(E_BOUNDS));
        std::int64_t producer_id = 0;
        const auto identity =
            resource_identity_valid_locked(
                *attachment, state, &producer_id);
        if (!identity.ok()) return identity;

        const bool same_epoch =
            attachment->perf.epoch == state.epoch;
        std::int64_t next_sequence =
            same_epoch ? attachment->perf.next_sequence : 1;
        if (next_sequence <= 0 ||
            next_sequence ==
                std::numeric_limits<std::int64_t>::max())
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::InvalidSchema,
                static_cast<std::int32_t>(E_BOUNDS));
        for (const auto &sample : persisted) {
            if (sample.producer_id != producer_id ||
                sample.session_id !=
                    static_cast<std::int64_t>(
                        attachment->session_id) ||
                sample.epoch != state.epoch)
                continue;
            if (sample.sequence ==
                    std::numeric_limits<std::int64_t>::max())
                return doctor_runtime_detail::action_result(
                    DoctorStoreFailure::InvalidSchema,
                    static_cast<std::int32_t>(E_BOUNDS));
            if (sample.sequence >= next_sequence)
                next_sequence = sample.sequence + 1;
        }
        attachment->perf.cpu_valid = false;
        attachment->perf.cpu_100ns = 0;
        attachment->perf.monotonic_end_ns = now;
        attachment->perf.epoch = state.epoch;
        attachment->perf.next_sequence = next_sequence;
        return {};
    }

    DoctorStoreActionResult sample_attachment_resources_locked(
        Attachment &attachment,
        const DoctorStoreState &state,
        std::int64_t now) {
        std::int64_t producer_id = 0;
        const auto identity =
            resource_identity_valid_locked(
                attachment, state, &producer_id);
        if (!identity.ok()) return identity;

        auto &baseline = attachment.perf;
        if (baseline.epoch != state.epoch ||
            baseline.monotonic_end_ns < 0 ||
            baseline.next_sequence <= 0 ||
            baseline.next_sequence ==
                std::numeric_limits<std::int64_t>::max())
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::InvalidSchema,
                static_cast<std::int32_t>(E_BOUNDS));

        const ProcessFacts facts =
            read_facts_(attachment.process.get());
        if (facts.exited) return {};

        DoctorPerformanceSample sample{};
        sample.producer_id = producer_id;
        sample.session_id =
            static_cast<std::int64_t>(
                attachment.session_id);
        sample.epoch = state.epoch;
        sample.sequence = baseline.next_sequence;
        sample.monotonic_start_ns =
            baseline.monotonic_end_ns;
        sample.monotonic_end_ns = now;
        sample.wall_utc_ms = clock_.wall_utc_ms();

        bool next_cpu_valid = false;
        std::uint64_t next_cpu_100ns = 0;
        if (facts.cpu_ok) {
            next_cpu_valid = true;
            next_cpu_100ns = facts.cpu_100ns;
            if (!baseline.cpu_valid ||
                facts.cpu_100ns < baseline.cpu_100ns) {
                sample.missing_mask |=
                    static_cast<std::uint32_t>(
                        DoctorPerformanceMissing::Cpu);
            } else {
                const auto delta =
                    facts.cpu_100ns -
                    baseline.cpu_100ns;
                if (delta >
                        doctor_runtime_detail::kSigned63Max) {
                    sample.missing_mask |=
                        static_cast<std::uint32_t>(
                            DoctorPerformanceMissing::
                                Cpu);
                } else {
                    sample.cpu_delta_100ns =
                        static_cast<std::int64_t>(delta);
                }
            }
        } else {
            sample.missing_mask |=
                static_cast<std::uint32_t>(
                    DoctorPerformanceMissing::Cpu);
        }

        if (facts.priv_ok &&
            facts.priv <=
                doctor_runtime_detail::kSigned63Max) {
            sample.private_bytes =
                static_cast<std::int64_t>(facts.priv);
        } else {
            sample.missing_mask |=
                static_cast<std::uint32_t>(
                    DoctorPerformanceMissing::Private);
        }
        if (facts.ws_ok &&
            facts.ws <=
                doctor_runtime_detail::kSigned63Max) {
            sample.working_set_bytes =
                static_cast<std::int64_t>(facts.ws);
        } else {
            sample.missing_mask |=
                static_cast<std::uint32_t>(
                    DoctorPerformanceMissing::WorkingSet);
        }

        const auto appended = store_->append(sample);
        if (!appended.ok()) return appended;
        baseline.cpu_valid = next_cpu_valid;
        baseline.cpu_100ns = next_cpu_100ns;
        baseline.monotonic_end_ns = now;
        baseline.epoch = state.epoch;
        ++baseline.next_sequence;
        return {};
    }

    DoctorStoreActionResult append_exited_tail_locked(
        Attachment &attachment,
        const DoctorStoreState &state) {
        std::int64_t producer_id = 0;
        const auto identity =
            resource_identity_valid_locked(
                attachment, state, &producer_id);
        if (!identity.ok()) return identity;

        auto &baseline = attachment.perf;
        const auto now = clock_.monotonic_ns();
        auto end = now;
        if (baseline.epoch != state.epoch ||
            baseline.monotonic_end_ns < 0 ||
            end < baseline.monotonic_end_ns ||
            baseline.next_sequence <= 0 ||
            baseline.next_sequence ==
                std::numeric_limits<std::int64_t>::max())
            return doctor_runtime_detail::action_result(
                DoctorStoreFailure::InvalidSchema,
                static_cast<std::int32_t>(E_BOUNDS));
        if (end == baseline.monotonic_end_ns) {
            if (end ==
                    std::numeric_limits<std::int64_t>::max())
                return doctor_runtime_detail::action_result(
                    DoctorStoreFailure::InvalidSchema,
                    static_cast<std::int32_t>(E_BOUNDS));
            ++end;
        }

        DoctorPerformanceSample sample{};
        sample.producer_id = producer_id;
        sample.session_id =
            static_cast<std::int64_t>(
                attachment.session_id);
        sample.epoch = state.epoch;
        sample.sequence = baseline.next_sequence;
        sample.monotonic_start_ns =
            baseline.monotonic_end_ns;
        sample.monotonic_end_ns = end;
        sample.wall_utc_ms = clock_.wall_utc_ms();
        sample.missing_mask =
            static_cast<std::uint32_t>(
                DoctorPerformanceMissing::Cpu) |
            static_cast<std::uint32_t>(
                DoctorPerformanceMissing::Private) |
            static_cast<std::uint32_t>(
                DoctorPerformanceMissing::WorkingSet);
        const auto appended = store_->append(sample);
        if (!appended.ok()) return appended;
        baseline.cpu_valid = false;
        baseline.cpu_100ns = 0;
        baseline.monotonic_end_ns = end;
        baseline.epoch = state.epoch;
        ++baseline.next_sequence;
        return {};
    }

    DoctorStoreActionResult drain_locked() {
        auto state = status_locked();
        if (!state.collecting) {
            const auto discarded = stop_queues_locked();
            if (!discarded.ok()) return discarded;
            if (state.enabled && !state.pending_clear &&
                state.failure != DoctorStoreFailure::None) {
                return doctor_runtime_detail::action_result(
                    state.failure, state.platform_result_code);
            }
            return {};
        }

        for (auto &attachment : attachments_) {
            if (!attachment.view ||
                !attachment.view->refresh_heartbeat()) {
                const auto failure =
                    doctor_runtime_detail::action_result(
                        DoctorStoreFailure::IoError,
                        static_cast<std::int32_t>(E_UNEXPECTED));
                fail_closed_locked(failure);
                return failure;
            }
            for (std::size_t count = 0;
                    count < ProcessCollectorView::Queue::capacity() * 2;
                    ++count) {
                EventRecord queued{};
                std::uint64_t queued_epoch = 0;
                const auto read = attachment.view->read(
                    &queued, &queued_epoch);
                if (read == ReadResult::Empty) break;
                if (read != ReadResult::Read) {
                    const auto failure =
                        doctor_runtime_detail::action_result(
                            DoctorStoreFailure::IoError,
                            static_cast<std::int32_t>(E_UNEXPECTED));
                    fail_closed_locked(failure);
                    return failure;
                }
                if (queued_epoch !=
                    static_cast<std::uint64_t>(state.epoch))
                    continue;

                DoctorEventRecord event{};
                if (!convert_record_locked(
                        attachment, queued, &event))
                    continue;
                const auto appended = store_->append(event);
                if (!appended.ok()) {
                    fail_closed_locked(appended);
                    return appended;
                }
                state = status_locked();
                if (!state.collecting) break;
            }
            if (!state.collecting) break;
        }
        return {};
    }

    bool convert_record_locked(
        const Attachment &attachment,
        const EventRecord &queued,
        DoctorEventRecord *output) const {
        if (!output || queued.schema_version != kSchemaVersion ||
            queued.reserved != 0 ||
            (queued.flags & ~doctor_runtime_detail::kKnownFlags) != 0 ||
            queued.event_code < static_cast<std::uint32_t>(Event::Created) ||
            queued.event_code >
                static_cast<std::uint32_t>(Event::DictionaryLoad))
            return false;
        const auto event = static_cast<Event>(queued.event_code);
        const bool cold_load = event == Event::DictionaryLoad;
        if (queued.scope != static_cast<std::uint32_t>(ScopeClass::Unknown) &&
            queued.scope != static_cast<std::uint32_t>(ScopeClass::Ordinary) &&
            queued.scope != static_cast<std::uint32_t>(ScopeClass::Sensitive))
            return false;
        if (cold_load) {
            if (queued.scope !=
                    static_cast<std::uint32_t>(ScopeClass::Unknown) ||
                queued.operation_id != 0 ||
                queued.callback_source != 0 ||
                queued.flags != 0 ||
                (queued.result_code !=
                    static_cast<std::int32_t>(S_OK) &&
                    queued.result_code !=
                        static_cast<std::int32_t>(E_FAIL)))
                return false;
        } else if (queued.scope !=
                static_cast<std::uint32_t>(ScopeClass::Ordinary) &&
            !doctor_runtime_detail::lifecycle_event(event)) {
            return false;
        }

        const std::int64_t producer_id =
            doctor_runtime_detail::positive_id(queued.producer_id);
        std::int64_t operation_id = 0;
        std::int64_t sequence = 0;
        std::int64_t monotonic_ns = 0;
        const bool lifecycle =
            doctor_runtime_detail::lifecycle_event(event);
        if (producer_id <= 0 ||
            (!cold_load && !lifecycle &&
                !doctor_runtime_detail::signed_id(
                    queued.operation_id, &operation_id)) ||
            !doctor_runtime_detail::signed_id(
                queued.sequence, &sequence) ||
            !doctor_runtime_detail::signed_id(
                queued.monotonic_ns, &monotonic_ns))
            return false;
        const auto state = store_->status();
        const std::int64_t wall_ms = clock_.wall_utc_ms();
        if (wall_ms < 0 ||
            state.epoch < 0 ||
            attachment.session_id == 0)
            return false;

        const auto duration_ns =
            static_cast<std::int64_t>(queued.duration_us) * 1000LL;
        std::int64_t cold_load_wall_ms = wall_ms;
        if (cold_load) {
            const auto drain_monotonic_ns =
                clock_.monotonic_ns();
            if (cold_load_epoch_start_ns_ < 0 ||
                monotonic_ns < duration_ns ||
                drain_monotonic_ns < 0 ||
                monotonic_ns > drain_monotonic_ns ||
                monotonic_ns - duration_ns <
                    cold_load_epoch_start_ns_)
                return false;
            const auto elapsed_ms =
                (drain_monotonic_ns - monotonic_ns) /
                    1'000'000LL;
            if (elapsed_ms > wall_ms)
                return false;
            cold_load_wall_ms = wall_ms - elapsed_ms;
        }

        DoctorEventRecord converted{};
        converted.producer_id = producer_id;
        converted.session_id =
            static_cast<std::int64_t>(attachment.session_id);
        converted.epoch = state.epoch;
        converted.operation_id = operation_id;
        converted.sequence = sequence;
        converted.monotonic_ns = monotonic_ns;
        converted.wall_utc_ms = cold_load_wall_ms;
        converted.timezone_offset_minutes =
            doctor_runtime_detail::timezone_offset_minutes();
        converted.event_code =
            static_cast<DoctorEventCode>(queued.event_code);
        converted.callback_source =
            doctor_runtime_detail::callback_source(queued);
        converted.scope = static_cast<DoctorInputScope>(queued.scope);
        converted.mode =
            (queued.flags & doctor_runtime_detail::kEngineFlag) == 0
                ? DoctorEventMode::None
                : ((queued.flags & doctor_runtime_detail::kEnglishFlag) != 0
                    ? DoctorEventMode::English
                    : DoctorEventMode::Liu);
        converted.phase = doctor_runtime_detail::phase(queued);
        converted.focus =
            (queued.flags & doctor_runtime_detail::kFocusFlag) != 0;
        converted.handled =
            (queued.flags & doctor_runtime_detail::kHandledFlag) != 0;
        converted.result_code =
            doctor_runtime_detail::fixed_result(queued.result_code);
        converted.duration_us =
            static_cast<std::int64_t>(queued.duration_us);
        if (queued.result_code != S_OK)
            converted.platform_result_code = queued.result_code;
        if (converted.phase == DoctorEventPhase::None)
            return false;
        *output = converted;
        return true;
    }

    DoctorRuntimeOwnership ownership_;
    std::unique_ptr<DoctorStore> store_;
    std::unique_ptr<analysis::AnalysisController> analysis_;
    std::vector<Attachment> attachments_;
    std::size_t maximum_attachments_;
    bool producer_limit_reached_ = false;
    std::int64_t cold_load_epoch_start_ns_ = -1;
    std::int64_t last_health_ns_;
    std::int64_t health_producer_id_;
    std::int64_t health_session_id_ = 1;
    std::int64_t health_sequence_ = 0;
    const DoctorClock &clock_;
    doctor_runtime_detail::DoctorAnalysisClock
        analysis_clock_;
    ProcessFacts (*read_facts_)(HANDLE);
    std::mutex command_mutex_;
    DoctorStoreFailure runtime_failure_ = DoctorStoreFailure::None;
    std::int32_t runtime_platform_result_ = 0;
};

} // namespace boshiamy::doctor

#endif
