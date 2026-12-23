// 記憶體裡的摘要與上次驗證過的匯出只是加速用：檔案在外部被改動時，結果必須和每次都完整重讀相同。
#include "doctor_store_fixture.hpp"

namespace {

using namespace doctor_fixture;

struct Fixture {
    TempDirectory temporary;
    Clock clock;
    DoctorStoreLimits limits = DoctorStoreLimits::defaults();
    std::unique_ptr<DoctorStore> store;

    fs::path record(const char *name) const { return temporary.path() / "records" / name; }
    void open() {
        store.reset();
        store = DoctorStore::open(temporary.path(), kBuild, clock, limits);
    }
    bool start() {
        open();
        return store->enable().ok();
    }
    /** 事件與取樣各 count 筆，每筆間隔一秒。 */
    bool fill(int count) {
        for (int index = 1; index <= count; ++index) {
            clock.advance(1'000);
            if (!store->append(event_at(clock, index)).ok() || !store->append(sample_at(clock, index)).ok())
                return false;
        }
        return true;
    }
    /** 只涵蓋最近 after 毫秒之後的視窗，先前的紀錄都在視窗外。 */
    DoctorStoreResult<DoctorExportSnapshot> prepare_later(std::int64_t after) {
        clock.advance(after);
        const auto mark = store->mark_issue(clock.wall, {after / 2, 1'000});
        if (!mark.ok()) return mark.action();
        return store->prepare_export(mark.value);
    }
};

/** 剛附加過的分段被改成無效內容（長度相同），而且不在匯出視窗內，匯出仍要發現；寫入時間被改回去也一樣。 */
int test_fresh_sample_outside_window() {
    for (const auto change : {tamper, tamper_quietly}) {
        Fixture fixture;
        CHECK(fixture.start() && fixture.fill(3));
        const auto path = fixture.record("doctor-performance-1.jsonl");
        CHECK(change(path, "\"schemaVersion\":1", "\"schemaVersion\":7"));
        const auto prepared = fixture.prepare_later(60'000);
        CHECK(prepared.failure == DoctorStoreFailure::InvalidSchema);
        CHECK(fixture.store->status().failure == DoctorStoreFailure::InvalidSchema);
        CHECK(!fixture.store->read_performance_samples().ok());
    }
    return 0;
}

/** 很久以前寫好的分段再附加一筆之後，又變回剛寫過的檔案。 */
int test_old_segment_appended_again() {
    Fixture fixture;
    CHECK(fixture.start() && fixture.fill(3));
    fixture.store.reset();
    age_records(fixture.temporary.path());
    fixture.open();
    fixture.clock.advance(1'000);
    CHECK(fixture.store->append(sample_at(fixture.clock, 4)).ok());
    CHECK(tamper_quietly(fixture.record("doctor-performance-1.jsonl"), "\"schemaVersion\":1", "\"schemaVersion\":7"));
    CHECK(fixture.prepare_later(60'000).failure == DoctorStoreFailure::InvalidSchema);
    return 0;
}

int test_fresh_event_outside_window() {
    for (const auto change : {tamper, tamper_quietly}) {
        Fixture fixture;
        CHECK(fixture.start() && fixture.fill(3));
        CHECK(change(fixture.record("doctor-record-1.jsonl"), "\"schemaVersion\":1", "\"schemaVersion\":7"));
        CHECK(fixture.prepare_later(60'000).ok());
        const auto status = fixture.store->status();
        CHECK(status.failure == DoctorStoreFailure::InvalidSchema);
        CHECK(status.ignored_lines == 1);
        CHECK(status.sequence_gap == 1);
        CHECK(fixture.store->read_records().value.size() == 2);
    }
    return 0;
}

/** 封存的分段也一樣；連寫入時間都被改回去時，剛寫完的檔案仍不能相信寫入時間。 */
int test_fresh_sealed_segment_with_restored_time() {
    Fixture fixture;
    fixture.limits.max_record_bytes = 700;
    CHECK(fixture.start() && fixture.fill(6));
    const auto path = fixture.record("doctor-performance-1.jsonl");
    CHECK(fs::exists(fixture.record("doctor-performance-2.jsonl")));
    CHECK(fixture.store->read_performance_samples().ok());
    CHECK(tamper_quietly(path, "\"epoch\":0", "\"epoch\":5"));
    CHECK(fixture.store->read_performance_samples().failure == DoctorStoreFailure::InvalidSchema);
    return 0;
}

/** 寫入平息很久之後才被改動：寫入時間變了就要重讀。 */
int test_settled_segment_changed_later() {
    Fixture fixture;
    fixture.limits.max_record_bytes = 700;
    CHECK(fixture.start() && fixture.fill(6));
    fixture.store.reset();
    age_records(fixture.temporary.path());
    fixture.open();
    CHECK(fixture.store->read_performance_samples().value.size() == 6);
    CHECK(fixture.store->read_records().value.size() == 6);
    CHECK(tamper(fixture.record("doctor-record-1.jsonl"), "\"epoch\":0", "\"epoch\":8"));
    CHECK(fixture.store->read_records().value.size() == 5);
    CHECK(fixture.store->status().ignored_lines == 1);
    CHECK(tamper(fixture.record("doctor-performance-1.jsonl"), "\"sequence\":1", "\"sequence\":9"));
    CHECK(fixture.store->read_performance_samples().failure == DoctorStoreFailure::InvalidSchema);
    return 0;
}

int test_changed_while_disabled() {
    Fixture fixture;
    CHECK(fixture.start() && fixture.fill(3));
    CHECK(fixture.store->disable().ok());
    Sleep(50);
    CHECK(tamper(fixture.record("doctor-performance-1.jsonl"), "\"epoch\":0", "\"epoch\":5"));
    CHECK(fixture.store->enable().ok());
    CHECK(fixture.store->status().failure == DoctorStoreFailure::InvalidSchema);
    CHECK(!fixture.store->status().collecting);
    return 0;
}

/** 分段被刪掉或整個換掉後，容量與時間範圍都要跟著更新。 */
int test_segment_removed_and_replaced() {
    Fixture fixture;
    fixture.limits.max_record_bytes = 700;
    CHECK(fixture.start() && fixture.fill(6));
    const auto before = fixture.store->status();
    const auto first = load(fixture.record("doctor-performance-1.jsonl"));
    fs::remove(fixture.record("doctor-performance-1.jsonl"));
    CHECK(fixture.store->read_performance_samples().ok());
    CHECK(fixture.store->status().raw_bytes == before.raw_bytes - first.size());
    store_file(fixture.record("doctor-performance-1.jsonl"), first);
    CHECK(fixture.store->read_performance_samples().value.size() == 6);
    CHECK(fixture.store->status().raw_bytes == before.raw_bytes);
    return 0;
}

/** 缺了結尾換行的檔案不能沿用摘要：下一筆會和它黏在一起。 */
int test_missing_final_newline() {
    Fixture fixture;
    CHECK(fixture.start() && fixture.fill(2));
    fixture.store.reset();
    const auto path = fixture.record("doctor-record-1.jsonl");
    auto bytes = load(path);
    bytes.pop_back();
    store_file(path, bytes);
    age_records(fixture.temporary.path());
    fixture.open();
    CHECK(fixture.store->status().failure == DoctorStoreFailure::None);
    CHECK(fixture.store->append(event_at(fixture.clock, 3)).ok());
    CHECK(fixture.store->read_records().value.size() == 1);
    CHECK(fixture.store->status().ignored_lines == 1);
    return 0;
}

/** 匯出檔在準備之後、預覽之後與儲存之前被改動，每一步都要重新驗證。 */
int test_export_changed_between_steps() {
    Fixture fixture;
    CHECK(fixture.start() && fixture.fill(3));
    const auto mark = fixture.store->mark_issue(fixture.clock.wall);
    CHECK(mark.ok());
    const auto prepared = fixture.store->prepare_export(mark.value);
    CHECK(prepared.ok());
    const auto original = load(prepared.value.archive);
    const auto destination = fixture.temporary.path() / "saved.zip";

    CHECK(tamper(prepared.value.archive, "\"sequence\":2", "\"sequence\":3"));
    CHECK(fixture.store->preview_export(prepared.value).failure == DoctorStoreFailure::IoError);
    store_file(prepared.value.archive, original);
    const auto preview = fixture.store->preview_export(prepared.value);
    CHECK(preview.ok());
    CHECK(preview.value.record_count == 3);

    CHECK(tamper(prepared.value.archive, "\"recordCount\":3", "\"recordCount\":4"));
    CHECK(!fixture.store->save_export(prepared.value, destination).ok());
    CHECK(!fs::exists(destination));
    store_file(prepared.value.archive, original.substr(0, original.size() - 1));
    CHECK(!fixture.store->preview_export(prepared.value).ok());

    store_file(prepared.value.archive, original);
    CHECK(fixture.store->save_export(prepared.value, destination).ok());
    CHECK(load(destination) == original);
    CHECK(!fs::exists(prepared.value.archive));
    CHECK(fixture.store->preview_export(prepared.value).failure == DoctorStoreFailure::ExportExpired);
    return 0;
}

/** 匯出橫跨多個分段：內容就是視窗內的每一行，而且改動任何一處都會被發現，不論落在讀取比對的哪一塊。 */
int test_large_export_changed_anywhere() {
    Fixture fixture;
    fixture.limits.max_record_bytes = 50'000;
    CHECK(fixture.start() && fixture.fill(500));
    CHECK(fs::exists(fixture.record("doctor-record-3.jsonl")));
    const auto mark = fixture.store->mark_issue(fixture.clock.wall, {399'000, 0});
    CHECK(mark.ok());
    const auto prepared = fixture.store->prepare_export(mark.value);
    CHECK(prepared.ok());
    const auto original = load(prepared.value.archive);
    CHECK(original.size() > 160'000);

    std::string events, samples;
    Clock clock;
    for (int index = 1; index <= 500; ++index) {
        clock.advance(1'000);
        if (index <= 100) continue;
        events += DoctorEventCodec::encode_line(kBuild, event_at(clock, index)).line + '\n';
        samples += DoctorPerformanceCodec::encode_line(sample_at(clock, index)).line + '\n';
    }
    std::map<std::string, std::string> entries;
    CHECK(files::read_zip(original, &entries));
    CHECK(entries.size() == 4);
    CHECK(entries[files::kEventsEntry] == events);
    CHECK(entries[files::kPerformanceEntry] == samples);

    for (const std::size_t at : {std::size_t{0}, std::size_t{16'383}, std::size_t{16'384}, std::size_t{65'535},
                                 std::size_t{65'536}, std::size_t{131'071}, std::size_t{131'072}, original.size() - 1}) {
        auto changed = original;
        changed[at] ^= 1;
        store_file(prepared.value.archive, changed);
        CHECK(!fixture.store->preview_export(prepared.value).ok());
    }
    store_file(prepared.value.archive, original);
    CHECK(fixture.store->preview_export(prepared.value).value.record_count == 400);
    const auto destination = fixture.temporary.path() / "saved.zip";
    CHECK(fixture.store->save_export(prepared.value, destination).ok());
    CHECK(load(destination) == original);
    return 0;
}

constexpr TestCase kTests[] = {
    {"fresh-sample-outside-window", test_fresh_sample_outside_window},
    {"old-segment-appended-again", test_old_segment_appended_again},
    {"fresh-event-outside-window", test_fresh_event_outside_window},
    {"fresh-sealed-segment-with-restored-time", test_fresh_sealed_segment_with_restored_time},
    {"settled-segment-changed-later", test_settled_segment_changed_later},
    {"changed-while-disabled", test_changed_while_disabled},
    {"segment-removed-and-replaced", test_segment_removed_and_replaced},
    {"missing-final-newline", test_missing_final_newline},
    {"export-changed-between-steps", test_export_changed_between_steps},
    {"large-export-changed-anywhere", test_large_export_changed_anywhere},
};

} // namespace

int main() { return run_tests(kTests); }
