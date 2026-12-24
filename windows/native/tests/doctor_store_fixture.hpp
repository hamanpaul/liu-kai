#ifndef BOSHIAMY_WINDOWS_TESTS_DOCTOR_STORE_FIXTURE_HPP
#define BOSHIAMY_WINDOWS_TESTS_DOCTOR_STORE_FIXTURE_HPP

// 儲存庫測試共用的暫存資料夾、時鐘、錯誤注入與紀錄產生器。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../doctor_store.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#define CHECK(value) \
    do { \
        if (!(value)) { \
            std::cerr << __func__ << ':' << __LINE__ << ": " << #value << '\n'; \
            return 1; \
        } \
    } while (false)

namespace doctor_fixture {

using namespace boshiamy::doctor;
namespace fs = std::filesystem;
namespace files = doctor_store_detail;

inline constexpr std::int64_t kStartWallMs = 1'764'057'600'000;
inline const DoctorBuildMetadata kBuild{"0.1.0-fixture", "e045f978eb52001abc8b632482a6f4536cbdf2ab"};

class TempDirectory {
public:
    TempDirectory() {
        static int counter = 0;
        path_ = fs::temp_directory_path() /
            (L"liu-kai-doctor-fixture-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++counter));
        if (!fs::create_directory(path_)) throw std::runtime_error("Test directory already exists");
    }
    TempDirectory(const TempDirectory &) = delete;
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    const fs::path &path() const noexcept { return path_; }

private:
    fs::path path_;
};

struct Clock final : DoctorClock {
    std::int64_t wall = kStartWallMs;
    std::int64_t monotonic = 9'000'000'000;
    std::int64_t wall_utc_ms() const override { return wall; }
    std::int64_t monotonic_ns() const override { return monotonic; }
    void advance(std::int64_t milliseconds) {
        wall += milliseconds;
        monotonic += milliseconds * 1'000'000;
    }
};

/** 第 fail_at 次遇到 operation 時失敗，從 1 起算。 */
struct Faults final : DoctorIoFaults {
    DoctorIoOperation operation = DoctorIoOperation::AppendRecord;
    std::set<int> fail_at;
    int seen = 0;
    std::optional<DoctorIoFault> before(DoctorIoOperation current) override {
        if (current != operation || fail_at.count(++seen) == 0) return std::nullopt;
        return DoctorIoFault{DoctorStoreFailure::DiskFull, HRESULT_FROM_WIN32(ERROR_DISK_FULL)};
    }
};

inline std::string load(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

inline void store_file(const fs::path &path, const std::string &bytes) {
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(bytes.data(), bytes.size());
}

/** 相同長度的改動：把第一次出現的 from 換成 to。 */
inline bool tamper(const fs::path &path, const std::string &from, const std::string &to) {
    auto bytes = load(path);
    const auto at = bytes.find(from);
    if (at == std::string::npos || from.size() != to.size()) return false;
    bytes.replace(at, from.size(), to);
    store_file(path, bytes);
    return load(path) == bytes;
}

inline bool set_written_at(const fs::path &path, std::uint64_t ticks) {
    const auto file = boshiamy::win32::open_file(path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, OPEN_EXISTING);
    const FILETIME time{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    return file && SetFileTime(file.get(), nullptr, nullptr, &time);
}

/** 和 tamper 相同，但寫入時間精確還原。fs::last_write_time 在發行用的工具鏈只有秒級精度，不能用來還原。 */
inline bool tamper_quietly(const fs::path &path, const std::string &from, const std::string &to) {
    const auto before = files::file_stamp(path);
    return before.written_at != 0 && tamper(path, from, to) && set_written_at(path, before.written_at) &&
        files::file_stamp(path) == before;
}

/** 把寫入時間往回調，模擬很久以前寫好的檔案。 */
inline bool age(const fs::path &path, std::int64_t seconds = 600) {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return set_written_at(path, files::file_ticks(now) - seconds * 10'000'000);
}

inline void age_records(const fs::path &root) {
    for (const auto &entry : fs::directory_iterator(root / "records")) age(entry.path());
}

inline DoctorEventRecord event_at(const Clock &clock, std::int64_t sequence, std::int64_t epoch = 0) {
    DoctorEventRecord event;
    event.producer_id = 11;
    event.session_id = 1;
    event.epoch = epoch;
    event.sequence = sequence;
    event.monotonic_ns = clock.monotonic;
    event.wall_utc_ms = clock.wall;
    return event;
}

inline DoctorPerformanceSample sample_at(const Clock &clock, std::int64_t sequence, std::int64_t epoch = 0) {
    DoctorPerformanceSample sample;
    sample.producer_id = 12;
    sample.session_id = 1;
    sample.epoch = epoch;
    sample.sequence = sequence;
    sample.monotonic_start_ns = sequence * 1'000;
    sample.monotonic_end_ns = sequence * 1'000 + 500;
    sample.wall_utc_ms = clock.wall;
    sample.cpu_delta_100ns = 7;
    sample.private_bytes = 1'000'000;
    sample.working_set_bytes = 2'000'000;
    return sample;
}

/** records 裡所有檔案的名稱與內容；不含索引。 */
inline std::vector<std::pair<std::string, std::string>> disk(const fs::path &root) {
    std::vector<std::pair<std::string, std::string>> found;
    for (const auto &entry : fs::directory_iterator(root / "records"))
        if (entry.path().extension() == ".jsonl")
            found.emplace_back(entry.path().filename().string(), load(entry.path()));
    std::sort(found.begin(), found.end());
    return found;
}

inline bool same_status(const DoctorStoreState &left, const DoctorStoreState &right) {
    return left.enabled == right.enabled && left.collecting == right.collecting && left.epoch == right.epoch &&
        left.failure == right.failure && left.platform_result_code == right.platform_result_code &&
        left.raw_bytes == right.raw_bytes && left.sequence_gap == right.sequence_gap &&
        left.ignored_lines == right.ignored_lines && left.has_retained_range == right.has_retained_range &&
        left.oldest_retained_ms == right.oldest_retained_ms && left.newest_retained_ms == right.newest_retained_ms;
}

struct TestCase {
    const char *name;
    int (*run)();
};

template <std::size_t Count>
int run_tests(const TestCase (&tests)[Count]) {
    int failed = 0;
    for (const auto &test : tests) {
        const int result = test.run();
        std::cout << (result == 0 ? "PASS: " : "FAILED: ") << test.name << '\n';
        failed += result != 0;
    }
    return failed != 0;
}

} // namespace doctor_fixture

#endif
