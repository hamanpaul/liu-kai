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
#include <optional>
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

    bool ok() const noexcept { return holder != nullptr && failure == DoctorStoreFailure::None; }
};

namespace doctor_runtime_detail {

inline constexpr std::uint32_t kFocusFlag = 1U << 0;
inline constexpr std::uint32_t kEngineFlag = 1U << 1;
inline constexpr std::uint32_t kEnglishFlag = 1U << 2;
inline constexpr std::uint32_t kComposingFlag = 1U << 3;
inline constexpr std::uint32_t kHandledFlag = 1U << 4;
inline constexpr std::uint32_t kKnownFlags = (1U << 5) - 1;
inline constexpr std::int64_t kInt64Max = std::numeric_limits<std::int64_t>::max();
inline constexpr std::uint64_t kSigned63Max = kInt64Max;
inline constexpr std::int64_t kPerformanceIntervalNs = 250'000'000;
inline constexpr std::int64_t kHealthIntervalNs = 10'000'000'000;

inline constexpr DoctorStoreActionResult kUnexpected{DoctorStoreFailure::IoError, E_UNEXPECTED};
inline constexpr DoctorStoreActionResult kInvalidArgument{DoctorStoreFailure::InvalidSchema, E_INVALIDARG};
inline constexpr DoctorStoreActionResult kOutOfBounds{DoctorStoreFailure::InvalidSchema, E_BOUNDS};

inline ProcessFacts read_process_facts(HANDLE process) noexcept {
    ProcessFacts result;
    result.exited = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
    FILETIME created{}, exited{}, kernel{}, user{};
    result.cpu_ok = GetProcessTimes(process, &created, &exited, &kernel, &user);
    result.cpu_100ns = detail::ticks(kernel) + detail::ticks(user);

    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    result.priv_ok = result.ws_ok = K32GetProcessMemoryInfo(
        process, reinterpret_cast<PPROCESS_MEMORY_COUNTERS>(&counters), counters.cb);
    result.priv = counters.PrivateUsage;
    result.ws = counters.WorkingSetSize;
    return result;
}

class DoctorAnalysisClock final : public analysis::AnalysisClock {
public:
    explicit DoctorAnalysisClock(const DoctorClock &clock) : clock_(clock) {}
    std::int64_t wall_utc_ms() const override { return clock_.wall_utc_ms(); }

private:
    const DoctorClock &clock_;
};

inline DoctorStoreActionResult failed(HRESULT result) noexcept {
    const bool denied = result == E_ACCESSDENIED || result == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) ||
        result == HRESULT_FROM_WIN32(ERROR_LOCK_VIOLATION) || result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    return {denied ? DoctorStoreFailure::PermissionDenied : DoctorStoreFailure::IoError, result};
}

/** 帶值的儲存庫結果只取失敗的部分。 */
template <typename Result>
DoctorStoreActionResult failure_of(const Result &result) noexcept {
    return {result.failure, result.platform_result_code};
}

/** 有 DACL 時回傳它，並在 is_protected 取出是否禁止繼承。 */
inline PACL descriptor_dacl(PSECURITY_DESCRIPTOR descriptor, bool *is_protected) noexcept {
    PACL dacl = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorDacl(descriptor, &present, &dacl, &defaulted) || !present ||
        !GetSecurityDescriptorControl(descriptor, &control, &revision))
        return nullptr;
    *is_protected = control & SE_DACL_PROTECTED;
    return dacl;
}

/**
 * 物件的擁有者就是自己，而且擁有者與 DACL 都和 expected 一致，完整性標籤不低於中等。
 * require_medium_label 時必須明確標示為中等。
 */
inline bool last_dacl_matches(HANDLE object, PSECURITY_DESCRIPTOR expected, bool require_medium_label = false) {
    auto actual = detail::object_security(
        object, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION);
    if (actual.empty() || !expected) return false;

    PSID expected_owner = nullptr;
    PSID actual_owner = nullptr;
    BOOL defaulted = FALSE;
    std::vector<unsigned char> own_sid;
    if (FAILED(detail::token_sid_copy(detail::process_token().get(), &own_sid)) ||
        !GetSecurityDescriptorOwner(actual.data(), &actual_owner, &defaulted) || !actual_owner ||
        !GetSecurityDescriptorOwner(expected, &expected_owner, &defaulted) ||
        (expected_owner && !EqualSid(actual_owner, expected_owner)) || !EqualSid(actual_owner, own_sid.data()))
        return false;

    bool expected_protected = false;
    bool actual_protected = false;
    const PACL expected_dacl = descriptor_dacl(expected, &expected_protected);
    const PACL actual_dacl = descriptor_dacl(actual.data(), &actual_protected);
    if (!expected_dacl || !actual_dacl || expected_protected != actual_protected ||
        expected_dacl->AclSize != actual_dacl->AclSize ||
        std::memcmp(expected_dacl, actual_dacl, expected_dacl->AclSize))
        return false;

    PACL labels = nullptr;
    BOOL labels_present = FALSE;
    if (!GetSecurityDescriptorSacl(actual.data(), &labels_present, &labels, &defaulted)) return false;
    // Windows treats an unlabeled object as medium integrity. Explicit low
    // labels must be rejected even when the owner and protected DACL match.
    if (!labels_present || !labels || !labels->AceCount) return !require_medium_label;
    void *raw = nullptr;
    if (labels->AceCount != 1 || !GetAce(labels, 0, &raw)) return false;
    auto *label = static_cast<SYSTEM_MANDATORY_LABEL_ACE *>(raw);
    const PSID sid = &label->SidStart;
    const SID_IDENTIFIER_AUTHORITY authority = SECURITY_MANDATORY_LABEL_AUTHORITY;
    if (label->Header.AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE || label->Header.AceSize < sizeof(*label) ||
        !IsValidSid(sid) || *GetSidSubAuthorityCount(sid) != 1 ||
        std::memcmp(GetSidIdentifierAuthority(sid), &authority, sizeof(authority)) ||
        !(label->Mask & SYSTEM_MANDATORY_LABEL_NO_WRITE_UP))
        return false;
    const DWORD level = *GetSidSubAuthority(sid, 0);
    return require_medium_label ? level == SECURITY_MANDATORY_MEDIUM_RID : level >= SECURITY_MANDATORY_MEDIUM_RID;
}

/** 這些事件與按鍵內容無關，因此不受欄位範圍限制，也沒有回呼來源與操作編號。 */
inline bool lifecycle_event(Event event) noexcept {
    return event <= Event::ActivateEnd || event == Event::Focus || event == Event::Deactivate;
}

inline DoctorCallbackSource callback_source(const EventRecord &record) noexcept {
    const auto event = static_cast<Event>(record.event_code);
    if (lifecycle_event(event)) return DoctorCallbackSource::None;
    const auto recorded = static_cast<DoctorCallbackSource>(record.callback_source);
    if (recorded >= DoctorCallbackSource::Dispatch && recorded <= DoctorCallbackSource::KeyAction) return recorded;
    switch (event) {
    case Event::KeySinkAdvice:
    case Event::ExtendedInterfaceQuery:
    case Event::CandidatePublish:
        return DoctorCallbackSource::Dispatch;
    case Event::EditRequest:
    case Event::EditApplied:
    case Event::CandidateUpdate:
        return DoctorCallbackSource::SlotForward;
    case Event::SettingsReload:
    case Event::DictionaryLoad:
        return DoctorCallbackSource::None;
    default:
        return DoctorCallbackSource::KeyAction;
    }
}

inline DoctorEventPhase phase(const EventRecord &record) noexcept {
    const bool composing = record.flags & kComposingFlag;
    switch (static_cast<Event>(record.event_code)) {
    case Event::DictionaryLoad:
        return DoctorEventPhase::Health;
    case Event::TestDown:
    case Event::KeyDown:
    case Event::EditRequest:
    case Event::EngineAction:
        return DoctorEventPhase::Composition;
    case Event::EditApplied:
        return composing ? DoctorEventPhase::Composition : DoctorEventPhase::Commit;
    case Event::ShiftTestUp:
    case Event::ShiftUp:
        return composing ? DoctorEventPhase::Composition : DoctorEventPhase::Candidate;
    case Event::ExtendedInterfaceQuery:
    case Event::CandidateUpdate:
    case Event::CandidatePublish:
        return DoctorEventPhase::Candidate;
    default:
        return DoctorEventPhase::Lifecycle;
    }
}

inline DoctorResultCode fixed_result(HRESULT result) noexcept {
    if (SUCCEEDED(result)) return DoctorResultCode::Ok;
    if (result == E_ABORT || result == E_ACCESSDENIED || result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return DoctorResultCode::Rejected;
    if (result == E_PENDING || result == E_NOTIMPL || result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED))
        return DoctorResultCode::Unavailable;
    return DoctorResultCode::Failed;
}

inline std::int32_t timezone_offset_minutes() noexcept {
    TIME_ZONE_INFORMATION zone{};
    const DWORD state = GetTimeZoneInformation(&zone);
    if (state == TIME_ZONE_ID_STANDARD) zone.Bias += zone.StandardBias;
    if (state == TIME_ZONE_ID_DAYLIGHT) zone.Bias += zone.DaylightBias;
    return std::clamp<LONG>(-zone.Bias, -12 * 60, 14 * 60);
}

} // namespace doctor_runtime_detail

class DoctorRuntimeOwnership {
public:
    static std::wstring mutex_name(const std::wstring &user_sid, const std::wstring &scope = {}) {
        return detail::mutex_name(user_sid) + (scope.empty() ? L"" : L"-" + scope);
    }

    bool try_acquire(const std::wstring &scope = {}) {
        result_ = acquire(scope);
        if (FAILED(result_)) mutex_.reset();
        return SUCCEEDED(result_);
    }

    bool recovered_abandoned() const noexcept { return recovered_abandoned_; }
    HRESULT result() const noexcept { return result_; }

private:
    /** mutex 只能由取得它的執行緒釋放；其他執行緒解構時只關閉控制代碼。 */
    struct Releaser {
        DWORD owner_thread_id;
        void operator()(HANDLE mutex) const noexcept {
            if (owner_thread_id == GetCurrentThreadId()) ReleaseMutex(mutex);
            CloseHandle(mutex);
        }
    };

    HRESULT acquire(const std::wstring &scope) {
        auto security = UserSecurity::create_mutex();
        if (FAILED(security.result)) return security.result;
        std::wstring user_sid;
        if (!detail::own_user_sid(&user_sid)) return E_ACCESSDENIED;
        const auto name = mutex_name(user_sid, scope);
        mutex_.reset(CreateMutexW(&security.attributes, FALSE, name.c_str()));
        if (!mutex_) return detail::hresult_from_last_error();
        if (!doctor_runtime_detail::last_dacl_matches(mutex_.get(), security.descriptor)) return E_ACCESSDENIED;
        const DWORD wait = WaitForSingleObject(mutex_.get(), 0);
        if (wait == WAIT_TIMEOUT) return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        if (wait == WAIT_FAILED) return detail::hresult_from_last_error();
        mutex_.get_deleter().owner_thread_id = GetCurrentThreadId();
        recovered_abandoned_ = wait == WAIT_ABANDONED;
        return S_OK;
    }

    std::unique_ptr<void, Releaser> mutex_;
    bool recovered_abandoned_ = false;
    HRESULT result_ = E_UNEXPECTED;
};

class DoctorRuntimeHolder {
public:
    using ReadFacts = ProcessFacts (*)(HANDLE);
    static constexpr std::size_t kMaximumAttachments = 64;

    DoctorRuntimeHolder(const DoctorRuntimeHolder &) = delete;

    ~DoctorRuntimeHolder() {
        const std::lock_guard lock(command_mutex_);
        stop_queues_locked();
    }

    static DoctorRuntimeOpenResult open(
        const std::filesystem::path &root, const DoctorBuildMetadata &build, const DoctorClock &clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(), DoctorIoFaults *io_faults = nullptr,
        std::size_t maximum_attachments = kMaximumAttachments,
        ReadFacts read_facts = doctor_runtime_detail::read_process_facts) {
        return open_with_analysis(root, {}, build, clock, limits, io_faults, maximum_attachments, {}, read_facts);
    }

    static DoctorRuntimeOpenResult open_with_analysis(
        const std::filesystem::path &root, const std::filesystem::path &analysis_root,
        const DoctorBuildMetadata &build, const DoctorClock &clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(), DoctorIoFaults *io_faults = nullptr,
        std::size_t maximum_attachments = kMaximumAttachments, std::wstring writer_scope = {},
        ReadFacts read_facts = doctor_runtime_detail::read_process_facts) {
        DoctorRuntimeOwnership ownership;
        const auto fail = [&ownership](const DoctorStoreActionResult &failure) {
            return DoctorRuntimeOpenResult{
                nullptr, failure.failure, failure.platform_result_code, ownership.recovered_abandoned()};
        };
        if (!maximum_attachments || maximum_attachments > kMaximumAttachments)
            return fail(doctor_runtime_detail::kInvalidArgument);
        try {
            if (!ownership.try_acquire(writer_scope)) return fail(doctor_runtime_detail::failed(ownership.result()));
            auto store = DoctorStore::open(root, build, clock, limits, io_faults);
            if (!store) return fail(doctor_runtime_detail::kUnexpected);
            auto result = fail({});
            result.holder.reset(new DoctorRuntimeHolder(
                std::move(ownership), std::move(store), analysis_root, clock, maximum_attachments, read_facts));
            return result;
        } catch (const std::bad_alloc &) {
            return fail({DoctorStoreFailure::IoError, E_OUTOFMEMORY});
        }
    }

    DoctorStoreState status() {
        const std::lock_guard lock(command_mutex_);
        return status_locked();
    }

    analysis::AnalysisControllerStatus analysis_status() {
        const std::lock_guard lock(command_mutex_);
        return analysis_status_locked();
    }

    analysis::AnalysisControllerReply analysis_execute(const analysis::AnalysisControllerRequest &request) {
        const std::lock_guard lock(command_mutex_);
        if (analysis_) return analysis_->execute(request);
        analysis::AnalysisControllerReply reply;
        reply.outcome = analysis::AnalysisControlOutcome::Failure;
        reply.status = analysis_status_locked();
        reply.failure = reply.status.failure;
        reply.platform_result_code = reply.status.platform_result_code;
        return reply;
    }

    bool analysis_attach(DWORD process_id, std::uint64_t process_creation) {
        const std::lock_guard lock(command_mutex_);
        return analysis_ && analysis_->attach(process_id, process_creation);
    }

    analysis::AnalysisStoreActionResult analysis_drain() {
        const std::lock_guard lock(command_mutex_);
        return analysis_ ? analysis_->drain(GetTickCount64()) : analysis::AnalysisStoreActionResult{};
    }

    bool any_enabled() {
        const std::lock_guard lock(command_mutex_);
        return status_locked().enabled || analysis_status_locked().enabled;
    }

    DoctorStoreActionResult enable() {
        const std::lock_guard lock(command_mutex_);
        const bool was_collecting = status_locked().collecting;
        const auto persisted = store_->enable();
        if (!persisted.ok()) return fail_closed_locked(persisted);
        last_health_ns_ = clock_.monotonic_ns();
        return restart_queues_locked(last_health_ns_, was_collecting);
    }

    DoctorStoreActionResult disable() {
        const std::lock_guard lock(command_mutex_);
        const auto stopped = stop_queues_locked();
        const auto persisted = store_->disable();
        return runtime_failure_ = persisted.ok() ? stopped : persisted;
    }

    DoctorStoreResult<DoctorExportSnapshot> prepare(
        std::int64_t selected_time_ms, std::int64_t before_ms, std::int64_t after_ms) {
        const std::lock_guard lock(command_mutex_);
        const auto drained = drain_locked();
        if (!drained.ok()) return {{}, drained.failure, drained.platform_result_code};
        const auto mark = store_->mark_issue(selected_time_ms, {before_ms, after_ms});
        if (mark.ok()) return observed_locked(store_->prepare_export(mark.value));
        observed_locked(mark);
        return {{}, mark.failure, mark.platform_result_code};
    }

    DoctorStoreResult<DoctorIssueMark> mark(
        std::int64_t selected_time_ms, std::int64_t before_ms, std::int64_t after_ms) {
        const std::lock_guard lock(command_mutex_);
        return observed_locked(store_->mark_issue(selected_time_ms, {before_ms, after_ms}));
    }

    DoctorStoreResult<DoctorExportSnapshot> prepare(const DoctorIssueMark &mark) {
        const std::lock_guard lock(command_mutex_);
        const auto drained = drain_locked();
        if (!drained.ok()) return {{}, drained.failure, drained.platform_result_code};
        return observed_locked(store_->prepare_export(mark));
    }

    DoctorStoreResult<DoctorExportPreview> preview(const DoctorExportSnapshot &snapshot) {
        const std::lock_guard lock(command_mutex_);
        return observed_locked(store_->preview_export(snapshot));
    }

    DoctorStoreActionResult save(const DoctorExportSnapshot &snapshot, const std::filesystem::path &destination) {
        const std::lock_guard lock(command_mutex_);
        if (snapshot.epoch != store_->status().epoch) return {DoctorStoreFailure::EpochMismatch};
        return observed_locked(store_->save_export(snapshot, destination));
    }

    DoctorStoreActionResult cancel(const DoctorExportSnapshot &snapshot) {
        const std::lock_guard lock(command_mutex_);
        return observed_locked(store_->cancel_export(snapshot));
    }

    DoctorStoreActionResult recover_pending_export() {
        const std::lock_guard lock(command_mutex_);
        return observed_locked(store_->cancel_active_export());
    }

    DoctorStoreActionResult clear() {
        const std::lock_guard lock(command_mutex_);
        const auto stopped = stop_queues_locked();
        const auto cleared = stopped.ok() ? store_->clear() : stopped;
        if (!cleared.ok()) return runtime_failure_ = cleared;
        return restart_queues_locked(clock_.monotonic_ns(), false);
    }

    DoctorStoreActionResult attach(DWORD process_id, std::uint64_t process_creation) {
        const std::lock_guard lock(command_mutex_);
        if (!process_id || !process_creation) return doctor_runtime_detail::kInvalidArgument;
        const auto reaped = reap_finished_attachments_locked();
        if (!reaped.ok()) return reaped;
        for (const auto &attachment : attachments_)
            if (attachment.process_id == process_id && attachment.process_creation == process_creation) return {};

        DWORD session_id = 0;
        if (!ProcessIdToSessionId(process_id, &session_id))
            return doctor_runtime_detail::failed(detail::hresult_from_last_error());
        if (!session_id) return doctor_runtime_detail::kInvalidArgument;
        win32::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, process_id));
        std::uint64_t actual_creation = 0;
        if (!process || !detail::creation_stamp(process.get(), &actual_creation))
            return doctor_runtime_detail::failed(detail::hresult_from_last_error());
        if (actual_creation != process_creation || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            return doctor_runtime_detail::failed(HRESULT_FROM_WIN32(ERROR_INVALID_STATE));

        Attachment attachment{process_id, process_creation, session_id,
                              std::make_unique<ProcessCollectorView>(process_id, process_creation),
                              std::move(process), {}};
        auto &view = *attachment.view;
        if (!view.open()) return doctor_runtime_detail::failed(view.last_hr());
        if (attachments_.size() >= maximum_attachments_) {
            producer_limit_reached_ = true;
            return doctor_runtime_detail::failed(HRESULT_FROM_WIN32(ERROR_TOO_MANY_OPEN_FILES));
        }
        const auto state = status_locked();
        if (!view.initialize(state.epoch, state.collecting)) return doctor_runtime_detail::kUnexpected;
        auto started = doctor_runtime_detail::kUnexpected;
        if (producer_id_locked(attachment, state))
            started = state.collecting ? start_sampling_locked(&attachment, 1, state) : discard_queue(view);
        if (started.ok()) attachments_.push_back(std::move(attachment));
        else view.disable();
        return started;
    }

    DoctorStoreActionResult drain() {
        const std::lock_guard lock(command_mutex_);
        const auto drained = drain_locked();
        const auto reaped = reap_finished_attachments_locked(true);
        return drained.ok() ? reaped : drained;
    }

    DoctorStoreActionResult sample_resources() {
        const std::lock_guard lock(command_mutex_);
        const auto state = status_locked();
        if (!state.collecting) {
            invalidate_performance_baselines_locked();
            return {};
        }
        const auto now = clock_.monotonic_ns();
        if (now < 0) return fail_closed_locked(doctor_runtime_detail::kOutOfBounds);
        for (auto &attachment : attachments_) {
            if (!attachment.perf.current(state.epoch) || now < attachment.perf.monotonic_end_ns ||
                now - attachment.perf.monotonic_end_ns < doctor_runtime_detail::kPerformanceIntervalNs)
                continue;
            const auto sampled = sample_attachment_locked(attachment, state, now);
            if (!sampled.ok()) return fail_closed_locked(sampled);
        }
        return {};
    }

    std::size_t attachment_count() {
        const std::lock_guard lock(command_mutex_);
        return attachments_.size();
    }

    DoctorStoreActionResult heartbeat() {
        const std::lock_guard lock(command_mutex_);
        const auto state = status_locked();
        const auto now = clock_.monotonic_ns();
        if (!state.collecting || now < last_health_ns_ ||
            now - last_health_ns_ < doctor_runtime_detail::kHealthIntervalNs ||
            health_sequence_ == doctor_runtime_detail::kInt64Max)
            return {};
        last_health_ns_ = now;
        DoctorEventRecord event;
        event.producer_id = health_producer_id_;
        event.session_id = health_session_id_;
        event.epoch = state.epoch;
        event.sequence = ++health_sequence_;
        event.monotonic_ns = now;
        event.wall_utc_ms = clock_.wall_utc_ms();
        event.timezone_offset_minutes = doctor_runtime_detail::timezone_offset_minutes();
        event.event_code = DoctorEventCode::Health;
        event.phase = DoctorEventPhase::Health;
        event.handled = true;
        const auto appended = store_->append(event);
        return appended.ok() ? appended : fail_closed_locked(appended);
    }

private:
    /** 下一筆效能樣本的起點；沒有 cpu_100ns 時該筆的 CPU 欄位記為缺少。 */
    struct PerfBaseline {
        std::optional<std::uint64_t> cpu_100ns;
        std::int64_t monotonic_end_ns = -1;
        std::int64_t epoch = -1;
        std::int64_t next_sequence = 1;

        bool current(std::int64_t state_epoch) const noexcept { return epoch == state_epoch && monotonic_end_ns >= 0; }
    };
    struct Attachment {
        DWORD process_id;
        std::uint64_t process_creation;
        DWORD session_id;
        std::unique_ptr<ProcessCollectorView> view;
        win32::Handle process;
        PerfBaseline perf;
    };

    DoctorRuntimeHolder(DoctorRuntimeOwnership ownership, std::unique_ptr<DoctorStore> store,
                        const std::filesystem::path &analysis_root, const DoctorClock &clock,
                        std::size_t maximum_attachments, ReadFacts read_facts)
        : ownership_(std::move(ownership)), store_(std::move(store)), maximum_attachments_(maximum_attachments),
          last_health_ns_(clock.monotonic_ns()),
          health_producer_id_(detail::random_producer_id(clock.monotonic_ns(), GetCurrentProcessId())),
          clock_(clock), analysis_clock_(clock), read_facts_(read_facts) {
        if (!analysis_root.empty()) analysis_ = analysis::AnalysisController::open(analysis_root, analysis_clock_);
        if (store_->status().collecting) cold_load_epoch_start_ns_ = clock_.monotonic_ns();
        DWORD session = 0;
        if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && session) health_session_id_ = session;
    }

    DoctorStoreActionResult reap_finished_attachments_locked(bool drained = false) {
        const auto state = status_locked();
        DoctorStoreActionResult result;
        for (auto current = attachments_.begin(); result.ok() && current != attachments_.end();) {
            // 先確認程序已結束再看佇列，之後就不會再有新事件。
            const bool exited = WaitForSingleObject(current->process.get(), 0) == WAIT_OBJECT_0;
            const auto snapshot = current->view->snapshot();
            if (!exited || !(drained || (snapshot.valid && !snapshot.queued))) {
                ++current;
                continue;
            }
            if (state.collecting) result = append_exited_tail_locked(*current, state);
            if (result.ok()) current = attachments_.erase(current);
            else fail_closed_locked(result);
        }
        if (attachments_.size() < maximum_attachments_) producer_limit_reached_ = false;
        return result;
    }

    DoctorStoreState status_locked() const {
        auto result = store_->status();
        result.producer_limit_reached = producer_limit_reached_;
        if (runtime_failure_.ok()) return result;
        result.failure = runtime_failure_.failure;
        result.platform_result_code = runtime_failure_.platform_result_code;
        result.collecting = false;
        if (result.failure == DoctorStoreFailure::EpochCommitFailed) {
            result.has_retained_range = false;
            result.oldest_retained_ms = result.newest_retained_ms = 0;
        }
        return result;
    }

    analysis::AnalysisControllerStatus analysis_status_locked() const {
        if (analysis_) return analysis_->status();
        analysis::AnalysisControllerStatus result;
        result.generation = 1;
        result.failure = analysis::AnalysisStoreFailure::IoError;
        result.platform_result_code = E_UNEXPECTED;
        return result;
    }

    DoctorStoreActionResult fail_closed_locked(const DoctorStoreActionResult &failure) {
        runtime_failure_ = failure;
        stop_queues_locked();
        return failure;
    }

    /** 儲存庫操作失敗而且它自己已停用時一併停止收集；結果原樣回傳。 */
    template <typename Result> Result observed_locked(Result result) {
        if (result.ok()) return result;
        const auto state = store_->status();
        if (state.failure != DoctorStoreFailure::None || state.pending_clear) stop_queues_locked();
        return result;
    }

    /** 儲存庫已就緒：清掉先前的失敗並重新開放佇列；新的收集期間從 activation_ns 起算冷啟動。 */
    DoctorStoreActionResult restart_queues_locked(std::int64_t activation_ns, bool was_collecting) {
        runtime_failure_ = {};
        const auto activated = activate_queues_locked();
        if (activated.ok() && !was_collecting && status_locked().collecting) cold_load_epoch_start_ns_ = activation_ns;
        return activated;
    }

    DoctorStoreActionResult activate_queues_locked() {
        const auto state = status_locked();
        for (auto &attachment : attachments_)
            if (!attachment.view->initialize(state.epoch, state.collecting))
                return fail_closed_locked(doctor_runtime_detail::kUnexpected);
        if (state.collecting) return start_sampling_locked(attachments_.data(), attachments_.size(), state);

        invalidate_performance_baselines_locked();
        if (!state.enabled || state.pending_clear || attachments_.empty()) return {};
        const auto persisted = doctor_runtime_detail::failure_of(store_->read_performance_samples(state.epoch));
        return fail_closed_locked(persisted.ok() ? doctor_runtime_detail::failure_of(state) : persisted);
    }

    /** 替還沒有目前世代基準的生產端決定下一筆效能樣本的起點與流水號。 */
    DoctorStoreActionResult start_sampling_locked(
        Attachment *attachments, std::size_t count, const DoctorStoreState &state) {
        const auto *end = attachments + count;
        const auto stale = [&state](const Attachment &attachment) { return !attachment.perf.current(state.epoch); };
        if (std::none_of(attachments, attachments + count, stale)) return {};
        const auto persisted = store_->read_performance_samples(state.epoch);
        if (!persisted.ok()) return fail_closed_locked(doctor_runtime_detail::failure_of(persisted));
        const auto now = clock_.monotonic_ns();
        for (; attachments != end; ++attachments) {
            if (!stale(*attachments)) continue;
            const auto initialized = initialize_perf_baseline_locked(*attachments, state, persisted.value, now);
            if (!initialized.ok()) return fail_closed_locked(initialized);
        }
        return {};
    }

    static DoctorStoreActionResult discard_queue(ProcessCollectorView &view) {
        for (std::size_t count = 0; count < kQueueCapacity * 2; ++count) {
            EventRecord record;
            const auto result = view.read(&record);
            if (result == ReadResult::Empty) return {};
            if (result != ReadResult::Read) break;
        }
        return doctor_runtime_detail::kUnexpected;
    }

    DoctorStoreActionResult stop_queues_locked() {
        cold_load_epoch_start_ns_ = -1;
        invalidate_performance_baselines_locked();
        bool gated = true;
        for (auto &attachment : attachments_) gated &= attachment.view->disable();
        DoctorStoreActionResult discarded;
        for (auto &attachment : attachments_) {
            const auto result = discard_queue(*attachment.view);
            if (discarded.ok()) discarded = result;
        }
        return gated ? discarded : doctor_runtime_detail::kUnexpected;
    }

    void invalidate_performance_baselines_locked() noexcept {
        for (auto &attachment : attachments_) {
            attachment.perf.cpu_100ns.reset();
            attachment.perf.monotonic_end_ns = -1;
        }
    }

    /** 佇列仍屬於登記時的程序與目前世代時回傳生產端編號，否則為 0。 */
    std::int64_t producer_id_locked(const Attachment &attachment, const DoctorStoreState &state) const {
        const auto snapshot = attachment.view->snapshot();
        const bool same = snapshot.valid && snapshot.process_id == attachment.process_id &&
            snapshot.process_creation == attachment.process_creation && state.epoch >= 0 &&
            snapshot.epoch == static_cast<std::uint64_t>(state.epoch) &&
            snapshot.producer_id <= doctor_runtime_detail::kSigned63Max;
        return same ? snapshot.producer_id : 0;
    }

    DoctorStoreActionResult initialize_perf_baseline_locked(
        Attachment &attachment, const DoctorStoreState &state, const std::vector<DoctorPerformanceSample> &persisted,
        std::int64_t now) {
        if (now < 0) return doctor_runtime_detail::kOutOfBounds;
        const auto producer_id = producer_id_locked(attachment, state);
        if (!producer_id) return doctor_runtime_detail::kUnexpected;
        auto last_sequence = attachment.perf.epoch == state.epoch ? attachment.perf.next_sequence - 1 : 0;
        for (const auto &sample : persisted)
            if (sample.producer_id == producer_id && sample.session_id == attachment.session_id &&
                sample.epoch == state.epoch)
                last_sequence = std::max(last_sequence, sample.sequence);
        if (last_sequence >= doctor_runtime_detail::kInt64Max - 1) return doctor_runtime_detail::kOutOfBounds;
        attachment.perf = {std::nullopt, now, state.epoch, last_sequence + 1};
        return {};
    }

    /** 佇列與基準都仍有效時填好樣本的身分與起點。 */
    DoctorStoreActionResult begin_sample_locked(
        const Attachment &attachment, const DoctorStoreState &state, DoctorPerformanceSample *sample) const {
        sample->producer_id = producer_id_locked(attachment, state);
        if (!sample->producer_id) return doctor_runtime_detail::kUnexpected;
        const auto &baseline = attachment.perf;
        if (!baseline.current(state.epoch) || baseline.next_sequence == doctor_runtime_detail::kInt64Max)
            return doctor_runtime_detail::kOutOfBounds;
        sample->session_id = attachment.session_id;
        sample->epoch = state.epoch;
        sample->sequence = baseline.next_sequence;
        sample->monotonic_start_ns = baseline.monotonic_end_ns;
        return {};
    }

    DoctorStoreActionResult finish_sample_locked(
        Attachment &attachment, DoctorPerformanceSample &sample, std::int64_t end, const ProcessFacts &facts) {
        const auto record = [&sample](
            bool known, std::uint64_t value, std::int64_t *field, DoctorPerformanceMissing metric) {
            if (known && value <= doctor_runtime_detail::kSigned63Max) *field = value;
            else sample.missing_mask |= static_cast<std::uint32_t>(metric);
        };
        auto &baseline = attachment.perf;
        const auto previous = baseline.cpu_100ns.value_or(std::numeric_limits<std::uint64_t>::max());
        record(facts.cpu_ok && facts.cpu_100ns >= previous, facts.cpu_100ns - previous, &sample.cpu_delta_100ns,
               DoctorPerformanceMissing::Cpu);
        record(facts.priv_ok, facts.priv, &sample.private_bytes, DoctorPerformanceMissing::Private);
        record(facts.ws_ok, facts.ws, &sample.working_set_bytes, DoctorPerformanceMissing::WorkingSet);
        sample.monotonic_end_ns = end;
        sample.wall_utc_ms = clock_.wall_utc_ms();
        const auto appended = store_->append(sample);
        if (!appended.ok()) return appended;
        baseline.cpu_100ns = facts.cpu_ok ? std::optional(facts.cpu_100ns) : std::nullopt;
        baseline.monotonic_end_ns = end;
        ++baseline.next_sequence;
        return {};
    }

    DoctorStoreActionResult sample_attachment_locked(
        Attachment &attachment, const DoctorStoreState &state, std::int64_t now) {
        DoctorPerformanceSample sample;
        const auto begun = begin_sample_locked(attachment, state, &sample);
        if (!begun.ok()) return begun;
        const auto facts = read_facts_(attachment.process.get());
        return facts.exited ? begun : finish_sample_locked(attachment, sample, now, facts);
    }

    /** 程序結束後補一筆只有時間範圍的樣本，讓資料看得出收集到何時為止。 */
    DoctorStoreActionResult append_exited_tail_locked(Attachment &attachment, const DoctorStoreState &state) {
        DoctorPerformanceSample sample;
        const auto begun = begin_sample_locked(attachment, state, &sample);
        if (!begun.ok()) return begun;
        auto end = clock_.monotonic_ns();
        if (end < sample.monotonic_start_ns || end == doctor_runtime_detail::kInt64Max)
            return doctor_runtime_detail::kOutOfBounds;
        if (end == sample.monotonic_start_ns) ++end;
        return finish_sample_locked(attachment, sample, end, {});
    }

    DoctorStoreActionResult drain_locked() {
        auto state = status_locked();
        if (!state.collecting) {
            const auto discarded = stop_queues_locked();
            if (!discarded.ok() || !state.enabled || state.pending_clear) return discarded;
            return doctor_runtime_detail::failure_of(state);
        }
        for (auto &attachment : attachments_) {
            if (!attachment.view->refresh_heartbeat()) return fail_closed_locked(doctor_runtime_detail::kUnexpected);
            for (std::size_t count = 0; count < kQueueCapacity * 2; ++count) {
                EventRecord queued;
                std::uint64_t queued_epoch = 0;
                const auto read = attachment.view->read(&queued, &queued_epoch);
                if (read == ReadResult::Empty) break;
                if (read != ReadResult::Read) return fail_closed_locked(doctor_runtime_detail::kUnexpected);
                DoctorEventRecord event;
                event.epoch = state.epoch;
                if (queued_epoch != static_cast<std::uint64_t>(state.epoch) ||
                    !convert_record_locked(attachment, queued, &event))
                    continue;
                const auto appended = store_->append(event);
                if (!appended.ok()) return fail_closed_locked(appended);
                state = status_locked();
                if (!state.collecting) return {};
            }
        }
        return {};
    }

    /** 驗證共享記憶體來的紀錄；任何不認得或不該收集的內容都整筆捨棄。event->epoch 由呼叫端填好。 */
    bool convert_record_locked(
        const Attachment &attachment, const EventRecord &queued, DoctorEventRecord *event) const {
        const auto code = static_cast<Event>(queued.event_code);
        if (queued.schema_version != kSchemaVersion || queued.reserved ||
            (queued.flags & ~doctor_runtime_detail::kKnownFlags) || code < Event::Created ||
            code > Event::DictionaryLoad || queued.scope > static_cast<std::uint32_t>(ScopeClass::Sensitive))
            return false;
        const bool cold_load = code == Event::DictionaryLoad;
        const bool lifecycle = doctor_runtime_detail::lifecycle_event(code);
        if (cold_load) {
            if (queued.scope || queued.operation_id || queued.callback_source || queued.flags ||
                (queued.result_code != S_OK && queued.result_code != E_FAIL))
                return false;
        } else if (!lifecycle) {
            if (static_cast<ScopeClass>(queued.scope) != ScopeClass::Ordinary ||
                queued.operation_id > doctor_runtime_detail::kSigned63Max)
                return false;
            event->operation_id = queued.operation_id;
        }
        event->producer_id = queued.producer_id & doctor_runtime_detail::kSigned63Max;
        if (!event->producer_id || queued.sequence > doctor_runtime_detail::kSigned63Max ||
            queued.monotonic_ns > doctor_runtime_detail::kSigned63Max)
            return false;
        event->session_id = attachment.session_id;
        event->sequence = queued.sequence;
        event->monotonic_ns = queued.monotonic_ns;
        event->duration_us = queued.duration_us;
        event->wall_utc_ms = clock_.wall_utc_ms();
        if (event->wall_utc_ms < 0 || event->epoch < 0) return false;
        if (cold_load) {
            // 冷啟動可能早於收集端看到它：只收本次收集期間內開始的，並把牆鐘時間推回完成當時。
            const auto drained_ns = clock_.monotonic_ns();
            if (cold_load_epoch_start_ns_ < 0 || event->monotonic_ns > drained_ns ||
                event->monotonic_ns - event->duration_us * 1000 < cold_load_epoch_start_ns_)
                return false;
            event->wall_utc_ms -= (drained_ns - event->monotonic_ns) / 1'000'000;
            if (event->wall_utc_ms < 0) return false;
        }

        event->timezone_offset_minutes = doctor_runtime_detail::timezone_offset_minutes();
        event->event_code = static_cast<DoctorEventCode>(queued.event_code);
        event->callback_source = doctor_runtime_detail::callback_source(queued);
        event->scope = static_cast<DoctorInputScope>(queued.scope);
        if (queued.flags & doctor_runtime_detail::kEngineFlag)
            event->mode = queued.flags & doctor_runtime_detail::kEnglishFlag ? DoctorEventMode::English
                                                                             : DoctorEventMode::Liu;
        event->phase = doctor_runtime_detail::phase(queued);
        event->focus = queued.flags & doctor_runtime_detail::kFocusFlag;
        event->handled = queued.flags & doctor_runtime_detail::kHandledFlag;
        event->result_code = doctor_runtime_detail::fixed_result(queued.result_code);
        if (queued.result_code != S_OK) event->platform_result_code = queued.result_code;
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
    doctor_runtime_detail::DoctorAnalysisClock analysis_clock_;
    ReadFacts read_facts_;
    std::mutex command_mutex_;
    DoctorStoreActionResult runtime_failure_;
};

} // namespace boshiamy::doctor

#endif
