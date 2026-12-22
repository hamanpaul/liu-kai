#ifndef LIUKAI_WINDOWS_ANALYSIS_STORE_HPP
#define LIUKAI_WINDOWS_ANALYSIS_STORE_HPP

#include "analysis_codec.hpp"
#include "analysis_security.hpp"
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wparentheses"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "doctor_store.hpp"
#include "tsf/doctor_transport.hpp"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <aclapi.h>

#include <array>
#include <filesystem>

namespace boshiamy::analysis {

enum class AnalysisStoreFailure : std::uint32_t {
    None = 0,
    Disabled = 1,
    NotFound = 2,
    GenerationMismatch = 3,
    InvalidSnapshot = 4,
    InvalidContent = 5,
    Incomplete = 6,
    UnsafePath = 7,
    UnsafeAcl = 8,
    Conflict = 9,
    DiskFull = 10,
    PermissionDenied = 11,
    IoError = 12,
};

struct AnalysisStoreActionResult {
    AnalysisStoreFailure failure = AnalysisStoreFailure::None;
    std::int32_t platform_result_code = 0;

    bool ok() const noexcept { return failure == AnalysisStoreFailure::None; }
};

struct AnalysisStoreClearResult : AnalysisStoreActionResult {
    ClearResult clear_result = ClearResult::CLEARED;
};

struct AnalysisStoreStatus : AnalysisStoreActionResult {
    bool enabled = false;
    bool collecting = false;
    std::int64_t generation = 1;
};

struct AnalysisClock {
    virtual ~AnalysisClock() = default;
    virtual std::int64_t wall_utc_ms() const = 0;
};

enum class AnalysisIoOperation : std::uint32_t { WritePending = 1, ReplaceSnapshot = 2, DeletePending = 3 };

struct AnalysisIoFault {
    AnalysisStoreFailure failure = AnalysisStoreFailure::IoError;
    std::int32_t platform_result_code = 0;
};

struct AnalysisIoFaults {
    virtual ~AnalysisIoFaults() = default;
    virtual std::optional<AnalysisIoFault> before(AnalysisIoOperation operation) = 0;
};

inline AnalysisStoreActionResult analysis_io_result(DWORD error) noexcept {
    const bool full = error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL;
    const bool denied =
        error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
    return {full ? AnalysisStoreFailure::DiskFull
                 : denied ? AnalysisStoreFailure::PermissionDenied : AnalysisStoreFailure::IoError,
        HRESULT_FROM_WIN32(error)};
}

/**
 * 只有目前使用者能存取的單一快照檔。每次變更先寫 snapshot.pending，再以暫存檔原子換掉 snapshot.tsv，最後刪除 pending；
 * 中途當機會留下痕跡，下次開啟時停在 Incomplete，等使用者清除。內部步驟以拋出 AnalysisStoreActionResult 回報失敗。
 */
class AnalysisStore {
public:
    AnalysisStore(const AnalysisStore&) = delete;
    AnalysisStore& operator=(const AnalysisStore&) = delete;

    static std::unique_ptr<AnalysisStore> open(
        const std::filesystem::path& root, const AnalysisClock& clock, AnalysisIoFaults* io_faults = nullptr) {
        return std::unique_ptr<AnalysisStore>(new AnalysisStore(root, clock, io_faults));
    }

    AnalysisStoreStatus status() const noexcept {
        return {failure_, runtime_enabled_, runtime_enabled_ && failure_.ok(), runtime_generation_};
    }

    AnalysisSnapshot snapshot() const { return snapshot_; }

    AnalysisStoreActionResult enable() {
        if (!baseline_trusted_) return failure_;
        AnalysisSnapshot next = snapshot_;
        next.control.enabled = true;
        next.control.consent_version = 1;
        next.control.generation = runtime_generation_;
        runtime_enabled_ = false;
        return persist(next);
    }

    AnalysisStoreActionResult disable() {
        runtime_enabled_ = false;
        if (!baseline_trusted_) return failure_;
        advance_generation();
        AnalysisSnapshot next = snapshot_;
        next.control.enabled = false;
        next.control.generation = runtime_generation_;
        return persist(next);
    }

    AnalysisStoreClearResult clear_and_disable() {
        const auto previous = runtime_generation_;
        advance_generation();
        runtime_enabled_ = false;
        AnalysisSnapshot next;
        next.control.generation = runtime_generation_;
        return {persist(next), previous == runtime_generation_ ? ClearResult::CLEARED_AT_GENERATION_LIMIT
                                                               : ClearResult::CLEARED};
    }

    AnalysisStoreActionResult confirm_pair(std::int64_t generation, const PairKey& key, std::int64_t event_utc_ms) {
        return mutate(generation, [&](AnalysisRecords& records) {
            records.confirm_pair(key, event_utc_ms);
            return true;
        });
    }

    AnalysisStoreActionResult observe(std::int64_t generation, const ObservationKey& key, std::int64_t event_utc_ms) {
        return mutate(generation, [&](AnalysisRecords& records) {
            records.observe(key, event_utc_ms);
            return true;
        });
    }

    AnalysisStoreActionResult edit_category(std::int64_t generation, const PairKey& key, PairCategory category) {
        return mutate(generation, [&](AnalysisRecords& records) { return records.edit_category(key, category); });
    }

    AnalysisStoreActionResult delete_pair(std::int64_t generation, const PairKey& key) {
        return mutate(generation, [&](AnalysisRecords& records) { return records.delete_pair(key); });
    }

    AnalysisStoreActionResult delete_observation(std::int64_t generation, const ObservationKey& key) {
        return mutate(generation, [&](AnalysisRecords& records) { return records.delete_observation(key); });
    }

    AnalysisStoreActionResult note_dropped(std::int64_t generation, std::int64_t count = 1) {
        return mutate(generation, [&](AnalysisRecords& records) {
            records.note_dropped(count);
            return true;
        });
    }

private:
    enum File : std::size_t { Snapshot, Temporary, Pending };
    using Presence = std::array<bool, 3>;

    AnalysisStore(const std::filesystem::path& root, const AnalysisClock& clock, AnalysisIoFaults* io_faults)
        : root_(root),
          paths_{root / L"snapshot.tsv", root / L"snapshot.tsv.tmp", root / L"snapshot.pending"},
          clock_(clock),
          io_faults_(io_faults) {
        try {
            load();
        } catch (const AnalysisStoreActionResult& failure) {
            snapshot_ = AnalysisSnapshot{};
            snapshot_.control.generation = runtime_generation_;
            baseline_trusted_ = runtime_enabled_ = false;
            failure_ = failure;
        }
    }

    [[noreturn]] static void fail(AnalysisStoreFailure failure, HRESULT code) {
        throw AnalysisStoreActionResult{failure, code};
    }
    [[noreturn]] static void fail_win32(DWORD error = GetLastError()) { throw analysis_io_result(error); }

    static void check(const doctor::DoctorStoreActionResult& result) {
        if (result.ok()) return;
        fail(result.failure == doctor::DoctorStoreFailure::DiskFull ? AnalysisStoreFailure::DiskFull
                : result.failure == doctor::DoctorStoreFailure::PermissionDenied
                ? AnalysisStoreFailure::PermissionDenied : AnalysisStoreFailure::IoError,
            result.platform_result_code);
    }

    template <typename Change> AnalysisStoreActionResult mutate(std::int64_t generation, Change change) {
        if (generation != runtime_generation_) return {AnalysisStoreFailure::GenerationMismatch};
        if (!failure_.ok()) return failure_;
        if (!runtime_enabled_) return {AnalysisStoreFailure::Disabled};
        AnalysisRecords records(snapshot_);
        try {
            if (!change(records)) return {AnalysisStoreFailure::NotFound};
            return persist(records.bounded_snapshot(clock_.wall_utc_ms()));
        } catch (const std::exception&) {
            return {AnalysisStoreFailure::InvalidSnapshot};
        }
    }

    void advance_generation() {
        if (runtime_generation_ != std::numeric_limits<std::int64_t>::max()) ++runtime_generation_;
    }

    static std::optional<AnalysisSnapshot> decode(const std::string& bytes) {
        try {
            return AnalysisCodec::decode(bytes);
        } catch (const std::invalid_argument&) {
            return std::nullopt;
        }
    }

    void load() {
        if (root_exists()) {
            const auto present = inspect();
            if (present[Temporary] || present[Pending]) {
                // 未完成的交易不採用，只沿用讀得出來的世代，讓之後的清除仍會遞增。
                recover_generation(present);
                fail(AnalysisStoreFailure::Incomplete, E_FAIL);
            }
            if (present[Snapshot]) return load_snapshot();
        }
        baseline_trusted_ = true;
    }

    void recover_generation(const Presence& present) {
        if (!present[Snapshot]) return;
        try {
            if (const auto recovered = decode(read_snapshot())) runtime_generation_ = recovered->control.generation;
        } catch (const AnalysisStoreActionResult&) {
        }
    }

    void load_snapshot() {
        baseline_bytes_ = read_snapshot();
        const auto stored = decode(*baseline_bytes_);
        if (!stored) fail(AnalysisStoreFailure::InvalidContent, E_INVALIDARG);
        snapshot_ = *stored;
        runtime_generation_ = snapshot_.control.generation;
        AnalysisSnapshot maintained;
        std::string maintained_bytes;
        try {
            maintained = AnalysisRecords(snapshot_).bounded_snapshot(clock_.wall_utc_ms());
            maintained_bytes = AnalysisCodec::encode(maintained);
        } catch (const std::exception&) {
            fail(AnalysisStoreFailure::InvalidContent, E_INVALIDARG);
        }
        runtime_enabled_ = snapshot_.control.enabled;
        baseline_trusted_ = true;
        if (maintained_bytes != *baseline_bytes_) persist(maintained);
    }

    AnalysisStoreActionResult persist(const AnalysisSnapshot& next) {
        std::string bytes;
        try {
            bytes = AnalysisCodec::encode(next);
        } catch (const std::exception&) {
            return {AnalysisStoreFailure::InvalidSnapshot};
        }
        try {
            commit(bytes);
        } catch (const AnalysisStoreActionResult& failure) {
            if (runtime_enabled_) advance_generation();
            runtime_enabled_ = false;
            return failure_ = failure;
        }
        snapshot_ = next;
        baseline_trusted_ = true;
        baseline_bytes_ = std::move(bytes);
        runtime_enabled_ = next.control.enabled;
        runtime_generation_ = next.control.generation;
        own_recovery_ = false;
        own_in_flight_bytes_.reset();
        return failure_ = {};
    }

    void commit(const std::string& bytes) {
        namespace files = doctor::doctor_store_detail;
        if (!root_exists()) create_root();
        const auto present = inspect();
        if (baseline_trusted_) verify_baseline(present);

        before(AnalysisIoOperation::WritePending);
        check(files::write_file_exact(paths_[Pending], "PENDING\n", true));
        own_recovery_ = true;
        check_security(paths_[Pending], false);
        if (present[Temporary]) check(files::delete_owned_file(paths_[Temporary]));

        before(AnalysisIoOperation::ReplaceSnapshot);
        check(files::replace_file_atomic(paths_[Snapshot], bytes, paths_[Temporary]));
        own_in_flight_bytes_ = bytes;
        check_security(paths_[Snapshot], false);

        before(AnalysisIoOperation::DeletePending);
        check(files::delete_owned_file(paths_[Pending]));
        if (inspect() != Presence{true, false, false}) fail(AnalysisStoreFailure::Incomplete, E_FAIL);
    }

    /** 磁碟內容必須仍是上次讀到或寫入的樣子；只有自己沒做完的交易可以接手殘留檔案。 */
    void verify_baseline(const Presence& present) const {
        if ((present[Temporary] || present[Pending]) && !own_recovery_) fail(AnalysisStoreFailure::Incomplete, E_FAIL);
        const auto& expected = own_in_flight_bytes_ ? own_in_flight_bytes_ : baseline_bytes_;
        if (present[Snapshot] != expected.has_value() || (own_in_flight_bytes_ && !present[Pending]) ||
            (expected && read_snapshot() != *expected))
            fail(AnalysisStoreFailure::Conflict, STG_E_NOTCURRENT);
    }

    bool root_exists() const {
        const DWORD attributes = GetFileAttributesW(root_.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
            fail(AnalysisStoreFailure::IoError, HRESULT_FROM_WIN32(error));
        }
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) || !(attributes & FILE_ATTRIBUTE_DIRECTORY))
            fail(AnalysisStoreFailure::UnsafePath, E_INVALIDARG);
        check_security(root_, true);
        return true;
    }

    void create_root() const {
        std::error_code error;
        if (root_.has_parent_path()) std::filesystem::create_directories(root_.parent_path(), error);
        if (error) fail(AnalysisStoreFailure::IoError, HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND));
        const auto sid = analysis_token_sid(GetCurrentProcessToken());
        if (sid.empty()) fail(AnalysisStoreFailure::UnsafeAcl, E_ACCESSDENIED);
        AnalysisSecurity security;
        if (!security.build(L"D:P(A;OICI;FA;;;" + sid + L")")) fail(AnalysisStoreFailure::UnsafeAcl, security.result);
        if (!CreateDirectoryW(root_.c_str(), &security.attributes) && GetLastError() != ERROR_ALREADY_EXISTS) fail_win32();
        check_security(root_, true);
    }

    Presence inspect() const {
        struct FindCloser {
            using pointer = HANDLE;
            void operator()(HANDLE find) const noexcept { FindClose(find); }
        };
        Presence present{};
        WIN32_FIND_DATAW found{};
        const HANDLE raw = FindFirstFileW((root_ / L"*").c_str(), &found);
        if (raw == INVALID_HANDLE_VALUE) fail_win32();
        const std::unique_ptr<void, FindCloser> find(raw);
        do {
            const std::wstring name = found.cFileName;
            if (name == L"." || name == L"..") continue;
            const auto known = std::find(paths_.begin(), paths_.end(), root_ / name);
            if (known == paths_.end()) fail(AnalysisStoreFailure::UnsafePath, E_INVALIDARG);
            if (found.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
                fail(AnalysisStoreFailure::UnsafePath, E_ACCESSDENIED);
            present[known - paths_.begin()] = true;
        } while (FindNextFileW(raw, &found));
        if (GetLastError() != ERROR_NO_MORE_FILES) fail_win32();
        for (std::size_t index = 0; index < present.size(); ++index)
            if (present[index]) check_security(paths_[index], false);
        return present;
    }

    std::string read_snapshot() const {
        auto file = win32::open_file(paths_[Snapshot], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_ATTRIBUTE_NORMAL);
        LARGE_INTEGER size{};
        if (!file || !GetFileSizeEx(file.get(), &size)) fail_win32();
        if (static_cast<std::uint64_t>(size.QuadPart) > kAnalysisMaxBytes)
            fail(AnalysisStoreFailure::InvalidContent, E_INVALIDARG);
        file.reset();
        std::string bytes;
        check(doctor::doctor_store_detail::read_file_bounded(paths_[Snapshot], kAnalysisMaxBytes, &bytes));
        return bytes;
    }

    /** 擁有者與唯一的允許項目都必須是目前使用者，而且有完整權限。 */
    static void check_security(const std::filesystem::path& path, bool require_protected) {
        PSECURITY_DESCRIPTOR raw = nullptr;
        const DWORD error = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, nullptr, &raw);
        const win32::Local<void> descriptor(raw);
        if (error != ERROR_SUCCESS) fail(AnalysisStoreFailure::UnsafeAcl, HRESULT_FROM_WIN32(error));
        const auto* ace = analysis_owner_ace(raw, analysis_token_sid(GetCurrentProcessToken()), require_protected);
        if (!ace || (ace->Mask & FILE_ALL_ACCESS) != FILE_ALL_ACCESS)
            fail(AnalysisStoreFailure::UnsafeAcl, E_ACCESSDENIED);
    }

    void before(AnalysisIoOperation operation) const {
        const auto fault = io_faults_ ? io_faults_->before(operation) : std::nullopt;
        if (fault) fail(fault->failure, fault->platform_result_code);
    }

    std::filesystem::path root_;
    std::array<std::filesystem::path, 3> paths_;
    const AnalysisClock& clock_;
    AnalysisIoFaults* io_faults_;

    AnalysisSnapshot snapshot_;
    bool baseline_trusted_ = false;
    std::optional<std::string> baseline_bytes_;
    bool own_recovery_ = false;
    std::optional<std::string> own_in_flight_bytes_;
    bool runtime_enabled_ = false;
    std::int64_t runtime_generation_ = 1;
    AnalysisStoreActionResult failure_;
};

}  // namespace boshiamy::analysis

#endif
