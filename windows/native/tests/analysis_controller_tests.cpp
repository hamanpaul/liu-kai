#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../analysis_controller.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace boshiamy::analysis;
using boshiamy::doctor::ScopeClass;
using boshiamy::doctor::ScopeObservation;
using boshiamy::doctor::ScopeToken;

namespace {

class ManualClock final : public AnalysisClock {
public:
    explicit ManualClock(std::int64_t now = 1'764'057'600'000)
        : now_(now) {}

    std::int64_t wall_utc_ms() const override { return now_; }
    void advance(std::int64_t delta) { now_ += delta; }

private:
    std::int64_t now_;
};

class ScriptedFaults final : public AnalysisIoFaults {
public:
    void fail_next(
        AnalysisIoOperation operation,
        AnalysisStoreFailure failure,
        std::int32_t platform_result_code = 0) {
        pending_[operation].push_back(
            AnalysisIoFault{failure, platform_result_code});
    }

    std::optional<AnalysisIoFault> before(
        AnalysisIoOperation operation) override {
        auto found = pending_.find(operation);
        if (found == pending_.end() || found->second.empty()) {
            return std::nullopt;
        }
        const auto result = found->second.front();
        found->second.pop_front();
        return result;
    }

private:
    std::map<
        AnalysisIoOperation,
        std::deque<AnalysisIoFault>> pending_;
};

class BlockingWritePendingFaults
    final : public AnalysisIoFaults {
public:
    void block_at_call(std::size_t call) noexcept {
        block_call_ = call;
        calls_.store(0);
        entered_.store(false);
        release_.store(false);
    }

    void wait_until_entered() const {
        while (!entered_.load()) Sleep(1);
    }

    void release() noexcept {
        release_.store(true);
    }

    std::optional<AnalysisIoFault> before(
        AnalysisIoOperation operation) override {
        if (operation ==
                AnalysisIoOperation::WritePending &&
            block_call_ != 0 &&
            ++calls_ == block_call_) {
            entered_.store(true);
            while (!release_.load()) Sleep(1);
        }
        return std::nullopt;
    }

private:
    std::size_t block_call_ = 0;
    std::atomic<std::size_t> calls_{0};
    std::atomic<bool> entered_{false};
    std::atomic<bool> release_{false};
};

class TempDirectory {
public:
    explicit TempDirectory(std::string_view name) {
        const auto base = fs::weakly_canonical(
            fs::temp_directory_path());
        path_ = base /
            (L"liu-kai-analysis-controller-" +
             std::to_wstring(
                 static_cast<unsigned long>(
                     GetCurrentProcessId())) +
             L"-" + std::to_wstring(GetTickCount64()) +
             L"-" + std::wstring(
                 name.begin(), name.end()));
        if (!fs::create_directories(path_)) {
            throw std::runtime_error(
                "Cannot create controller test directory");
        }
    }

    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

class InlineAttachment final : public AnalysisQueueAttachment {
public:
    InlineAttachment(
        DWORD process_id,
        std::uint64_t creation)
        : queue_(&storage_),
          process_id_(process_id),
          creation_(creation) {
        if (!queue_.initialize_if_empty()) {
            throw std::runtime_error(
                "Cannot initialize inline queue");
        }
    }

    ~InlineAttachment() override {
        if (publisher_.valid()) {
            (void)queue_.release_publisher(&publisher_);
        }
    }

    DWORD process_id() const noexcept override {
        return process_id_;
    }

    std::uint64_t process_creation() const noexcept override {
        return creation_;
    }

    bool alive() const noexcept override {
        return alive_;
    }

    bool publish_permit(
        std::int64_t generation,
        bool enabled,
        std::uint64_t heartbeat_ms) noexcept override {
        return queue_.publish_permit(
            generation, enabled, heartbeat_ms);
    }

    bool refresh_heartbeat(
        std::uint64_t heartbeat_ms) noexcept override {
        return queue_.refresh_heartbeat(heartbeat_ms);
    }

    bool disable() noexcept override {
        return queue_.disable();
    }

    AnalysisReadResult read(
        AnalysisQueuedObservation* output,
        std::uint64_t now_ms) noexcept override {
        return queue_.read(output, now_ms);
    }

    std::uint64_t dropped() const noexcept override {
        return queue_.dropped();
    }

    std::uint64_t queued() const noexcept override {
        return queue_.queued();
    }

    bool discard_all() noexcept override {
        return queue_.discard_all();
    }

    AnalysisCaptureContext capture(
        std::uint64_t now_ms) const noexcept {
        return queue_.capture(publisher_, now_ms);
    }

    AnalysisWriteResult offer(
        const AnalysisCaptureContext& context,
        const ObservationKey& observation,
        std::uint64_t now_ms) noexcept {
        return queue_.offer(
            context, observation, now_ms);
    }

    bool ordinary_scope() noexcept {
        ScopeObservation scope{};
        scope.context_available = true;
        scope.query_result = S_OK;
        scope.token_count = 1;
        scope.tokens[0] = ScopeToken::Default;
        return publisher_.valid()
            ? queue_.update_publisher(
                &publisher_, scope, true)
            : queue_.claim_publisher(
                scope, true, &publisher_);
    }

    void stop() noexcept { alive_ = false; }

private:
    AnalysisQueue::Storage storage_{};
    AnalysisQueue queue_;
    AnalysisPublisherToken publisher_{};
    DWORD process_id_;
    std::uint64_t creation_;
    bool alive_ = true;
};

ObservationKey no_match(std::string code) {
    return ObservationKey{
        ObservationKind::NO_MATCH,
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        CodeKind::LIU,
        Language::TRADITIONAL,
        std::move(code),
        std::nullopt,
    };
}

PairKey pair(
    std::string wrong = "synthetic-wrong",
    std::string correct = "synthetic-correct") {
    return PairKey{std::move(wrong), std::move(correct)};
}

bool write_bytes(
    const fs::path& path,
    const std::string& bytes) {
    std::error_code error;
    fs::create_directories(
        path.parent_path(), error);
    std::ofstream output(
        path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(
        bytes.data(),
        static_cast<std::streamsize>(
            bytes.size()));
    return static_cast<bool>(output);
}

AnalysisControllerRequest command(
    AnalysisControllerCommand value) {
    AnalysisControllerRequest result;
    result.command = value;
    return result;
}

static int test_generation_barrier_rejects_queued_and_late_items() {
    TempDirectory temporary("generation");
    ManualClock clock;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock);
    CHECK(controller);
    CHECK(!controller->status().enabled);

    auto attachment = std::make_unique<InlineAttachment>(
        71, 0x7100);
    auto* queue = attachment.get();
    CHECK(controller->attach(std::move(attachment)));
    CHECK(queue->ordinary_scope());

    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable), 10).acked());
    auto captured = queue->capture(10);
    CHECK(captured.valid());
    CHECK(queue->offer(
            captured, no_match("disabled-before-drain"), 10) ==
        AnalysisWriteResult::Written);
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Disable), 10).acked());
    CHECK(!controller->status().enabled);
    CHECK(queue->offer(
            captured, no_match("late-after-disable"), 10) ==
        AnalysisWriteResult::Disabled);
    CHECK(controller->drain(300).ok());
    CHECK(controller->snapshot().observations.empty());

    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable), 300).acked());
    captured = queue->capture(300);
    CHECK(captured.valid());
    CHECK(captured.generation ==
        controller->status().generation);
    CHECK(queue->offer(
            captured, no_match("accepted-new-generation"), 300) ==
        AnalysisWriteResult::Written);
    CHECK(controller->drain(550).ok());
    CHECK(controller->snapshot().observations.size() == 1);
    CHECK(controller->snapshot().observations[0].key.code_snapshot ==
        std::optional<std::string>("accepted-new-generation"));

    auto clear = command(AnalysisControllerCommand::ClearAndDisable);
    CHECK(controller->execute(clear, 550).acked());
    CHECK(!controller->status().enabled);
    CHECK(controller->snapshot().observations.empty());
    CHECK(queue->offer(
            captured, no_match("late-after-clear"), 550) ==
        AnalysisWriteResult::Disabled);
    return 0;
}

static int test_two_producers_share_batch_and_drop_quota() {
    TempDirectory temporary("batch");
    ManualClock clock;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock);
    CHECK(controller);
    auto first = std::make_unique<InlineAttachment>(
        81, 0x8100);
    auto second = std::make_unique<InlineAttachment>(
        82, 0x8200);
    auto* first_raw = first.get();
    auto* second_raw = second.get();
    CHECK(controller->attach(std::move(first)));
    CHECK(controller->attach(std::move(second)));
    CHECK(first_raw->ordinary_scope());
    CHECK(second_raw->ordinary_scope());
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable), 100).acked());
    const auto first_capture = first_raw->capture(100);
    const auto second_capture = second_raw->capture(100);
    CHECK(first_capture.valid() && second_capture.valid());
    for (std::size_t index = 0;
            index < kAnalysisQueueCapacity;
            ++index) {
        CHECK(first_raw->offer(
                first_capture,
                no_match("first-" + std::to_string(index)),
                100) == AnalysisWriteResult::Written);
        if (index < 24) {
            CHECK(second_raw->offer(
                    second_capture,
                    no_match("second-" + std::to_string(index)),
                    100) == AnalysisWriteResult::Written);
        }
    }
    CHECK(first_raw->offer(
            first_capture, no_match("first-overflow"), 100) ==
        AnalysisWriteResult::Full);
    CHECK(controller->drain(100).ok());
    CHECK(controller->snapshot().observations.size() == 16);
    CHECK(controller->drain(200).ok());
    CHECK(controller->snapshot().observations.size() == 16);
    for (std::size_t batch = 1;
            batch < 6;
            ++batch) {
        CHECK(controller->drain(
            100 + batch * kAnalysisBatchIntervalMs).ok());
    }
    const auto snapshot = controller->snapshot();
    CHECK(snapshot.observations.size() == 88);
    CHECK(snapshot.control.dropped == 1);
    CHECK(snapshot.observations.front().count == 1);
    return 0;
}

static int test_manual_mutations_and_detached_snapshot() {
    TempDirectory temporary("snapshot");
    ManualClock clock;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock);
    CHECK(controller);
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable), 1000).acked());
    const auto initial_generation =
        controller->status().generation;

    auto confirm = command(
        AnalysisControllerCommand::ConfirmPair);
    confirm.generation = initial_generation;
    confirm.pair = pair();
    CHECK(controller->execute(confirm).acked());
    auto category = command(
        AnalysisControllerCommand::EditCategory);
    category.generation = initial_generation;
    category.pair = pair();
    category.category = PairCategory::TYPO;
    CHECK(controller->execute(category).acked());
    CHECK(controller->snapshot().pairs.size() == 1);
    CHECK(controller->snapshot().pairs[0].category ==
        PairCategory::TYPO);

    auto prepared = command(
        AnalysisControllerCommand::Prepare);
    const auto prepare_reply =
        controller->execute(prepared);
    CHECK(prepare_reply.acked());
    CHECK(prepare_reply.snapshot.handle != 0);
    CHECK(controller->execute(prepared).outcome ==
        AnalysisControlOutcome::Busy);

    auto preview = command(
        AnalysisControllerCommand::Preview);
    preview.snapshot = prepare_reply.snapshot;
    const auto preview_reply = controller->execute(preview);
    CHECK(preview_reply.acked());
    const std::string fixed_bytes =
        preview_reply.preview_tsv;

    confirm.pair = pair("synthetic-new-wrong", "synthetic-new-right");
    CHECK(controller->execute(confirm).acked());
    CHECK(controller->execute(preview).preview_tsv ==
        fixed_bytes);

    auto save = command(AnalysisControllerCommand::Save);
    save.snapshot = prepare_reply.snapshot;
    save.destination = (
        temporary.path() / "fixed-preview.tsv").wstring();
    CHECK(controller->execute(save).acked());
    std::ifstream input(
        save.destination, std::ios::binary);
    CHECK(std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()) == fixed_bytes);
    CHECK(controller->execute(preview).outcome ==
        AnalysisControlOutcome::Failure);

    auto delete_pair = command(
        AnalysisControllerCommand::DeletePair);
    delete_pair.generation = initial_generation;
    delete_pair.pair = pair();
    CHECK(controller->execute(delete_pair).acked());
    CHECK(controller->snapshot().pairs.size() == 1);
    return 0;
}

static int test_io_failure_has_typed_reply_and_revokes_permit() {
    TempDirectory temporary("failure");
    ManualClock clock;
    ScriptedFaults faults;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock,
        &faults);
    CHECK(controller);
    auto attachment = std::make_unique<InlineAttachment>(
        91, 0x9100);
    auto* queue = attachment.get();
    CHECK(controller->attach(std::move(attachment)));
    CHECK(queue->ordinary_scope());
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable), 1000).acked());
    const auto captured = queue->capture(1000);
    CHECK(captured.valid());
    CHECK(queue->offer(
            captured, no_match("persist-failure"), 1000) ==
        AnalysisWriteResult::Written);
    faults.fail_next(
        AnalysisIoOperation::WritePending,
        AnalysisStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    const auto drained = controller->drain(1000);
    CHECK(!drained.ok());
    CHECK(drained.failure ==
        AnalysisStoreFailure::DiskFull);
    CHECK(!controller->status().collecting);
    CHECK(!queue->capture(1000).valid());
    CHECK(controller->snapshot().observations.empty());
    return 0;
}

static int test_prepare_rejects_actual_failed_open() {
    TempDirectory temporary("prepare-failure");
    ManualClock clock;

    const auto corrupt_root =
        temporary.path() / "corrupt" / "analysis";
    auto corrupt_seed = AnalysisStore::open(
        corrupt_root, clock);
    CHECK(corrupt_seed);
    CHECK(corrupt_seed->enable().ok());
    corrupt_seed.reset();
    CHECK(write_bytes(
        corrupt_root / "snapshot.tsv",
        "not-an-analysis-snapshot\n"));
    auto corrupt =
        AnalysisController::open(
            corrupt_root, clock);
    CHECK(corrupt);
    const auto corrupt_status =
        corrupt->status();
    CHECK(corrupt_status.failure ==
        AnalysisStoreFailure::InvalidContent);
    const auto corrupt_prepare =
        corrupt->execute(command(
            AnalysisControllerCommand::Prepare));
    CHECK(corrupt_prepare.outcome ==
        AnalysisControlOutcome::Failure);
    CHECK(corrupt_prepare.failure ==
        corrupt_status.failure);
    CHECK(corrupt_prepare.platform_result_code ==
        corrupt_status.platform_result_code);
    CHECK(corrupt_prepare.snapshot.handle == 0);
    CHECK(corrupt_prepare.preview_tsv.empty());

    const auto incomplete_root =
        temporary.path() / "incomplete" / "analysis";
    auto incomplete_seed = AnalysisStore::open(
        incomplete_root, clock);
    CHECK(incomplete_seed);
    CHECK(incomplete_seed->enable().ok());
    incomplete_seed.reset();
    CHECK(write_bytes(
        incomplete_root / "snapshot.tsv.tmp",
        "owned-partial-stage\n"));
    auto incomplete =
        AnalysisController::open(
            incomplete_root, clock);
    CHECK(incomplete);
    const auto incomplete_status =
        incomplete->status();
    CHECK(incomplete_status.failure ==
        AnalysisStoreFailure::Incomplete);
    const auto incomplete_prepare =
        incomplete->execute(command(
            AnalysisControllerCommand::Prepare));
    CHECK(incomplete_prepare.outcome ==
        AnalysisControlOutcome::Failure);
    CHECK(incomplete_prepare.failure ==
        incomplete_status.failure);
    CHECK(incomplete_prepare.platform_result_code ==
        incomplete_status.platform_result_code);
    CHECK(incomplete_prepare.snapshot.handle == 0);
    CHECK(incomplete_prepare.preview_tsv.empty());
    return 0;
}

static int test_clear_and_enable_rebases_drops() {
    TempDirectory temporary("drop-rebase");
    ManualClock clock;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock);
    CHECK(controller);
    auto attachment = std::make_unique<InlineAttachment>(
        101, 0x10100);
    auto* queue = attachment.get();
    CHECK(controller->attach(std::move(attachment)));
    CHECK(queue->ordinary_scope());
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable),
        10).acked());
    auto captured = queue->capture(10);
    CHECK(captured.valid());
    for (std::size_t index = 0;
            index < kAnalysisQueueCapacity;
            ++index) {
        CHECK(queue->offer(
                captured,
                no_match(
                    "old-" +
                    std::to_string(index)),
                10) == AnalysisWriteResult::Written);
    }
    CHECK(queue->offer(
            captured,
            no_match("old-overflow"),
            10) == AnalysisWriteResult::Full);
    CHECK(controller->execute(
        command(
            AnalysisControllerCommand::ClearAndDisable),
        20).acked());
    CHECK(controller->snapshot().control.dropped == 0);
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable),
        300).acked());
    CHECK(controller->drain(550).ok());
    CHECK(controller->snapshot().control.dropped == 0);

    captured = queue->capture(550);
    CHECK(captured.valid());
    for (std::size_t index = 0;
            index < kAnalysisQueueCapacity;
            ++index) {
        CHECK(queue->offer(
                captured,
                no_match(
                    "new-" +
                    std::to_string(index)),
                550) == AnalysisWriteResult::Written);
    }
    CHECK(queue->offer(
            captured,
            no_match("new-overflow"),
            550) == AnalysisWriteResult::Full);
    CHECK(controller->drain(800).ok());
    CHECK(controller->snapshot().control.dropped == 1);
    return 0;
}

static int test_detached_preview_survives_later_store_failure() {
    TempDirectory temporary("detached-failure");
    ManualClock clock;
    ScriptedFaults faults;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock,
        &faults);
    CHECK(controller);
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable),
        10).acked());

    const auto prepared =
        controller->execute(command(
            AnalysisControllerCommand::Prepare));
    CHECK(prepared.acked());
    auto preview =
        command(AnalysisControllerCommand::Preview);
    preview.snapshot = prepared.snapshot;
    const auto original =
        controller->execute(preview);
    CHECK(original.acked());

    faults.fail_next(
        AnalysisIoOperation::WritePending,
        AnalysisStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    auto confirm =
        command(AnalysisControllerCommand::ConfirmPair);
    confirm.generation =
        controller->status().generation;
    confirm.pair = pair(
        "synthetic-failed-wrong",
        "synthetic-failed-right");
    const auto failed =
        controller->execute(confirm);
    CHECK(failed.outcome ==
        AnalysisControlOutcome::Failure);
    CHECK(failed.failure ==
        AnalysisStoreFailure::PermissionDenied);
    CHECK(controller->execute(command(
        AnalysisControllerCommand::Prepare)).outcome ==
        AnalysisControlOutcome::Busy);
    const auto detached =
        controller->execute(preview);
    CHECK(detached.acked());
    CHECK(detached.preview_tsv ==
        original.preview_tsv);

    auto cancel =
        command(AnalysisControllerCommand::Cancel);
    cancel.snapshot = prepared.snapshot;
    CHECK(controller->execute(cancel).acked());
    return 0;
}

static int test_failed_clear_keeps_detached_preview() {
    TempDirectory temporary("failed-clear-preview");
    ManualClock clock;
    ScriptedFaults faults;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock,
        &faults);
    CHECK(controller);
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable),
        10).acked());
    const auto prepared =
        controller->execute(command(
            AnalysisControllerCommand::Prepare));
    CHECK(prepared.acked());

    faults.fail_next(
        AnalysisIoOperation::ReplaceSnapshot,
        AnalysisStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    const auto cleared =
        controller->execute(command(
            AnalysisControllerCommand::ClearAndDisable));
    CHECK(cleared.outcome ==
        AnalysisControlOutcome::Failure);
    CHECK(cleared.failure ==
        AnalysisStoreFailure::DiskFull);

    auto preview =
        command(AnalysisControllerCommand::Preview);
    preview.snapshot = prepared.snapshot;
    const auto detached =
        controller->execute(preview);
    CHECK(detached.acked());
    CHECK(!detached.preview_tsv.empty());
    return 0;
}

static int test_concurrent_drop_after_note_is_not_swallowed() {
    TempDirectory temporary(
        "drop-concurrent-baseline");
    ManualClock clock;
    BlockingWritePendingFaults faults;
    auto controller = AnalysisController::open(
        temporary.path() / "analysis",
        clock,
        &faults);
    CHECK(controller);
    auto attachment =
        std::make_unique<InlineAttachment>(
            111, 0x11100);
    auto* queue = attachment.get();
    CHECK(controller->attach(
        std::move(attachment)));
    CHECK(queue->ordinary_scope());
    CHECK(controller->execute(
        command(AnalysisControllerCommand::Enable),
        10).acked());
    const auto captured =
        queue->capture(10);
    CHECK(captured.valid());
    for (std::size_t index = 0;
            index < kAnalysisQueueCapacity;
            ++index) {
        CHECK(queue->offer(
                captured,
                no_match(
                    "initial-" +
                    std::to_string(index)),
                10) == AnalysisWriteResult::Written);
    }
    CHECK(queue->offer(
            captured,
            no_match("initial-overflow"),
            10) == AnalysisWriteResult::Full);

    faults.block_at_call(
        kAnalysisBatchCapacity + 1);
    AnalysisStoreActionResult drained;
    std::thread drain_thread([&] {
        drained = controller->drain(100);
    });
    faults.wait_until_entered();
    for (std::size_t index = 0;
            index < kAnalysisBatchCapacity;
            ++index) {
        CHECK(queue->offer(
                captured,
                no_match(
                    "concurrent-" +
                    std::to_string(index)),
                100) == AnalysisWriteResult::Written);
    }
    CHECK(queue->offer(
            captured,
            no_match("concurrent-overflow"),
            100) == AnalysisWriteResult::Full);
    faults.release();
    drain_thread.join();
    CHECK(drained.ok());
    CHECK(controller->drain(350).ok());
    CHECK(controller->snapshot().control.dropped ==
        2);
    return 0;
}

struct TestCase {
    const char* name;
    int (*run)();
};

}  // namespace

int main(int argc, char** argv) {
    constexpr std::array<TestCase, 9> tests{{
        {"generation-barrier", test_generation_barrier_rejects_queued_and_late_items},
        {"two-producer-batch-drop", test_two_producers_share_batch_and_drop_quota},
        {"manual-snapshot", test_manual_mutations_and_detached_snapshot},
        {"typed-io-failure", test_io_failure_has_typed_reply_and_revokes_permit},
        {"prepare-failed-open", test_prepare_rejects_actual_failed_open},
        {"drop-rebase", test_clear_and_enable_rebases_drops},
        {"detached-store-failure", test_detached_preview_survives_later_store_failure},
        {"failed-clear-preview", test_failed_clear_keeps_detached_preview},
        {"concurrent-drop-baseline", test_concurrent_drop_after_note_is_not_swallowed},
    }};
    const std::string selected = argc == 2 ? argv[1] : std::string();
    std::size_t passed = 0;
    for (const auto& test : tests) {
        if (!selected.empty() && selected != test.name) continue;
        const int result = test.run();
        if (result != 0) return result;
        std::cout << "analysis_controller_tests[" << test.name << "]=passed\n";
        ++passed;
    }
    if (passed == 0) {
        std::cerr << "Unknown analysis controller case: " << selected << '\n';
        return 2;
    }
    std::cout << "analysis_controller_tests=" << passed << " passed\n";
    return 0;
}
