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
#include <map>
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

/** 逐一交出讀得到建立時間的執行中程序；列不出程序時回傳 false。 */
template <typename Visit>
bool for_each_process(const Visit &visit) {
    const auto snapshot = win32::own(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL found = Process32FirstW(snapshot.get(), &entry); found; found = Process32NextW(snapshot.get(), &entry)) {
        std::uint64_t creation = 0;
        if (detail::process_creation_stamp(entry.th32ProcessID, &creation) && creation)
            visit(entry.th32ProcessID, creation);
    }
    return true;
}

/** 執行中程序的 PID；拿不到時為空。比 Toolhelp 便宜兩個數量級，但沒有其他資訊。 */
inline std::vector<DWORD> running_process_ids() {
    std::vector<DWORD> ids(1024);
    DWORD bytes = 0;
    while (K32EnumProcesses(ids.data(), static_cast<DWORD>(ids.size() * sizeof(DWORD)), &bytes) &&
           bytes == ids.size() * sizeof(DWORD))
        ids.resize(ids.size() * 2);
    ids.resize(bytes / sizeof(DWORD));
    return ids;
}

/**
 * 反覆尋找輸入法程序時記住看過的程序：新出現的才查身分，其餘只要試著開啟它的共享記憶體。
 * 控制代碼還開著時，系統不會把同一個 PID 給別的程序，所以清單裡還有這個 PID 就是同一個程序。
 */
class ProcessWatch {
public:
    struct Process {
        win32::Handle handle;
        std::uint64_t creation = 0;
        std::wstring doctor_mapping;    // 空字串代表永遠接不上，例如別人的程序。
        std::wstring analysis_mapping;
        bool analysis_attached = false;
    };

    static bool exists(const std::wstring &mapping) {
        win32::Handle handle;
        return !mapping.empty() && SUCCEEDED(detail::open_mapping(mapping, &handle));
    }

    /** 交出每一個執行中的程序。 */
    template <typename Visit>
    void visit(const Visit &visit) {
        // 剛開始與拿不到便宜的清單時才完整列舉。
        auto ids = known_.empty() ? std::vector<DWORD>() : running_process_ids();
        if (ids.empty()) for_each_process([&ids](DWORD process_id, std::uint64_t) { ids.push_back(process_id); });
        std::map<DWORD, Process> running;
        for (const DWORD process_id : ids) {
            if (auto node = known_.extract(process_id)) {
                running.insert(std::move(node));
                continue;
            }
            Process process;
            if (identify(process_id, &process)) running.emplace(process_id, std::move(process));
        }
        // 同時放掉已結束程序的控制代碼。
        known_ = std::move(running);
        for (auto &[process_id, process] : known_) visit(process_id, process);
    }

    void reset() { known_.clear(); }

private:
    /** 回傳 false 時不記住，下一次再查。 */
    static bool identify(DWORD process_id, Process *process) {
        process->handle.reset(
            process_id ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id) : nullptr);
        if (!process->handle || !detail::creation_stamp(process->handle.get(), &process->creation)) return false;
        detail::TargetMappingIdentity identity;
        const HRESULT result = detail::process_target_mapping(process_id, process->creation, true, &identity);
        if (FAILED(result)) return result == E_ACCESSDENIED;
        process->doctor_mapping = std::move(identity.name);
        // 輸入分析不收 AppContainer 裡的程序。
        if (!identity.app_container)
            process->analysis_mapping = analysis::analysis_mapping_name(process_id, process->creation);
        return true;
    }

    std::map<DWORD, Process> known_;
};

/**
 * 物件的擁有者就是自己，而且擁有者與 DACL 都和 expected 一致，完整性標籤不低於中等。
 * require_medium_label 時必須明確標示為中等。
 */
inline bool last_dacl_matches(HANDLE object, PSECURITY_DESCRIPTOR expected, bool require_medium_label = false) {
    auto descriptor = win32::object_security(
        object, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION);
    if (descriptor.empty()) return false;
    const win32::SecurityParts actual(descriptor.data());
    const win32::SecurityParts wanted(expected);
    std::vector<unsigned char> own_sid;
    if (FAILED(detail::token_sid_copy(detail::process_token().get(), &own_sid)) || !actual.owner ||
        (wanted.owner && !EqualSid(actual.owner, wanted.owner)) || !EqualSid(actual.owner, own_sid.data()))
        return false;
    if (!wanted.dacl || !actual.dacl || wanted.is_protected != actual.is_protected ||
        wanted.dacl->AclSize != actual.dacl->AclSize ||
        std::memcmp(wanted.dacl, actual.dacl, wanted.dacl->AclSize))
        return false;

    // Windows treats an unlabeled object as medium integrity. Explicit low
    // labels must be rejected even when the owner and protected DACL match.
    if (!actual.labels || !actual.labels->AceCount) return !require_medium_label;
    const DWORD level = win32::no_write_up_level(actual.labels);
    return require_medium_label ? level == SECURITY_MANDATORY_MEDIUM_RID : level >= SECURITY_MANDATORY_MEDIUM_RID;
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
    static constexpr DoctorStoreActionResult kUnexpected{DoctorStoreFailure::IoError, E_UNEXPECTED};
    static constexpr DoctorStoreActionResult kInvalidArgument{DoctorStoreFailure::InvalidSchema, E_INVALIDARG};
    static constexpr DoctorStoreActionResult kOutOfBounds{DoctorStoreFailure::InvalidSchema, E_BOUNDS};

    DoctorRuntimeHolder(const DoctorRuntimeHolder &) = delete;

    ~DoctorRuntimeHolder() {
        const std::lock_guard lock(command_mutex_);
        stop_queues_locked();
    }

    static DoctorRuntimeOpenResult open(
        const std::filesystem::path &root, const DoctorBuildMetadata &build, const DoctorClock &clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(), DoctorIoFaults *io_faults = nullptr,
        std::size_t maximum_attachments = kMaximumAttachments,
        ReadFacts read_facts = read_process_facts) {
        return open_with_analysis(root, {}, build, clock, limits, io_faults, maximum_attachments, {}, read_facts);
    }

    static DoctorRuntimeOpenResult open_with_analysis(
        const std::filesystem::path &root, const std::filesystem::path &analysis_root,
        const DoctorBuildMetadata &build, const DoctorClock &clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(), DoctorIoFaults *io_faults = nullptr,
        std::size_t maximum_attachments = kMaximumAttachments, std::wstring writer_scope = {},
        ReadFacts read_facts = read_process_facts) {
        DoctorRuntimeOwnership ownership;
        const auto fail = [&ownership](const DoctorStoreActionResult &failure) {
            return DoctorRuntimeOpenResult{
                nullptr, failure.failure, failure.platform_result_code, ownership.recovered_abandoned()};
        };
        if (!maximum_attachments || maximum_attachments > kMaximumAttachments)
            return fail(kInvalidArgument);
        try {
            if (!ownership.try_acquire(writer_scope)) return fail(failed(ownership.result()));
            auto store = DoctorStore::open(root, build, clock, limits, io_faults);
            if (!store) return fail(kUnexpected);
            auto result = fail({});
            result.holder.reset(new DoctorRuntimeHolder(
                std::move(ownership), std::move(store), analysis_root, clock, maximum_attachments, read_facts));
            return result;
        } catch (const std::bad_alloc &) {
            return fail({DoctorStoreFailure::IoError, E_OUTOFMEMORY});
        }
    }

    static ProcessFacts read_process_facts(HANDLE process) noexcept {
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

    static DoctorStoreActionResult failed(HRESULT result) noexcept {
        const bool denied = result == E_ACCESSDENIED || result == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) ||
            result == HRESULT_FROM_WIN32(ERROR_LOCK_VIOLATION) || result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        return {denied ? DoctorStoreFailure::PermissionDenied : DoctorStoreFailure::IoError, result};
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
        if (!drained.ok()) return drained;
        const auto mark = observed_locked(store_->mark_issue(selected_time_ms, {before_ms, after_ms}));
        if (!mark.ok()) return mark.action();
        return observed_locked(store_->prepare_export(mark.value));
    }

    DoctorStoreResult<DoctorIssueMark> mark(
        std::int64_t selected_time_ms, std::int64_t before_ms, std::int64_t after_ms) {
        const std::lock_guard lock(command_mutex_);
        return observed_locked(store_->mark_issue(selected_time_ms, {before_ms, after_ms}));
    }

    DoctorStoreResult<DoctorExportSnapshot> prepare(const DoctorIssueMark &mark) {
        const std::lock_guard lock(command_mutex_);
        const auto drained = drain_locked();
        if (!drained.ok()) return drained;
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
        if (!process_id || !process_creation) return kInvalidArgument;
        const auto reaped = reap_finished_attachments_locked();
        if (!reaped.ok()) return reaped;
        for (const auto &attachment : attachments_)
            if (attachment.process_id == process_id && attachment.process_creation == process_creation) return {};

        DWORD session_id = 0;
        if (!ProcessIdToSessionId(process_id, &session_id))
            return failed(detail::hresult_from_last_error());
        if (!session_id) return kInvalidArgument;
        win32::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, process_id));
        std::uint64_t actual_creation = 0;
        if (!process || !detail::creation_stamp(process.get(), &actual_creation))
            return failed(detail::hresult_from_last_error());
        if (actual_creation != process_creation || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            return failed(HRESULT_FROM_WIN32(ERROR_INVALID_STATE));

        Attachment attachment{process_id, process_creation, session_id,
                              std::make_unique<ProcessCollectorView>(process_id, process_creation),
                              std::move(process), {}};
        auto &view = *attachment.view;
        if (!view.open()) return failed(view.last_hr());
        if (attachments_.size() >= maximum_attachments_) {
            producer_limit_reached_ = true;
            return failed(HRESULT_FROM_WIN32(ERROR_TOO_MANY_OPEN_FILES));
        }
        const auto state = status_locked();
        if (!view.initialize(state.epoch, state.collecting)) return kUnexpected;
        auto started = kUnexpected;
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

    /** 最近一次一般欄位的文字寫入失敗（只在記憶體）。 */
    struct EditFailure {
        std::int64_t time_ms = 0;
        std::int32_t result = 0;
    };
    /** 取出最近一次文字寫入失敗並清除，同一次失敗只會取到一次；沒有、或資料期次已換過時回傳空值。 */
    std::optional<EditFailure> take_edit_failure() {
        const std::lock_guard lock(command_mutex_);
        const auto failure = std::exchange(edit_failure_, {});
        if (!failure || failure->epoch != status_locked().epoch) return std::nullopt;
        return EditFailure{failure->time_ms, failure->result};
    }

    DoctorStoreActionResult sample_resources() {
        const std::lock_guard lock(command_mutex_);
        const auto state = status_locked();
        if (!state.collecting) {
            invalidate_performance_baselines_locked();
            return {};
        }
        const auto now = clock_.monotonic_ns();
        if (now < 0) return fail_closed_locked(kOutOfBounds);
        std::vector<PerfBaseline> before;
        for (const auto &attachment : attachments_) before.push_back(attachment.perf);
        DoctorStore::Batch batch(*store_);
        DoctorStoreActionResult sampled;
        for (auto &attachment : attachments_) {
            if (!attachment.perf.current(state.epoch) || now < attachment.perf.monotonic_end_ns ||
                now - attachment.perf.monotonic_end_ns < kPerformanceIntervalNs)
                continue;
            sampled = sample_attachment_locked(attachment, state, now);
            if (!sampled.ok()) break;
        }
        const auto written = batch.finish();
        const auto &outcome = written.ok() ? sampled : written;
        if (outcome.ok()) return outcome;
        // 沒寫進磁碟的樣本不能用掉流水號；已寫入的會在重新開始收集時從磁碟得知。
        for (std::size_t index = 0; index < before.size(); ++index) attachments_[index].perf = before[index];
        return fail_closed_locked(outcome);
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
            now - last_health_ns_ < kHealthIntervalNs ||
            health_sequence_ == kInt64Max)
            return {};
        last_health_ns_ = now;
        DoctorEventRecord event;
        event.producer_id = health_producer_id_;
        event.session_id = health_session_id_;
        event.epoch = state.epoch;
        event.sequence = ++health_sequence_;
        event.monotonic_ns = now;
        event.wall_utc_ms = clock_.wall_utc_ms();
        event.timezone_offset_minutes = timezone_offset_minutes();
        event.event_code = DoctorEventCode::Health;
        event.phase = DoctorEventPhase::Health;
        event.handled = true;
        const auto appended = store_->append(event);
        return appended.ok() ? appended : fail_closed_locked(appended);
    }

private:
    static constexpr std::int64_t kInt64Max = std::numeric_limits<std::int64_t>::max();
    static constexpr std::uint64_t kSigned63Max = kInt64Max;
    static constexpr std::int64_t kPerformanceIntervalNs = 250'000'000;
    static constexpr std::int64_t kHealthIntervalNs = 10'000'000'000;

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
          clock_(clock), read_facts_(read_facts) {
        if (!analysis_root.empty()) analysis_ = analysis::AnalysisController::open(analysis_root, clock_);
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

    static DoctorStoreActionResult failure_of(const DoctorStoreState &state) noexcept {
        return {state.failure, state.platform_result_code};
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
                return fail_closed_locked(kUnexpected);
        if (state.collecting) return start_sampling_locked(attachments_.data(), attachments_.size(), state);

        invalidate_performance_baselines_locked();
        if (!state.enabled || state.pending_clear || attachments_.empty()) return {};
        const auto persisted = store_->read_performance_tails(state.epoch).action();
        return fail_closed_locked(persisted.ok() ? failure_of(state) : persisted);
    }

    /** 替還沒有目前世代基準的生產端決定下一筆效能樣本的起點與流水號。 */
    DoctorStoreActionResult start_sampling_locked(
        Attachment *attachments, std::size_t count, const DoctorStoreState &state) {
        const auto *end = attachments + count;
        const auto stale = [&state](const Attachment &attachment) { return !attachment.perf.current(state.epoch); };
        if (std::none_of(attachments, attachments + count, stale)) return {};
        const auto persisted = store_->read_performance_tails(state.epoch);
        if (!persisted.ok()) return fail_closed_locked(persisted.action());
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
        return kUnexpected;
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
        return gated ? discarded : kUnexpected;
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
            snapshot.producer_id <= kSigned63Max;
        return same ? snapshot.producer_id : 0;
    }

    DoctorStoreActionResult initialize_perf_baseline_locked(
        Attachment &attachment, const DoctorStoreState &state,
        const doctor_store_detail::StreamSpans &persisted, std::int64_t now) {
        if (now < 0) return kOutOfBounds;
        const auto producer_id = producer_id_locked(attachment, state);
        if (!producer_id) return kUnexpected;
        auto next_sequence = attachment.perf.epoch == state.epoch ? attachment.perf.next_sequence : 1;
        if (next_sequence == kInt64Max) return kOutOfBounds;
        const auto tail = persisted.find({state.epoch, producer_id, attachment.session_id});
        if (tail != persisted.end()) {
            if (tail->second.last == kInt64Max) return kOutOfBounds;
            next_sequence = std::max(next_sequence, tail->second.last + 1);
        }
        attachment.perf = {std::nullopt, now, state.epoch, next_sequence};
        return {};
    }

    /** 佇列與基準都仍有效時填好樣本的身分與起點。 */
    DoctorStoreActionResult begin_sample_locked(
        const Attachment &attachment, const DoctorStoreState &state, DoctorPerformanceSample *sample) const {
        sample->producer_id = producer_id_locked(attachment, state);
        if (!sample->producer_id) return kUnexpected;
        const auto &baseline = attachment.perf;
        if (!baseline.current(state.epoch) || baseline.next_sequence == kInt64Max)
            return kOutOfBounds;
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
            if (known && value <= kSigned63Max) *field = value;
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
        if (end < sample.monotonic_start_ns || end == kInt64Max)
            return kOutOfBounds;
        if (end == sample.monotonic_start_ns) ++end;
        return finish_sample_locked(attachment, sample, end, {});
    }

    DoctorStoreActionResult drain_locked() {
        const auto state = status_locked();
        if (!state.collecting) {
            const auto discarded = stop_queues_locked();
            if (!discarded.ok() || !state.enabled || state.pending_clear) return discarded;
            return failure_of(state);
        }
        DoctorStore::Batch batch(*store_);
        const auto drained = drain_queues_locked(state.epoch);
        // 排進去的事件比 drained 的失敗早發生，寫入失敗要先回報。
        const auto written = batch.finish();
        const auto &outcome = written.ok() ? drained : written;
        return outcome.ok() ? outcome : fail_closed_locked(outcome);
    }

    DoctorStoreActionResult drain_queues_locked(std::int64_t epoch) {
        std::optional<std::int32_t> timezone;
        for (auto &attachment : attachments_) {
            if (!attachment.view->refresh_heartbeat()) return kUnexpected;
            for (std::size_t count = 0; count < kQueueCapacity * 2; ++count) {
                EventRecord queued;
                std::uint64_t queued_epoch = 0;
                const auto read = attachment.view->read(&queued, &queued_epoch);
                if (read == ReadResult::Empty) break;
                if (read != ReadResult::Read) return kUnexpected;
                DoctorEventRecord event;
                event.epoch = epoch;
                if (queued_epoch != static_cast<std::uint64_t>(epoch) ||
                    !convert_record_locked(attachment, queued, &event))
                    continue;
                if (!timezone) timezone = timezone_offset_minutes();
                event.timezone_offset_minutes = *timezone;
                const auto appended = store_->append(event);
                if (!appended.ok()) return appended;
                remember_edit_failure_locked(event);
                // 淘汰舊分段時可能發現檔案損壞而停止收集。
                if (!store_->collecting()) return {};
            }
        }
        return {};
    }

    /** 只記住一般欄位的 EditApplied 失敗；EditRequest 失敗無法分辨宿主拒絕時機，不算。 */
    void remember_edit_failure_locked(const DoctorEventRecord &event) {
        if (event.event_code != DoctorEventCode::EditApplied || event.scope != DoctorInputScope::Ordinary ||
            event.result_code != DoctorResultCode::Failed)
            return;
        edit_failure_ = StoredEditFailure{event.epoch, event.wall_utc_ms,
                                          event.platform_result_code.value_or(E_FAIL)};
    }

    /** 紀錄檔裡每種事件的回呼來源與階段；組字中的階段可能不同。 */
    struct EventRule {
        DoctorCallbackSource source;
        DoctorEventPhase phase;
        DoctorEventPhase composing;
    };

    static EventRule event_rule(Event event) noexcept {
        using Source = DoctorCallbackSource;
        using Phase = DoctorEventPhase;
        switch (event) {
        case Event::KeySinkAdvice:
            return {Source::Dispatch, Phase::Lifecycle, Phase::Lifecycle};
        case Event::TestDown:
        case Event::KeyDown:
        case Event::EngineAction:
            return {Source::KeyAction, Phase::Composition, Phase::Composition};
        case Event::EditRequest:
            return {Source::SlotForward, Phase::Composition, Phase::Composition};
        case Event::EditApplied:
            return {Source::SlotForward, Phase::Commit, Phase::Composition};
        case Event::ShiftTestUp:
        case Event::ShiftUp:
            return {Source::KeyAction, Phase::Candidate, Phase::Composition};
        case Event::CandidateUpdate:
            return {Source::SlotForward, Phase::Candidate, Phase::Candidate};
        case Event::ExtendedInterfaceQuery:
        case Event::CandidatePublish:
            return {Source::Dispatch, Phase::Candidate, Phase::Candidate};
        case Event::DictionaryLoad:
            return {Source::None, Phase::Health, Phase::Health};
        default:
            return {Source::None, Phase::Lifecycle, Phase::Lifecycle};
        }
    }

    static DoctorResultCode fixed_result(HRESULT result) noexcept {
        if (SUCCEEDED(result)) return DoctorResultCode::Ok;
        if (result == E_ABORT || result == E_ACCESSDENIED || result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
            return DoctorResultCode::Rejected;
        if (result == E_PENDING || result == E_NOTIMPL || result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED))
            return DoctorResultCode::Unavailable;
        return DoctorResultCode::Failed;
    }

    static std::int32_t timezone_offset_minutes() noexcept {
        TIME_ZONE_INFORMATION zone{};
        const DWORD state = GetTimeZoneInformation(&zone);
        if (state == TIME_ZONE_ID_STANDARD) zone.Bias += zone.StandardBias;
        if (state == TIME_ZONE_ID_DAYLIGHT) zone.Bias += zone.DaylightBias;
        return std::clamp<LONG>(-zone.Bias, -12 * 60, 14 * 60);
    }

    /** 驗證共享記憶體來的紀錄；任何不認得或不該收集的內容都整筆捨棄。event 的世代與時區由呼叫端填好。 */
    bool convert_record_locked(
        const Attachment &attachment, const EventRecord &queued, DoctorEventRecord *event) const {
        const auto code = static_cast<Event>(queued.event_code);
        if (queued.schema_version != kSchemaVersion || queued.reserved ||
            (queued.flags & ~doctor_runtime_detail::kKnownFlags) || code < Event::Created ||
            code > Event::DictionaryLoad || queued.scope > static_cast<std::uint32_t>(ScopeClass::Sensitive))
            return false;
        const bool cold_load = code == Event::DictionaryLoad;
        // 這些事件與按鍵內容無關，因此不受欄位範圍限制，也沒有回呼來源與操作編號。
        const bool lifecycle = code <= Event::ActivateEnd || code == Event::Focus || code == Event::Deactivate;
        if (cold_load) {
            if (queued.scope || queued.operation_id || queued.callback_source || queued.flags ||
                (queued.result_code != S_OK && queued.result_code != E_FAIL))
                return false;
        } else if (!lifecycle) {
            if (static_cast<ScopeClass>(queued.scope) != ScopeClass::Ordinary ||
                queued.operation_id > kSigned63Max)
                return false;
            event->operation_id = queued.operation_id;
        }
        event->producer_id = queued.producer_id & kSigned63Max;
        if (!event->producer_id || queued.sequence > kSigned63Max ||
            queued.monotonic_ns > kSigned63Max)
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

        event->event_code = static_cast<DoctorEventCode>(queued.event_code);
        const auto rule = event_rule(code);
        const auto recorded = static_cast<DoctorCallbackSource>(queued.callback_source);
        const bool trusted_source = !lifecycle && recorded >= DoctorCallbackSource::Dispatch &&
            recorded <= DoctorCallbackSource::KeyAction;
        event->callback_source = trusted_source ? recorded : rule.source;
        event->scope = static_cast<DoctorInputScope>(queued.scope);
        if (queued.flags & doctor_runtime_detail::kEngineFlag)
            event->mode = queued.flags & doctor_runtime_detail::kEnglishFlag ? DoctorEventMode::English
                                                                             : DoctorEventMode::Liu;
        event->phase = queued.flags & doctor_runtime_detail::kComposingFlag ? rule.composing : rule.phase;
        event->focus = queued.flags & doctor_runtime_detail::kFocusFlag;
        event->handled = queued.flags & doctor_runtime_detail::kHandledFlag;
        event->result_code = fixed_result(queued.result_code);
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
    struct StoredEditFailure {
        std::int64_t epoch, time_ms;
        std::int32_t result;
    };
    std::optional<StoredEditFailure> edit_failure_;
    std::int64_t last_health_ns_;
    std::int64_t health_producer_id_;
    std::int64_t health_session_id_ = 1;
    std::int64_t health_sequence_ = 0;
    const DoctorClock &clock_;
    ReadFacts read_facts_;
    std::mutex command_mutex_;
    DoctorStoreActionResult runtime_failure_;
};

} // namespace boshiamy::doctor

#endif
