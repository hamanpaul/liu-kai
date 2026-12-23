// 快速路徑必須和原本的做法得到相同的結果：編碼、CRC、合併寫入、分段索引與程序清單。
#include "doctor_store_fixture.hpp"

#include "../doctor_runtime.hpp"

namespace {

using namespace doctor_fixture;
using doctor_runtime_detail::ProcessWatch;

int test_crc_matches_bitwise() {
    const auto bitwise = [](std::string_view bytes) {
        std::uint32_t crc = 0xffffffffU;
        for (const unsigned char byte : bytes) {
            crc ^= byte;
            for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
        }
        return ~crc;
    };
    CHECK(files::crc32("123456789") == 0xcbf43926U);
    std::string bytes;
    std::uint32_t state = 1;
    for (int length = 0; length < 300; ++length) {
        for (std::size_t skip = 0; skip < std::min<std::size_t>(bytes.size(), 9); ++skip)
            CHECK(files::crc32(std::string_view(bytes).substr(skip)) == bitwise(std::string_view(bytes).substr(skip)));
        bytes += static_cast<char>((state = state * 1'103'515'245 + 12'345) >> 16);
    }
    return 0;
}

/** 每個欄位都有值。 */
DoctorEventRecord full_event() {
    Clock clock;
    auto event = event_at(clock, 9'007'199'254'740'993);
    event.operation_id = 42;
    event.timezone_offset_minutes = -720;
    event.event_code = DoctorEventCode::Touch;
    event.callback_source = DoctorCallbackSource::KeyAction;
    event.scope = DoctorInputScope::Ordinary;
    event.focus = event.handled = true;
    event.duration_us = 1'234;
    event.gesture_token = 5;
    event.pointer_count = 2;
    event.pressed = true;
    event.drop_count = 0;
    event.gap_from_sequence = 77;
    event.platform_result_code = -2'147'467'259;
    return event;
}

/** 開頭多一個空白的行只能走原本的解碼器，拿來對照快速解碼的結果。 */
std::string spaced(const std::string &line) { return "{ " + line.substr(1); }

/** 每個位置都改壞一個字元：快速解碼與原本的解碼器對每一行都要有相同的判斷與內容。 */
int test_mutated_lines_decode_the_same() {
    Clock clock;
    const auto event = DoctorEventCodec::encode_line(kBuild, full_event());
    const auto sample = DoctorPerformanceCodec::encode_line(sample_at(clock, 3));
    CHECK(event.failure == DoctorEventFailure::None);
    CHECK(sample.failure == DoctorPerformanceFailure::None);
    doctor_event_detail::CanonicalEvents canonical;
    CHECK(canonical.read(event.line));
    bool fast = false;
    DoctorPerformanceSample decoded;
    CHECK(doctor_performance_detail::decode_line(sample.line, &decoded, &fast) == DoctorPerformanceFailure::None);
    CHECK(fast);

    int accepted = 0;
    for (const char replacement : std::string("0159-.e\"{}:, tfnu\\\x01\xe4"))
        for (std::size_t at = 1; at < event.line.size(); ++at) {
            auto line = event.line;
            line[at] = replacement;
            const auto original = DoctorEventCodec::decode_jsonl(spaced(line));
            const auto current = DoctorEventCodec::decode_jsonl(line);
            CHECK(current.failure == original.failure);
            CHECK(current.events.size() == original.events.size());
            const bool read = canonical.read(line);
            CHECK(!read || !original.events.empty());
            if (original.events.empty()) continue;
            const auto expected = DoctorEventCodec::encode_line(
                original.events.front().build, original.events.front().event).line;
            CHECK(DoctorEventCodec::encode_line(current.events.front().build, current.events.front().event).line ==
                  expected);
            // 快速解碼接受的行會原樣複製進匯出，所以必須就是重新編碼的樣子。
            CHECK(!read || line == expected);
            accepted += read;
        }
    CHECK(accepted > 100);
    for (const char replacement : std::string("0159-.e\"{}:, tfnu\\\x01\xe4"))
        for (std::size_t at = 1; at < sample.line.size(); ++at) {
            auto line = sample.line;
            line[at] = replacement;
            DoctorPerformanceSample original, current;
            const auto expected = doctor_performance_detail::decode_line(spaced(line), &original, &fast);
            CHECK(!fast);
            CHECK(doctor_performance_detail::decode_line(line, &current, &fast) == expected);
            if (expected != DoctorPerformanceFailure::None) continue;
            const auto encoded = DoctorPerformanceCodec::encode_line(original).line;
            CHECK(DoctorPerformanceCodec::encode_line(current).line == encoded);
            CHECK(!fast || line == encoded);
        }
    return 0;
}

struct Store {
    TempDirectory temporary;
    Clock clock;
    Faults faults;
    DoctorStoreLimits limits = DoctorStoreLimits::defaults();
    std::unique_ptr<DoctorStore> store;

    fs::path index() const { return temporary.path() / "records" / files::kIndexName; }
    fs::path record(const std::string &name) const { return temporary.path() / "records" / name; }
    void open() {
        store.reset();
        store = DoctorStore::open(temporary.path(), kBuild, clock, limits, &faults);
    }
    bool fill(int first, int last, std::int64_t step_ms = 1'000) {
        for (int index = first; index <= last; ++index) {
            clock.advance(step_ms);
            if (!store->append(event_at(clock, index)).ok() || !store->append(sample_at(clock, index)).ok())
                return false;
        }
        return true;
    }
    /** 每個分段只放得下幾筆，並且寫好一陣子之後重新開啟。 */
    bool sealed(int count) {
        limits.max_record_bytes = 1'200;
        limits.min_index_bytes = 1;
        open();
        if (!store->enable().ok() || !fill(1, count)) return false;
        store.reset();
        age_records(temporary.path());
        return true;
    }
};

/** 同一串附加逐筆寫與合併寫，任何一筆失敗時回傳值、狀態與磁碟內容都要一樣。 */
int test_batch_matches_single_appends() {
    for (int fail_at = 0; fail_at <= 14; ++fail_at) {
        Store single, merged;
        for (auto *side : {&single, &merged}) {
            side->limits.max_record_bytes = 1'500;
            if (fail_at != 0) side->faults.fail_at = {fail_at};
            side->open();
            CHECK(side->store->enable().ok());
        }
        std::vector<DoctorStoreFailure> expected;
        const auto append = [](Store &side, int index) {
            side.clock.advance(10);
            auto event = event_at(side.clock, index);
            // 第 9 筆的世代不對，前面排好的仍要寫出。
            if (index == 9) event.epoch = 5;
            return index % 3 == 0 && index != 9 ? side.store->append(sample_at(side.clock, index)).failure
                                                : side.store->append(event).failure;
        };
        for (int index = 1; index <= 14; ++index) expected.push_back(append(single, index));
        {
            DoctorStore::Batch batch(*merged.store);
            for (int index = 1; index <= 14; ++index) CHECK(append(merged, index) == expected[index - 1]);
            CHECK(batch.finish().ok());
        }
        CHECK(disk(single.temporary.path()) == disk(merged.temporary.path()));
        CHECK(same_status(single.store->status(), merged.store->status()));
        CHECK(single.faults.seen == merged.faults.seen);
    }
    return 0;
}

/** 寫不出去時（檔案被別人鎖住），合併的每一行都不能算成功。 */
int test_batch_reports_blocked_write() {
    Store fixture;
    fixture.open();
    CHECK(fixture.store->enable().ok() && fixture.fill(1, 1));
    const auto before = disk(fixture.temporary.path());
    const auto lock = boshiamy::win32::open_file(
        fixture.record("doctor-record-1.jsonl"), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    CHECK(lock != nullptr);
    {
        DoctorStore::Batch batch(*fixture.store);
        for (int index = 2; index <= 4; ++index) CHECK(fixture.store->append(event_at(fixture.clock, index)).ok());
        CHECK(batch.finish().failure == DoctorStoreFailure::PermissionDenied);
    }
    CHECK(fixture.store->status().failure == DoctorStoreFailure::PermissionDenied);
    CHECK(disk(fixture.temporary.path()) == before);
    return 0;
}

/** 合併的寫入做到一半才失敗（後面一段被別人鎖住）時改回逐行寫，寫得下的前幾行要留下。 */
int test_merged_write_falls_back_to_single_lines() {
    Store fixture;
    fixture.open();
    CHECK(fixture.store->enable().ok() && fixture.fill(1, 1));
    const auto path = fixture.record("doctor-record-1.jsonl");
    const auto line = static_cast<DWORD>(fs::file_size(path));
    auto other = boshiamy::win32::open_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
    CHECK(other && LockFile(other.get(), line * 3 + line / 2, 0, line * 10, 0));
    {
        DoctorStore::Batch batch(*fixture.store);
        for (int index = 2; index <= 6; ++index) CHECK(fixture.store->append(event_at(fixture.clock, index)).ok());
        CHECK(!batch.finish().ok());
    }
    other.reset();
    CHECK(!fixture.store->status().collecting);
    CHECK(fixture.store->read_records().value.size() == 3);
    return 0;
}

/** 一次附加的量就超過容量上限時，寫完仍不能超過。 */
int test_batch_respects_the_cap() {
    Store fixture;
    fixture.limits.max_record_bytes = 1'200;
    fixture.limits.max_raw_bytes = 3'600;
    fixture.open();
    CHECK(fixture.store->enable().ok());
    {
        DoctorStore::Batch batch(*fixture.store);
        for (int index = 1; index <= 60; ++index) CHECK(fixture.store->append(event_at(fixture.clock, index)).ok());
        CHECK(batch.finish().ok());
    }
    CHECK(fixture.store->status().raw_bytes <= fixture.limits.max_raw_bytes);
    CHECK(fixture.store->status().sequence_gap > 0);
    return 0;
}

int test_unfinished_batch_leaves_nothing() {
    Store fixture;
    fixture.open();
    CHECK(fixture.store->enable().ok() && fixture.fill(1, 1));
    const auto before = disk(fixture.temporary.path());
    {
        const DoctorStore::Batch batch(*fixture.store);
        CHECK(fixture.store->append(event_at(fixture.clock, 2)).ok());
    }
    CHECK(fixture.store->append(event_at(fixture.clock, 3)).ok());
    CHECK(fixture.store->read_records().value.size() == 2);
    CHECK(disk(fixture.temporary.path()) != before);
    return 0;
}

std::uint64_t bytes_read(const std::function<void()> &work) {
    IO_COUNTERS before{}, after{};
    GetProcessIoCounters(GetCurrentProcess(), &before);
    work();
    GetProcessIoCounters(GetCurrentProcess(), &after);
    return after.ReadTransferCount - before.ReadTransferCount;
}

/** 有索引時只讀作用中的分段，結果與完整讀取相同。 */
int test_index_spares_sealed_segments() {
    Store fixture;
    CHECK(fixture.sealed(40));
    fixture.open();
    const auto expected = fixture.store->status();
    CHECK(expected.failure == DoctorStoreFailure::None);
    CHECK(fs::exists(fixture.index()));
    const auto index = load(fixture.index());
    for (const auto *text : {"producerId", "keyDown", kBuild.version.c_str(), kBuild.source_commit.c_str()})
        CHECK(index.find(text) == std::string::npos);
    const auto indexed = bytes_read([&] { fixture.open(); });
    CHECK(same_status(fixture.store->status(), expected));
    CHECK(fs::remove(fixture.index()));
    fixture.limits.min_index_bytes = std::uint64_t{1} << 40;
    const auto complete = bytes_read([&] { fixture.open(); });
    CHECK(same_status(fixture.store->status(), expected));
    CHECK(complete >= expected.raw_bytes);
    CHECK(indexed < complete / 2);
    CHECK(fixture.store->read_records().value.size() == 40);
    CHECK(fixture.store->append(sample_at(fixture.clock, 41)).ok());
    return 0;
}

/** 索引的任何一個位元組壞掉、被截短或換成別的東西，都只是重新讀取。 */
int test_damaged_index_is_ignored() {
    Store fixture;
    CHECK(fixture.sealed(12));
    fixture.open();
    const auto expected = fixture.store->status();
    const auto index = load(fixture.index());
    CHECK(index.size() > 100);
    fixture.limits.min_index_bytes = std::uint64_t{1} << 40;
    for (std::size_t at = 0; at < index.size(); at += 7) {
        auto damaged = index;
        damaged[at] ^= 0x41;
        store_file(fixture.index(), at % 2 ? damaged : index.substr(0, at));
        fixture.open();
        CHECK(same_status(fixture.store->status(), expected));
        // 看不懂的索引不留著，換成這次重新讀到的內容。
        CHECK(load(fixture.index()) != damaged);
    }
    CHECK(fixture.store->read_performance_samples().value.size() == 12);
    return 0;
}

/** 索引寫好之後分段才被改動：寫入時間或大小不同就重讀，並發現損壞。 */
int test_index_does_not_hide_changes() {
    Store fixture;
    CHECK(fixture.sealed(12));
    fixture.open();
    CHECK(fs::exists(fixture.index()));
    fixture.store.reset();
    CHECK(tamper(fixture.record("doctor-record-2.jsonl"), "\"epoch\":0", "\"epoch\":8"));
    fixture.open();
    CHECK(fixture.store->status().failure == DoctorStoreFailure::InvalidSchema);
    CHECK(fixture.store->status().ignored_lines == 1);
    CHECK(fixture.store->read_records().value.size() == 11);
    return 0;
}

/** 剛寫完的分段不能記進索引：同一個時間刻度內的改動看不出來。 */
int test_recent_segments_are_not_indexed() {
    Store fixture;
    CHECK(fixture.sealed(12));
    for (const auto &entry : fs::directory_iterator(fixture.temporary.path() / "records")) CHECK(age(entry.path(), 0));
    fixture.open();
    CHECK(!fs::exists(fixture.index()));
    age_records(fixture.temporary.path());
    CHECK(age(fixture.record("doctor-record-1.jsonl"), 0));
    fixture.open();
    CHECK(fs::exists(fixture.index()));
    fixture.store.reset();
    CHECK(tamper_quietly(fixture.record("doctor-record-1.jsonl"), "\"epoch\":0", "\"epoch\":8"));
    fixture.open();
    CHECK(fixture.store->status().ignored_lines == 1);
    return 0;
}

/** 清除連同索引一起完成；索引刪不掉時清除就不算完成。 */
int test_clear_removes_index() {
    Store fixture;
    CHECK(fixture.sealed(12));
    fixture.open();
    CHECK(fs::exists(fixture.index()));
    auto lock = boshiamy::win32::open_file(fixture.index(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    CHECK(lock != nullptr);
    CHECK(fixture.store->clear().failure == DoctorStoreFailure::ClearIncomplete);
    CHECK(fixture.store->status().pending_clear);
    lock.reset();
    CHECK(fixture.store->clear().ok());
    CHECK(fs::is_empty(fixture.temporary.path() / "records"));
    return 0;
}

/** 索引寫不出去時收集照常，狀態也看不出差別。 */
int test_unwritable_index_is_silent() {
    Store fixture;
    CHECK(fixture.sealed(12));
    CHECK(fs::create_directory(fixture.index()));
    fixture.open();
    CHECK(fixture.store->status().failure == DoctorStoreFailure::None);
    CHECK(fixture.store->status().collecting);
    CHECK(fixture.fill(13, 20));
    CHECK(fixture.store->status().failure == DoctorStoreFailure::None);
    return 0;
}

/** 分段過期後，它的時間與序號不能繼續留在索引裡。 */
int test_expired_segments_leave_index() {
    Store fixture;
    CHECK(fixture.sealed(12));
    fixture.open();
    const auto oldest = fixture.store->status().oldest_retained_ms;
    std::string needle;
    files::append_value(&needle, oldest);
    CHECK(load(fixture.index()).find(needle) != std::string::npos);
    fixture.clock.wall = oldest + fixture.limits.max_age_ms + 3'500;
    fixture.open();
    CHECK(fixture.store->status().oldest_retained_ms > oldest);
    CHECK(load(fixture.index()).find(needle) == std::string::npos);
    fixture.clock.advance(fixture.limits.max_age_ms);
    fixture.open();
    CHECK(!fixture.store->status().has_retained_range);
    CHECK(fs::is_empty(fixture.temporary.path() / "records"));
    return 0;
}

/** 索引用的檔名在舊版眼中是殘留的暫存檔，開啟時會刪掉。 */
int test_index_name_is_an_old_staging_file() {
    const auto parsed = files::parse_file_name(fs::path(files::kIndexName));
    CHECK(parsed.stage && parsed.kind == files::FileKind::Record);
    return 0;
}

/** 期限跨過作用中的分段時最多每分鐘重寫一次，過期的紀錄一筆都不多留。 */
int test_expiry_rewrites_at_most_once_a_minute() {
    Store fixture;
    fixture.open();
    CHECK(fixture.store->enable().ok());
    CHECK(fixture.fill(1, 400));
    fixture.clock.wall += fixture.limits.max_age_ms - 400'000;
    const auto path = fixture.record("doctor-record-1.jsonl");
    const auto file_id = [&] {
        const auto file = boshiamy::win32::open_file(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
        BY_HANDLE_FILE_INFORMATION info{};
        GetFileInformationByHandle(file.get(), &info);
        return std::uint64_t{info.nFileIndexHigh} << 32 | info.nFileIndexLow;
    };
    auto current = file_id();
    int rewrites = 0;
    for (int second = 1; second <= 180; ++second) {
        fixture.clock.advance(1'000);
        CHECK(fixture.store->append(event_at(fixture.clock, 400 + second)).ok());
        const auto status = fixture.store->status();
        CHECK(status.oldest_retained_ms >= fixture.clock.wall - fixture.limits.max_age_ms);
        CHECK(status.oldest_retained_ms <= fixture.clock.wall - fixture.limits.max_age_ms + 61'000);
        const auto next = file_id();
        rewrites += next != std::exchange(current, next);
    }
    CHECK(rewrites >= 3 && rewrites <= 4);
    // 移除的紀錄仍計入缺口。
    CHECK(fixture.store->read_records().value.size() + fixture.store->status().sequence_gap == 580);
    return 0;
}

struct Child {
    PROCESS_INFORMATION info{};
    Child() {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring command = L"\"" + std::wstring(path) + L"\" --wait";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                       &info);
    }
    void stop() {
        if (!info.hProcess) return;
        TerminateProcess(info.hProcess, 0);
        WaitForSingleObject(info.hProcess, 10'000);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        info = {};
    }
    ~Child() { stop(); }
};

/** 新程序在下一次就出現，結束後立刻忘掉；看過的程序沿用同一份身分。 */
int test_process_watch_follows_processes() {
    ProcessWatch watch;
    std::map<DWORD, std::uint64_t> seen;
    std::map<DWORD, HANDLE> handles;
    const auto visit = [&] {
        seen.clear();
        watch.visit([&](DWORD process_id, ProcessWatch::Process &process) {
            seen[process_id] = process.creation;
            handles[process_id] = process.handle.get();
        });
    };
    visit();
    std::uint64_t own = 0;
    CHECK(detail::process_creation_stamp(&own));
    CHECK(seen[GetCurrentProcessId()] == own);
    Child child;
    CHECK(child.info.hProcess != nullptr);
    const DWORD process_id = child.info.dwProcessId;
    std::uint64_t creation = 0;
    CHECK(detail::creation_stamp(child.info.hProcess, &creation));
    visit();
    CHECK(seen[process_id] == creation);
    CHECK(seen[GetCurrentProcessId()] == own);
    child.stop();
    visit();
    CHECK(seen.count(process_id) == 0);
    // 控制代碼已經放掉，系統才能回收這個 PID。
    CHECK(GetProcessId(handles[process_id]) != process_id);
    return 0;
}

/** 看過的程序後來才建立共享記憶體，也要在下一次就發現。 */
int test_process_watch_notices_new_mapping() {
    ProcessWatch watch;
    bool doctor = false, analysis = false;
    const auto visit = [&] {
        watch.visit([&](DWORD process_id, ProcessWatch::Process &process) {
            if (process_id != GetCurrentProcessId()) return;
            doctor = ProcessWatch::exists(process.doctor_mapping);
            analysis = ProcessWatch::exists(process.analysis_mapping);
        });
    };
    visit();
    CHECK(!doctor && !analysis);
    std::uint64_t creation = 0;
    CHECK(detail::process_creation_stamp(&creation));
    const auto create = [&](const std::wstring &name) {
        return boshiamy::win32::Handle(
            CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 4'096, name.c_str()));
    };
    const auto first = create(detail::local_mapping_name(GetCurrentProcessId(), creation));
    CHECK(first != nullptr);
    visit();
    CHECK(doctor && !analysis);
    const auto second = create(boshiamy::analysis::analysis_mapping_name(GetCurrentProcessId(), creation));
    CHECK(second != nullptr);
    visit();
    CHECK(doctor && analysis);
    return 0;
}

/** 索引只留現存的分段：容量淘汰、淘汰中斷、寫新索引前當機都一樣。 */
int test_index_only_lists_existing_segments() {
    const auto needle_of = [](std::int64_t wall) {
        std::string bytes;
        files::append_value(&bytes, wall);
        return bytes;
    };
    { // 容量淘汰
        Store fixture;
        CHECK(fixture.sealed(12));
        fixture.open();
        const auto needle = needle_of(fixture.store->status().oldest_retained_ms);
        CHECK(load(fixture.index()).find(needle) != std::string::npos);
        fixture.limits.max_raw_bytes = fixture.store->status().raw_bytes + 1;
        fixture.open();
        for (int next = 13; fs::exists(fixture.record("doctor-record-1.jsonl")) ||
                            fs::exists(fixture.record("doctor-performance-1.jsonl")); ++next)
            CHECK(fixture.fill(next, next));
        CHECK(load(fixture.index()).find(needle) == std::string::npos);
    }
    { // 刪了分段、還沒寫新索引就當機
        Store fixture;
        CHECK(fixture.sealed(12));
        fixture.open();
        const auto needle = needle_of(fixture.store->status().oldest_retained_ms);
        fixture.store.reset();
        CHECK(fs::remove(fixture.record("doctor-record-1.jsonl")));
        CHECK(fs::remove(fixture.record("doctor-performance-1.jsonl")));
        fixture.limits.min_index_bytes = std::uint64_t{1} << 40;
        fixture.open();
        CHECK(load(fixture.index()).find(needle) == std::string::npos);
    }
    { // 過期淘汰刪檔失敗後結束，重開時補完
        Store fixture;
        CHECK(fixture.sealed(12));
        fixture.open();
        const auto needle = needle_of(fixture.store->status().oldest_retained_ms);
        fixture.limits.min_index_bytes = std::uint64_t{1} << 40;
        fixture.clock.advance(fixture.limits.max_age_ms - 5'000);
        fixture.faults.operation = DoctorIoOperation::DeleteOldRecord;
        for (int at = 1; at < 100; ++at) fixture.faults.fail_at.insert(at);
        fixture.open();
        fixture.faults.fail_at.clear();
        fixture.open();
        CHECK(load(fixture.index()).find(needle) == std::string::npos);
    }
    { // 後面的分段一直刪不掉時，前面已刪除的分段照樣離開索引
        Store fixture;
        fixture.limits.max_record_bytes = 1'200;
        fixture.limits.min_index_bytes = 1;
        fixture.open();
        CHECK(fixture.store->enable().ok());
        for (int next = 1; next <= 12; ++next) {
            fixture.clock.advance(1'000);
            CHECK(fixture.store->append(event_at(fixture.clock, next)).ok());
        }
        fixture.store.reset();
        age_records(fixture.temporary.path());
        fixture.open();
        const auto needle = needle_of(fixture.store->status().oldest_retained_ms);
        CHECK(load(fixture.index()).find(needle) != std::string::npos);
        const auto lock = boshiamy::win32::open_file(
            fixture.record("doctor-record-2.jsonl"), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
        CHECK(lock != nullptr);
        fixture.clock.advance(fixture.limits.max_age_ms + 1);
        CHECK(!fixture.store->append(event_at(fixture.clock, 13)).ok());
        CHECK(!fs::exists(fixture.record("doctor-record-1.jsonl")));
        CHECK(fs::exists(fixture.record("doctor-record-2.jsonl")));
        CHECK(!fs::exists(fixture.index()) || load(fixture.index()).find(needle) == std::string::npos);
    }
    return 0;
}

constexpr TestCase kTests[] = {
    {"crc-matches-bitwise", test_crc_matches_bitwise},
    {"mutated-lines-decode-the-same", test_mutated_lines_decode_the_same},
    {"batch-matches-single-appends", test_batch_matches_single_appends},
    {"batch-reports-blocked-write", test_batch_reports_blocked_write},
    {"merged-write-falls-back-to-single-lines", test_merged_write_falls_back_to_single_lines},
    {"batch-respects-the-cap", test_batch_respects_the_cap},
    {"unfinished-batch-leaves-nothing", test_unfinished_batch_leaves_nothing},
    {"index-spares-sealed-segments", test_index_spares_sealed_segments},
    {"damaged-index-is-ignored", test_damaged_index_is_ignored},
    {"index-does-not-hide-changes", test_index_does_not_hide_changes},
    {"recent-segments-are-not-indexed", test_recent_segments_are_not_indexed},
    {"clear-removes-index", test_clear_removes_index},
    {"unwritable-index-is-silent", test_unwritable_index_is_silent},
    {"expired-segments-leave-index", test_expired_segments_leave_index},
    {"index-only-lists-existing-segments", test_index_only_lists_existing_segments},
    {"index-name-is-an-old-staging-file", test_index_name_is_an_old_staging_file},
    {"expiry-rewrites-at-most-once-a-minute", test_expiry_rewrites_at_most_once_a_minute},
    {"process-watch-follows-processes", test_process_watch_follows_processes},
    {"process-watch-notices-new-mapping", test_process_watch_notices_new_mapping},
};

} // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::string(argv[1]) == "--wait") {
        Sleep(60'000);
        return 0;
    }
    return run_tests(kTests);
}
