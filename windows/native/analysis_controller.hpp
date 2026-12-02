#ifndef LIUKAI_WINDOWS_ANALYSIS_CONTROLLER_HPP
#define LIUKAI_WINDOWS_ANALYSIS_CONTROLLER_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#include "analysis_store.hpp"
#include "analysis_transport.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace boshiamy::analysis {

enum class AnalysisControlOutcome : std::uint32_t {
    Ack = 1,
    Busy = 2,
    Failure = 3,
};

enum class AnalysisControllerCommand : std::uint32_t {
    Status = 1,
    Enable = 2,
    Disable = 3,
    ClearAndDisable = 4,
    ConfirmPair = 5,
    EditCategory = 6,
    DeletePair = 7,
    DeleteObservation = 8,
    Prepare = 9,
    Preview = 10,
    Save = 11,
    Cancel = 12,
};

struct AnalysisControllerSnapshot {
    std::int64_t generation = 0;
    std::uint64_t handle = 0;
};

struct AnalysisControllerStatus : AnalysisStoreStatus {
    std::size_t attachment_count = 0;
    std::uint64_t queued = 0;
    std::uint64_t dropped = 0;
};

struct AnalysisControllerRequest {
    AnalysisControllerCommand command =
        AnalysisControllerCommand::Status;
    std::int64_t generation = 0;
    PairKey pair{};
    PairCategory category = PairCategory::UNKNOWN;
    ObservationKey observation{};
    AnalysisControllerSnapshot snapshot{};
    std::filesystem::path destination;
};

struct AnalysisControllerReply {
    AnalysisControlOutcome outcome =
        AnalysisControlOutcome::Failure;
    AnalysisStoreFailure failure =
        AnalysisStoreFailure::None;
    std::int32_t platform_result_code = 0;
    AnalysisControllerStatus status{};
    AnalysisControllerSnapshot snapshot{};
    ClearResult clear_result = ClearResult::CLEARED;
    std::string preview_tsv;
    std::uint64_t preview_pair_count = 0;
    std::uint64_t preview_observation_count = 0;

    bool acked() const noexcept {
        return outcome == AnalysisControlOutcome::Ack &&
            failure == AnalysisStoreFailure::None;
    }
};

class AnalysisQueueAttachment {
public:
    virtual ~AnalysisQueueAttachment() = default;
    virtual DWORD process_id() const noexcept = 0;
    virtual std::uint64_t process_creation() const noexcept = 0;
    virtual bool alive() const noexcept = 0;
    virtual bool publish_permit(
        std::int64_t generation,
        bool enabled,
        std::uint64_t heartbeat_ms) noexcept = 0;
    virtual bool refresh_heartbeat(
        std::uint64_t heartbeat_ms) noexcept = 0;
    virtual bool disable() noexcept = 0;
    virtual AnalysisReadResult read(
        AnalysisQueuedObservation* output,
        std::uint64_t now_ms) noexcept = 0;
    virtual std::uint64_t dropped() const noexcept = 0;
    virtual std::uint64_t queued() const noexcept = 0;
    virtual bool discard_all() noexcept = 0;
};

class SystemAnalysisQueueAttachment
    final : public AnalysisQueueAttachment {
public:
    static std::unique_ptr<SystemAnalysisQueueAttachment> open(
        DWORD process_id,
        std::uint64_t process_creation) {
        try {
            std::unique_ptr<SystemAnalysisQueueAttachment> result(
                new SystemAnalysisQueueAttachment(
                    process_id, process_creation));
            if (!result->view_.open()) return nullptr;
            result->process_ = OpenProcess(
                SYNCHRONIZE,
                FALSE,
                process_id);
            if (!result->process_) return nullptr;
            return result;
        } catch (const std::bad_alloc&) {
            return nullptr;
        }
    }

    ~SystemAnalysisQueueAttachment() override {
        if (process_) CloseHandle(process_);
    }

    DWORD process_id() const noexcept override {
        return process_id_;
    }

    std::uint64_t process_creation() const noexcept override {
        return creation_;
    }

    bool alive() const noexcept override {
        return process_ &&
            WaitForSingleObject(
                process_, 0) == WAIT_TIMEOUT;
    }

    bool publish_permit(
        std::int64_t generation,
        bool enabled,
        std::uint64_t heartbeat_ms) noexcept override {
        return view_.publish_permit(
            generation, enabled, heartbeat_ms);
    }

    bool refresh_heartbeat(
        std::uint64_t heartbeat_ms) noexcept override {
        return view_.refresh_heartbeat(heartbeat_ms);
    }

    bool disable() noexcept override {
        return view_.disable();
    }

    AnalysisReadResult read(
        AnalysisQueuedObservation* output,
        std::uint64_t now_ms) noexcept override {
        return view_.read(output, now_ms);
    }

    std::uint64_t dropped() const noexcept override {
        return view_.dropped();
    }

    std::uint64_t queued() const noexcept override {
        return view_.queued();
    }

    bool discard_all() noexcept override {
        return view_.discard_all();
    }

private:
    SystemAnalysisQueueAttachment(
        DWORD process_id,
        std::uint64_t process_creation)
        : process_id_(process_id),
          creation_(process_creation),
          view_(process_id, process_creation) {}

    DWORD process_id_ = 0;
    std::uint64_t creation_ = 0;
    AnalysisCollectorView view_;
    HANDLE process_ = nullptr;
};

class AnalysisController {
public:
    static constexpr std::size_t kMaximumAttachments = 64;

    AnalysisController(const AnalysisController&) = delete;
    AnalysisController& operator=(
        const AnalysisController&) = delete;

    ~AnalysisController() {
        revoke_all();
    }

    static std::unique_ptr<AnalysisController> open(
        const std::filesystem::path& root,
        const AnalysisClock& clock,
        AnalysisIoFaults* io_faults = nullptr) {
        try {
            std::unique_ptr<AnalysisStore> store =
                AnalysisStore::open(root, clock, io_faults);
            return store
                ? std::unique_ptr<AnalysisController>(
                    new AnalysisController(
                        std::move(store), clock))
                : nullptr;
        } catch (const std::bad_alloc&) {
            return nullptr;
        }
    }

    AnalysisControllerStatus status() const {
        AnalysisControllerStatus result{};
        const auto state = store_->status();
        static_cast<AnalysisStoreStatus&>(result) = state;
        if (runtime_failure_ !=
                AnalysisStoreFailure::None) {
            result.failure = runtime_failure_;
            result.platform_result_code =
                runtime_platform_result_;
            result.collecting = false;
        }
        result.attachment_count = attachments_.size();
        for (const auto& attachment : attachments_) {
            result.queued += attachment.attachment->queued();
            result.dropped +=
                attachment.attachment->dropped();
        }
        return result;
    }

    AnalysisSnapshot snapshot() const {
        return store_->snapshot();
    }

    bool attach(
        DWORD process_id,
        std::uint64_t process_creation) {
        auto attachment =
            SystemAnalysisQueueAttachment::open(
                process_id, process_creation);
        if (!attachment) return false;
        return attach(std::move(attachment));
    }

    bool attach(
        std::unique_ptr<AnalysisQueueAttachment> attachment) {
        try {
            if (!attachment ||
                attachment->process_id() == 0 ||
                attachment->process_creation() == 0) {
                return false;
            }
            reap_finished();
            if (attachments_.size() >=
                kMaximumAttachments) {
                return false;
            }
            for (const auto& current : attachments_) {
                if (current.attachment->process_id() ==
                        attachment->process_id() &&
                    current.attachment->process_creation() ==
                        attachment->process_creation()) {
                    return true;
                }
            }
            const auto state = status();
            if (!attachment->publish_permit(
                    state.generation,
                    state.collecting,
                    GetTickCount64())) {
                attachment->disable();
                return false;
            }
            attachments_.push_back(Attachment{
                std::move(attachment),
                0,
            });
            attachments_.back().last_dropped =
                attachments_.back().attachment->dropped();
            return true;
        } catch (const std::bad_alloc&) {
            return false;
        }
    }

    bool has_enabled_capture() const noexcept {
        return status().collecting;
    }

    AnalysisStoreActionResult drain(
        std::uint64_t now_ms) {
        const auto state = status();
        if (!state.collecting) {
            const bool discarded = discard_all();
            if (!discarded) {
                return action_result(
                    AnalysisStoreFailure::IoError,
                    static_cast<std::int32_t>(
                        E_UNEXPECTED));
            }
            if (state.failure !=
                AnalysisStoreFailure::None) {
                return action_result(
                    state.failure,
                    state.platform_result_code);
            }
            return {};
        }
        if (has_drain_time_ &&
            (now_ms < last_drain_ms_ ||
                now_ms - last_drain_ms_ <
                    kAnalysisBatchIntervalMs)) {
            return {};
        }
        has_drain_time_ = true;
        last_drain_ms_ = now_ms;

        for (const auto& attachment : attachments_) {
            if (!attachment.attachment->alive() ||
                !attachment.attachment->refresh_heartbeat(
                    now_ms)) {
                if (attachment.attachment->alive()) {
                    const auto failure = action_result(
                        AnalysisStoreFailure::IoError,
                        static_cast<std::int32_t>(
                            E_UNEXPECTED));
                    fail_closed(failure);
                    return failure;
                }
            }
        }
        std::size_t processed = 0;
        std::size_t checked_empty = 0;
        while (!attachments_.empty() &&
            processed <
                kAnalysisBatchCapacity &&
            checked_empty < attachments_.size()) {
            const auto index =
                next_attachment_ % attachments_.size();
            auto& attachment = attachments_[index];
            next_attachment_ =
                (next_attachment_ + 1) %
                    attachments_.size();
            if (!attachment.attachment->alive()) {
                attachment.attachment->discard_all();
                ++checked_empty;
                continue;
            }
            AnalysisQueuedObservation queued{};
            const auto read =
                attachment.attachment->read(
                    &queued, now_ms);
            if (read == AnalysisReadResult::Empty) {
                ++checked_empty;
                continue;
            }
            if (read != AnalysisReadResult::Read) {
                const auto failure = action_result(
                    AnalysisStoreFailure::IoError,
                    static_cast<std::int32_t>(
                        E_UNEXPECTED));
                fail_closed(failure);
                return failure;
            }
            checked_empty = 0;
            ++processed;
            ObservationKey key;
            if (queued.generation !=
                    status().generation ||
                !decode_analysis_observation(
                    queued, &key)) {
                continue;
            }
            const auto observed = store_->observe(
                queued.generation,
                key,
                clock_.wall_utc_ms());
            if (!observed.ok()) {
                fail_closed(observed);
                return observed;
            }
        }
        const auto dropped =
            note_drops();
        if (!dropped.ok()) {
            fail_closed(dropped);
            return dropped;
        }
        reap_finished();
        return {};
    }

    AnalysisControllerReply execute(
        const AnalysisControllerRequest& request,
        std::uint64_t now_ms = GetTickCount64()) {
        AnalysisControllerReply reply;
        switch (request.command) {
        case AnalysisControllerCommand::Status:
            reply.outcome = AnalysisControlOutcome::Ack;
            break;
        case AnalysisControllerCommand::Enable:
            enable(request, now_ms, &reply);
            break;
        case AnalysisControllerCommand::Disable:
            disable(request, now_ms, &reply);
            break;
        case AnalysisControllerCommand::ClearAndDisable:
            clear(request, now_ms, &reply);
            break;
        case AnalysisControllerCommand::ConfirmPair:
            set_store_result(
                store_->confirm_pair(
                    request.generation,
                    request.pair,
                    clock_.wall_utc_ms()),
                &reply);
            break;
        case AnalysisControllerCommand::EditCategory:
            set_store_result(
                store_->edit_category(
                    request.generation,
                    request.pair,
                    request.category),
                &reply);
            break;
        case AnalysisControllerCommand::DeletePair:
            set_store_result(
                store_->delete_pair(
                    request.generation,
                    request.pair),
                &reply);
            break;
        case AnalysisControllerCommand::DeleteObservation:
            set_store_result(
                store_->delete_observation(
                    request.generation,
                    request.observation),
                &reply);
            break;
        case AnalysisControllerCommand::Prepare:
            prepare(&reply);
            break;
        case AnalysisControllerCommand::Preview:
            preview(request, &reply);
            break;
        case AnalysisControllerCommand::Save:
            save(request, &reply);
            break;
        case AnalysisControllerCommand::Cancel:
            cancel(request, &reply);
            break;
        default:
            reply.failure =
                AnalysisStoreFailure::InvalidContent;
            reply.platform_result_code =
                static_cast<std::int32_t>(
                    E_INVALIDARG);
        }
        reply.status = status();
        return reply;
    }

private:
    struct Attachment {
        std::unique_ptr<AnalysisQueueAttachment> attachment;
        std::uint64_t last_dropped = 0;
        std::uint64_t observed_dropped = 0;
    };

    struct DetachedSnapshot {
        AnalysisControllerSnapshot identity;
        std::string bytes;
        std::uint64_t pair_count = 0;
        std::uint64_t observation_count = 0;
        bool valid = false;
    };

    AnalysisController(
        std::unique_ptr<AnalysisStore> store,
        const AnalysisClock& clock)
        : store_(std::move(store)),
          clock_(clock) {}

    static AnalysisStoreActionResult action_result(
        AnalysisStoreFailure failure,
        std::int32_t platform_result_code = 0) {
        return AnalysisStoreActionResult{
            failure,
            platform_result_code,
        };
    }

    void set_store_result(
        const AnalysisStoreActionResult& result,
        AnalysisControllerReply* reply) {
        if (!reply) return;
        reply->failure = result.failure;
        reply->platform_result_code =
            result.platform_result_code;
        reply->outcome = result.ok()
            ? AnalysisControlOutcome::Ack
            : AnalysisControlOutcome::Failure;
        if (!result.ok()) {
            const auto state = store_->status();
            if (state.failure !=
                AnalysisStoreFailure::None) {
                fail_closed(result);
            }
        }
    }

    void enable(
        const AnalysisControllerRequest&,
        std::uint64_t now_ms,
        AnalysisControllerReply* reply) {
        const auto result = store_->enable();
        if (!result.ok()) {
            set_store_result(result, reply);
            return;
        }
        runtime_failure_ =
            AnalysisStoreFailure::None;
        runtime_platform_result_ = 0;
        has_drain_time_ = false;
        const auto state = store_->status();
        bool published = true;
        for (auto& attachment : attachments_) {
            attachment.last_dropped =
                attachment.attachment->dropped();
            if (!attachment.attachment->publish_permit(
                    state.generation, true, now_ms)) {
                attachment.attachment->disable();
                published = false;
            }
        }
        if (!published) {
            const auto failure = action_result(
                AnalysisStoreFailure::IoError,
                static_cast<std::int32_t>(
                    E_UNEXPECTED));
            fail_closed(failure);
            set_store_result(failure, reply);
            return;
        }
        set_store_result({}, reply);
    }

    bool revoke_all() noexcept {
        bool revoked = true;
        for (auto& attachment : attachments_) {
            if (!attachment.attachment->disable()) {
                revoked = false;
            }
            if (!attachment.attachment->discard_all()) {
                revoked = false;
            } else {
                attachment.last_dropped =
                    attachment.attachment->dropped();
            }
        }
        return revoked;
    }

    bool discard_all() noexcept {
        bool discarded = true;
        for (auto& attachment : attachments_) {
            if (!attachment.attachment->discard_all()) {
                discarded = false;
            } else {
                attachment.last_dropped =
                    attachment.attachment->dropped();
            }
        }
        return discarded;
    }

    void disable(
        const AnalysisControllerRequest&,
        std::uint64_t,
        AnalysisControllerReply* reply) {
        const bool revoked = revoke_all();
        const auto result = store_->disable();
        if (!result.ok()) {
            fail_closed(result);
            set_store_result(result, reply);
            return;
        }
        if (!revoked) {
            const auto failure = action_result(
                AnalysisStoreFailure::IoError,
                static_cast<std::int32_t>(
                    E_UNEXPECTED));
            fail_closed(failure);
            set_store_result(failure, reply);
            return;
        }
        runtime_failure_ =
            AnalysisStoreFailure::None;
        runtime_platform_result_ = 0;
        set_store_result({}, reply);
    }

    void clear(
        const AnalysisControllerRequest&,
        std::uint64_t,
        AnalysisControllerReply* reply) {
        const bool revoked = revoke_all();
        const auto result =
            store_->clear_and_disable();
        reply->clear_result = result.clear_result;
        if (!result.ok()) {
            fail_closed(result);
            set_store_result(result, reply);
            return;
        }
        if (!revoked) {
            const auto failure = action_result(
                AnalysisStoreFailure::IoError,
                static_cast<std::int32_t>(
                    E_UNEXPECTED));
            fail_closed(failure);
            set_store_result(failure, reply);
            return;
        }
        runtime_failure_ =
            AnalysisStoreFailure::None;
        runtime_platform_result_ = 0;
        detached_snapshot_.valid = false;
        set_store_result({}, reply);
    }

    void prepare(AnalysisControllerReply* reply) {
        if (!reply) return;
        if (detached_snapshot_.valid) {
            reply->outcome =
                AnalysisControlOutcome::Busy;
            return;
        }
        const auto state = status();
        if (state.failure !=
            AnalysisStoreFailure::None) {
            reply->failure = state.failure;
            reply->platform_result_code =
                state.platform_result_code;
            reply->outcome =
                AnalysisControlOutcome::Failure;
            return;
        }
        try {
            const auto snapshot = store_->snapshot();
            detached_snapshot_.identity = {
                snapshot.control.generation,
                random_snapshot_handle(),
            };
            detached_snapshot_.bytes =
                AnalysisCodec::encode(snapshot);
            detached_snapshot_.pair_count =
                snapshot.pairs.size();
            detached_snapshot_.observation_count =
                snapshot.observations.size();
            detached_snapshot_.valid = true;
            reply->snapshot =
                detached_snapshot_.identity;
            reply->preview_pair_count =
                detached_snapshot_.pair_count;
            reply->preview_observation_count =
                detached_snapshot_.observation_count;
            reply->outcome =
                AnalysisControlOutcome::Ack;
        } catch (const std::bad_alloc&) {
            detached_snapshot_.valid = false;
            reply->failure =
                AnalysisStoreFailure::IoError;
            reply->platform_result_code =
                static_cast<std::int32_t>(
                    E_OUTOFMEMORY);
            reply->outcome =
                AnalysisControlOutcome::Failure;
        } catch (...) {
            detached_snapshot_.valid = false;
            reply->failure =
                AnalysisStoreFailure::InvalidSnapshot;
            reply->platform_result_code = 0;
            reply->outcome =
                AnalysisControlOutcome::Failure;
        }
    }

    bool snapshot_matches(
        const AnalysisControllerSnapshot& snapshot) const {
        return detached_snapshot_.valid &&
            detached_snapshot_.identity.generation ==
                snapshot.generation &&
            detached_snapshot_.identity.handle ==
                snapshot.handle &&
            snapshot.handle != 0 &&
            snapshot.generation > 0;
    }

    void preview(
        const AnalysisControllerRequest& request,
        AnalysisControllerReply* reply) {
        if (!reply) return;
        if (!snapshot_matches(request.snapshot)) {
            reply->failure =
                AnalysisStoreFailure::GenerationMismatch;
            reply->outcome =
                AnalysisControlOutcome::Failure;
            return;
        }
        try {
            reply->snapshot =
                detached_snapshot_.identity;
            reply->preview_tsv =
                detached_snapshot_.bytes;
            reply->preview_pair_count =
                detached_snapshot_.pair_count;
            reply->preview_observation_count =
                detached_snapshot_.observation_count;
            reply->outcome =
                AnalysisControlOutcome::Ack;
        } catch (const std::bad_alloc&) {
            reply->failure =
                AnalysisStoreFailure::IoError;
            reply->platform_result_code =
                static_cast<std::int32_t>(
                    E_OUTOFMEMORY);
            reply->outcome =
                AnalysisControlOutcome::Failure;
        }
    }

    void save(
        const AnalysisControllerRequest& request,
        AnalysisControllerReply* reply) {
        if (!reply) return;
        if (!snapshot_matches(request.snapshot)) {
            reply->failure =
                AnalysisStoreFailure::GenerationMismatch;
            reply->outcome =
                AnalysisControlOutcome::Failure;
            return;
        }
        const auto saved =
            save_snapshot(
                request.destination,
                detached_snapshot_.bytes);
        if (!saved.ok()) {
            set_store_result(saved, reply);
            return;
        }
        detached_snapshot_.valid = false;
        set_store_result({}, reply);
    }

    void cancel(
        const AnalysisControllerRequest& request,
        AnalysisControllerReply* reply) {
        if (!reply) return;
        if (!snapshot_matches(request.snapshot)) {
            reply->failure =
                AnalysisStoreFailure::GenerationMismatch;
            reply->outcome =
                AnalysisControlOutcome::Failure;
            return;
        }
        detached_snapshot_.valid = false;
        set_store_result({}, reply);
    }

    AnalysisStoreActionResult note_drops() {
        const auto state = store_->status();
        if (!state.enabled ||
            state.failure !=
                AnalysisStoreFailure::None ||
            runtime_failure_ !=
                AnalysisStoreFailure::None) {
            return {};
        }
        std::int64_t total = 0;
        for (auto& attachment : attachments_) {
            const auto current =
                attachment.attachment->dropped();
            attachment.observed_dropped = current;
            if (current <
                attachment.last_dropped) {
                continue;
            }
            const auto delta =
                current - attachment.last_dropped;
            const auto remaining =
                static_cast<std::uint64_t>(
                    (std::numeric_limits<
                        std::int64_t>::max)()) -
                static_cast<std::uint64_t>(total);
            total += static_cast<std::int64_t>(
                std::min(delta, remaining));
        }
        if (total == 0) {
            for (auto& attachment : attachments_) {
                attachment.last_dropped =
                    attachment.observed_dropped;
            }
            return {};
        }
        const auto noted =
            store_->note_dropped(
                state.generation, total);
        if (!noted.ok()) return noted;
        for (auto& attachment : attachments_) {
            attachment.last_dropped =
                attachment.observed_dropped;
        }
        return {};
    }

    void fail_closed(
        const AnalysisStoreActionResult& failure) {
        if (failure.ok()) return;
        runtime_failure_ = failure.failure;
        runtime_platform_result_ =
            failure.platform_result_code;
        revoke_all();
    }

    void reap_finished() {
        attachments_.erase(
            std::remove_if(
                attachments_.begin(),
                attachments_.end(),
                [](const Attachment& value) {
                    return !value.attachment->alive() &&
                        value.attachment->queued() == 0;
                }),
            attachments_.end());
        if (!attachments_.empty()) {
            next_attachment_ %=
                attachments_.size();
        } else {
            next_attachment_ = 0;
        }
    }

    static std::uint64_t random_snapshot_handle() noexcept {
        std::uint64_t value = 0;
        for (std::size_t attempt = 0;
                attempt < 4;
                ++attempt) {
            if (BCryptGenRandom(
                    nullptr,
                    reinterpret_cast<PUCHAR>(&value),
                    static_cast<ULONG>(sizeof(value)),
                    BCRYPT_USE_SYSTEM_PREFERRED_RNG) ==
                    S_OK &&
                value != 0) {
                return value;
            }
        }
        static volatile LONG64 fallback = 0;
        value =
            static_cast<std::uint64_t>(
                InterlockedIncrement64(&fallback)) ^
            static_cast<std::uint64_t>(
                GetTickCount64()) ^
            (static_cast<std::uint64_t>(
                GetCurrentProcessId()) << 32);
        return value == 0 ? 1 : value;
    }

    static AnalysisStoreActionResult save_snapshot(
        const std::filesystem::path& destination,
        const std::string& bytes) {
        const auto path = destination.wstring();
        if (path.empty() ||
            !destination.is_absolute() ||
            path.find(L'\0') !=
                std::wstring::npos ||
            bytes.size() > kAnalysisMaxBytes) {
            return action_result(
                AnalysisStoreFailure::InvalidContent,
                static_cast<std::int32_t>(
                    E_INVALIDARG));
        }
        HANDLE file = INVALID_HANDLE_VALUE;
        std::filesystem::path stage;
        for (std::size_t attempt = 0;
                attempt < 16;
                ++attempt) {
            stage =
                destination.wstring() +
                L".liukai-analysis-" +
                std::to_wstring(
                    static_cast<unsigned long>(
                        GetCurrentProcessId())) +
                L"-" +
                std::to_wstring(
                    GetTickCount64() + attempt) +
                L".tmp";
            file = CreateFileW(
                stage.c_str(),
                GENERIC_WRITE,
                0,
                nullptr,
                CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
            if (file != INVALID_HANDLE_VALUE) break;
            if (GetLastError() !=
                ERROR_FILE_EXISTS) {
                return io_result(GetLastError());
            }
        }
        if (file == INVALID_HANDLE_VALUE) {
            return action_result(
                AnalysisStoreFailure::IoError,
                static_cast<std::int32_t>(
                    HRESULT_FROM_WIN32(
                        ERROR_ALREADY_EXISTS)));
        }
        std::size_t written = 0;
        bool success = true;
        DWORD error = ERROR_SUCCESS;
        while (written < bytes.size() && success) {
            const auto remaining =
                bytes.size() - written;
            const DWORD chunk =
                static_cast<DWORD>(
                    std::min<std::size_t>(
                        remaining,
                        static_cast<std::size_t>(
                            (std::numeric_limits<
                                DWORD>::max)())));
            DWORD count = 0;
            success = WriteFile(
                file,
                bytes.data() + written,
                chunk,
                &count,
                nullptr) != FALSE &&
                count != 0;
            if (!success) {
                error = GetLastError();
            } else {
                written += count;
            }
        }
        if (success &&
            (!FlushFileBuffers(file))) {
            success = false;
            error = GetLastError();
        }
        CloseHandle(file);
        if (success &&
            !MoveFileExW(
                stage.c_str(),
                destination.c_str(),
                MOVEFILE_REPLACE_EXISTING |
                    MOVEFILE_WRITE_THROUGH)) {
            success = false;
            error = GetLastError();
        }
        if (!success) {
            DeleteFileW(stage.c_str());
            return io_result(error);
        }
        return {};
    }

    static AnalysisStoreActionResult io_result(
        DWORD error) {
        const auto result =
            HRESULT_FROM_WIN32(error);
        AnalysisStoreFailure failure =
            AnalysisStoreFailure::IoError;
        if (error == ERROR_DISK_FULL ||
            error == ERROR_HANDLE_DISK_FULL) {
            failure = AnalysisStoreFailure::DiskFull;
        } else if (
            error == ERROR_ACCESS_DENIED ||
            error == ERROR_SHARING_VIOLATION ||
            error == ERROR_LOCK_VIOLATION) {
            failure =
                AnalysisStoreFailure::PermissionDenied;
        }
        return action_result(
            failure,
            static_cast<std::int32_t>(result));
    }

    std::unique_ptr<AnalysisStore> store_;
    const AnalysisClock& clock_;
    std::vector<Attachment> attachments_;
    std::size_t next_attachment_ = 0;
    bool has_drain_time_ = false;
    std::uint64_t last_drain_ms_ = 0;
    DetachedSnapshot detached_snapshot_{};
    AnalysisStoreFailure runtime_failure_ =
        AnalysisStoreFailure::None;
    std::int32_t runtime_platform_result_ = 0;
};

}  // namespace boshiamy::analysis

#endif
