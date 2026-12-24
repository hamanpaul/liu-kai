#ifndef LIUKAI_WINDOWS_ANALYSIS_CONTROLLER_HPP
#define LIUKAI_WINDOWS_ANALYSIS_CONTROLLER_HPP

#include "analysis_store.hpp"
#include "analysis_transport.hpp"

namespace boshiamy::analysis {

enum class AnalysisControlOutcome : std::uint32_t { Ack = 1, Busy = 2, Failure = 3 };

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
    AnalysisControllerCommand command = AnalysisControllerCommand::Status;
    std::int64_t generation = 0;
    PairKey pair{};
    PairCategory category = PairCategory::UNKNOWN;
    ObservationKey observation{};
    AnalysisControllerSnapshot snapshot{};
    std::filesystem::path destination;
};

struct AnalysisControllerReply : AnalysisStoreActionResult {
    AnalysisControlOutcome outcome = AnalysisControlOutcome::Failure;
    AnalysisControllerStatus status{};
    AnalysisControllerSnapshot snapshot{};
    ClearResult clear_result = ClearResult::CLEARED;
    std::string preview_tsv;
    std::uint64_t preview_pair_count = 0;
    std::uint64_t preview_observation_count = 0;

    bool acked() const noexcept { return outcome == AnalysisControlOutcome::Ack && ok(); }
};

/** 收集端對一個輸入法程序的連線；測試以覆寫代替真正的共享記憶體。 */
class AnalysisQueueAttachment {
public:
    explicit AnalysisQueueAttachment(DWORD process_id = 0, std::uint64_t process_creation = 0) noexcept
        : process_id_(process_id), process_creation_(process_creation), view_(process_id, process_creation) {}
    virtual ~AnalysisQueueAttachment() = default;

    bool open() noexcept {
        if (view_.open()) process_.reset(OpenProcess(SYNCHRONIZE, FALSE, process_id_));
        return process_ != nullptr;
    }

    virtual DWORD process_id() const noexcept { return process_id_; }
    virtual std::uint64_t process_creation() const noexcept { return process_creation_; }
    virtual bool alive() const noexcept { return WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT; }
    virtual bool publish_permit(std::int64_t generation, bool enabled, std::uint64_t heartbeat_ms) noexcept {
        return view_.publish_permit(generation, enabled, heartbeat_ms);
    }
    virtual bool refresh_heartbeat(std::uint64_t heartbeat_ms) noexcept {
        return view_.refresh_heartbeat(heartbeat_ms);
    }
    virtual bool disable() noexcept { return view_.disable(); }
    virtual AnalysisReadResult read(AnalysisQueuedObservation* output, std::uint64_t now_ms) noexcept {
        return view_.read(output, now_ms);
    }
    virtual std::uint64_t dropped() const noexcept { return view_.dropped(); }
    virtual std::uint64_t queued() const noexcept { return view_.queued(); }
    virtual bool discard_all() noexcept { return view_.discard_all(); }

private:
    DWORD process_id_;
    std::uint64_t process_creation_;
    AnalysisCollectorView view_;
    win32::Handle process_;
};

/** 收集端：依序讀取各程序的佇列寫進儲存區，並處理設定視窗的命令。任何異常都先關掉所有佇列再回報。 */
class AnalysisController {
public:
    static constexpr std::size_t kMaximumAttachments = 64;

    AnalysisController(const AnalysisController&) = delete;
    AnalysisController& operator=(const AnalysisController&) = delete;
    ~AnalysisController() { revoke_all(); }

    static std::unique_ptr<AnalysisController> open(
        const std::filesystem::path& root, const AnalysisClock& clock, AnalysisIoFaults* io_faults = nullptr) {
        try {
            return std::unique_ptr<AnalysisController>(
                new AnalysisController(AnalysisStore::open(root, clock, io_faults), clock));
        } catch (const std::bad_alloc&) {
            return nullptr;
        }
    }

    AnalysisControllerStatus status() const {
        AnalysisControllerStatus result{store_->status()};
        if (!runtime_failure_.ok()) {
            static_cast<AnalysisStoreActionResult&>(result) = runtime_failure_;
            result.collecting = false;
        }
        result.attachment_count = attachments_.size();
        for (const auto& attachment : attachments_) {
            result.queued += attachment.queue->queued();
            result.dropped += attachment.queue->dropped() + attachment.unsaved;
        }
        return result;
    }

    AnalysisSnapshot snapshot() const { return store_->snapshot(); }

    bool attach(DWORD process_id, std::uint64_t process_creation) {
        std::unique_ptr<AnalysisQueueAttachment> queue(
            new (std::nothrow) AnalysisQueueAttachment(process_id, process_creation));
        return queue && queue->open() && attach(std::move(queue));
    }

    bool attach(std::unique_ptr<AnalysisQueueAttachment> queue) {
        if (!queue || !queue->process_id() || !queue->process_creation()) return false;
        try {
            reap_finished();
            if (attachments_.size() >= kMaximumAttachments) return false;
            for (const auto& current : attachments_)
                if (current.queue->process_id() == queue->process_id() &&
                    current.queue->process_creation() == queue->process_creation())
                    return true;
            const auto state = status();
            if (!queue->publish_permit(state.generation, state.collecting, GetTickCount64())) {
                queue->disable();
                return false;
            }
            const auto dropped = queue->dropped();
            attachments_.push_back({std::move(queue), dropped});
            return true;
        } catch (const std::bad_alloc&) {
            return false;
        }
    }

    AnalysisStoreActionResult drain(std::uint64_t now_ms) {
        const auto state = status();
        if (!state.collecting) return discard_all() ? state : kUnexpected;
        if (last_drain_ms_ && (now_ms < *last_drain_ms_ || now_ms - *last_drain_ms_ < kAnalysisBatchIntervalMs))
            return {};
        last_drain_ms_ = now_ms;

        for (const auto& [queue, last_dropped, unsaved] : attachments_)
            if (queue->alive() && !queue->refresh_heartbeat(now_ms) && queue->alive()) return fail_closed(kUnexpected);

        std::vector<AnalysisObserved> batch;
        std::vector<std::uint64_t*> later; // 第一筆觀察之後讀出的，各自屬於哪個佇列的 unsaved。
        std::size_t retry_from = next_attachment_;
        bool readable = true;
        std::size_t processed = 0;
        std::size_t idle = 0;
        while (processed < kAnalysisBatchCapacity && idle < attachments_.size()) {
            auto& attachment = attachments_[next_attachment_];
            auto& queue = *attachment.queue;
            next_attachment_ = (next_attachment_ + 1) % attachments_.size();
            if (!queue.alive()) {
                queue.discard_all();
                ++idle;
                continue;
            }
            AnalysisQueuedObservation queued;
            const auto read = queue.read(&queued, now_ms);
            if (read == AnalysisReadResult::Empty) {
                ++idle;
                continue;
            }
            readable = read == AnalysisReadResult::Read;
            if (!readable) break;
            idle = 0;
            ++processed;
            if (batch.empty()) retry_from = next_attachment_;
            else later.push_back(&attachment.unsaved);
            ObservationKey key;
            if (queued.generation == state.generation && decode_analysis_observation(queued, &key))
                batch.push_back({std::move(key), clock_.wall_utc_ms()});
        }
        // 佇列毀損時，已經讀出的觀察仍要先存下來。
        const auto observed = store_->observe(state.generation, batch);
        if (!observed.ok()) {
            // 與逐筆存檔相同：停在第一筆，其餘視同仍在佇列裡，隨佇列關閉算成丟失。
            for (auto* unsaved : later) ++*unsaved;
            next_attachment_ = retry_from;
            return fail_closed(observed);
        }
        if (!readable) return fail_closed(kUnexpected);
        const auto noted = note_drops();
        if (!noted.ok()) return fail_closed(noted);
        reap_finished();
        return {};
    }

    AnalysisControllerReply execute(const AnalysisControllerRequest& request, std::uint64_t now_ms = GetTickCount64()) {
        AnalysisControllerReply reply;
        reply.outcome = AnalysisControlOutcome::Ack;
        const auto result = perform(request, now_ms, reply);
        static_cast<AnalysisStoreActionResult&>(reply) = result;
        if (!result.ok()) reply.outcome = AnalysisControlOutcome::Failure;
        reply.status = status();
        return reply;
    }

private:
    struct Attachment {
        std::unique_ptr<AnalysisQueueAttachment> queue;
        std::uint64_t last_dropped;
        std::uint64_t unsaved = 0; // 讀出後沒能存檔的筆數；佇列自己的丟失計數不含這些。
    };

    static constexpr AnalysisStoreActionResult kUnexpected{AnalysisStoreFailure::IoError, E_UNEXPECTED};

    AnalysisController(std::unique_ptr<AnalysisStore> store, const AnalysisClock& clock)
        : store_(std::move(store)), clock_(clock) {}

    AnalysisStoreActionResult perform(
        const AnalysisControllerRequest& request, std::uint64_t now_ms, AnalysisControllerReply& reply) {
        switch (request.command) {
        case AnalysisControllerCommand::Status:
            return {};
        case AnalysisControllerCommand::Enable:
            return enable(now_ms);
        case AnalysisControllerCommand::Disable:
        case AnalysisControllerCommand::ClearAndDisable:
            return stop(request.command == AnalysisControllerCommand::ClearAndDisable, reply);
        case AnalysisControllerCommand::ConfirmPair:
            return stored(store_->confirm_pair(request.generation, request.pair, clock_.wall_utc_ms()));
        case AnalysisControllerCommand::EditCategory:
            return stored(store_->edit_category(request.generation, request.pair, request.category));
        case AnalysisControllerCommand::DeletePair:
            return stored(store_->delete_pair(request.generation, request.pair));
        case AnalysisControllerCommand::DeleteObservation:
            return stored(store_->delete_observation(request.generation, request.observation));
        case AnalysisControllerCommand::Prepare:
            return prepare(reply);
        case AnalysisControllerCommand::Preview:
        case AnalysisControllerCommand::Save:
        case AnalysisControllerCommand::Cancel:
            return use_prepared(request, reply);
        }
        return {AnalysisStoreFailure::InvalidContent, E_INVALIDARG};
    }

    /** 儲存區本身已經失效時，連同所有佇列一起關閉。 */
    AnalysisStoreActionResult stored(const AnalysisStoreActionResult& result) {
        return result.ok() || store_->status().ok() ? result : fail_closed(result);
    }

    AnalysisStoreActionResult fail_closed(const AnalysisStoreActionResult& failure) {
        runtime_failure_ = failure;
        revoke_all();
        return failure;
    }

    AnalysisStoreActionResult enable(std::uint64_t now_ms) {
        const auto result = store_->enable();
        if (!result.ok()) return stored(result);
        runtime_failure_ = {};
        last_drain_ms_.reset();
        bool published = true;
        for (auto& [queue, last_dropped, unsaved] : attachments_) {
            last_dropped = queue->dropped();
            if (queue->publish_permit(store_->status().generation, true, now_ms)) continue;
            queue->disable();
            published = false;
        }
        return published ? result : fail_closed(kUnexpected);
    }

    AnalysisStoreActionResult stop(bool clear, AnalysisControllerReply& reply) {
        const bool revoked = revoke_all();
        AnalysisStoreActionResult result;
        if (clear) {
            const auto cleared = store_->clear_and_disable();
            reply.clear_result = cleared.clear_result;
            result = cleared;
        } else {
            result = store_->disable();
        }
        if (!result.ok()) return fail_closed(result);
        if (!revoked) return fail_closed(kUnexpected);
        runtime_failure_ = {};
        if (clear) prepared_.reset();
        return {};
    }

    bool revoke_all() noexcept {
        bool revoked = true;
        for (auto& attachment : attachments_) revoked = attachment.queue->disable() && revoked;
        return discard_all() && revoked;
    }

    bool discard_all() noexcept {
        bool discarded = true;
        for (auto& [queue, last_dropped, unsaved] : attachments_) {
            if (queue->discard_all()) last_dropped = queue->dropped();
            else discarded = false;
        }
        return discarded;
    }

    /** 固定一份快照供預覽與存檔；同時只能有一份。 */
    AnalysisStoreActionResult prepare(AnalysisControllerReply& reply) {
        if (prepared_) {
            reply.outcome = AnalysisControlOutcome::Busy;
            return {};
        }
        const auto state = status();
        if (!state.ok()) return state;
        try {
            const auto snapshot = store_->snapshot();
            auto bytes = AnalysisCodec::encode(snapshot);
            static std::atomic<std::uint64_t> sequence{0};
            reply.snapshot = {snapshot.control.generation,
                doctor::detail::random_producer_id(++sequence, GetCurrentProcessId())};
            reply.preview_pair_count = snapshot.pairs.size();
            reply.preview_observation_count = snapshot.observations.size();
            prepared_ = reply;
            prepared_->preview_tsv = std::move(bytes);
            return {};
        } catch (const std::bad_alloc&) {
            return {AnalysisStoreFailure::IoError, E_OUTOFMEMORY};
        } catch (...) {
            return {AnalysisStoreFailure::InvalidSnapshot};
        }
    }

    AnalysisStoreActionResult use_prepared(const AnalysisControllerRequest& request, AnalysisControllerReply& reply) {
        if (!prepared_ || prepared_->snapshot.generation != request.snapshot.generation ||
            prepared_->snapshot.handle != request.snapshot.handle)
            return {AnalysisStoreFailure::GenerationMismatch};
        if (request.command == AnalysisControllerCommand::Preview) {
            try {
                reply = *prepared_;
                return {};
            } catch (const std::bad_alloc&) {
                return {AnalysisStoreFailure::IoError, E_OUTOFMEMORY};
            }
        }
        if (request.command == AnalysisControllerCommand::Save) {
            const auto saved = save(request.destination, prepared_->preview_tsv);
            if (!saved.ok()) return stored(saved);
        }
        prepared_.reset();
        return {};
    }

    AnalysisStoreActionResult note_drops() {
        std::int64_t total = 0;
        for (auto& [queue, last_dropped, unsaved] : attachments_) {
            const auto current = queue->dropped();
            const auto room = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() - total);
            if (current > last_dropped) total += std::min(current - last_dropped, room);
            last_dropped = current;
        }
        return total ? store_->note_dropped(store_->status().generation, total) : AnalysisStoreActionResult{};
    }

    void reap_finished() {
        const auto finished = [](const Attachment& value) { return !value.queue->alive() && !value.queue->queued(); };
        attachments_.erase(std::remove_if(attachments_.begin(), attachments_.end(), finished), attachments_.end());
        next_attachment_ %= std::max<std::size_t>(attachments_.size(), 1);
    }

    /** 使用者選的位置可能是雲端同步的 reparse point，因此不用儲存區那套嚴格的取代函式。 */
    static AnalysisStoreActionResult save(const std::filesystem::path& destination, const std::string& bytes) {
        if (!destination.is_absolute() || destination.native().find(L'\0') != std::wstring::npos)
            return {AnalysisStoreFailure::InvalidContent, E_INVALIDARG};
        namespace files = doctor::doctor_store_detail;
        for (int attempt = 0; attempt < 16; ++attempt) {
            const std::filesystem::path stage = destination.native() + L".liukai-analysis-" +
                std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64() + attempt) + L".tmp";
            const auto written = files::write_file_exact(stage, bytes, false);
            if (written.ok())
                return analysis_result(files::commit_stage(stage, destination, MOVEFILE_REPLACE_EXISTING));
            if (written.platform_result_code != HRESULT_FROM_WIN32(ERROR_FILE_EXISTS)) return analysis_result(written);
        }
        return {AnalysisStoreFailure::IoError, HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)};
    }

    std::unique_ptr<AnalysisStore> store_;
    const AnalysisClock& clock_;
    std::vector<Attachment> attachments_;
    std::size_t next_attachment_ = 0;
    std::optional<std::uint64_t> last_drain_ms_;
    std::optional<AnalysisControllerReply> prepared_;
    AnalysisStoreActionResult runtime_failure_;
};

}  // namespace boshiamy::analysis

#endif
