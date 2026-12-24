#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../analysis_controller.hpp"

#include <iostream>
#include <map>
#include <random>

using namespace boshiamy;
using namespace boshiamy::analysis;
namespace fs = std::filesystem;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return false; \
    } \
} while (0)

namespace {

class Clock final : public AnalysisClock {
public:
    std::int64_t now = 1'766'000'000'000;
    std::int64_t wall_utc_ms() const override { return now; }
};

/** 下次遇到 operation 時失敗一次；同時計數。 */
class Faults final : public AnalysisIoFaults {
public:
    std::map<AnalysisIoOperation, int> calls;
    std::optional<AnalysisIoOperation> operation;

    std::optional<AnalysisIoFault> before(AnalysisIoOperation current) override {
        ++calls[current];
        if (operation != current) return std::nullopt;
        operation.reset();
        return AnalysisIoFault{AnalysisStoreFailure::DiskFull, 112};
    }
};

ObservationKey no_match(std::string code) {
    return {ObservationKind::NO_MATCH, ObservationReason::NO_MATCH_AT_CONFIRMATION, CodeKind::LIU,
        Language::TRADITIONAL, std::move(code), std::nullopt};
}

bool same(const AnalysisStoreActionResult& left, const AnalysisStoreActionResult& right) {
    return left.failure == right.failure && left.platform_result_code == right.platform_result_code;
}
bool same(const AnalysisStoreStatus& left, const AnalysisStoreStatus& right) {
    return same(static_cast<const AnalysisStoreActionResult&>(left), right) && left.enabled == right.enabled &&
        left.collecting == right.collecting && left.generation == right.generation;
}

/** 逐筆存檔的結果；第一次失敗後就停，與背景程序的作法相同。 */
AnalysisStoreActionResult one_by_one(AnalysisStore& store, std::int64_t generation,
    const std::vector<AnalysisObserved>& batch) {
    for (const auto& [key, event] : batch)
        if (const auto result = store.observe(generation, key, event); !result.ok()) return result;
    return {};
}

/** 把 rows 筆觀察放進儲存區；最後出現時間有相同的，也有快過期的。 */
bool seed(const fs::path& root, const Clock& clock, std::size_t rows) {
    if (!AnalysisStore::open(root, clock)->enable().ok()) return false;
    AnalysisSnapshot snapshot;
    snapshot.control.enabled = true;
    snapshot.control.consent_version = 1;
    for (std::size_t index = 0; index < rows; ++index) {
        EngineObservation row;
        row.key = no_match("s" + std::to_string(index));
        row.first_seen_utc_ms = row.last_seen_utc_ms =
            clock.now - static_cast<std::int64_t>(index / 3) * (kAnalysisTtlMs / 700);
        snapshot.observations.push_back(row);
    }
    snapshot = AnalysisRecords(snapshot).bounded_snapshot(clock.now);
    const auto bytes = AnalysisCodec::encode(snapshot);
    return boshiamy::doctor::doctor_store_detail::replace_file_atomic(
        root / L"snapshot.tsv", bytes, root / L"snapshot.tsv.tmp").ok();
}

bool test_batches_match_single_saves(const fs::path& base) {
    std::mt19937 random(20261223);
    const auto pick = [&](std::size_t count) { return random() % count; };
    for (const std::size_t rows : {std::size_t{0}, std::size_t{40}, kAnalysisMaxKeys - 5, kAnalysisMaxKeys}) {
        Clock clock;
        const auto left = base / (L"batch-" + std::to_wstring(rows));
        const auto right = base / (L"single-" + std::to_wstring(rows));
        CHECK(seed(left, clock, rows) && seed(right, clock, rows));
        auto batched = AnalysisStore::open(left, clock);
        auto single = AnalysisStore::open(right, clock);
        CHECK(batched->status().ok() && single->status().ok());
        for (int step = 0; step < 25; ++step) {
            const auto generation = batched->status().generation;
            const auto before = batched->snapshot().observations;
            std::vector<AnalysisObserved> batch;
            for (auto count = pick(16) + 1; count; --count) {
                std::string code = pick(2) ? "n" + std::to_string(pick(60)) : "s" + std::to_string(pick(2100));
                // 最舊的紀錄最先被淘汰，同一批又出現時次數要從頭算。
                if (!before.empty() && !pick(3))
                    code = *(before.end() - 1 - pick(std::min<std::size_t>(before.size(), 20)))->key.code_snapshot;
                const std::int64_t rollback = pick(4) ? 0 : static_cast<std::int64_t>(pick(5'000));
                batch.push_back({no_match(code), clock.now - rollback});
            }
            // 其中一筆無法採用時，前面的仍要存下來。
            if (!pick(6)) batch[pick(batch.size())].key.code_snapshot = " ";
            if (!pick(6)) batch[pick(batch.size())].event_utc_ms = -1;
            const auto used = pick(12) ? generation : generation + 1;
            CHECK(same(batched->observe(used, batch), one_by_one(*single, used, batch)));
            CHECK(batched->snapshot() == single->snapshot());
            CHECK(same(batched->status(), single->status()));
            if (!pick(8)) CHECK(same(batched->note_dropped(generation, 3), single->note_dropped(generation, 3)));
            if (!pick(10)) {
                CHECK(same(batched->disable(), single->disable()));
                CHECK(same(batched->observe(batched->status().generation, batch),
                    one_by_one(*single, single->status().generation, batch)));
                CHECK(same(batched->enable(), single->enable()));
            }
            clock.now += static_cast<std::int64_t>(pick(3)) * (kAnalysisTtlMs / 900);
        }
        const auto kept = batched->snapshot();
        batched.reset();
        CHECK(AnalysisStore::open(left, clock)->snapshot() == AnalysisStore::open(right, clock)->snapshot());
        CHECK(AnalysisCodec::encode(kept) == AnalysisCodec::encode(single->snapshot()));
        CHECK(rows < kAnalysisMaxKeys - 5 || kept.control.pruned > 0);
    }
    return true;
}

bool test_batch_is_saved_once(const fs::path& base) {
    Clock clock;
    Faults faults;
    auto store = AnalysisStore::open(base / L"once", clock, &faults);
    CHECK(store->enable().ok());
    faults.calls.clear();
    std::vector<AnalysisObserved> batch;
    for (int index = 0; index < 16; ++index) batch.push_back({no_match("c" + std::to_string(index)), clock.now});
    CHECK(store->observe(1, batch).ok());
    CHECK(store->snapshot().observations.size() == 16);
    CHECK(faults.calls[AnalysisIoOperation::ReplaceSnapshot] == 1);
    CHECK(faults.calls[AnalysisIoOperation::DeletePending] == 1);
    faults.calls.clear();
    CHECK(store->observe(1, {}).ok());
    CHECK(faults.calls.empty());
    CHECK(store->observe(2, {}).failure == AnalysisStoreFailure::GenerationMismatch);
    return true;
}

/** 存檔失敗時不留下半批，狀態與逐筆存檔在第一筆就失敗時相同，而且之後可以清除重來。 */
bool test_failed_batch_matches_failed_save(const fs::path& base) {
    int index = 0;
    for (const auto operation : {AnalysisIoOperation::WritePending, AnalysisIoOperation::ReplaceSnapshot,
             AnalysisIoOperation::DeletePending}) {
        Clock clock;
        Faults batch_faults, single_faults;
        const auto name = std::to_wstring(index++);
        auto batched = AnalysisStore::open(base / (L"failed-batch-" + name), clock, &batch_faults);
        auto single = AnalysisStore::open(base / (L"failed-single-" + name), clock, &single_faults);
        CHECK(batched->enable().ok() && single->enable().ok());
        const std::vector<AnalysisObserved> kept{{no_match("kept"), clock.now}};
        CHECK(batched->observe(1, kept).ok() && single->observe(1, kept).ok());
        batch_faults.operation = single_faults.operation = operation;
        std::vector<AnalysisObserved> batch;
        for (int at = 0; at < 5; ++at) batch.push_back({no_match("lost" + std::to_string(at)), clock.now});
        const auto failed = batched->observe(1, batch);
        CHECK(failed.failure == AnalysisStoreFailure::DiskFull);
        CHECK(same(failed, one_by_one(*single, 1, batch)));
        CHECK(same(batched->status(), single->status()));
        CHECK(!batched->status().collecting);
        CHECK(batched->snapshot() == single->snapshot());
        CHECK(batched->snapshot().observations.size() == 1);
        CHECK(same(batched->observe(batched->status().generation, batch), failed));
        CHECK(batched->clear_and_disable().ok() && single->clear_and_disable().ok());
        CHECK(batched->enable().ok() && single->enable().ok());
        CHECK(same(batched->status(), single->status()));
    }
    return true;
}

/** 不經共用記憶體的佇列。 */
class LocalQueue final : public AnalysisQueueAttachment {
public:
    explicit LocalQueue(DWORD id) : id_(id) {
        queue_.initialize_if_empty();
        doctor::ScopeObservation scope{};
        scope.context_available = true;
        scope.query_result = S_OK;
        scope.token_count = 1;
        scope.tokens[0] = doctor::ScopeToken::Default;
        queue_.claim_publisher(scope, true, &publisher_);
    }

    bool offer(const std::string& code, std::uint64_t now_ms) {
        const auto capture = queue_.capture(publisher_, now_ms);
        return capture.valid() && queue_.offer(capture, no_match(code), now_ms) == AnalysisWriteResult::Written;
    }

    DWORD process_id() const noexcept override { return id_; }
    std::uint64_t process_creation() const noexcept override { return id_; }
    bool alive() const noexcept override { return true; }
    bool publish_permit(std::int64_t generation, bool enabled, std::uint64_t heartbeat_ms) noexcept override {
        return queue_.publish_permit(generation, enabled, heartbeat_ms);
    }
    bool refresh_heartbeat(std::uint64_t heartbeat_ms) noexcept override {
        return queue_.refresh_heartbeat(heartbeat_ms);
    }
    bool disable() noexcept override { return queue_.disable(); }
    AnalysisReadResult read(AnalysisQueuedObservation* output, std::uint64_t now_ms) noexcept override {
        return queue_.read(output, now_ms);
    }
    std::uint64_t dropped() const noexcept override { return queue_.dropped(); }
    std::uint64_t queued() const noexcept override { return queue_.queued(); }
    bool discard_all() noexcept override { return queue_.discard_all(); }

private:
    AnalysisQueue::Storage storage_{};
    AnalysisQueue queue_{&storage_};
    AnalysisPublisherToken publisher_{};
    DWORD id_;
};

/** 已經讀出卻沒存成的觀察，要和還在佇列裡被丟棄的一樣算進排隊丟失；只有存檔失敗的那一筆不算。 */
bool test_unsaved_batch_counts_as_dropped(const fs::path& base) {
    Clock clock;
    Faults faults;
    const auto controller = AnalysisController::open(base / L"dropped", clock, &faults);
    auto first = std::make_unique<LocalQueue>(1), second = std::make_unique<LocalQueue>(2);
    auto &left = *first, &right = *second;
    CHECK(controller->attach(std::move(first)) && controller->attach(std::move(second)));
    AnalysisControllerRequest enable;
    enable.command = AnalysisControllerCommand::Enable;
    std::uint64_t now = 1'000;
    std::uint64_t dropped = 0;
    for (const int count : {1, 7, 15}) {
        CHECK(controller->execute(enable, now).ok());
        for (int index = 0; index < count; ++index)
            CHECK(left.offer("l" + std::to_string(index), now) && right.offer("r" + std::to_string(index), now));
        faults.operation = AnalysisIoOperation::ReplaceSnapshot;
        CHECK(controller->drain(now).failure == AnalysisStoreFailure::DiskFull);
        dropped += static_cast<std::uint64_t>(count) * 2 - 1;
        CHECK(controller->status().dropped == dropped && controller->status().queued == 0);
        now += 1'000;
    }
    CHECK(controller->execute(enable, now).ok());
    CHECK(left.offer("saved", now) && right.offer("saved", now));
    CHECK(controller->drain(now).ok());
    CHECK(controller->status().dropped == dropped);
    // 失敗當下的丟失只顯示在狀態，不寫進紀錄。
    CHECK(controller->snapshot().observations.size() == 1 && controller->snapshot().control.dropped == 0);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const fs::path base = argv[1];
    if (!test_batches_match_single_saves(base) || !test_batch_is_saved_once(base) ||
        !test_failed_batch_matches_failed_save(base) || !test_unsaved_batch_counts_as_dropped(base))
        return 1;
    std::cout << "analysis_batch_tests=passed\n";
    return 0;
}
