#ifndef LIUKAI_WINDOWS_ANALYSIS_STORE_HPP
#define LIUKAI_WINDOWS_ANALYSIS_STORE_HPP

#include "analysis_codec.hpp"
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
#include <sddl.h>

#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace boshiamy {
namespace analysis {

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

    bool ok() const noexcept {
        return failure == AnalysisStoreFailure::None;
    }
};

struct AnalysisStoreClearResult : AnalysisStoreActionResult {
    ClearResult clear_result = ClearResult::CLEARED;
};

struct AnalysisStoreStatus {
    bool enabled = false;
    bool collecting = false;
    std::int64_t generation = 1;
    AnalysisStoreFailure failure = AnalysisStoreFailure::None;
    std::int32_t platform_result_code = 0;
};

struct AnalysisClock {
    virtual ~AnalysisClock() = default;
    virtual std::int64_t wall_utc_ms() const = 0;
};

enum class AnalysisIoOperation : std::uint32_t {
    WritePending = 1,
    ReplaceSnapshot = 2,
    DeletePending = 3,
};

struct AnalysisIoFault {
    AnalysisStoreFailure failure = AnalysisStoreFailure::IoError;
    std::int32_t platform_result_code = 0;
};

struct AnalysisIoFaults {
    virtual ~AnalysisIoFaults() = default;
    virtual std::optional<AnalysisIoFault> before(
        AnalysisIoOperation operation) = 0;
};

class AnalysisStore {
public:
    AnalysisStore(const AnalysisStore&) = delete;
    AnalysisStore& operator=(const AnalysisStore&) = delete;

    static std::unique_ptr<AnalysisStore> open(
        const std::filesystem::path& root,
        const AnalysisClock& clock,
        AnalysisIoFaults* io_faults = nullptr) {
        return std::unique_ptr<AnalysisStore>(
            new AnalysisStore(root, clock, io_faults));
    }

    AnalysisStoreStatus status() const noexcept {
        return AnalysisStoreStatus{
            runtime_enabled_,
            runtime_enabled_ && failure_ == AnalysisStoreFailure::None,
            runtime_generation_,
            failure_,
            platform_result_code_,
        };
    }

    AnalysisSnapshot snapshot() const {
        return snapshot_;
    }

    AnalysisStoreActionResult enable() {
        if (!baseline_trusted_ &&
            failure_ != AnalysisStoreFailure::None) {
            return visible_failure();
        }
        AnalysisSnapshot next = snapshot_;
        next.control.enabled = true;
        next.control.consent_version = 1;
        next.control.generation = runtime_generation_;
        runtime_enabled_ = false;
        return persist(next, own_recovery_);
    }

    AnalysisStoreActionResult disable() {
        runtime_enabled_ = false;
        if (!baseline_trusted_) return visible_failure();
        const auto next_generation = advance_runtime_generation();
        AnalysisSnapshot next = snapshot_;
        next.control.enabled = false;
        next.control.generation = next_generation;
        return persist(next, true);
    }

    AnalysisStoreClearResult clear_and_disable() {
        const bool at_generation_limit =
            runtime_generation_ ==
                (std::numeric_limits<std::int64_t>::max)();
        advance_runtime_generation();
        const ClearResult clear_result = at_generation_limit
            ? ClearResult::CLEARED_AT_GENERATION_LIMIT
            : ClearResult::CLEARED;
        AnalysisSnapshot next;
        next.control = AnalysisControl{
            false,
            0,
            runtime_generation_,
            0,
            0,
            0,
        };
        runtime_enabled_ = false;
        const auto result = persist(next, true);
        return AnalysisStoreClearResult{{result.failure, result.platform_result_code},
            clear_result};
    }

    AnalysisStoreActionResult confirm_pair(
        std::int64_t generation,
        const PairKey& key,
        std::int64_t event_utc_ms) {
        const auto guard = mutation_guard(generation);
        if (!guard.ok()) return guard;
        AnalysisRecords records(snapshot_);
        try {
            records.confirm_pair(key, event_utc_ms);
            const auto next =
                records.bounded_snapshot(clock_.wall_utc_ms());
            return persist(next, false);
        } catch (const std::exception&) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidSnapshot,
                0,
            };
        }
    }

    AnalysisStoreActionResult observe(
        std::int64_t generation,
        const ObservationKey& key,
        std::int64_t event_utc_ms) {
        const auto guard = mutation_guard(generation);
        if (!guard.ok()) return guard;
        AnalysisRecords records(snapshot_);
        try {
            records.observe(key, event_utc_ms);
            const auto next =
                records.bounded_snapshot(clock_.wall_utc_ms());
            return persist(next, false);
        } catch (const std::exception&) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidSnapshot,
                0,
            };
        }
    }

    AnalysisStoreActionResult edit_category(
        std::int64_t generation,
        const PairKey& key,
        PairCategory category) {
        const auto guard = mutation_guard(generation);
        if (!guard.ok()) return guard;
        AnalysisRecords records(snapshot_);
        try {
            if (!records.edit_category(key, category)) {
                return AnalysisStoreActionResult{
                    AnalysisStoreFailure::NotFound,
                    0,
                };
            }
            const auto next = records.bounded_snapshot(clock_.wall_utc_ms());
            return persist(next, false);
        } catch (const std::exception&) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidSnapshot,
                0,
            };
        }
    }

    AnalysisStoreActionResult delete_pair(
        std::int64_t generation,
        const PairKey& key) {
        const auto guard = mutation_guard(generation);
        if (!guard.ok()) return guard;
        AnalysisRecords records(snapshot_);
        try {
            if (!records.delete_pair(key)) {
                return AnalysisStoreActionResult{
                    AnalysisStoreFailure::NotFound,
                    0,
                };
            }
            const auto next = records.bounded_snapshot(clock_.wall_utc_ms());
            return persist(next, false);
        } catch (const std::exception&) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidSnapshot,
                0,
            };
        }
    }

    AnalysisStoreActionResult delete_observation(
        std::int64_t generation,
        const ObservationKey& key) {
        const auto guard = mutation_guard(generation);
        if (!guard.ok()) return guard;
        AnalysisRecords records(snapshot_);
        try {
            if (!records.delete_observation(key)) {
                return AnalysisStoreActionResult{
                    AnalysisStoreFailure::NotFound,
                    0,
                };
            }
            const auto next = records.bounded_snapshot(clock_.wall_utc_ms());
            return persist(next, false);
        } catch (const std::exception&) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidSnapshot,
                0,
            };
        }
    }

    AnalysisStoreActionResult note_dropped(
        std::int64_t generation,
        std::int64_t count = 1) {
        const auto guard = mutation_guard(generation);
        if (!guard.ok()) return guard;
        AnalysisRecords records(snapshot_);
        try {
            records.note_dropped(count);
            const auto next = records.bounded_snapshot(clock_.wall_utc_ms());
            return persist(next, false);
        } catch (const std::exception&) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidSnapshot,
                0,
            };
        }
    }

private:
    struct DirectoryInspection {
        bool has_snapshot = false;
        bool has_temporary = false;
        bool has_pending = false;
    };

    AnalysisStore(
        std::filesystem::path root,
        const AnalysisClock& clock,
        AnalysisIoFaults* io_faults)
        : root_(std::move(root)),
          snapshot_path_(root_ / L"snapshot.tsv"),
          temporary_path_(root_ / L"snapshot.tsv.tmp"),
          pending_path_(root_ / L"snapshot.pending"),
          clock_(clock),
          io_faults_(io_faults) {
        initialize();
    }

    AnalysisStoreActionResult mutation_guard(
        std::int64_t generation) const noexcept {
        if (generation != runtime_generation_) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::GenerationMismatch,
                0,
            };
        }
        if (!runtime_enabled_) {
            if (failure_ != AnalysisStoreFailure::None) {
                return visible_failure();
            }
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::Disabled,
                0,
            };
        }
        if (failure_ != AnalysisStoreFailure::None) return visible_failure();
        return {};
    }

    AnalysisStoreActionResult visible_failure() const noexcept {
        return AnalysisStoreActionResult{failure_, platform_result_code_};
    }

    void initialize() {
        const DWORD attributes = GetFileAttributesW(root_.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
                baseline_trusted_ = true;
                baseline_has_snapshot_ = false;
                runtime_generation_ = snapshot_.control.generation;
                return;
            }
            set_open_failure(
                AnalysisStoreFailure::IoError,
                doctor::doctor_store_detail::hresult_from_win32(error));
            return;
        }
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            set_open_failure(
                AnalysisStoreFailure::UnsafePath,
                static_cast<std::int32_t>(E_INVALIDARG));
            return;
        }
        const auto secure = owner_only_security(root_, true);
        if (!secure.ok()) {
            set_open_failure(secure.failure, secure.platform_result_code);
            return;
        }

        DirectoryInspection inspection;
        const auto inspected = inspect_directory(&inspection);
        if (!inspected.ok()) {
            set_open_failure(inspected.failure, inspected.platform_result_code);
            return;
        }
        if (inspection.has_temporary || inspection.has_pending) {
            const auto recovery_generation =
                recover_snapshot_generation(inspection);
            set_open_failure(
                AnalysisStoreFailure::Incomplete,
                static_cast<std::int32_t>(E_FAIL),
                recovery_generation);
            return;
        }
        baseline_trusted_ = true;
        baseline_has_snapshot_ = inspection.has_snapshot;
        if (!inspection.has_snapshot) {
            runtime_generation_ = snapshot_.control.generation;
            return;
        }

        std::string bytes;
        const auto read = read_snapshot_bytes(&bytes);
        if (!read.ok()) {
            set_open_failure(read.failure, read.platform_result_code);
            return;
        }
        try {
            snapshot_ = AnalysisCodec::decode(bytes);
            baseline_bytes_ = bytes;
            runtime_generation_ = snapshot_.control.generation;
            runtime_enabled_ = snapshot_.control.enabled;
        } catch (const std::invalid_argument&) {
            set_open_failure(
                AnalysisStoreFailure::InvalidContent,
                static_cast<std::int32_t>(E_INVALIDARG),
                runtime_generation_);
            return;
        }

        AnalysisSnapshot maintained;
        try {
            maintained = AnalysisRecords(snapshot_).bounded_snapshot(
                clock_.wall_utc_ms());
        } catch (const std::exception&) {
            set_open_failure(
                AnalysisStoreFailure::InvalidContent,
                static_cast<std::int32_t>(E_INVALIDARG),
                runtime_generation_);
            return;
        }
        std::string maintained_bytes;
        try {
            maintained_bytes = AnalysisCodec::encode(maintained);
        } catch (const std::invalid_argument&) {
            set_open_failure(
                AnalysisStoreFailure::InvalidContent,
                static_cast<std::int32_t>(E_INVALIDARG));
            return;
        }
        if (maintained_bytes == bytes) return;
        const auto persisted = persist(maintained, false);
        if (!persisted.ok()) return;
    }

    void set_open_failure(
        AnalysisStoreFailure failure,
        std::int32_t platform_result_code,
        std::optional<std::int64_t> recovery_generation = std::nullopt) {
        snapshot_ = AnalysisSnapshot{};
        if (recovery_generation && *recovery_generation > 0) {
            snapshot_.control.generation = *recovery_generation;
        }
        baseline_trusted_ = false;
        baseline_has_snapshot_ = false;
        baseline_bytes_.reset();
        own_recovery_ = false;
        own_in_flight_bytes_.reset();
        runtime_enabled_ = false;
        runtime_generation_ = snapshot_.control.generation;
        failure_ = failure;
        platform_result_code_ = platform_result_code;
    }

    std::optional<std::int64_t> recover_snapshot_generation(
        const DirectoryInspection& inspection) const {
        if (!inspection.has_snapshot) return std::nullopt;
        std::string bytes;
        if (!read_snapshot_bytes(&bytes).ok()) return std::nullopt;
        try {
            return AnalysisCodec::decode(bytes).control.generation;
        } catch (const std::invalid_argument&) {
            return std::nullopt;
        }
    }

    std::int64_t advance_runtime_generation() {
        runtime_enabled_ = false;
        const auto max = (std::numeric_limits<std::int64_t>::max)();
        if (runtime_generation_ != max) ++runtime_generation_;
        return runtime_generation_;
    }

    AnalysisStoreActionResult persist(
        const AnalysisSnapshot& next,
        bool permit_owned_recovery) {
        std::string bytes;
        try {
            bytes = AnalysisCodec::encode(next);
        } catch (const std::exception&) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidSnapshot,
                0,
            };
        }

        const auto root = ensure_secure_root();
        if (!root.ok()) return persistence_failure(root, false);
        DirectoryInspection inspection;
        auto inspected = inspect_directory(&inspection);
        if (!inspected.ok()) return persistence_failure(inspected, false);
        const bool allow_owned_residue =
            own_recovery_ ||
            (!baseline_trusted_ && permit_owned_recovery);
        if ((inspection.has_temporary || inspection.has_pending) &&
            !allow_owned_residue) {
            return persistence_failure(
                AnalysisStoreActionResult{
                    AnalysisStoreFailure::Incomplete,
                    static_cast<std::int32_t>(E_FAIL),
                },
                false);
        }

        if (baseline_trusted_) {
            const auto conflict = verify_baseline(inspection);
            if (!conflict.ok()) return persistence_failure(conflict, false);
        }

        const auto pending_fault = injected(AnalysisIoOperation::WritePending);
        if (!pending_fault.ok()) return persistence_failure(pending_fault, false);
        auto written_pending = map_doctor_action(
            doctor::doctor_store_detail::write_file_exact(
                pending_path_,
                "PENDING\n",
                true));
        if (!written_pending.ok()) {
            return persistence_failure(written_pending, false);
        }
        own_recovery_ = true;
        if (!owner_only_security(pending_path_, false).ok()) {
            const auto security = owner_only_security(pending_path_, false);
            return persistence_failure(security, true);
        }

        if (inspection.has_temporary) {
            const auto deleted = map_doctor_action(
                doctor::doctor_store_detail::delete_owned_file(temporary_path_));
            if (!deleted.ok()) return persistence_failure(deleted, true);
        }

        const auto replace_fault =
            injected(AnalysisIoOperation::ReplaceSnapshot);
        if (!replace_fault.ok()) {
            return persistence_failure(replace_fault, true);
        }
        const auto replaced = map_doctor_action(
            doctor::doctor_store_detail::replace_file_atomic(
                snapshot_path_,
                bytes,
                temporary_path_));
        if (!replaced.ok()) return persistence_failure(replaced, true);
        own_in_flight_bytes_ = bytes;
        const auto final_security =
            owner_only_security(snapshot_path_, false);
        if (!final_security.ok()) {
            return persistence_failure(final_security, true);
        }

        const auto delete_fault =
            injected(AnalysisIoOperation::DeletePending);
        if (!delete_fault.ok()) {
            return persistence_failure(delete_fault, true);
        }
        const auto deleted_pending = map_doctor_action(
            doctor::doctor_store_detail::delete_owned_file(pending_path_));
        if (!deleted_pending.ok()) {
            return persistence_failure(deleted_pending, true);
        }

        DirectoryInspection completed;
        const auto completed_inspection = inspect_directory(&completed);
        if (!completed_inspection.ok()) {
            return persistence_failure(completed_inspection, true);
        }
        if (completed.has_pending || completed.has_temporary ||
            !completed.has_snapshot) {
            return persistence_failure(
                AnalysisStoreActionResult{
                    AnalysisStoreFailure::Incomplete,
                    static_cast<std::int32_t>(E_FAIL),
                },
                true);
        }

        snapshot_ = next;
        baseline_trusted_ = true;
        baseline_has_snapshot_ = true;
        baseline_bytes_ = bytes;
        runtime_enabled_ = next.control.enabled;
        runtime_generation_ = next.control.generation;
        failure_ = AnalysisStoreFailure::None;
        platform_result_code_ = 0;
        own_recovery_ = false;
        own_in_flight_bytes_.reset();
        return {};
    }

    AnalysisStoreActionResult ensure_secure_root() {
        const DWORD attributes = GetFileAttributesW(root_.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
                (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                return AnalysisStoreActionResult{
                    AnalysisStoreFailure::UnsafePath,
                    static_cast<std::int32_t>(E_INVALIDARG),
                };
            }
            return owner_only_security(root_, true);
        }

        const DWORD initial_error = GetLastError();
        if (initial_error != ERROR_FILE_NOT_FOUND &&
            initial_error != ERROR_PATH_NOT_FOUND) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::IoError,
                doctor::doctor_store_detail::hresult_from_win32(initial_error),
            };
        }
        std::error_code parent_error;
        if (!root_.parent_path().empty()) {
            std::filesystem::create_directories(root_.parent_path(), parent_error);
        }
        if (parent_error) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::IoError,
                static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)),
            };
        }

        std::wstring sid;
        if (!doctor::detail::own_user_sid(&sid)) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::UnsafeAcl,
                static_cast<std::int32_t>(E_ACCESSDENIED),
            };
        }
        const std::wstring sddl =
            L"D:P(A;OICI;FA;;;" + sid + L")";
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(),
                SDDL_REVISION_1,
                &descriptor,
                nullptr) ||
            !descriptor) {
            const DWORD error = GetLastError();
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::UnsafeAcl,
                doctor::doctor_store_detail::hresult_from_win32(error),
            };
        }
        SECURITY_ATTRIBUTES security{};
        security.nLength = sizeof(security);
        security.lpSecurityDescriptor = descriptor;
        security.bInheritHandle = FALSE;
        const BOOL created = CreateDirectoryW(root_.c_str(), &security);
        const DWORD create_error = GetLastError();
        LocalFree(descriptor);
        if (!created && create_error != ERROR_ALREADY_EXISTS) {
            return AnalysisStoreActionResult{
                map_win32(create_error),
                doctor::doctor_store_detail::hresult_from_win32(create_error),
            };
        }
        const auto path_security = owner_only_security(root_, true);
        if (!path_security.ok()) return path_security;
        return {};
    }

    AnalysisStoreActionResult inspect_directory(
        DirectoryInspection* output) const {
        *output = DirectoryInspection{};
        const std::wstring pattern = (root_ / L"*").native();
        WIN32_FIND_DATAW found{};
        HANDLE handle = FindFirstFileW(pattern.c_str(), &found);
        if (handle == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            return AnalysisStoreActionResult{
                map_win32(error),
                doctor::doctor_store_detail::hresult_from_win32(error),
            };
        }
        AnalysisStoreActionResult result;
        do {
            const std::wstring name = found.cFileName;
            if (name == L"." || name == L"..") continue;
            if (name != L"snapshot.tsv" &&
                name != L"snapshot.tsv.tmp" &&
                name != L"snapshot.pending") {
                result = AnalysisStoreActionResult{
                    AnalysisStoreFailure::UnsafePath,
                    static_cast<std::int32_t>(E_INVALIDARG),
                };
                break;
            }
            if ((found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
                (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                result = AnalysisStoreActionResult{
                    AnalysisStoreFailure::UnsafePath,
                    static_cast<std::int32_t>(E_ACCESSDENIED),
                };
                break;
            }
            if (name == L"snapshot.tsv") output->has_snapshot = true;
            if (name == L"snapshot.tsv.tmp") output->has_temporary = true;
            if (name == L"snapshot.pending") output->has_pending = true;
        } while (FindNextFileW(handle, &found));
        if (result.ok() && GetLastError() != ERROR_NO_MORE_FILES) {
            const DWORD error = GetLastError();
            result = AnalysisStoreActionResult{
                map_win32(error),
                doctor::doctor_store_detail::hresult_from_win32(error),
            };
        }
        FindClose(handle);
        if (!result.ok()) return result;

        if (output->has_snapshot) {
            result = owner_only_security(snapshot_path_, false);
            if (!result.ok()) return result;
        }
        if (output->has_temporary) {
            result = owner_only_security(temporary_path_, false);
            if (!result.ok()) return result;
        }
        if (output->has_pending) {
            result = owner_only_security(pending_path_, false);
            if (!result.ok()) return result;
        }
        return {};
    }

    AnalysisStoreActionResult verify_baseline(
        const DirectoryInspection& inspection) const {
        if ((inspection.has_temporary || inspection.has_pending) &&
            !own_recovery_) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::Incomplete,
                static_cast<std::int32_t>(E_FAIL),
            };
        }
        if (own_in_flight_bytes_) {
            if (!inspection.has_snapshot || !inspection.has_pending) {
                return AnalysisStoreActionResult{
                    AnalysisStoreFailure::Conflict,
                    static_cast<std::int32_t>(STG_E_NOTCURRENT),
                };
            }
            std::string current;
            const auto read = read_snapshot_bytes(&current);
            if (!read.ok()) return read;
            return current == *own_in_flight_bytes_
                ? AnalysisStoreActionResult{}
                : AnalysisStoreActionResult{
                    AnalysisStoreFailure::Conflict,
                    static_cast<std::int32_t>(STG_E_NOTCURRENT),
                };
        }
        if (!baseline_has_snapshot_) {
            return inspection.has_snapshot
                ? AnalysisStoreActionResult{
                    AnalysisStoreFailure::Conflict,
                    static_cast<std::int32_t>(STG_E_NOTCURRENT),
                }
                : AnalysisStoreActionResult{};
        }
        if (!inspection.has_snapshot) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::Conflict,
                static_cast<std::int32_t>(STG_E_NOTCURRENT),
            };
        }
        std::string current;
        const auto read = read_snapshot_bytes(&current);
        if (!read.ok()) return read;
        if (!baseline_bytes_ || current != *baseline_bytes_) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::Conflict,
                static_cast<std::int32_t>(STG_E_NOTCURRENT),
            };
        }
        return {};
    }

    AnalysisStoreActionResult read_snapshot_bytes(std::string* bytes) const {
        LARGE_INTEGER size{};
        HANDLE file = CreateFileW(
            snapshot_path_.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            return AnalysisStoreActionResult{
                map_win32(error),
                doctor::doctor_store_detail::hresult_from_win32(error),
            };
        }
        const BOOL sized = GetFileSizeEx(file, &size);
        CloseHandle(file);
        if (!sized) {
            const DWORD error = GetLastError();
            return AnalysisStoreActionResult{
                map_win32(error),
                doctor::doctor_store_detail::hresult_from_win32(error),
            };
        }
        if (size.QuadPart < 0 ||
            static_cast<std::uint64_t>(size.QuadPart) > kAnalysisMaxBytes) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::InvalidContent,
                static_cast<std::int32_t>(E_INVALIDARG),
            };
        }
        const auto read = doctor::doctor_store_detail::read_file_bounded(
            snapshot_path_,
            kAnalysisMaxBytes,
            bytes);
        return read.ok()
            ? AnalysisStoreActionResult{}
            : map_doctor_action(read);
    }

    AnalysisStoreActionResult owner_only_security(
        const std::filesystem::path& path,
        bool require_protected) const {
        std::wstring sid_text;
        if (!doctor::detail::own_user_sid(&sid_text)) {
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::UnsafeAcl,
                static_cast<std::int32_t>(E_ACCESSDENIED),
            };
        }
        PSID expected_sid = nullptr;
        if (!ConvertStringSidToSidW(sid_text.c_str(), &expected_sid) ||
            !expected_sid) {
            const DWORD error = GetLastError();
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::UnsafeAcl,
                doctor::doctor_store_detail::hresult_from_win32(error),
            };
        }

        PSECURITY_DESCRIPTOR security = nullptr;
        const DWORD read_result = GetNamedSecurityInfoW(
            const_cast<wchar_t*>(path.c_str()),
            SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            &security);
        if (read_result != ERROR_SUCCESS || !security) {
            LocalFree(expected_sid);
            return AnalysisStoreActionResult{
                AnalysisStoreFailure::UnsafeAcl,
                doctor::doctor_store_detail::hresult_from_win32(read_result),
            };
        }

        bool valid = true;
        PSID owner = nullptr;
        BOOL defaulted = FALSE;
        if (!GetSecurityDescriptorOwner(security, &owner, &defaulted) ||
            !owner || !EqualSid(owner, expected_sid)) {
            valid = false;
        }
        BOOL present = FALSE;
        PACL dacl = nullptr;
        if (!GetSecurityDescriptorDacl(
                security, &present, &dacl, &defaulted) ||
            !present || !dacl || dacl->AceCount != 1) {
            valid = false;
        } else {
            void* raw = nullptr;
            if (!GetAce(dacl, 0, &raw) || !raw) {
                valid = false;
            } else {
                const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
                const auto minimum_size =
                    offsetof(ACCESS_ALLOWED_ACE, SidStart) +
                    GetLengthSid(expected_sid);
                if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
                    ace->Header.AceSize < minimum_size ||
                    (ace->Mask & FILE_ALL_ACCESS) != FILE_ALL_ACCESS ||
                    !IsValidSid(const_cast<DWORD*>(&ace->SidStart)) ||
                    !EqualSid(
                        const_cast<DWORD*>(&ace->SidStart),
                        expected_sid)) {
                    valid = false;
                }
            }
        }
        if (require_protected) {
            SECURITY_DESCRIPTOR_CONTROL control{};
            DWORD revision = 0;
            if (!GetSecurityDescriptorControl(
                    security, &control, &revision) ||
                (control & SE_DACL_PROTECTED) == 0) {
                valid = false;
            }
        }
        LocalFree(security);
        LocalFree(expected_sid);
        return valid
            ? AnalysisStoreActionResult{}
            : AnalysisStoreActionResult{
                AnalysisStoreFailure::UnsafeAcl,
                static_cast<std::int32_t>(E_ACCESSDENIED),
            };
    }

    AnalysisStoreActionResult injected(
        AnalysisIoOperation operation) const noexcept {
        if (!io_faults_) return {};
        const auto fault = io_faults_->before(operation);
        if (!fault) return {};
        return AnalysisStoreActionResult{
            fault->failure,
            fault->platform_result_code,
        };
    }

    static AnalysisStoreFailure map_win32(DWORD error) noexcept {
        if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL)
            return AnalysisStoreFailure::DiskFull;
        if (error == ERROR_ACCESS_DENIED ||
            error == ERROR_SHARING_VIOLATION ||
            error == ERROR_LOCK_VIOLATION)
            return AnalysisStoreFailure::PermissionDenied;
        return AnalysisStoreFailure::IoError;
    }

    static AnalysisStoreActionResult map_doctor_action(
        const doctor::DoctorStoreActionResult& result) noexcept {
        if (result.ok()) return {};
        AnalysisStoreFailure failure = AnalysisStoreFailure::IoError;
        if (result.failure == doctor::DoctorStoreFailure::DiskFull) {
            failure = AnalysisStoreFailure::DiskFull;
        } else if (
            result.failure == doctor::DoctorStoreFailure::PermissionDenied) {
            failure = AnalysisStoreFailure::PermissionDenied;
        }
        return AnalysisStoreActionResult{
            failure,
            result.platform_result_code,
        };
    }

    AnalysisStoreActionResult persistence_failure(
        const AnalysisStoreActionResult& result,
        bool owned_transaction) {
        if (runtime_enabled_) advance_runtime_generation();
        runtime_enabled_ = false;
        failure_ = result.failure;
        platform_result_code_ = result.platform_result_code;
        if (owned_transaction) own_recovery_ = true;
        return result;
    }

    std::filesystem::path root_;
    std::filesystem::path snapshot_path_;
    std::filesystem::path temporary_path_;
    std::filesystem::path pending_path_;
    const AnalysisClock& clock_;
    AnalysisIoFaults* io_faults_ = nullptr;

    AnalysisSnapshot snapshot_;
    bool baseline_trusted_ = false;
    bool baseline_has_snapshot_ = false;
    std::optional<std::string> baseline_bytes_;
    bool own_recovery_ = false;
    std::optional<std::string> own_in_flight_bytes_;
    bool runtime_enabled_ = false;
    std::int64_t runtime_generation_ = 1;
    AnalysisStoreFailure failure_ = AnalysisStoreFailure::None;
    std::int32_t platform_result_code_ = 0;
};

}  // namespace analysis
}  // namespace boshiamy

#endif
