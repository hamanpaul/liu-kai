#ifndef BOSHIAMY_WINDOWS_DOCTOR_STORE_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_STORE_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "doctor_event.hpp"
#include "doctor_performance.hpp"
#include "win32.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace boshiamy::doctor {

enum class DoctorStoreFailure : std::uint32_t {
    None = 0,
    Disabled = 1,
    PrivacyRejected = 2,
    InvalidSchema = 3,
    TornTail = 4,
    EpochMismatch = 5,
    EpochCommitFailed = 6,
    ClearIncomplete = 7,
    DiskFull = 8,
    PermissionDenied = 9,
    IoError = 10,
    ExportExists = 11,
    ExportExpired = 12,
    ExportLimit = 13,
    TotalLimit = 14,
    RecordTooLarge = 15,
};

template <class T>
struct DoctorStoreResult;

struct DoctorStoreActionResult {
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;

    constexpr bool ok() const noexcept { return failure == DoctorStoreFailure::None; }

    /** 讓回傳內容的函式能直接把失敗往外傳。 */
    template <class T>
    operator DoctorStoreResult<T>() const {
        return {{}, failure, platform_result_code};
    }
};

template <class T>
struct DoctorStoreResult {
    T value{};
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;

    bool ok() const noexcept { return failure == DoctorStoreFailure::None; }
    DoctorStoreActionResult action() const noexcept { return {failure, platform_result_code}; }
};

enum class DoctorIoOperation : std::uint32_t {
    PersistControl,
    AppendRecord,
    RotateRecord,
    CommitEpoch,
    DeleteOldRecord,
    CreateExport,
    SaveExport,
};

struct DoctorIoFault {
    DoctorStoreFailure failure = DoctorStoreFailure::IoError;
    std::int32_t platform_result_code = 0;
};

struct DoctorIoFaults {
    virtual ~DoctorIoFaults() = default;
    virtual std::optional<DoctorIoFault> before(
        DoctorIoOperation operation) = 0;
};

struct DoctorClock {
    virtual ~DoctorClock() = default;
    virtual std::int64_t wall_utc_ms() const = 0;
    virtual std::int64_t monotonic_ns() const = 0;
};

struct DoctorStoreLimits {
    std::uint64_t max_raw_bytes = 32ULL * 1024 * 1024;
    std::int64_t max_age_ms = 7LL * 24 * 60 * 60 * 1000;
    std::uint64_t max_record_bytes = 1024ULL * 1024;
    std::uint64_t max_export_bytes = 32ULL * 1024 * 1024;
    std::uint64_t max_raw_and_temp_bytes =
        64ULL * 1024 * 1024;
    std::int64_t export_ttl_ms = 15LL * 60 * 1000;

    static DoctorStoreLimits defaults() {
        return DoctorStoreLimits{};
    }
};

struct DoctorStoreState {
    bool enabled = false;
    bool collecting = false;
    bool pending_clear = false;
    std::int64_t epoch = 0;
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;
    std::uint64_t raw_bytes = 0;
    std::uint64_t temp_bytes = 0;
    std::uint64_t sequence_gap = 0;
    std::uint64_t ignored_lines = 0;
    bool producer_limit_reached = false;
    bool has_retained_range = false;
    std::int64_t oldest_retained_ms = 0;
    std::int64_t newest_retained_ms = 0;
};

struct DoctorExportWindow {
    std::int64_t before_ms = 300000;
    std::int64_t after_ms = 30000;
};

struct DoctorIssueMark {
    std::int64_t epoch = 0;
    std::int64_t action_time_ms = 0;
    std::int64_t selected_issue_time_ms = 0;
    DoctorExportWindow window{};
};

struct DoctorExportSnapshot {
    std::int64_t epoch = 0;
    std::filesystem::path archive;
};

struct DoctorExportPreview {
    std::int64_t epoch = 0;
    std::size_t record_count = 0;
    std::uint64_t sequence_gap = 0;
    std::int64_t missing_before_ms = 0;
    std::int64_t missing_after_ms = 0;
};

namespace doctor_store_detail {

inline constexpr std::uint32_t kControlMagic = 0x43444b4cU;
inline constexpr std::uint32_t kControlLegacyVersion = 1;
inline constexpr std::uint32_t kControlVersion = 2;
inline constexpr std::size_t kMaximumControlBytes = 4096;
inline constexpr std::size_t kMinimumZipEntries = 3;
inline constexpr std::size_t kMaximumZipEntries = 4;
inline constexpr std::uint32_t kZipLocalSignature = 0x04034b50U;
inline constexpr std::uint32_t kZipCentralSignature = 0x02014b50U;
inline constexpr std::uint32_t kZipEndSignature = 0x06054b50U;
inline constexpr std::uint32_t kCrc32Polynomial = 0xedb88320U;
inline constexpr char kManifestEntry[] = "doctor/manifest-v1.json";
inline constexpr char kMarkEntry[] = "doctor/mark-v1.json";
inline constexpr char kEventsEntry[] = "doctor/events-v1.jsonl";
inline constexpr char kPerformanceEntry[] = "doctor/performance-v1.jsonl";

inline constexpr DoctorStoreActionResult kInvalidSchema{DoctorStoreFailure::InvalidSchema};
inline constexpr DoctorStoreActionResult kEpochMismatch{DoctorStoreFailure::EpochMismatch};
inline constexpr DoctorStoreActionResult kInvalidArgument{DoctorStoreFailure::IoError, E_INVALIDARG};
inline constexpr DoctorStoreActionResult kAccessDenied{DoctorStoreFailure::PermissionDenied, E_ACCESSDENIED};

inline std::int32_t hresult_from_win32(DWORD error) noexcept {
    return error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error);
}

/** 一律是失敗；error 為 0 時仍回報 IoError。 */
inline DoctorStoreActionResult win32_failure(DWORD error) noexcept {
    auto failure = DoctorStoreFailure::IoError;
    if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL) failure = DoctorStoreFailure::DiskFull;
    if (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION)
        failure = DoctorStoreFailure::PermissionDenied;
    return {failure, hresult_from_win32(error)};
}

inline DoctorStoreActionResult directory_failure(const std::error_code& error) noexcept {
    return {DoctorStoreFailure::IoError, error.category() == std::system_category()
        ? hresult_from_win32(static_cast<DWORD>(error.value())) : std::int32_t{E_FAIL}};
}

inline std::uint32_t crc32(std::string_view bytes) noexcept {
    std::uint32_t crc = 0xffffffffU;
    for (const unsigned char value : bytes) {
        crc ^= value;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1U) ? kCrc32Polynomial : 0U);
    }
    return ~crc;
}

/** 磁碟上的整數都是 little-endian，與 Windows 的記憶體內容相同。 */
template <class T>
void append_value(std::string* bytes, const T& value) {
    bytes->append(reinterpret_cast<const char*>(&value), sizeof(value));
}

template <class T>
bool read_value(std::string_view bytes, std::size_t offset, T* value) noexcept {
    if (offset > bytes.size() || bytes.size() - offset < sizeof(T)) return false;
    std::memcpy(value, bytes.data() + offset, sizeof(T));
    return true;
}

/** 屬性查不到時也算連結，呼叫端才不會動到來路不明的檔案。 */
inline bool is_link(const std::filesystem::path& path) noexcept {
    return (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

inline bool present(const std::filesystem::path& path) noexcept {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool ensure_directory(const std::filesystem::path& path) noexcept {
    return present(path) ? win32::plain_directory(path)
        : CreateDirectoryW(path.c_str(), nullptr) ||
            (GetLastError() == ERROR_ALREADY_EXISTS && win32::plain_directory(path));
}

inline bool ensure_tree(const std::filesystem::path& root) noexcept {
    std::error_code error;
    std::filesystem::create_directories(root, error);
    return !error && win32::plain_directory(root) && ensure_directory(root / L"records") &&
        ensure_directory(root / L"temp");
}

inline win32::Handle open_regular(const std::filesystem::path& path, std::uint64_t* size) noexcept {
    if (!win32::plain_file(path)) return {};
    auto file = win32::open_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
    LARGE_INTEGER value{};
    if (!file || !GetFileSizeEx(file.get(), &value)) return {};
    *size = static_cast<std::uint64_t>(value.QuadPart);
    return file;
}

inline DoctorStoreActionResult read_file_bounded(
    const std::filesystem::path& path, std::uint64_t maximum, std::string* bytes) noexcept {
    bytes->clear();
    std::uint64_t size = 0;
    const auto file = open_regular(path, &size);
    // 超過上限時沒有系統錯誤可用，沿用找不到檔案的代碼。
    if (!file || size > maximum) return win32_failure(win32::last_error(ERROR_FILE_NOT_FOUND));
    try {
        bytes->resize(static_cast<std::size_t>(size));
    } catch (...) {
        return {DoctorStoreFailure::IoError, E_OUTOFMEMORY};
    }
    const DWORD error = win32::read_exact(file.get(), bytes->data(), size);
    return error == ERROR_SUCCESS ? DoctorStoreActionResult{} : win32_failure(error);
}

inline DoctorStoreActionResult write_file_exact(
    const std::filesystem::path& path, std::string_view bytes, bool replace_existing) noexcept {
    if (present(path) && is_link(path)) return kAccessDenied;
    auto file = win32::open_file(path, GENERIC_WRITE, FILE_SHARE_READ, replace_existing ? CREATE_ALWAYS : CREATE_NEW);
    if (!file) return win32_failure(GetLastError());
    DWORD error = win32::write_all(file.get(), bytes);
    if (error == ERROR_SUCCESS && !FlushFileBuffers(file.get())) error = win32::last_error(ERROR_WRITE_FAULT);
    if (!CloseHandle(file.release()) && error == ERROR_SUCCESS) error = win32::last_error(ERROR_WRITE_FAULT);
    if (error == ERROR_SUCCESS) return {};
    DeleteFileW(path.c_str());
    return win32_failure(error);
}

/** 把寫好的暫存檔換成正式檔；失敗時刪掉暫存檔。 */
inline DoctorStoreActionResult commit_stage(
    const std::filesystem::path& stage, const std::filesystem::path& path, DWORD flags) noexcept {
    if (MoveFileExW(stage.c_str(), path.c_str(), flags | MOVEFILE_WRITE_THROUGH)) return {};
    const auto failure = win32_failure(GetLastError());
    DeleteFileW(stage.c_str());
    return failure;
}

inline DoctorStoreActionResult replace_file_atomic(
    const std::filesystem::path& path, std::string_view bytes, std::filesystem::path stage = {}) noexcept {
    const bool fixed_owned_stage = stage.empty();
    if (fixed_owned_stage) stage = path.native() + L".tmp";
    if (present(stage)) {
        if (!fixed_owned_stage)
            return {DoctorStoreFailure::PermissionDenied, hresult_from_win32(ERROR_FILE_EXISTS)};
        if (is_link(stage)) return kAccessDenied;
        if (!DeleteFileW(stage.c_str())) return win32_failure(GetLastError());
    }
    const auto written = write_file_exact(stage, bytes, false);
    if (!written.ok()) return written;
    if (present(path) && is_link(path)) {
        DeleteFileW(stage.c_str());
        return kAccessDenied;
    }
    return commit_stage(stage, path, MOVEFILE_REPLACE_EXISTING);
}

inline DoctorStoreActionResult append_file(
    const std::filesystem::path& path, std::uint64_t expected_size, std::string_view bytes,
    decltype(&WriteFile) write = WriteFile) noexcept {
    const auto open = [&] {
        return win32::open_file(path, GENERIC_WRITE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT);
    };
    auto file = open();
    // Retry a transient sharing conflict once, only before any bytes were sent.
    if (!file && GetLastError() == ERROR_SHARING_VIOLATION) {
        Sleep(10);
        file = open();
    }
    // Check the opened file, not a separate path lookup. Rotation and the
    // retention budget both rely on this segment still having the known size.
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || !GetFileInformationByHandle(file.get(), &info)) return win32_failure(GetLastError());
    LARGE_INTEGER original{};
    original.LowPart = info.nFileSizeLow;
    original.HighPart = static_cast<LONG>(info.nFileSizeHigh);
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        info.nNumberOfLinks != 1 || static_cast<std::uint64_t>(original.QuadPart) != expected_size)
        return win32_failure(ERROR_INVALID_DATA);
    // The handle excludes other writers. Keep the verified EOF for rollback.
    if (!SetFilePointerEx(file.get(), original, nullptr, FILE_BEGIN)) return win32_failure(GetLastError());
    DWORD written = 0;
    DWORD error = ERROR_SUCCESS;
    if (!write(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr))
        error = win32::last_error(ERROR_WRITE_FAULT);
    else if (written != bytes.size()) error = ERROR_WRITE_FAULT;
    // Never retry an uncertain commit or truncate a reopened path.
    if ((error != ERROR_SUCCESS &&
         (!SetFilePointerEx(file.get(), original, nullptr, FILE_BEGIN) || !SetEndOfFile(file.get()))) ||
        !CloseHandle(file.release()))
        return {DoctorStoreFailure::TornTail, hresult_from_win32(GetLastError())};
    return error == ERROR_SUCCESS ? DoctorStoreActionResult{} : win32_failure(error);
}

inline DoctorStoreActionResult delete_owned_file(const std::filesystem::path& path) noexcept {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return {};
        return win32_failure(error);
    }
    if (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) return kAccessDenied;
    return DeleteFileW(path.c_str()) ? DoctorStoreActionResult{} : win32_failure(GetLastError());
}

enum class FileKind { Foreign, Record, Performance, Export };

struct OwnedFile {
    std::filesystem::path path;
    FileKind kind = FileKind::Foreign;
    bool stage = false;
    std::uint64_t ordinal = 0;
};

/** 只認得本程式建立的檔名；其他檔案都是 Foreign，不讀也不刪。 */
inline OwnedFile parse_file_name(const std::filesystem::path& path) {
    const auto text = path.filename().string();
    std::string_view name = text;
    const auto strip = [&name](std::string_view prefix, std::string_view suffix) {
        if (name.size() <= prefix.size() + suffix.size() || name.substr(0, prefix.size()) != prefix ||
            name.substr(name.size() - suffix.size()) != suffix)
            return false;
        name = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
        return true;
    };
    OwnedFile file{path};
    file.stage = strip({}, ".tmp");
    if (strip("doctor-export-", ".zip")) {
        if (name.find_first_not_of("0123456789abcdef-") == std::string_view::npos) file.kind = FileKind::Export;
        return file;
    }
    const bool record = strip("doctor-record-", ".jsonl");
    if (!record && !strip("doctor-performance-", ".jsonl")) return file;
    const auto end = name.data() + name.size();
    const auto parsed = std::from_chars(name.data(), end, file.ordinal);
    if (name.front() != '0' && parsed.ec == std::errc() && parsed.ptr == end)
        file.kind = record ? FileKind::Record : FileKind::Performance;
    return file;
}

inline bool is_export_name(const std::filesystem::path& path) {
    const auto file = parse_file_name(path);
    return file.kind == FileKind::Export && !file.stage;
}

struct ControlState {
    bool enabled = false;
    bool pending_clear = false;
    std::int64_t epoch = 0;
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;
    std::uint64_t sequence_gap = 0;
    std::int64_t export_created_ms = 0;
    std::string active_export_name;
    std::uint64_t pending_event_ordinal = 0;
    std::uint64_t pending_event_count = 0;
};

#pragma pack(push, 1)
/** 控制檔的固定開頭；後面依序是匯出檔名、待淘汰的事件分段（第 2 版起）與 CRC。 */
struct ControlHeader {
    std::uint32_t magic = kControlMagic;
    std::uint32_t version = kControlVersion;
    std::uint32_t flags = 0;
    std::int64_t epoch = 0;
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;
    std::int64_t export_created_ms = 0;
    std::uint64_t sequence_gap = 0;
    std::uint32_t name_size = 0;
};

struct PendingPrune {
    std::uint64_t ordinal = 0;
    std::uint64_t count = 0;
};

/** 本機標頭與中央目錄共用的欄位；內容一律不壓縮，時間固定為 DOS 起始日。 */
struct ZipFields {
    std::uint16_t version = 20;
    std::uint16_t flags = 0;
    std::uint16_t method = 0;
    std::uint16_t time = 0;
    std::uint16_t date = 0x0021U;
    std::uint32_t checksum = 0;
    std::uint32_t compressed = 0;
    std::uint32_t uncompressed = 0;
    std::uint16_t name_size = 0;
    std::uint16_t extra_size = 0;
};

struct ZipLocalHeader {
    std::uint32_t signature = kZipLocalSignature;
    ZipFields fields;
};

struct ZipCentralHeader {
    std::uint32_t signature = kZipCentralSignature;
    std::uint16_t creator = 20;
    ZipFields fields;
    std::uint16_t comment_size = 0;
    std::uint16_t disk = 0;
    std::uint16_t internal_attributes = 0;
    std::uint32_t external_attributes = 0;
    std::uint32_t local_offset = 0;
};

struct ZipEnd {
    std::uint32_t signature = kZipEndSignature;
    std::uint16_t disk = 0;
    std::uint16_t central_disk = 0;
    std::uint16_t disk_count = 0;
    std::uint16_t count = 0;
    std::uint32_t central_size = 0;
    std::uint32_t central_offset = 0;
    std::uint16_t comment_size = 0;
};
#pragma pack(pop)

static_assert(sizeof(ControlHeader) == 48 && sizeof(ZipLocalHeader) == 30 && sizeof(ZipCentralHeader) == 46 &&
              sizeof(ZipEnd) == 22);

inline std::string encode_control(const ControlState& control) {
    ControlHeader header;
    header.flags = (control.enabled ? 1U : 0U) | (control.pending_clear ? 2U : 0U);
    header.epoch = control.epoch;
    header.failure = control.failure;
    header.platform_result_code = control.platform_result_code;
    header.export_created_ms = control.export_created_ms;
    header.sequence_gap = control.sequence_gap;
    header.name_size = static_cast<std::uint32_t>(control.active_export_name.size());
    std::string bytes;
    append_value(&bytes, header);
    bytes += control.active_export_name;
    append_value(&bytes, PendingPrune{control.pending_event_ordinal, control.pending_event_count});
    append_value(&bytes, crc32(bytes));
    return bytes;
}

inline bool decode_control(std::string_view bytes, ControlState* control) noexcept {
    ControlHeader header;
    if (bytes.size() > kMaximumControlBytes || !read_value(bytes, 0, &header) || header.magic != kControlMagic ||
        (header.version != kControlLegacyVersion && header.version != kControlVersion) || header.flags > 3 ||
        header.epoch < 0 || header.failure > DoctorStoreFailure::RecordTooLarge || header.export_created_ms < 0 ||
        header.name_size > kMaximumControlBytes)
        return false;
    PendingPrune pending;
    std::uint32_t checksum = 0;
    std::size_t end = sizeof(header) + header.name_size;
    if (header.version == kControlVersion) {
        if (!read_value(bytes, end, &pending)) return false;
        end += sizeof(pending);
    }
    if (!read_value(bytes, end, &checksum) || bytes.size() != end + sizeof(checksum) ||
        checksum != crc32(bytes.substr(0, end)))
        return false;
    const std::string name(bytes.substr(sizeof(header), header.name_size));
    const bool pending_clear = (header.flags & 2U) != 0;
    if ((!name.empty() && !is_export_name(name)) || (pending.ordinal == 0) != (pending.count == 0) ||
        (pending_clear && pending.ordinal != 0) ||
        pending.count > std::numeric_limits<std::uint64_t>::max() - header.sequence_gap)
        return false;
    *control = {(header.flags & 1U) != 0, pending_clear, header.epoch, header.failure, header.platform_result_code,
                header.sequence_gap, header.export_created_ms, name, pending.ordinal, pending.count};
    return true;
}

struct ZipEntry {
    std::string name;
    std::string bytes;
};

/** 失敗（項目太多或超過 32 位元大小）時回傳空字串。 */
inline std::string make_zip(const std::vector<ZipEntry>& entries) {
    if (entries.size() > kMaximumZipEntries) return {};
    std::string archive;
    std::string directory;
    for (const auto& entry : entries) {
        ZipCentralHeader central;
        central.fields.checksum = crc32(entry.bytes);
        central.fields.compressed = static_cast<std::uint32_t>(entry.bytes.size());
        central.fields.uncompressed = central.fields.compressed;
        central.fields.name_size = static_cast<std::uint16_t>(entry.name.size());
        central.local_offset = static_cast<std::uint32_t>(archive.size());
        append_value(&directory, central);
        directory += entry.name;
        append_value(&archive, ZipLocalHeader{kZipLocalSignature, central.fields});
        archive += entry.name;
        archive += entry.bytes;
    }
    ZipEnd end;
    end.disk_count = end.count = static_cast<std::uint16_t>(entries.size());
    end.central_size = static_cast<std::uint32_t>(directory.size());
    end.central_offset = static_cast<std::uint32_t>(archive.size());
    archive += directory;
    append_value(&archive, end);
    return archive.size() > std::numeric_limits<std::uint32_t>::max() ? std::string() : archive;
}

inline bool read_zip(std::string_view archive, std::map<std::string, std::string>* entries) {
    ZipEnd end;
    if (archive.size() < sizeof(end)) return false;
    const std::size_t directory_end = archive.size() - sizeof(end);
    if (!read_value(archive, directory_end, &end) || end.signature != kZipEndSignature || end.disk != 0 ||
        end.central_disk != 0 || end.disk_count != end.count || end.count < kMinimumZipEntries ||
        end.count > kMaximumZipEntries || end.comment_size != 0 ||
        std::uint64_t{end.central_offset} + end.central_size != directory_end)
        return false;
    std::size_t cursor = end.central_offset;
    for (; end.count != 0; --end.count) {
        ZipCentralHeader central;
        ZipLocalHeader local;
        if (!read_value(archive, cursor, &central) || central.signature != kZipCentralSignature ||
            !read_value(archive, central.local_offset, &local) || local.signature != kZipLocalSignature ||
            central.fields.method != 0 || local.fields.method != 0 ||
            central.fields.compressed != central.fields.uncompressed ||
            central.fields.name_size != local.fields.name_size)
            return false;
        const std::size_t name = cursor + sizeof(central);
        const std::size_t local_name = central.local_offset + sizeof(local);
        const std::size_t data = local_name + local.fields.name_size + local.fields.extra_size;
        cursor = name + central.fields.name_size + central.fields.extra_size + central.comment_size;
        if (cursor > archive.size() || data > archive.size() || archive.size() - data < central.fields.compressed)
            return false;
        const auto bytes = archive.substr(data, central.fields.compressed);
        if (archive.substr(name, central.fields.name_size) != archive.substr(local_name, local.fields.name_size) ||
            crc32(bytes) != central.fields.checksum ||
            !entries->emplace(archive.substr(name, central.fields.name_size), bytes).second)
            return false;
    }
    return cursor == directory_end;
}

/** 一段紀錄的筆數與牆鐘範圍。 */
struct WallRange {
    std::uint64_t count = 0;
    std::int64_t oldest = std::numeric_limits<std::int64_t>::max();
    std::int64_t newest = 0;

    void include(const WallRange& other) noexcept {
        count += other.count;
        oldest = std::min(oldest, other.oldest);
        newest = std::max(newest, other.newest);
    }
    void include(std::int64_t wall_ms) noexcept { include(WallRange{1, wall_ms, wall_ms}); }
    std::int64_t oldest_or_zero() const noexcept { return count ? oldest : 0; }
};

struct SegmentInfo {
    std::uint64_t ordinal = 0;
    std::uint64_t bytes = 0;
    WallRange walls{};
};

/** 一種紀錄檔在磁碟上的現況；最後一個分段是作用中的。 */
struct Journal {
    FileKind kind;
    std::uint64_t ordinal = 0;
    std::uint64_t bytes = 0;
    std::vector<SegmentInfo> segments{};
    DoctorStreamTails tails{};
};

/** 把來源推進到這筆事件，回傳中間缺少的筆數；倒退的序號不計。 */
inline std::uint64_t advance_sequence(DoctorStreamTails* tails, const DoctorEventRecord& event) {
    const auto [tail, first] = tails->try_emplace(stream_of(event), event.sequence, 0);
    auto& last = tail->second.first;
    if (first || event.sequence <= last) return 0;
    return static_cast<std::uint64_t>(event.sequence - std::exchange(last, event.sequence) - 1);
}

/** 只接受完整且以 LF 結尾的效能檔。 */
inline DoctorStoreFailure decode_performance(std::string_view bytes, std::vector<DoctorPerformanceSample>* samples) {
    if (!bytes.empty() && bytes.back() != '\n') return DoctorStoreFailure::TornTail;
    if (bytes.find('\r') != std::string_view::npos) return DoctorStoreFailure::InvalidSchema;
    auto decoded = DoctorPerformanceCodec::decode_jsonl(bytes);
    if (decoded.failure == DoctorPerformanceFailure::TornLine) return DoctorStoreFailure::TornTail;
    if (decoded.failure != DoctorPerformanceFailure::None) return DoctorStoreFailure::InvalidSchema;
    *samples = std::move(decoded.samples);
    return DoctorStoreFailure::None;
}

struct DoctorExportManifest {
    DoctorBuildMetadata build;
    std::int64_t epoch = 0;
    std::int64_t created_at_ms = 0;
    std::int64_t expires_at_ms = 0;
    std::uint64_t record_count = 0;
    std::int64_t oldest_retained_ms = 0;
    std::int64_t newest_retained_ms = 0;
    std::uint64_t ignored_lines = 0;
    std::uint64_t sequence_gap = 0;
};

template <class Manifest, class Visit>
void visit_manifest(Manifest& manifest, const Visit& visit) {
    auto schema = kDoctorSchemaVersion;
    visit("schemaVersion", schema);
    visit("version", manifest.build.version);
    visit("sourceCommit", manifest.build.source_commit);
    visit("epoch", manifest.epoch);
    visit("createdAtMs", manifest.created_at_ms);
    visit("expiresAtMs", manifest.expires_at_ms);
    visit("recordCount", manifest.record_count);
    visit("oldestRetainedMs", manifest.oldest_retained_ms);
    visit("newestRetainedMs", manifest.newest_retained_ms);
    visit("ignoredLines", manifest.ignored_lines);
    visit("sequenceGap", manifest.sequence_gap);
}

template <class Mark, class Visit>
void visit_mark(Mark& mark, const Visit& visit) {
    auto schema = kDoctorSchemaVersion;
    visit("schemaVersion", schema);
    visit("epoch", mark.epoch);
    visit("actionTimeMs", mark.action_time_ms);
    visit("selectedIssueTimeMs", mark.selected_issue_time_ms);
    visit("beforeMs", mark.window.before_ms);
    visit("afterMs", mark.window.after_ms);
}

inline bool valid_mark(const DoctorIssueMark& mark) {
    return std::min({mark.epoch, mark.action_time_ms, mark.selected_issue_time_ms, mark.window.before_ms,
                     mark.window.after_ms}) >= 0;
}

/** 兩個非負數相加，超出範圍時停在上限。 */
inline std::int64_t saturating_add(std::int64_t left, std::int64_t right) noexcept {
    constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
    return left > maximum - right ? maximum : left + right;
}

/** 匯出視窗的牆鐘起訖；開頭不早於 0。 */
struct ExportWindow {
    std::int64_t begin_ms = 0;
    std::int64_t end_ms = 0;

    bool contains(std::int64_t wall_ms) const noexcept { return wall_ms >= begin_ms && wall_ms <= end_ms; }
};

inline ExportWindow export_window(const DoctorIssueMark& mark) {
    return {std::max<std::int64_t>(0, mark.selected_issue_time_ms - mark.window.before_ms),
            saturating_add(mark.selected_issue_time_ms, mark.window.after_ms)};
}

struct LoadedDoctorExport {
    std::string archive;
    DoctorExportManifest manifest;
    DoctorIssueMark mark;
    std::vector<DoctorEventEnvelope> events;
    std::vector<DoctorPerformanceSample> performance;
    ExportWindow window;
};

inline bool parse_export_archive(LoadedDoctorExport* loaded) {
    std::map<std::string, std::string> entries;
    if (!read_zip(loaded->archive, &entries) || entries.count(kManifestEntry) == 0 ||
        entries.count(kMarkEntry) == 0 || entries.count(kEventsEntry) == 0 ||
        entries.size() != kMinimumZipEntries + entries.count(kPerformanceEntry))
        return false;
    auto& manifest = loaded->manifest;
    const doctor_event_detail::FieldReader reader;
    if (doctor_event_detail::read_object<DoctorEventFailure>(
            entries[kManifestEntry], [&](const auto& visit) { visit_manifest(manifest, visit); }, reader) !=
            DoctorEventFailure::None ||
        doctor_event_detail::read_object<DoctorEventFailure>(
            entries[kMarkEntry], [&](const auto& visit) { visit_mark(loaded->mark, visit); }, reader) !=
            DoctorEventFailure::None ||
        !doctor_event_detail::valid_build(manifest.build) || manifest.epoch < 0 || manifest.created_at_ms < 0 ||
        manifest.expires_at_ms < manifest.created_at_ms || !valid_mark(loaded->mark))
        return false;

    const auto& events = entries[kEventsEntry];
    auto decoded = DoctorEventCodec::decode_jsonl(events);
    if ((!events.empty() && events.back() != '\n') || events.find('\r') != std::string::npos ||
        decoded.failure != DoctorEventFailure::None)
        return false;
    WallRange walls;
    for (const auto& envelope : decoded.events) walls.include(envelope.event.wall_utc_ms);
    loaded->events = std::move(decoded.events);
    return manifest.record_count == walls.count && manifest.oldest_retained_ms == walls.oldest_or_zero() &&
        manifest.newest_retained_ms == walls.newest &&
        decode_performance(entries[kPerformanceEntry], &loaded->performance) == DoctorStoreFailure::None;
}

class DoctorStore {
public:
    DoctorStore(const DoctorStore&) = delete;
    DoctorStore& operator=(const DoctorStore&) = delete;

    static std::unique_ptr<DoctorStore> open(
        const std::filesystem::path& root, const DoctorBuildMetadata& build, const DoctorClock& clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(), DoctorIoFaults* io_faults = nullptr) {
        return std::unique_ptr<DoctorStore>(new DoctorStore(root, build, clock, limits, io_faults));
    }

    DoctorStoreState status() const {
        const DoctorStoreActionResult control_failure{control_.failure, control_.platform_result_code};
        const auto& failure = control_.failure == DoctorStoreFailure::EpochCommitFailed ? control_failure
            : !runtime_failure_.ok() ? runtime_failure_
            : !control_staging_failure_.ok() ? control_staging_failure_ : performance_failure_;
        DoctorStoreState result;
        result.enabled = control_.enabled;
        result.collecting = control_.enabled && !control_.pending_clear && failure.ok();
        result.pending_clear = control_.pending_clear;
        result.epoch = control_.epoch;
        result.failure = failure.failure;
        result.platform_result_code = failure.platform_result_code;
        result.raw_bytes = raw_bytes();
        result.temp_bytes = temp_bytes_;
        result.sequence_gap = control_.sequence_gap + observed_gap_;
        result.ignored_lines = ignored_lines_;
        if (control_.pending_clear || failure.failure == DoctorStoreFailure::EpochCommitFailed) return result;
        WallRange walls;
        for (const auto* journal : {&events_, &performance_})
            for (const auto& segment : journal->segments) walls.include(segment.walls);
        result.has_retained_range = walls.count != 0;
        result.oldest_retained_ms = walls.oldest_or_zero();
        result.newest_retained_ms = walls.newest;
        return result;
    }

    DoctorStoreActionResult enable() { return set_enabled(true); }
    DoctorStoreActionResult disable() { return set_enabled(false); }

    DoctorStoreActionResult append(const DoctorEventRecord& event) {
        const auto ready = append_guard(event.epoch);
        if (!ready.ok()) return ready;
        auto encoded = DoctorEventCodec::encode_line(build_, event);
        if (encoded.failure != DoctorEventFailure::None) {
            const bool restricted = encoded.failure >= DoctorEventFailure::RestrictedInputEvent &&
                encoded.failure <= DoctorEventFailure::RestrictedSequenceGap;
            return set_runtime_failure(
                {restricted ? DoctorStoreFailure::PrivacyRejected : DoctorStoreFailure::InvalidSchema});
        }
        const auto line = encoded.line + '\n';
        if (line.size() > limits_.max_record_bytes) return set_runtime_failure({DoctorStoreFailure::RecordTooLarge});
        const auto cleanup = enforce_retention();
        if (!cleanup.ok()) return note_runtime_failure(cleanup);

        DoctorStoreActionResult written;
        if (needs_rotation(events_, line)) written = rotate(events_, {}, 0);
        if (written.ok()) written = inject(DoctorIoOperation::AppendRecord);
        if (written.ok()) written = extend(events_, line, event.wall_utc_ms);
        if (!written.ok()) return set_runtime_failure(written);
        observed_gap_ += advance_sequence(&events_.tails, event);
        clear_runtime_failure();
        return note_runtime_failure(enforce_raw_byte_cap());
    }

    DoctorStoreActionResult append(const DoctorPerformanceSample& sample) {
        const auto ready = append_guard(sample.epoch);
        if (!ready.ok()) return ready;
        if (!performance_failure_.ok()) return performance_failure_;
        const auto encoded = DoctorPerformanceCodec::encode_line(sample);
        if (encoded.failure != DoctorPerformanceFailure::None)
            return set_runtime_failure(kInvalidSchema);
        const auto line = encoded.line + '\n';
        if (line.size() > std::min(limits_.max_record_bytes, limits_.max_raw_bytes))
            return set_runtime_failure({DoctorStoreFailure::RecordTooLarge});
        if (check_stream(performance_.tails, sample) != DoctorPerformanceFailure::None)
            return set_runtime_failure(kInvalidSchema);
        const auto cleanup = enforce_retention();
        if (!cleanup.ok()) return note_runtime_failure(cleanup);

        auto written = inject(DoctorIoOperation::AppendRecord);
        if (written.ok())
            written = needs_rotation(performance_, line) ? rotate(performance_, line, sample.wall_utc_ms)
                                                         : extend(performance_, line, sample.wall_utc_ms);
        // Block further samples until a scan reconciles the on-disk tail.
        if (written.failure == DoctorStoreFailure::TornTail) performance_failure_ = written;
        if (!written.ok()) return set_runtime_failure(written);
        performance_.tails[stream_of(sample)] = {sample.sequence, sample.monotonic_end_ns};
        clear_runtime_failure();
        return note_runtime_failure(enforce_raw_byte_cap());
    }

    DoctorStoreResult<std::vector<DoctorEventRecord>> read_records() const { return read_records(control_.epoch); }

    // 讀取也會淘汰過期分段並修復檔尾；對外仍是 const，與狀態查詢一致。
    DoctorStoreResult<std::vector<DoctorEventRecord>> read_records(std::int64_t epoch) const {
        auto& self = const_cast<DoctorStore&>(*this);
        const auto ready = self.read_guard(epoch);
        if (!ready.ok()) return ready;
        const auto scanned = self.scan_events();
        DoctorStoreResult<std::vector<DoctorEventRecord>> records = scanned.action();
        for (const auto& envelope : scanned.value) records.value.push_back(envelope.event);
        return records;
    }

    DoctorStoreResult<std::vector<DoctorPerformanceSample>> read_performance_samples() const {
        return read_performance_samples(control_.epoch);
    }

    DoctorStoreResult<std::vector<DoctorPerformanceSample>> read_performance_samples(std::int64_t epoch) const {
        auto& self = const_cast<DoctorStore&>(*this);
        const auto ready = self.read_guard(epoch);
        if (!ready.ok()) return ready;
        return self.scan_performance();
    }

    DoctorStoreActionResult clear() {
        if (control_.pending_clear) {
            complete_pending_clear();
            if (!control_.pending_clear) return {};
            return {DoctorStoreFailure::ClearIncomplete, runtime_failure_.platform_result_code};
        }
        const auto old_export = active_export_path();
        const bool enabled_after_clear = control_.enabled;
        DoctorStoreActionResult intent;
        if (control_.epoch == std::numeric_limits<std::int64_t>::max())
            intent = {DoctorStoreFailure::EpochCommitFailed, E_BOUNDS};
        else if (!ensure_tree(root_))
            intent = win32_failure(win32::last_error(ERROR_CANNOT_MAKE));
        // A durable intent keeps old history inaccessible after a failed epoch
        // write even if writing the subsequent failure record also fails.
        else intent = update_control([](auto& next) {
            next.pending_event_ordinal = 0;
            next.pending_event_count = 0;
            next.enabled = false;
            next.failure = DoctorStoreFailure::EpochCommitFailed;
            next.platform_result_code = 0;
        });
        if (!intent.ok()) {
            // No intent committed: preserve consent for retry without exposing
            // the old records or allowing more collection in this writer.
            control_.failure = DoctorStoreFailure::EpochCommitFailed;
            control_.platform_result_code = intent.platform_result_code;
            set_runtime_failure({DoctorStoreFailure::EpochCommitFailed, intent.platform_result_code});
            return intent;
        }
        const auto committed = update_control([&](auto& next) {
            next.enabled = enabled_after_clear;
            ++next.epoch;
            next.pending_clear = true;
            next.active_export_name.clear();
            next.export_created_ms = 0;
            next.failure = DoctorStoreFailure::None;
        }, DoctorIoOperation::CommitEpoch);
        if (!committed.ok()) {
            control_.platform_result_code = committed.platform_result_code;
            const auto recorded = persist_control(control_);
            set_runtime_failure({DoctorStoreFailure::EpochCommitFailed,
                                 (recorded.ok() ? committed : recorded).platform_result_code});
            return {DoctorStoreFailure::EpochCommitFailed, committed.platform_result_code};
        }
        set_runtime_failure({});
        temp_bytes_ = 0;

        if (!old_export.empty()) {
            const auto removed = delete_with_fault(old_export);
            if (!removed.ok()) return clear_incomplete(removed);
        }
        if (!delete_all_owned_files())
            return clear_incomplete({DoctorStoreFailure::ClearIncomplete, runtime_failure_.platform_result_code});
        const auto completed = finish_clear(inject(DoctorIoOperation::PersistControl));
        if (completed.ok()) return {};
        return clear_incomplete({DoctorStoreFailure::ClearIncomplete, completed.platform_result_code});
    }

    DoctorStoreResult<DoctorIssueMark> mark_issue(
        std::int64_t selected_issue_time_ms, DoctorExportWindow window = DoctorExportWindow{300000, 30000}) {
        const auto guard = operation_guard();
        if (!guard.ok()) return guard;
        const DoctorIssueMark mark{control_.epoch, clock_.wall_utc_ms(), selected_issue_time_ms, window};
        if (!valid_mark(mark)) return kInvalidSchema;
        return {mark};
    }

    DoctorStoreResult<DoctorExportSnapshot> prepare_export(const DoctorIssueMark& mark) {
        const auto guard = operation_guard();
        if (!guard.ok()) return guard;
        if (!valid_mark(mark)) return kInvalidSchema;
        if (mark.epoch != control_.epoch) return kEpochMismatch;
        if (!control_.active_export_name.empty()) {
            if (!active_export_expired()) return DoctorStoreActionResult{DoctorStoreFailure::ExportExists};
            const auto expired = discard_export();
            if (!expired.ok()) return expired;
        }
        const auto cleanup = enforce_retention();
        if (!cleanup.ok()) return cleanup;
        const auto retained = scan_events();
        if (!retained.ok()) return retained.action();
        const auto retained_performance = read_performance_samples();
        if (!retained_performance.ok()) return retained_performance.action();

        DoctorExportManifest manifest{build_, control_.epoch, clock_.wall_utc_ms()};
        const auto window = export_window(mark);
        if (mark.window.after_ms > std::numeric_limits<std::int64_t>::max() - mark.selected_issue_time_ms ||
            manifest.created_at_ms < 0 || limits_.export_ttl_ms < 0)
            return kInvalidSchema;
        std::string events;
        WallRange walls;
        for (const auto& envelope : retained.value) {
            const auto wall_ms = envelope.event.wall_utc_ms;
            if (!window.contains(wall_ms)) continue;
            events += DoctorEventCodec::encode_line(envelope.build, envelope.event).line + '\n';
            walls.include(wall_ms);
        }
        std::string performance;
        for (const auto& sample : retained_performance.value)
            if (window.contains(sample.wall_utc_ms))
                performance += DoctorPerformanceCodec::encode_line(sample).line + '\n';

        manifest.expires_at_ms = saturating_add(manifest.created_at_ms, limits_.export_ttl_ms);
        manifest.record_count = walls.count;
        manifest.oldest_retained_ms = walls.oldest_or_zero();
        manifest.newest_retained_ms = walls.newest;
        manifest.ignored_lines = ignored_lines_;
        manifest.sequence_gap = control_.sequence_gap + observed_gap_;
        std::vector<ZipEntry> entries{
            {kManifestEntry, doctor_event_detail::write_object(
                [&](const auto& visit) { visit_manifest(manifest, visit); })},
            {kMarkEntry, doctor_event_detail::write_object(
                [&](const auto& visit) { visit_mark(mark, visit); })},
            {kEventsEntry, std::move(events)},
        };
        if (!performance.empty()) entries.push_back({kPerformanceEntry, std::move(performance)});
        const auto archive = make_zip(entries);
        if (archive.empty()) return DoctorStoreActionResult{DoctorStoreFailure::IoError, E_OUTOFMEMORY};
        if (archive.size() > limits_.max_export_bytes)
            return DoctorStoreActionResult{DoctorStoreFailure::ExportLimit};
        if (raw_bytes() + archive.size() > limits_.max_raw_and_temp_bytes)
            return DoctorStoreActionResult{DoctorStoreFailure::TotalLimit};

        const auto fault = inject(DoctorIoOperation::CreateExport);
        if (!fault.ok()) return fault;
        const auto path = next_export_path();
        if (path.empty()) return DoctorStoreActionResult{DoctorStoreFailure::IoError, E_UNEXPECTED};
        const std::filesystem::path stage = path.native() + L".tmp";
        auto created = write_file_exact(stage, archive, false);
        if (created.ok()) created = commit_stage(stage, path, 0);
        if (!created.ok()) return created;
        const auto activated = update_control([&](auto& next) {
            next.active_export_name = path.filename().string();
            next.export_created_ms = manifest.created_at_ms;
        });
        if (!activated.ok()) {
            DeleteFileW(path.c_str());
            return activated;
        }
        temp_bytes_ = archive.size();
        return {DoctorExportSnapshot{control_.epoch, path}};
    }

    DoctorStoreResult<DoctorExportPreview> preview_export(const DoctorExportSnapshot& snapshot) {
        const auto loaded = load_export_snapshot(snapshot);
        if (!loaded.ok()) return loaded.action();
        const auto& manifest = loaded.value.manifest;
        const auto& window = loaded.value.window;
        // 載入時已確認紀錄都落在視窗內；沒有紀錄時整個視窗都算在前段缺少。
        const bool empty = manifest.record_count == 0;
        return {DoctorExportPreview{snapshot.epoch, loaded.value.events.size(), manifest.sequence_gap,
                                    (empty ? window.end_ms : manifest.oldest_retained_ms) - window.begin_ms,
                                    empty ? 0 : window.end_ms - manifest.newest_retained_ms}};
    }

    DoctorStoreActionResult save_export(
        const DoctorExportSnapshot& snapshot, const std::filesystem::path& destination) {
        const auto loaded = load_export_snapshot(snapshot);
        if (!loaded.ok()) return set_runtime_failure(loaded.action());
        std::error_code identity_error;
        if (std::filesystem::equivalent(snapshot.archive, destination, identity_error) ||
            !destination.has_parent_path())
            return kInvalidArgument;
        const auto fault = inject(DoctorIoOperation::SaveExport);
        if (!fault.ok()) return set_runtime_failure(fault);
        if (!win32::plain_directory(destination.parent_path()))
            return set_runtime_failure(kInvalidArgument);
        const auto written = replace_file_atomic(
            destination, loaded.value.archive, destination.native() + L".doctor-" + unique_name() + L".tmp");
        if (!written.ok()) return set_runtime_failure(written);
        return finish_export();
    }

    DoctorStoreActionResult cancel_export(const DoctorExportSnapshot& snapshot) {
        const auto valid = validate_snapshot(snapshot);
        if (valid.ok()) return finish_export();
        if (valid.failure == DoctorStoreFailure::ExportExpired) return {};
        // 匯出檔已不是原本的檔案時不去動它，只忘掉這次匯出。
        if ((valid.failure == DoctorStoreFailure::IoError || valid.failure == DoctorStoreFailure::PermissionDenied) &&
            snapshot.epoch == control_.epoch && is_active_export(snapshot))
            return forget_export();
        return valid;
    }

    DoctorStoreActionResult cancel_active_export() {
        if (control_.active_export_name.empty()) return {};
        return cancel_export(DoctorExportSnapshot{control_.epoch, active_export_path()});
    }

private:
    /** 誰留下目前的執行期失敗；只有同一個流程重試成功時才能清掉。 */
    enum class RuntimeFailureOwner { None, PendingEvent, Bootstrap };

    DoctorStore(std::filesystem::path root, DoctorBuildMetadata build, const DoctorClock& clock,
                DoctorStoreLimits limits, DoctorIoFaults* io_faults)
        : root_(std::move(root)), build_(std::move(build)), clock_(clock), limits_(limits), io_faults_(io_faults) {
        initialize();
    }

    void initialize() {
        if (!doctor_event_detail::valid_build(build_)) {
            set_runtime_failure(kInvalidSchema);
            return;
        }
        if (!ensure_tree(root_)) {
            set_runtime_failure(win32_failure(GetLastError()));
            return;
        }
        cleanup_staging();
        const auto path = control_path();
        if (present(path)) {
            std::string bytes;
            auto loaded = kAccessDenied;
            if (!is_link(path)) {
                loaded = read_file_bounded(path, kMaximumControlBytes, &bytes);
                if (loaded.ok() && !decode_control(bytes, &control_)) loaded = kInvalidArgument;
                if (!loaded.ok()) loaded.failure = DoctorStoreFailure::InvalidSchema;
            }
            if (!loaded.ok()) {
                set_runtime_failure(loaded);
                control_load_invalid_ = true;
                return;
            }
        }
        if (!control_.pending_clear) note_runtime_failure({control_.failure, control_.platform_result_code});
        pending_bootstrap_incomplete_ = !resolve_pending_event_prune(RuntimeFailureOwner::Bootstrap).ok();
        if (pending_bootstrap_incomplete_) return;
        cleanup_orphan_exports();
        rebuild_metadata();
        if (control_.pending_clear) complete_pending_clear();
    }

    DoctorStoreActionResult set_enabled(bool enabled) {
        const auto guard = operation_guard();
        if (!guard.ok()) return guard;
        const bool starting = enabled && !control_.enabled;
        if (starting || !enabled) {
            if (!ensure_tree(root_))
                return set_runtime_failure(win32_failure(GetLastError()));
            const auto written = update_control([&](auto& next) {
                next.enabled = enabled;
                next.failure = DoctorStoreFailure::None;
                next.platform_result_code = 0;
            });
            if (!written.ok()) return set_runtime_failure(written);
        }
        clear_runtime_failure();
        if (starting) rebuild_metadata();
        return {};
    }

    DoctorStoreActionResult set_runtime_failure(
        const DoctorStoreActionResult& failure, RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        runtime_failure_ = failure;
        runtime_failure_owner_ = owner;
        return failure;
    }

    /** 保留最早的執行期失敗；成功的結果不影響狀態。 */
    DoctorStoreActionResult note_runtime_failure(
        const DoctorStoreActionResult& failure, RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        if (runtime_failure_.ok() && !failure.ok()) set_runtime_failure(failure, owner);
        return failure;
    }

    void clear_runtime_failure() {
        set_runtime_failure({});
        control_staging_failure_ = {};
    }

    void clear_owned_runtime_failure(RuntimeFailureOwner owner) {
        if (runtime_failure_owner_ == owner) set_runtime_failure({});
    }

    /** 測試用的錯誤注入；不屬於 I/O 的原因一律當成 IoError。 */
    DoctorStoreActionResult inject(DoctorIoOperation operation) {
        const auto fault = io_faults_ ? io_faults_->before(operation) : std::nullopt;
        if (!fault) return {};
        const bool io = fault->failure >= DoctorStoreFailure::EpochCommitFailed &&
            fault->failure != DoctorStoreFailure::ExportExists && fault->failure != DoctorStoreFailure::ExportExpired;
        return {io ? fault->failure : DoctorStoreFailure::IoError, fault->platform_result_code};
    }

    std::filesystem::path control_path() const { return root_ / L"doctor-control-v1.bin"; }

    DoctorStoreActionResult persist_control(const ControlState& control) const {
        return replace_file_atomic(control_path(), encode_control(control));
    }

    /** 先寫入磁碟再採用；失敗時記憶體中的狀態不變。 */
    template <class Edit>
    DoctorStoreActionResult update_control(
        const Edit& edit, DoctorIoOperation operation = DoctorIoOperation::PersistControl) {
        auto next = control_;
        edit(next);
        auto written = inject(operation);
        if (written.ok()) written = persist_control(next);
        if (!written.ok()) return written;
        control_ = std::move(next);
        control_staging_failure_ = {};
        return {};
    }

    std::uint64_t raw_bytes() const noexcept { return events_.bytes + performance_.bytes; }

    std::filesystem::path segment_path(FileKind kind, std::uint64_t ordinal) const {
        return folder(false) / ((kind == FileKind::Record ? L"doctor-record-" : L"doctor-performance-") +
                                     std::to_wstring(ordinal) + L".jsonl");
    }

    std::filesystem::path folder(bool exports) const { return root_ / (exports ? L"temp" : L"records"); }

    /** 資料夾裡由本程式建立的檔案；資料夾本身不安全時視為沒有。 */
    std::vector<OwnedFile> owned_files(bool exports, std::error_code& error) const {
        std::vector<OwnedFile> files;
        const auto directory = folder(exports);
        if (!win32::plain_directory(directory)) return files;
        for (std::filesystem::directory_iterator current(directory, error), end; !error && current != end;
             current.increment(error)) {
            auto file = parse_file_name(current->path());
            // 匯出檔只在 temp，紀錄檔只在 records；放錯位置的不是我們的。
            if (file.kind != FileKind::Foreign && (file.kind == FileKind::Export) == exports)
                files.push_back(std::move(file));
        }
        return files;
    }

    void cleanup_staging() {
        control_staging_failure_ = delete_owned_file(control_path().native() + L".tmp");
        for (const bool exports : {false, true}) {
            std::error_code error;
            for (const auto& file : owned_files(exports, error))
                if (file.stage && !is_link(file.path))
                    note_runtime_failure(delete_owned_file(file.path));
        }
    }

    DoctorStoreActionResult cleanup_orphan_exports(RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        DoctorStoreActionResult outcome;
        const auto remember = [&](const DoctorStoreActionResult& failure) {
            if (outcome.ok()) outcome = failure;
            note_runtime_failure(failure, owner);
        };
        std::error_code error;
        for (const auto& file : owned_files(true, error))
            if (!file.stage && !is_link(file.path) &&
                file.path.filename().string() != control_.active_export_name)
                remember(delete_owned_file(file.path));
        if (error) remember(directory_failure(error));
        return outcome;
    }

    DoctorStoreActionResult rebuild_metadata(RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        DoctorStoreActionResult outcome;
        const auto remember = [&](const DoctorStoreActionResult& failure) {
            if (outcome.ok()) outcome = failure;
            note_runtime_failure(failure, owner);
        };
        remember(scan_events().action());
        remember(scan_performance().action());
        remember(enforce_retention());
        remember(enforce_raw_byte_cap());
        std::uint64_t size = 0;
        open_regular(active_export_path(), &size);
        temp_bytes_ = size <= limits_.max_export_bytes ? size : 0;
        return outcome;
    }

    /** 依序號列出一種紀錄檔；records 不見時忘掉所有分段，但不重用序號。 */
    DoctorStoreActionResult list_segments(Journal& journal, std::vector<std::uint64_t>* ordinals) {
        if (!win32::plain_directory(folder(false))) {
            journal = {journal.kind, journal.ordinal};
            return win32_failure(ERROR_PATH_NOT_FOUND);
        }
        std::error_code error;
        for (const auto& file : owned_files(false, error))
            if (file.kind == journal.kind && !file.stage) ordinals->push_back(file.ordinal);
        std::sort(ordinals->begin(), ordinals->end());
        return error ? directory_failure(error) : DoctorStoreActionResult{};
    }

    DoctorStoreResult<std::vector<DoctorEventEnvelope>> scan_events() {
        std::vector<std::uint64_t> ordinals;
        const auto listed = list_segments(events_, &ordinals);
        if (!listed.ok()) return listed;
        std::vector<DoctorEventEnvelope> records;
        Journal fresh{FileKind::Record};
        std::uint64_t ignored = 0;
        std::uint64_t observed_gap = 0;
        DoctorStoreActionResult failure;
        const auto remember = [&](const DoctorStoreActionResult& next) {
            if (failure.ok()) failure = next;
        };
        for (const auto ordinal : ordinals) {
            const auto path = segment_path(FileKind::Record, ordinal);
            fresh.ordinal = ordinal;
            std::string bytes;
            DoctorStoreActionResult read{DoctorStoreFailure::PermissionDenied};
            if (win32::plain_file(path))
                read = read_file_bounded(path, limits_.max_raw_bytes, &bytes);
            if (!read.ok()) {
                remember(read);
                ++ignored;
                continue;
            }
            SegmentInfo segment{ordinal, bytes.size()};
            std::string valid_bytes;
            const auto ignored_before = ignored;
            std::string_view rest = bytes;
            for (std::string_view line; doctor_event_detail::next_line(&rest, &line);) {
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                const auto decoded = DoctorEventCodec::decode_jsonl(line);
                if (decoded.events.empty() || decoded.events.front().event.epoch != control_.epoch) {
                    ++ignored;
                    ++observed_gap;
                    remember({decoded.failure == DoctorEventFailure::TornLine ? DoctorStoreFailure::TornTail
                                                                              : DoctorStoreFailure::InvalidSchema});
                    continue;
                }
                const auto& envelope = decoded.events.front();
                observed_gap += advance_sequence(&fresh.tails, envelope.event);
                segment.walls.include(envelope.event.wall_utc_ms);
                records.push_back(envelope);
                valid_bytes += line;
                valid_bytes += '\n';
            }
            const bool damaged = ignored != ignored_before;
            if (damaged) {
                const auto repaired = valid_bytes.empty()
                    ? delete_owned_file(path)
                    : replace_file_atomic(path, valid_bytes);
                remember(repaired);
                if (repaired.ok()) segment.bytes = valid_bytes.size();
            }
            fresh.bytes += segment.bytes;
            if (!damaged || !valid_bytes.empty()) fresh.segments.push_back(segment);
        }
        events_ = std::move(fresh);
        // A clean rescan must not erase evidence of a tail already repaired.
        observed_gap_ = std::max(observed_gap_, observed_gap);
        ignored_lines_ = std::max(ignored_lines_, ignored);
        if (!failure.ok()) set_runtime_failure(failure);
        return {std::move(records)};
    }

    DoctorStoreResult<std::vector<DoctorPerformanceSample>> scan_performance() {
        std::vector<std::uint64_t> ordinals;
        performance_failure_ = list_segments(performance_, &ordinals);
        if (!performance_failure_.ok()) return performance_failure_;
        std::vector<DoctorPerformanceSample> samples;
        Journal fresh{FileKind::Performance};
        for (const auto ordinal : ordinals) {
            fresh.ordinal = ordinal;
            fresh.segments.push_back({ordinal});
            const auto scanned = scan_performance_segment(&fresh, &samples);
            if (performance_failure_.ok()) performance_failure_ = scanned;
        }
        performance_ = std::move(fresh);
        if (!performance_failure_.ok()) return performance_failure_;
        return {std::move(samples)};
    }

    /** 讀取 journal 的最後一個分段；損壞的效能檔保留原樣，不像事件那樣就地修復。 */
    DoctorStoreActionResult scan_performance_segment(Journal* journal, std::vector<DoctorPerformanceSample>* samples) {
        auto& segment = journal->segments.back();
        const auto path = segment_path(FileKind::Performance, segment.ordinal);
        if (!win32::plain_file(path)) return kAccessDenied;
        if (!open_regular(path, &segment.bytes))
            return win32_failure(GetLastError());
        journal->bytes += segment.bytes;
        if (segment.bytes > limits_.max_raw_bytes) return {DoctorStoreFailure::TotalLimit};
        std::string bytes;
        const auto read = read_file_bounded(path, limits_.max_raw_bytes, &bytes);
        if (!read.ok()) return read;
        std::vector<DoctorPerformanceSample> decoded;
        const auto failure = decode_performance(bytes, &decoded);
        if (failure != DoctorStoreFailure::None) return {failure};
        for (const auto& sample : decoded) {
            if (sample.epoch != control_.epoch ||
                check_stream(journal->tails, sample) != DoctorPerformanceFailure::None)
                return kInvalidSchema;
            journal->tails[stream_of(sample)] = {sample.sequence, sample.monotonic_end_ns};
            segment.walls.include(sample.wall_utc_ms);
            samples->push_back(sample);
        }
        return {};
    }

    DoctorStoreActionResult enforce_retention() {
        if (events_.segments.empty() && performance_.segments.empty()) return {};
        if (!performance_failure_.ok()) return performance_failure_;
        const auto cutoff = std::max<std::int64_t>(0, clock_.wall_utc_ms() - limits_.max_age_ms);
        // 淘汰分段會重新掃描並換掉 segments，先複製一份再走訪。
        for (const auto& segment : std::vector<SegmentInfo>(events_.segments)) {
            if (segment.walls.count == 0 || segment.walls.newest >= cutoff) continue;
            const auto removed = prune_event_segment(segment);
            if (!removed.ok()) return removed;
        }
        bool rewritten = false;
        for (const auto& segment : events_.segments) {
            if (segment.walls.oldest >= cutoff) continue;
            const auto rebuilt = rewrite_event_segment(segment, cutoff);
            if (!rebuilt.ok()) return rebuilt;
            rewritten = true;
        }
        if (rewritten) {
            const auto refreshed = scan_events();
            if (!refreshed.ok()) return refreshed.action();
        }

        const auto sweep = [this](const auto& selected, const auto& apply) {
            DoctorStoreActionResult outcome;
            bool changed = false;
            for (const auto& segment : performance_.segments) {
                if (segment.walls.count == 0 || !selected(segment.walls)) continue;
                outcome = apply(segment);
                if (!outcome.ok()) break;
                changed = true;
            }
            if (!changed) return outcome;
            const auto refreshed = scan_performance().action();
            return outcome.ok() ? refreshed : outcome;
        };
        const auto expired = sweep(
            [&](const auto& walls) { return walls.newest < cutoff; },
            [&](const auto& segment) { return delete_with_fault(segment_path(FileKind::Performance, segment.ordinal)); });
        if (!expired.ok()) return expired;
        return sweep(
            [&](const auto& walls) { return walls.oldest < cutoff; },
            [&](const auto& segment) { return rewrite_performance_segment(segment, cutoff); });
    }

    static DoctorStoreActionResult write_retained(const std::filesystem::path& path, const std::string& retained) {
        return retained.empty() ? delete_owned_file(path)
                                : replace_file_atomic(path, retained);
    }

    DoctorStoreActionResult rewrite_event_segment(const SegmentInfo& segment, std::int64_t cutoff) {
        const auto path = segment_path(FileKind::Record, segment.ordinal);
        std::string bytes;
        const auto loaded = read_file_bounded(path, limits_.max_raw_bytes, &bytes);
        if (!loaded.ok()) return loaded;
        std::string retained;
        std::uint64_t removed = 0;
        std::string_view rest = bytes;
        for (std::string_view line; doctor_event_detail::next_line(&rest, &line);) {
            const auto decoded = DoctorEventCodec::decode_jsonl(line);
            if (decoded.events.empty()) continue;
            if (decoded.events.front().event.wall_utc_ms < cutoff) {
                ++removed;
                continue;
            }
            retained += line;
            retained += '\n';
        }
        const auto written = write_retained(path, retained);
        if (!written.ok() || removed == 0) return written;
        control_.sequence_gap += removed;
        return persist_control(control_);
    }

    DoctorStoreActionResult rewrite_performance_segment(const SegmentInfo& segment, std::int64_t cutoff) {
        const auto path = segment_path(FileKind::Performance, segment.ordinal);
        std::string bytes;
        const auto loaded = read_file_bounded(path, limits_.max_raw_bytes, &bytes);
        if (!loaded.ok()) return loaded;
        std::vector<DoctorPerformanceSample> samples;
        auto failure = decode_performance(bytes, &samples);
        std::string retained;
        for (const auto& sample : samples) {
            if (sample.epoch != control_.epoch) failure = DoctorStoreFailure::InvalidSchema;
            if (sample.wall_utc_ms >= cutoff) retained += DoctorPerformanceCodec::encode_line(sample).line + '\n';
        }
        if (failure != DoctorStoreFailure::None) return {failure, E_INVALIDARG};
        return write_retained(path, retained);
    }

    DoctorStoreActionResult enforce_raw_byte_cap() {
        const auto recovered = resolve_pending_event_prune();
        if (!recovered.ok()) return recovered;
        if (raw_bytes() <= limits_.max_raw_bytes) return {};
        if (!performance_failure_.ok()) return performance_failure_;
        // 只有事件時依分段序號淘汰，時鐘回撥也不會先丟掉較新的分段；混有效能取樣時才比時間。
        const bool by_time = !performance_.segments.empty();
        std::map<std::tuple<std::int64_t, FileKind, std::uint64_t>, SegmentInfo> ordered;
        for (const auto* journal : {&events_, &performance_})
            for (const auto& segment : journal->segments)
                ordered.emplace(std::tuple(by_time ? segment.walls.oldest : 0, journal->kind, segment.ordinal), segment);
        if (ordered.empty()) return {DoctorStoreFailure::TotalLimit};
        DoctorStoreActionResult outcome;
        for (const auto& [key, segment] : ordered) {
            if (raw_bytes() <= limits_.max_raw_bytes) break;
            if (ordered.size() == 1 && segment.bytes > limits_.max_raw_bytes)
                return {DoctorStoreFailure::RecordTooLarge};
            const auto kind = std::get<FileKind>(key);
            const auto known = std::find_if(events_.segments.begin(), events_.segments.end(),
                [&, ordinal = segment.ordinal](const auto& event) { return event.ordinal == ordinal; });
            if (kind == FileKind::Record && known != events_.segments.end())
                outcome = prune_event_segment(SegmentInfo(*known));
            else outcome = delete_with_fault(segment_path(kind, segment.ordinal));
            if (!outcome.ok()) break;
            // 有事件的分段淘汰後已重新掃描，其餘要自己扣掉。
            auto& journal = kind == FileKind::Record ? events_ : performance_;
            if (kind != FileKind::Record || segment.walls.count == 0)
                journal.bytes -= std::min(journal.bytes, segment.bytes);
        }
        const auto events = scan_events().action();
        if (outcome.ok()) outcome = events;
        const auto performance = scan_performance().action();
        if (outcome.ok()) outcome = performance;
        if (!outcome.ok() || raw_bytes() <= limits_.max_raw_bytes) return outcome;
        return {DoctorStoreFailure::TotalLimit};
    }

    bool needs_rotation(const Journal& journal, const std::string& line) const {
        return journal.segments.empty() || journal.segments.back().bytes + line.size() > limits_.max_record_bytes;
    }

    /** 建立下一個分段；first_line 是空的時只建立空檔。 */
    DoctorStoreActionResult rotate(Journal& journal, std::string_view first_line, std::int64_t wall_ms) {
        const auto fault = inject(DoctorIoOperation::RotateRecord);
        if (!fault.ok()) return fault;
        if (journal.kind == FileKind::Record && journal.ordinal == std::numeric_limits<std::uint64_t>::max())
            return {DoctorStoreFailure::TotalLimit, E_BOUNDS};
        const auto created = write_file_exact(
            segment_path(journal.kind, journal.ordinal + 1), first_line, false);
        if (!created.ok()) return created;
        journal.segments.push_back({++journal.ordinal, first_line.size()});
        journal.bytes += first_line.size();
        if (!first_line.empty()) journal.segments.back().walls.include(wall_ms);
        return {};
    }

    DoctorStoreActionResult extend(Journal& journal, std::string_view line, std::int64_t wall_ms) {
        auto& segment = journal.segments.back();
        const auto appended = append_file(
            segment_path(journal.kind, segment.ordinal), segment.bytes, line);
        if (!appended.ok()) return appended;
        segment.bytes += line.size();
        journal.bytes += line.size();
        segment.walls.include(wall_ms);
        return {};
    }

    DoctorStoreActionResult delete_with_fault(const std::filesystem::path& path) {
        const auto fault = inject(DoctorIoOperation::DeleteOldRecord);
        return fault.ok() ? delete_owned_file(path) : fault;
    }

    /** 完成控制檔記下的淘汰：刪檔、把筆數計入缺口，再重新掃描。 */
    DoctorStoreActionResult resolve_pending_event_prune(RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        if (control_.pending_event_ordinal == 0) return {};
        const auto removed = delete_with_fault(segment_path(FileKind::Record, control_.pending_event_ordinal));
        if (!removed.ok()) return note_runtime_failure(removed, RuntimeFailureOwner::PendingEvent);
        const auto persisted = update_control([](auto& next) {
            next.sequence_gap += next.pending_event_count;
            next.pending_event_ordinal = 0;
            next.pending_event_count = 0;
        });
        note_runtime_failure(persisted, RuntimeFailureOwner::PendingEvent);
        if (persisted.ok()) clear_owned_runtime_failure(RuntimeFailureOwner::PendingEvent);
        const auto scanned = scan_events().action();
        return persisted.ok() ? note_runtime_failure(scanned, owner) : persisted;
    }

    /** 先把要刪的分段與筆數寫進控制檔，中途當機時下次開啟才能補完並計入缺口。 */
    DoctorStoreActionResult prune_event_segment(const SegmentInfo& segment) {
        const auto recovered = resolve_pending_event_prune();
        if (!recovered.ok()) return recovered;
        const auto count = segment.walls.count;
        if (count == 0) return delete_with_fault(segment_path(FileKind::Record, segment.ordinal));
        DoctorStoreActionResult persisted{DoctorStoreFailure::TotalLimit, E_BOUNDS};
        if (count <= std::numeric_limits<std::uint64_t>::max() - control_.sequence_gap)
            persisted = update_control([&](auto& next) {
                next.pending_event_ordinal = segment.ordinal;
                next.pending_event_count = count;
            });
        if (!persisted.ok()) return note_runtime_failure(persisted, RuntimeFailureOwner::PendingEvent);
        return resolve_pending_event_prune();
    }

    /** 刪掉所有紀錄與匯出，包括暫存檔；連結不是我們建立的，一律略過。 */
    bool delete_all_owned_files() {
        for (const bool exports : {false, true}) {
            if (!win32::plain_directory(folder(exports))) return false;
            std::error_code error;
            DoctorStoreActionResult outcome;
            for (const auto& file : owned_files(exports, error)) {
                // 查不到屬性的紀錄檔不能當成連結略過，否則會誤報已清除。
                if (is_link(file.path) &&
                    (exports || present(file.path)))
                    continue;
                outcome = delete_with_fault(file.path);
                if (!outcome.ok()) break;
            }
            if (outcome.ok() && error) outcome = directory_failure(error);
            if (outcome.ok()) continue;
            set_runtime_failure(outcome);
            return false;
        }
        return true;
    }

    DoctorStoreActionResult clear_incomplete(const DoctorStoreActionResult& failure) {
        set_runtime_failure(failure);
        auto pending = control_;
        pending.failure = failure.failure;
        pending.platform_result_code = failure.platform_result_code;
        if (persist_control(pending).ok()) control_ = std::move(pending);
        return {DoctorStoreFailure::ClearIncomplete, failure.platform_result_code};
    }

    void complete_pending_clear() {
        if (delete_all_owned_files()) finish_clear({});
    }

    /** 檔案都刪完後結束清除，記憶體回到剛開啟空白日誌的狀態。 */
    DoctorStoreActionResult finish_clear(const DoctorStoreActionResult& fault) {
        if (!fault.ok()) return fault;
        auto next = control_;
        next.pending_clear = false;
        next.failure = DoctorStoreFailure::None;
        next.platform_result_code = 0;
        next.sequence_gap = 0;
        const auto written = persist_control(next);
        if (!written.ok()) return written;
        control_ = std::move(next);
        events_ = {FileKind::Record};
        performance_ = {FileKind::Performance};
        temp_bytes_ = 0;
        observed_gap_ = 0;
        ignored_lines_ = 0;
        performance_failure_ = {};
        pending_bootstrap_incomplete_ = false;
        control_load_invalid_ = false;
        clear_runtime_failure();
        return {};
    }

    std::filesystem::path active_export_path() const {
        if (control_.active_export_name.empty()) return {};
        return folder(true) / control_.active_export_name;
    }

    bool is_active_export(const DoctorExportSnapshot& snapshot) const {
        return snapshot.archive.lexically_normal() == active_export_path().lexically_normal();
    }

    static std::wstring unique_name() {
        static std::atomic<std::uint64_t> counter{0};
        return std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) + L"-" +
            std::to_wstring(++counter);
    }

    std::filesystem::path next_export_path() const {
        const auto base = folder(true) / (L"doctor-export-" + unique_name());
        for (int attempt = -1; attempt < 15; ++attempt) {
            const auto suffix = attempt < 0 ? std::wstring() : L"-" + std::to_wstring(attempt);
            const std::filesystem::path path = base.native() + suffix + L".zip";
            if (!present(path)) return path;
        }
        return {};
    }

    bool active_export_expired() const {
        const auto now = clock_.wall_utc_ms();
        return now < control_.export_created_ms || limits_.export_ttl_ms < 0 ||
            saturating_add(control_.export_created_ms, limits_.export_ttl_ms) <= now;
    }

    DoctorStoreActionResult forget_export() {
        const auto written = update_control([](auto& next) {
            next.active_export_name.clear();
            next.export_created_ms = 0;
        });
        if (!written.ok()) return set_runtime_failure(written);
        temp_bytes_ = 0;
        return {};
    }

    DoctorStoreActionResult discard_export() {
        const auto removed = delete_owned_file(active_export_path());
        return removed.ok() ? forget_export() : set_runtime_failure(removed);
    }

    DoctorStoreActionResult finish_export() {
        const auto discarded = discard_export();
        if (discarded.ok()) clear_runtime_failure();
        return discarded;
    }

    DoctorStoreActionResult validate_snapshot(const DoctorExportSnapshot& snapshot) {
        if (snapshot.epoch != control_.epoch) return kEpochMismatch;
        const auto guard = operation_guard();
        if (!guard.ok()) return guard;
        if (control_.active_export_name.empty()) return {DoctorStoreFailure::ExportExpired};
        if (!is_active_export(snapshot)) return kInvalidArgument;
        if (active_export_expired()) {
            const auto expired = discard_export();
            return expired.ok() ? DoctorStoreActionResult{DoctorStoreFailure::ExportExpired} : expired;
        }
        return win32::plain_file(snapshot.archive) ? DoctorStoreActionResult{} : kInvalidArgument;
    }

    DoctorStoreResult<LoadedDoctorExport> load_export_snapshot(
        const DoctorExportSnapshot& snapshot) {
        const auto valid = validate_snapshot(snapshot);
        if (!valid.ok()) return valid;
        LoadedDoctorExport loaded;
        const auto read = read_file_bounded(
            snapshot.archive, limits_.max_export_bytes, &loaded.archive);
        if (!read.ok()) return read;
        if (!parse_export_archive(&loaded)) return kInvalidArgument;

        const auto every_record = [&](const auto& accepted) {
            return std::all_of(loaded.events.begin(), loaded.events.end(),
                               [&](const auto& envelope) { return accepted(envelope.event); }) &&
                std::all_of(loaded.performance.begin(), loaded.performance.end(), accepted);
        };
        if (loaded.manifest.epoch != snapshot.epoch || loaded.mark.epoch != snapshot.epoch ||
            !every_record([&](const auto& record) { return record.epoch == snapshot.epoch; }))
            return kEpochMismatch;
        loaded.window = export_window(loaded.mark);
        if (loaded.manifest.created_at_ms != control_.export_created_ms ||
            loaded.manifest.expires_at_ms !=
                saturating_add(control_.export_created_ms, limits_.export_ttl_ms) ||
            !every_record([&](const auto& record) { return loaded.window.contains(record.wall_utc_ms); }))
            return kInvalidArgument;
        return {std::move(loaded)};
    }

    DoctorStoreActionResult operation_guard() {
        if (control_load_invalid_ || !doctor_event_detail::valid_build(build_))
            return runtime_failure_.ok() ? kInvalidSchema : runtime_failure_;
        if (control_.pending_clear) return {DoctorStoreFailure::ClearIncomplete, control_.platform_result_code};
        if (control_.failure == DoctorStoreFailure::EpochCommitFailed)
            return {control_.failure, control_.platform_result_code};
        const auto recovered = resolve_pending_event_prune(
            pending_bootstrap_incomplete_ ? RuntimeFailureOwner::Bootstrap : RuntimeFailureOwner::None);
        if (!recovered.ok() || !pending_bootstrap_incomplete_) return recovered;
        // 上次開啟時沒補完淘汰，其餘的開啟步驟延到這裡才做。
        clear_owned_runtime_failure(RuntimeFailureOwner::Bootstrap);
        const auto cleaned = cleanup_orphan_exports(RuntimeFailureOwner::Bootstrap);
        const auto rebuilt = rebuild_metadata(RuntimeFailureOwner::Bootstrap);
        pending_bootstrap_incomplete_ = !cleaned.ok() || !rebuilt.ok();
        return cleaned.ok() ? rebuilt : cleaned;
    }

    DoctorStoreActionResult append_guard(std::int64_t epoch) {
        if (!control_.enabled || control_.pending_clear) return {DoctorStoreFailure::Disabled};
        const auto guard = operation_guard();
        return guard.ok() && epoch != control_.epoch ? kEpochMismatch : guard;
    }

    DoctorStoreActionResult read_guard(std::int64_t epoch) {
        if (epoch != control_.epoch) return kEpochMismatch;
        auto ready = operation_guard();
        if (ready.ok()) ready = enforce_retention();
        if (ready.ok()) ready = enforce_raw_byte_cap();
        return ready;
    }

    std::filesystem::path root_;
    DoctorBuildMetadata build_;
    const DoctorClock& clock_;
    DoctorStoreLimits limits_;
    DoctorIoFaults* io_faults_ = nullptr;
    ControlState control_;
    Journal events_{FileKind::Record};
    Journal performance_{FileKind::Performance};
    std::uint64_t temp_bytes_ = 0;
    std::uint64_t observed_gap_ = 0;
    std::uint64_t ignored_lines_ = 0;
    DoctorStoreActionResult runtime_failure_;
    RuntimeFailureOwner runtime_failure_owner_ = RuntimeFailureOwner::None;
    DoctorStoreActionResult control_staging_failure_;
    DoctorStoreActionResult performance_failure_;
    bool pending_bootstrap_incomplete_ = false;
    bool control_load_invalid_ = false;
};

} // namespace doctor_store_detail

using doctor_store_detail::DoctorStore;

} // namespace boshiamy::doctor

#endif
