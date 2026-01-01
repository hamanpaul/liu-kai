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
#include <array>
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
#include <set>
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
    constexpr explicit operator bool() const noexcept { return ok(); }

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

/** 測試注入的檔案操作失敗；Failure 是各儲存庫自己的失敗代碼。 */
template <class Failure>
struct IoFault {
    Failure failure = Failure::IoError;
    std::int32_t platform_result_code = 0;
};

template <class Operation, class Failure>
struct IoFaults {
    virtual ~IoFaults() = default;
    virtual std::optional<IoFault<Failure>> before(Operation operation) = 0;
};

using DoctorIoFault = IoFault<DoctorStoreFailure>;
using DoctorIoFaults = IoFaults<DoctorIoOperation, DoctorStoreFailure>;

struct WallClock {
    virtual ~WallClock() = default;
    virtual std::int64_t wall_utc_ms() const = 0;
};

struct DoctorClock : WallClock {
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
    /** 還沒記進索引的已封存分段累積到這個量才更新索引；更少時重讀比維護索引便宜。 */
    std::uint64_t min_index_bytes = 512ULL * 1024;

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

using Path = std::filesystem::path;

inline constexpr std::uint32_t kControlVersion = 2;
inline constexpr std::size_t kMaximumControlBytes = 4096;
inline constexpr std::size_t kMaximumZipEntries = 4;
inline constexpr char kManifestEntry[] = "doctor/manifest-v1.json";
inline constexpr char kMarkEntry[] = "doctor/mark-v1.json";
inline constexpr char kEventsEntry[] = "doctor/events-v1.jsonl";
inline constexpr char kPerformanceEntry[] = "doctor/performance-v1.jsonl";

inline constexpr DoctorStoreActionResult kInvalidSchema{DoctorStoreFailure::InvalidSchema};
inline constexpr DoctorStoreActionResult kEpochMismatch{DoctorStoreFailure::EpochMismatch};
inline constexpr DoctorStoreActionResult kInvalidArgument{DoctorStoreFailure::IoError, E_INVALIDARG};
inline constexpr DoctorStoreActionResult kAccessDenied{DoctorStoreFailure::PermissionDenied, E_ACCESSDENIED};

/** 一律是失敗；error 為 0 時仍回報 IoError。 */
inline DoctorStoreActionResult win32_failure(DWORD error) noexcept {
    auto failure = DoctorStoreFailure::IoError;
    if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL) failure = DoctorStoreFailure::DiskFull;
    if (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION)
        failure = DoctorStoreFailure::PermissionDenied;
    return {failure, HRESULT_FROM_WIN32(error)};
}

/** 一次處理 8 個位元組的查表：tables[n][b] 是位元組 b 後面再接 n 個 0 的 CRC。 */
inline constexpr auto kCrcTables = [] {
    std::array<std::array<std::uint32_t, 256>, 8> tables{};
    for (std::uint32_t value = 0; value < 256; ++value) {
        std::uint32_t crc = value;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
        tables[0][value] = crc;
    }
    for (std::size_t table = 1; table < tables.size(); ++table)
        for (std::size_t value = 0; value < 256; ++value) {
            const auto crc = tables[table - 1][value];
            tables[table][value] = (crc >> 8) ^ tables[0][crc & 0xffU];
        }
    return tables;
}();

inline std::uint32_t crc32(std::string_view bytes) noexcept {
    std::uint32_t crc = 0xffffffffU;
    const auto* at = reinterpret_cast<const unsigned char*>(bytes.data());
    std::size_t left = bytes.size();
    for (; left >= 8; at += 8, left -= 8) {
        std::uint32_t words[2];
        std::memcpy(words, at, sizeof(words));
        words[0] ^= crc;
        crc = kCrcTables[7][words[0] & 0xffU] ^ kCrcTables[6][words[0] >> 8 & 0xffU] ^
            kCrcTables[5][words[0] >> 16 & 0xffU] ^ kCrcTables[4][words[0] >> 24] ^
            kCrcTables[3][words[1] & 0xffU] ^ kCrcTables[2][words[1] >> 8 & 0xffU] ^
            kCrcTables[1][words[1] >> 16 & 0xffU] ^ kCrcTables[0][words[1] >> 24];
    }
    for (; left != 0; ++at, --left) crc = (crc >> 8) ^ kCrcTables[0][(crc ^ *at) & 0xffU];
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
inline bool is_link(const Path& path) noexcept {
    return (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

inline bool present(const Path& path) noexcept {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool ensure_directory(const Path& path) noexcept {
    return present(path) ? win32::plain_directory(path)
        : CreateDirectoryW(path.c_str(), nullptr) ||
            (GetLastError() == ERROR_ALREADY_EXISTS && win32::plain_directory(path));
}

inline bool ensure_tree(const Path& root) noexcept {
    std::error_code error;
    std::filesystem::create_directories(root, error);
    return !error && win32::plain_directory(root) && ensure_directory(root / L"records") &&
        ensure_directory(root / L"temp");
}

/** 檔案的大小與寫入時間；written_at 為 0 代表不知道。 */
struct FileStamp {
    std::uint64_t bytes = 0;
    std::uint64_t written_at = 0;

    bool operator==(const FileStamp& other) const noexcept {
        return bytes == other.bytes && written_at == other.written_at;
    }
};

inline std::uint64_t file_ticks(const FILETIME& time) noexcept {
    return std::uint64_t{time.dwHighDateTime} << 32 | time.dwLowDateTime;
}

inline FileStamp stamp_of(const BY_HANDLE_FILE_INFORMATION& info) noexcept {
    return {std::uint64_t{info.nFileSizeHigh} << 32 | info.nFileSizeLow, file_ticks(info.ftLastWriteTime)};
}

/** 真的開檔才看得出內容現在讀不讀得到；讀不到、或不是一般檔案時沒有寫入時間。 */
inline FileStamp file_stamp(const Path& path) noexcept {
    const auto file = win32::open_file(
        path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT);
    BY_HANDLE_FILE_INFORMATION info{};
    const bool regular = file && GetFileInformationByHandle(file.get(), &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    return regular ? stamp_of(info) : FileStamp{};
}

inline win32::Handle open_regular(const Path& path, std::uint64_t* size) noexcept {
    if (!win32::plain_file(path)) return {};
    auto file = win32::open_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
    LARGE_INTEGER value{};
    if (!file || !GetFileSizeEx(file.get(), &value)) return {};
    *size = static_cast<std::uint64_t>(value.QuadPart);
    return file;
}

inline DoctorStoreActionResult read_file_bounded(
    const Path& path, std::uint64_t maximum, std::string* bytes) noexcept {
    bytes->clear();
    DWORD error = win32::plain_file(path) ? win32::read_file(path, maximum, bytes)
                                          : win32::last_error(ERROR_FILE_NOT_FOUND);
    // 超過上限時沒有系統錯誤可用，沿用找不到檔案的代碼。
    if (error == ERROR_FILE_TOO_LARGE) error = win32::last_error(ERROR_FILE_NOT_FOUND);
    return error == ERROR_SUCCESS ? DoctorStoreActionResult{} : win32_failure(error);
}

/** 檔案內容是否恰好是 bytes；讀不到也算不同。 */
inline bool file_equals(const Path& path, std::string_view bytes) noexcept {
    std::uint64_t size = 0;
    const auto file = open_regular(path, &size);
    if (!file || size != bytes.size()) return false;
    char chunk[64 * 1024];
    for (; !bytes.empty(); bytes.remove_prefix(std::min(sizeof(chunk), bytes.size()))) {
        const auto length = std::min(sizeof(chunk), bytes.size());
        if (win32::read_exact(file.get(), chunk, length) != ERROR_SUCCESS ||
            std::memcmp(chunk, bytes.data(), length) != 0)
            return false;
    }
    return true;
}

inline DoctorStoreActionResult write_file_exact(
    const Path& path, std::string_view bytes, bool replace_existing) noexcept {
    if (present(path) && is_link(path)) return kAccessDenied;
    auto file = win32::open_file(path, GENERIC_WRITE, FILE_SHARE_READ, replace_existing ? CREATE_ALWAYS : CREATE_NEW);
    if (!file) return win32_failure(GetLastError());
    DWORD error = win32::write_all(file.get(), bytes);
    if (error == ERROR_SUCCESS && (!FlushFileBuffers(file.get()) || !CloseHandle(file.release())))
        error = win32::last_error(ERROR_WRITE_FAULT);
    if (error == ERROR_SUCCESS) return {};
    file.reset();
    DeleteFileW(path.c_str());
    return win32_failure(error);
}

/** 把寫好的暫存檔換成正式檔；失敗時刪掉暫存檔。 */
inline DoctorStoreActionResult commit_stage(
    const Path& stage, const Path& path, DWORD flags) noexcept {
    if (MoveFileExW(stage.c_str(), path.c_str(), flags | MOVEFILE_WRITE_THROUGH)) return {};
    const auto failure = win32_failure(GetLastError());
    DeleteFileW(stage.c_str());
    return failure;
}

inline DoctorStoreActionResult replace_file_atomic(
    const Path& path, std::string_view bytes, Path stage = {}) noexcept {
    const bool fixed_owned_stage = stage.empty();
    if (fixed_owned_stage) stage = path.native() + L".tmp";
    if (present(stage)) {
        if (!fixed_owned_stage)
            return {DoctorStoreFailure::PermissionDenied, HRESULT_FROM_WIN32(ERROR_FILE_EXISTS)};
        if (is_link(stage)) return kAccessDenied;
        if (!DeleteFileW(stage.c_str())) return win32_failure(GetLastError());
    }
    const auto written = write_file_exact(stage, bytes, false);
    if (!written) return written;
    if (present(path) && is_link(path)) {
        DeleteFileW(stage.c_str());
        return kAccessDenied;
    }
    return commit_stage(stage, path, MOVEFILE_REPLACE_EXISTING);
}

/** written_at 是上次寫完時的寫入時間，成功後更新；期間被別人動過或這次沒寫完就歸 0。 */
inline DoctorStoreActionResult append_file(
    const Path& path, std::uint64_t expected_size, std::string_view bytes,
    decltype(&WriteFile) write = WriteFile, std::uint64_t* written_at = nullptr) noexcept {
    const auto previous = written_at ? std::exchange(*written_at, 0) : 0;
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
    if (error == ERROR_SUCCESS && previous != 0 && previous == stamp_of(info).written_at &&
        GetFileInformationByHandle(file.get(), &info))
        *written_at = stamp_of(info).written_at;
    // Never retry an uncertain commit or truncate a reopened path.
    if ((error != ERROR_SUCCESS &&
         (!SetFilePointerEx(file.get(), original, nullptr, FILE_BEGIN) || !SetEndOfFile(file.get()))) ||
        !CloseHandle(file.release()))
        return {DoctorStoreFailure::TornTail, HRESULT_FROM_WIN32(GetLastError())};
    return error == ERROR_SUCCESS ? DoctorStoreActionResult{} : win32_failure(error);
}

inline DoctorStoreActionResult delete_owned_file(const Path& path) noexcept {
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
    Path path;
    FileKind kind = FileKind::Foreign;
    bool stage = false;
    std::uint64_t ordinal = 0;
};

inline std::string segment_name(FileKind kind, std::uint64_t ordinal) {
    return (kind == FileKind::Record ? "doctor-record-" : "doctor-performance-") + std::to_string(ordinal) + ".jsonl";
}

/** 只認得本程式建立的檔名；其他檔案都是 Foreign，不讀也不刪。 */
inline OwnedFile parse_file_name(const Path& path) {
    constexpr std::string_view export_prefix = "doctor-export-";
    OwnedFile file{path};
    auto name = path.filename().string();
    file.stage = name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0;
    if (file.stage) name.resize(name.size() - 4);
    const auto end = name.find_first_not_of("0123456789abcdef-", export_prefix.size());
    if (name.rfind(export_prefix, 0) == 0 && end > export_prefix.size() && end != std::string::npos &&
        name.substr(end) == ".zip")
        file.kind = FileKind::Export;
    // 重新組出檔名比對，前導 0、正負號與溢位的序號都不會相符。
    const auto digits = std::min(name.find_first_of("0123456789"), name.size());
    std::from_chars(name.data() + digits, name.data() + name.size(), file.ordinal);
    for (const auto kind : {FileKind::Record, FileKind::Performance})
        if (file.ordinal != 0 && name == segment_name(kind, file.ordinal)) file.kind = kind;
    return file;
}

/**
 * 分段索引。檔名刻意用舊版也認得的暫存檔：舊版開啟時會當成殘留刪掉，清除時新舊版都會刪除。
 * 分段序號用不到最大值，不會和真正的暫存檔撞名。
 */
inline const std::string kIndexName =
    segment_name(FileKind::Record, std::numeric_limits<std::uint64_t>::max()) + ".tmp";
inline constexpr std::size_t kMaximumIndexBytes = 4 * 1024 * 1024;

#pragma pack(push, 1)
struct ControlFields {
    std::int64_t epoch = 0;
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;
    std::int64_t export_created_ms = 0;
    std::uint64_t sequence_gap = 0;
};

/** 已決定刪除但還沒完成的事件分段；沒有時兩者都是 0。 */
struct PendingPrune {
    std::uint64_t pending_event_ordinal = 0;
    std::uint64_t pending_event_count = 0;
};

/** 控制檔的固定開頭；後面依序是匯出檔名、PendingPrune（第 2 版起）與 CRC。 */
struct ControlHeader {
    std::uint32_t magic = 0x43444b4cU;
    std::uint32_t version = kControlVersion;
    std::uint32_t flags = 0;
    ControlFields fields;
    std::uint32_t name_size = 0;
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
    std::uint32_t signature = 0x04034b50U;
    ZipFields fields;
};

struct ZipCentralHeader {
    std::uint32_t signature = 0x02014b50U;
    std::uint16_t creator = 20;
    ZipFields fields;
    std::uint16_t comment_size = 0;
    std::uint16_t disk = 0;
    std::uint16_t internal_attributes = 0;
    std::uint32_t external_attributes = 0;
    std::uint32_t local_offset = 0;
};

struct ZipEnd {
    std::uint32_t signature = 0x06054b50U;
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

struct ControlState : ControlFields, PendingPrune {
    bool enabled = false;
    bool pending_clear = false;
    std::string active_export_name{};
};

inline std::string encode_control(const ControlState& control) {
    ControlHeader header;
    header.flags = (control.enabled ? 1U : 0U) | (control.pending_clear ? 2U : 0U);
    header.fields = control;
    header.name_size = static_cast<std::uint32_t>(control.active_export_name.size());
    std::string bytes;
    append_value(&bytes, header);
    bytes += control.active_export_name;
    append_value<PendingPrune>(&bytes, control);
    append_value(&bytes, crc32(bytes));
    return bytes;
}

inline bool decode_control(std::string_view bytes, ControlState* control) noexcept {
    ControlHeader header;
    if (bytes.size() > kMaximumControlBytes || !read_value(bytes, 0, &header) ||
        header.magic != ControlHeader{}.magic || header.version == 0 || header.version > kControlVersion ||
        header.flags > 3 || header.fields.epoch < 0 || header.fields.failure > DoctorStoreFailure::RecordTooLarge ||
        header.fields.export_created_ms < 0 || header.name_size > kMaximumControlBytes)
        return false;
    ControlState state{header.fields, {}, (header.flags & 1U) != 0, (header.flags & 2U) != 0};
    state.active_export_name = bytes.substr(sizeof(header), header.name_size);
    std::size_t end = sizeof(header) + header.name_size;
    // 第 1 版沒有待刪除的分段。
    if (header.version == kControlVersion) {
        if (!read_value<PendingPrune>(bytes, end, &state)) return false;
        end += sizeof(PendingPrune);
    }
    std::uint32_t checksum = 0;
    if (!read_value(bytes, end, &checksum) || bytes.size() != end + sizeof(checksum) ||
        checksum != crc32(bytes.substr(0, end)))
        return false;
    const auto active = parse_file_name(state.active_export_name);
    if ((!state.active_export_name.empty() && (active.kind != FileKind::Export || active.stage)) ||
        (state.pending_event_ordinal == 0) != (state.pending_event_count == 0) ||
        (state.pending_clear && state.pending_event_ordinal != 0) ||
        state.pending_event_count > std::numeric_limits<std::uint64_t>::max() - state.sequence_gap)
        return false;
    *control = std::move(state);
    return true;
}

struct ZipEntry {
    std::string name;
    std::string bytes;
};

/** 失敗（項目太多或超過 32 位元大小）時回傳空字串。 */
inline std::string make_zip(const std::vector<ZipEntry>& entries) {
    if (entries.size() > kMaximumZipEntries) return {};
    std::size_t size = sizeof(ZipEnd);
    for (const auto& entry : entries)
        size += sizeof(ZipLocalHeader) + sizeof(ZipCentralHeader) + 2 * entry.name.size() + entry.bytes.size();
    std::string archive;
    archive.reserve(size);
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
        append_value(&archive, ZipLocalHeader{ZipLocalHeader{}.signature, central.fields});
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

/** Doctor 匯出至少三項；其他用途（例如本機回報）可降低下限。 */
inline bool read_zip(std::string_view archive, std::map<std::string, std::string>* entries,
                     std::uint16_t minimum_entries = 3) {
    ZipEnd end;
    if (archive.size() < sizeof(end)) return false;
    const std::size_t directory_end = archive.size() - sizeof(end);
    if (!read_value(archive, directory_end, &end) || end.signature != ZipEnd{}.signature || end.disk != 0 ||
        end.central_disk != 0 || end.disk_count != end.count || end.count < minimum_entries ||
        end.count > kMaximumZipEntries || end.comment_size != 0 ||
        std::uint64_t{end.central_offset} + end.central_size != directory_end)
        return false;
    std::size_t cursor = end.central_offset;
    for (; end.count != 0; --end.count) {
        ZipCentralHeader central;
        ZipLocalHeader local;
        if (!read_value(archive, cursor, &central) || central.signature != ZipCentralHeader{}.signature ||
            !read_value(archive, central.local_offset, &local) || local.signature != ZipLocalHeader{}.signature ||
            central.fields.method != 0 || local.fields.method != 0 ||
            central.fields.compressed != central.fields.uncompressed ||
            central.fields.name_size != local.fields.name_size)
            return false;
        const std::size_t name = cursor + sizeof(central);
        const std::size_t local_name = central.local_offset + sizeof(local);
        const std::size_t data = local_name + local.fields.name_size + local.fields.extra_size;
        cursor = name + central.fields.name_size + central.fields.extra_size + central.comment_size;
        if (data > archive.size()) return false;
        const auto entry_name = archive.substr(name, central.fields.name_size);
        const auto bytes = archive.substr(data, central.fields.compressed);
        if (entry_name != archive.substr(local_name, local.fields.name_size) ||
            bytes.size() != central.fields.compressed || crc32(bytes) != central.fields.checksum ||
            !entries->emplace(entry_name, bytes).second)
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
    bool operator==(const WallRange& other) const noexcept {
        return count == other.count && oldest == other.oldest && newest == other.newest;
    }
};

/** 同一來源連續一段紀錄的頭尾；事件沒有時段，起訖固定為 0。 */
struct StreamSpan {
    std::int64_t first = 0;
    std::int64_t first_start = 0;
    std::int64_t last = 0;
    std::int64_t last_end = 0;
    /** 中間缺少的事件筆數；取樣沒有缺口的概念，固定為 0。 */
    std::uint64_t gap = 0;

    bool operator==(const StreamSpan& other) const noexcept {
        return std::tie(first, first_start, last, last_end, gap) ==
            std::tie(other.first, other.first_start, other.last, other.last_end, other.gap);
    }
};

using StreamSpans = std::map<DoctorStreamId, StreamSpan>;

inline StreamSpan span_of(const DoctorEventRecord& event) { return {event.sequence, 0, event.sequence, 0}; }
inline StreamSpan span_of(const DoctorPerformanceSample& sample) {
    return {sample.sequence, sample.monotonic_start_ns, sample.sequence, sample.monotonic_end_ns};
}

/**
 * 只看頭尾能不能把 next 接到 tail 之後。取樣的序號必須遞增，時段不得重疊；
 * 事件可以整段倒退，只有部分重疊時才要逐筆判斷。單筆事件一定接得上。
 */
inline bool joins(FileKind kind, const StreamSpan& tail, const StreamSpan& next) noexcept {
    return kind == FileKind::Record ? next.first > tail.last || next.last <= tail.last
                                    : next.first > tail.last && next.first_start >= tail.last_end;
}

inline bool joins(FileKind kind, const StreamSpans& tails, const DoctorStreamId& stream, const StreamSpan& next) {
    const auto tail = tails.find(stream);
    return tail == tails.end() || joins(kind, tail->second, next);
}

/** 把接得上的 next 接到來源的尾端，回傳新增的缺口；倒退的事件不計。 */
inline std::uint64_t join(FileKind kind, StreamSpans* tails, const DoctorStreamId& stream, const StreamSpan& next) {
    const auto [found, added] = tails->try_emplace(stream, next);
    if (added) return next.gap;
    auto& tail = found->second;
    if (next.first <= tail.last) return 0;
    const auto gap = kind == FileKind::Record ? next.gap + (next.first - tail.last - 1) : 0;
    tail.last = next.last;
    tail.last_end = next.last_end;
    tail.gap += gap;
    return gap;
}

/** FAT 的寫入時間以兩秒為單位；超過這段時間沒有寫入，之後的變動才一定會改到寫入時間。 */
inline constexpr std::uint64_t kSettleTicks = 3 * 10'000'000;

inline std::uint64_t now_ticks() noexcept {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return file_ticks(now);
}

struct SegmentInfo {
    std::uint64_t bytes = 0;
    WallRange walls{};
    StreamSpans streams{};
    /** 摘要對應的檔案寫入時間；0 代表檔案可能和摘要不同，必須重讀。 */
    std::uint64_t written_at = 0;
    /** 讀取內容時檔案已有一陣子沒有寫入，之後的變動一定會改到寫入時間。 */
    bool settled = false;
    bool indexed = false;

    template <class Record>
    void include(FileKind kind, const Record& record) {
        walls.include(record.wall_utc_ms);
        join(kind, &streams, stream_of(record), span_of(record));
    }
};

/** 索引檔依序是標頭、每個分段（後面接著它的各來源）與整份內容的 CRC。只有筆數、時間與序號。 */
struct IndexHeader {
    std::uint32_t magic = 0x58444b4cU;
    std::uint32_t version = 1;
    std::int64_t epoch = 0;
    std::uint64_t created_at = 0;
    std::uint64_t segments = 0;
};

struct IndexSegment {
    std::uint64_t kind = 0;
    std::uint64_t ordinal = 0;
    std::uint64_t bytes = 0;
    std::uint64_t written_at = 0;
    WallRange walls{};
    std::uint64_t streams = 0;
};

struct IndexStream {
    DoctorStreamId stream{};
    StreamSpan span{};
};

/** 一種紀錄檔在磁碟上的現況；分段依序號排列，最後一個是作用中的。 */
struct Journal {
    FileKind kind;
    std::uint64_t ordinal = 0;
    std::uint64_t bytes = 0;
    std::map<std::uint64_t, SegmentInfo> segments{};
    StreamSpans tails{};
};

/** line 之前的各行，去掉 CR；line 必須是 bytes 的一部分。 */
inline std::string retained_before(std::string_view bytes, std::string_view line) {
    std::string retained;
    auto rest = bytes.substr(0, line.data() - bytes.data());
    for (std::string_view kept; doctor_event_detail::next_line(&rest, &kept);) {
        if (!kept.empty() && kept.back() == '\r') kept.remove_suffix(1);
        (retained += kept) += '\n';
    }
    return retained;
}

using Samples = std::vector<DoctorPerformanceSample>;

/** 只接受完整且以 LF 結尾的效能檔；失敗時不附內容。 */
inline DoctorStoreResult<Samples> decode_performance(std::string_view bytes) {
    constexpr DoctorStoreActionResult torn{DoctorStoreFailure::TornTail};
    if (!bytes.empty() && bytes.back() != '\n') return torn;
    if (bytes.find('\r') != std::string_view::npos) return kInvalidSchema;
    auto decoded = DoctorPerformanceCodec::decode_jsonl(bytes);
    if (decoded.failure == DoctorPerformanceFailure::TornLine) return torn;
    if (decoded.failure != DoctorPerformanceFailure::None) return kInvalidSchema;
    return {std::move(decoded.samples)};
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

template <class Manifest>
auto manifest_fields(Manifest& manifest) {
    return [&](const auto& visit) {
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
    };
}

template <class Mark>
auto mark_fields(Mark& mark) {
    return [&](const auto& visit) {
        auto schema = kDoctorSchemaVersion;
        visit("schemaVersion", schema);
        visit("epoch", mark.epoch);
        visit("actionTimeMs", mark.action_time_ms);
        visit("selectedIssueTimeMs", mark.selected_issue_time_ms);
        visit("beforeMs", mark.window.before_ms);
        visit("afterMs", mark.window.after_ms);
    };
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
    bool overlaps(const WallRange& walls) const noexcept {
        return walls.count != 0 && walls.oldest <= end_ms && walls.newest >= begin_ms;
    }
};

inline ExportWindow export_window(const DoctorIssueMark& mark) {
    return {std::max<std::int64_t>(0, mark.selected_issue_time_ms - mark.window.before_ms),
            saturating_add(mark.selected_issue_time_ms, mark.window.after_ms)};
}

struct LoadedDoctorExport {
    std::string archive;
    DoctorExportManifest manifest;
    ExportWindow window;
};

/** 已通過檢查、還沒寫到磁碟的行，都屬於 journal 作用中的分段。 */
struct PendingLines {
    struct Entry {
        std::size_t bytes;
        DoctorStreamId stream;
        StreamSpan span;
        std::int64_t wall_ms;
    };
    Journal* journal = nullptr;
    std::string text{};
    std::vector<Entry> entries{};
    WallRange walls{};

    template <class Record>
    void add(Journal* target, const Record& record, const std::string& line) {
        journal = target;
        text += line;
        entries.push_back({line.size(), stream_of(record), span_of(record), record.wall_utc_ms});
        walls.include(record.wall_utc_ms);
    }
    bool contains(const DoctorStreamId& stream) const {
        return std::any_of(entries.begin(), entries.end(), [&](const auto& entry) { return entry.stream == stream; });
    }
};

/** 掃描時順便取出視窗內的紀錄；預設的視窗是空的，什麼都不取。 */
template <class Record>
struct Harvest {
    ExportWindow window{0, -1};
    std::string* lines = nullptr;
    std::vector<Record>* records = nullptr;
    WallRange walls{};

    /** line 是這筆紀錄編碼後的內容。 */
    void take(std::string_view line, const Record& record) {
        if (!window.contains(record.wall_utc_ms)) return;
        walls.include(record.wall_utc_ms);
        if (records) records->push_back(record);
        if (lines) (*lines += line) += '\n';
    }
};

inline constexpr ExportWindow kEverything{0, std::numeric_limits<std::int64_t>::max()};

class DoctorStore {
public:
    DoctorStore(const DoctorStore&) = delete;
    DoctorStore& operator=(const DoctorStore&) = delete;

    static std::unique_ptr<DoctorStore> open(
        const Path& root, const DoctorBuildMetadata& build, const DoctorClock& clock,
        DoctorStoreLimits limits = DoctorStoreLimits::defaults(), DoctorIoFaults* io_faults = nullptr) {
        return std::unique_ptr<DoctorStore>(new DoctorStore(root, build, clock, limits, io_faults));
    }

    /**
     * 合併期間附加的寫入：每一筆仍各自檢查與注入錯誤，內容最慢在 finish 時一次寫出。
     * 期間只能附加，不能讀取或匯出。
     */
    class Batch {
    public:
        explicit Batch(DoctorStore& store) : store_(store) { store_.batching_ = true; }
        Batch(const Batch&) = delete;
        // 記憶體不足而中途離開時沒有 finish；留著沒寫出的行會混進之後的世代。
        ~Batch() {
            store_.batching_ = false;
            store_.pending_ = {};
        }
        DoctorStoreActionResult finish() { return store_.flush(); }

    private:
        DoctorStore& store_;
    };

    bool collecting() const noexcept { return control_.enabled && !control_.pending_clear && current_failure(); }

    DoctorStoreState status() const {
        const auto failure = current_failure();
        DoctorStoreState result{control_.enabled, collecting(),
                                control_.pending_clear, control_.epoch, failure.failure, failure.platform_result_code,
                                raw_bytes(), temp_bytes_, sequence_gap(), ignored_lines_};
        if (control_.pending_clear || failure.failure == DoctorStoreFailure::EpochCommitFailed) return result;
        WallRange walls;
        for (const auto* journal : {&events_, &performance_})
            for (const auto& [ordinal, segment] : journal->segments) walls.include(segment.walls);
        result.has_retained_range = walls.count != 0;
        result.oldest_retained_ms = walls.oldest_or_zero();
        result.newest_retained_ms = walls.newest;
        return result;
    }

    DoctorStoreActionResult enable() { return set_enabled(true); }
    DoctorStoreActionResult disable() { return set_enabled(false); }

    DoctorStoreActionResult append(const DoctorEventRecord& event) {
        const auto ready = append_guard(event.epoch);
        if (!ready) return ready;
        auto [line, failure] = DoctorEventCodec::encode_line(build_, event);
        if (failure >= DoctorEventFailure::RestrictedInputEvent && failure <= DoctorEventFailure::RestrictedSequenceGap)
            return reject({DoctorStoreFailure::PrivacyRejected});
        if (failure != DoctorEventFailure::None) return reject(kInvalidSchema);
        line += '\n';
        if (line.size() > limits_.max_record_bytes) return reject({DoctorStoreFailure::RecordTooLarge});
        return store_line(events_, event, line);
    }

    DoctorStoreActionResult append(const DoctorPerformanceSample& sample) {
        auto ready = append_guard(sample.epoch);
        if (ready) ready = performance_failure_;
        if (!ready) return ready;
        auto [line, failure] = DoctorPerformanceCodec::encode_line(sample);
        if (failure != DoctorPerformanceFailure::None) return reject(kInvalidSchema);
        line += '\n';
        if (line.size() > std::min(limits_.max_record_bytes, limits_.max_raw_bytes))
            return reject({DoctorStoreFailure::RecordTooLarge});
        // 同一來源的上一筆還沒寫出時，尾端尚未更新。
        const auto written = pending_.contains(stream_of(sample)) ? flush() : DoctorStoreActionResult{};
        if (!written) return written;
        if (!joins(FileKind::Performance, performance_.tails, stream_of(sample), span_of(sample)))
            return reject(kInvalidSchema);
        return store_line(performance_, sample, line);
    }

    DoctorStoreResult<std::vector<DoctorEventRecord>> read_records() const { return read_records(control_.epoch); }

    // 讀取也會淘汰過期分段並修復檔尾；對外仍是 const，與狀態查詢一致。
    DoctorStoreResult<std::vector<DoctorEventRecord>> read_records(std::int64_t epoch) const {
        auto& self = const_cast<DoctorStore&>(*this);
        const auto ready = self.read_guard(epoch);
        if (!ready) return ready;
        std::vector<DoctorEventRecord> records;
        Harvest<DoctorEventRecord> harvest{kEverything, nullptr, &records};
        const auto scanned = self.scan_events(Reuse::Settled, &harvest);
        if (!scanned) return scanned;
        return {std::move(records)};
    }

    DoctorStoreResult<Samples> read_performance_samples() const {
        return read_performance_samples(control_.epoch);
    }

    DoctorStoreResult<Samples> read_performance_samples(std::int64_t epoch) const {
        auto& self = const_cast<DoctorStore&>(*this);
        const auto ready = self.read_guard(epoch);
        if (!ready) return ready;
        Samples samples;
        Harvest<DoctorPerformanceSample> harvest{kEverything, nullptr, &samples};
        const auto scanned = self.scan_performance(Reuse::Settled, &harvest);
        if (!scanned) return scanned;
        return {std::move(samples)};
    }

    /** 各來源最後一筆取樣；檢查與失敗結果和 read_performance_samples 相同，但不交出內容。 */
    DoctorStoreResult<StreamSpans> read_performance_tails(std::int64_t epoch) {
        auto ready = read_guard(epoch);
        if (ready) ready = scan_performance(Reuse::Unchanged);
        if (!ready) return ready;
        return {performance_.tails};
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
        if (!intent) {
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
        if (!committed) {
            control_.platform_result_code = committed.platform_result_code;
            const auto recorded = persist_control(control_);
            set_runtime_failure({DoctorStoreFailure::EpochCommitFailed,
                                 (recorded ? committed : recorded).platform_result_code});
            return {DoctorStoreFailure::EpochCommitFailed, committed.platform_result_code};
        }
        set_runtime_failure({});
        temp_bytes_ = 0;
        loaded_export_ = {};

        if (!old_export.empty()) {
            const auto removed = delete_with_fault(old_export);
            if (!removed) return clear_incomplete(removed);
        }
        if (!delete_all_owned_files())
            return clear_incomplete({DoctorStoreFailure::ClearIncomplete, runtime_failure_.platform_result_code});
        auto completed = inject(DoctorIoOperation::PersistControl);
        if (completed) completed = finish_clear();
        if (completed) return completed;
        return clear_incomplete({DoctorStoreFailure::ClearIncomplete, completed.platform_result_code});
    }

    DoctorStoreResult<DoctorIssueMark> mark_issue(
        std::int64_t selected_issue_time_ms, DoctorExportWindow window = DoctorExportWindow{300000, 30000}) {
        const auto guard = operation_guard();
        if (!guard) return guard;
        const DoctorIssueMark mark{control_.epoch, clock_.wall_utc_ms(), selected_issue_time_ms, window};
        if (!valid_mark(mark)) return kInvalidSchema;
        return {mark};
    }

    DoctorStoreResult<DoctorExportSnapshot> prepare_export(const DoctorIssueMark& mark) {
        const auto guard = operation_guard();
        if (!guard) return guard;
        if (!valid_mark(mark)) return kInvalidSchema;
        if (mark.epoch != control_.epoch) return kEpochMismatch;
        if (!control_.active_export_name.empty()) {
            if (!active_export_expired()) return DoctorStoreActionResult{DoctorStoreFailure::ExportExists};
            const auto expired = discard_export();
            if (!expired) return expired;
        }
        const auto cleanup = enforce_retention();
        if (!cleanup) return cleanup;
        const auto window = export_window(mark);
        std::string events;
        std::string performance;
        // 先配置好，大範圍的內容才不會邊讀邊搬。
        for (const auto& [journal, lines] : {std::pair{&events_, &events}, {&performance_, &performance}}) {
            std::uint64_t bytes = 0;
            for (const auto& [ordinal, segment] : journal->segments)
                if (window.overlaps(segment.walls)) bytes += segment.bytes;
            lines->reserve(bytes);
        }
        Harvest<DoctorEventRecord> event_harvest{window, &events};
        Harvest<DoctorPerformanceSample> sample_harvest{window, &performance};
        auto scanned = scan_events(Reuse::Settled, &event_harvest);
        if (scanned) scanned = read_guard(control_.epoch);
        if (scanned) scanned = scan_performance(Reuse::Settled, &sample_harvest);
        if (!scanned) return scanned;

        const auto now = clock_.wall_utc_ms();
        if (mark.window.after_ms > std::numeric_limits<std::int64_t>::max() - mark.selected_issue_time_ms || now < 0 ||
            limits_.export_ttl_ms < 0)
            return kInvalidSchema;
        const auto& walls = event_harvest.walls;
        const DoctorExportManifest manifest{build_, control_.epoch, now, saturating_add(now, limits_.export_ttl_ms),
                                            walls.count, walls.oldest_or_zero(), walls.newest, ignored_lines_,
                                            sequence_gap()};
        std::vector<ZipEntry> entries{
            {kManifestEntry, doctor_event_detail::write_object(manifest_fields(manifest))},
            {kMarkEntry, doctor_event_detail::write_object(mark_fields(mark))},
            {kEventsEntry, std::move(events)},
        };
        if (!performance.empty()) entries.push_back({kPerformanceEntry, std::move(performance)});
        auto archive = make_zip(entries);
        if (archive.empty()) return DoctorStoreActionResult{DoctorStoreFailure::IoError, E_OUTOFMEMORY};
        if (archive.size() > limits_.max_export_bytes) return DoctorStoreActionResult{DoctorStoreFailure::ExportLimit};
        if (raw_bytes() + archive.size() > limits_.max_raw_and_temp_bytes)
            return DoctorStoreActionResult{DoctorStoreFailure::TotalLimit};
        auto created = inject(DoctorIoOperation::CreateExport);
        if (!created) return created;
        const auto path = next_export_path();
        if (path.empty()) return DoctorStoreActionResult{DoctorStoreFailure::IoError, E_UNEXPECTED};
        const Path stage = path.native() + L".tmp";
        created = write_file_exact(stage, archive, false);
        if (created) created = commit_stage(stage, path, 0);
        if (!created) return created;
        created = update_control([&](auto& next) {
            next.active_export_name = path.filename().string();
            next.export_created_ms = now;
        });
        if (!created) {
            DeleteFileW(path.c_str());
            return created;
        }
        temp_bytes_ = archive.size();
        loaded_export_ = {std::move(archive), manifest, window};
        return {DoctorExportSnapshot{control_.epoch, path}};
    }

    DoctorStoreResult<DoctorExportPreview> preview_export(const DoctorExportSnapshot& snapshot) {
        const auto loaded = load_export_snapshot(snapshot);
        if (!loaded) return loaded;
        const auto& manifest = loaded_export_.manifest;
        const auto& window = loaded_export_.window;
        // 載入時已確認紀錄都落在視窗內；沒有紀錄時整個視窗都算在前段缺少。
        const bool empty = manifest.record_count == 0;
        return {DoctorExportPreview{snapshot.epoch, manifest.record_count, manifest.sequence_gap,
                                    (empty ? window.end_ms : manifest.oldest_retained_ms) - window.begin_ms,
                                    empty ? 0 : window.end_ms - manifest.newest_retained_ms}};
    }

    DoctorStoreActionResult save_export(
        const DoctorExportSnapshot& snapshot, const Path& destination) {
        const auto loaded = load_export_snapshot(snapshot);
        if (!loaded) return set_runtime_failure(loaded);
        std::error_code identity_error;
        if (std::filesystem::equivalent(snapshot.archive, destination, identity_error) ||
            !destination.has_parent_path())
            return kInvalidArgument;
        const auto fault = inject(DoctorIoOperation::SaveExport);
        if (!fault) return set_runtime_failure(fault);
        if (!win32::plain_directory(destination.parent_path()))
            return set_runtime_failure(kInvalidArgument);
        const auto written = replace_file_atomic(
            destination, loaded_export_.archive, destination.native() + L".doctor-" + unique_name() + L".tmp");
        if (!written) return set_runtime_failure(written);
        return finish_export();
    }

    DoctorStoreActionResult cancel_export(const DoctorExportSnapshot& snapshot) {
        const auto valid = validate_snapshot(snapshot);
        if (valid) return finish_export();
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

    /**
     * 哪些分段可以沿用記憶體中的摘要：寫入時間沒變就可以，或還要求內容是寫入平息後才讀的。
     * 讀取與匯出要能發現檔案剛寫完就被改動，同一個時間刻度內的改動不會反映在寫入時間上。
     */
    enum class Reuse { Nothing, Unchanged, Settled };

    DoctorStore(Path root, DoctorBuildMetadata build, const DoctorClock& clock,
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
                if (loaded && !decode_control(bytes, &control_)) loaded = kInvalidArgument;
                if (!loaded.ok()) loaded.failure = DoctorStoreFailure::InvalidSchema;
            }
            if (!loaded.ok()) {
                set_runtime_failure(loaded);
                control_load_invalid_ = true;
                return;
            }
        }
        if (!control_.pending_clear) note_runtime_failure({control_.failure, control_.platform_result_code});
        // 沒有載入的索引一律要換掉。
        index_stale_ = present(index_path());
        pending_bootstrap_incomplete_ = !resolve_pending_event_prune(RuntimeFailureOwner::Bootstrap).ok();
        if (pending_bootstrap_incomplete_) return;
        cleanup_orphan_exports();
        // 上次有失敗、清除沒做完，或剛補完淘汰（已掃描過）時照舊完整讀取。
        if (!control_.pending_clear && current_failure() && events_.segments.empty()) load_index();
        rebuild_metadata(Reuse::Settled);
        if (control_.pending_clear) complete_pending_clear();
        else update_index();
    }

    DoctorStoreActionResult set_enabled(bool enabled) {
        const auto guard = operation_guard();
        if (!guard) return guard;
        const bool starting = enabled && !control_.enabled;
        // 先前有任何失敗時，重新開啟收集要完整重讀一次。
        const auto reuse = status().failure == DoctorStoreFailure::None ? Reuse::Unchanged : Reuse::Nothing;
        if (starting || !enabled) {
            if (!ensure_tree(root_))
                return set_runtime_failure(win32_failure(GetLastError()));
            const auto written = update_control([&](auto& next) {
                next.enabled = enabled;
                next.failure = DoctorStoreFailure::None;
                next.platform_result_code = 0;
            });
            if (!written) return set_runtime_failure(written);
        }
        clear_runtime_failure();
        if (starting) rebuild_metadata(reuse);
        return {};
    }

    DoctorStoreActionResult current_failure() const noexcept {
        if (control_.failure == DoctorStoreFailure::EpochCommitFailed)
            return {control_.failure, control_.platform_result_code};
        return !runtime_failure_ ? runtime_failure_
            : !control_staging_failure_ ? control_staging_failure_ : performance_failure_;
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
        if (runtime_failure_ && !failure) set_runtime_failure(failure, owner);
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

    Path control_path() const { return root_ / L"doctor-control-v1.bin"; }

    DoctorStoreActionResult persist_control(const ControlState& control) const {
        return replace_file_atomic(control_path(), encode_control(control));
    }

    /** 先寫入磁碟再採用；失敗時記憶體中的狀態不變。 */
    DoctorStoreActionResult adopt_control(ControlState next) {
        const auto written = persist_control(next);
        if (!written) return written;
        control_ = std::move(next);
        control_staging_failure_ = {};
        return {};
    }

    template <class Edit>
    DoctorStoreActionResult update_control(
        const Edit& edit, DoctorIoOperation operation = DoctorIoOperation::PersistControl) {
        const auto fault = inject(operation);
        if (!fault) return fault;
        auto next = control_;
        edit(next);
        return adopt_control(std::move(next));
    }

    std::uint64_t raw_bytes() const noexcept { return events_.bytes + performance_.bytes; }
    std::uint64_t sequence_gap() const noexcept { return control_.sequence_gap + observed_gap_; }

    Path folder(bool exports) const { return root_ / (exports ? L"temp" : L"records"); }
    Path segment_path(FileKind kind, std::uint64_t ordinal) const {
        return folder(false) / segment_name(kind, ordinal);
    }

    /** 資料夾裡由本程式建立的檔案；資料夾本身不安全時視為沒有。列舉中斷時仍附上已找到的檔案。 */
    DoctorStoreResult<std::vector<OwnedFile>> owned_files(bool exports) const {
        DoctorStoreResult<std::vector<OwnedFile>> files;
        const auto directory = folder(exports);
        if (!win32::plain_directory(directory)) return files;
        std::error_code error;
        for (std::filesystem::directory_iterator current(directory, error), end; !error && current != end;
             current.increment(error)) {
            auto file = parse_file_name(current->path());
            // 匯出檔只在 temp，紀錄檔只在 records；放錯位置的不是我們的。
            if (file.kind != FileKind::Foreign && (file.kind == FileKind::Export) == exports)
                files.value.push_back(std::move(file));
        }
        if (error) {
            files.failure = DoctorStoreFailure::IoError;
            files.platform_result_code = error.category() == std::system_category()
                ? HRESULT_FROM_WIN32(static_cast<DWORD>(error.value())) : std::int32_t{E_FAIL};
        }
        return files;
    }

    void cleanup_staging() {
        control_staging_failure_ = delete_owned_file(control_path().native() + L".tmp");
        for (const bool exports : {false, true})
            for (const auto& file : owned_files(exports).value)
                if (file.stage && !is_link(file.path) && file.path != index_path())
                    note_runtime_failure(delete_owned_file(file.path));
    }

    DoctorStoreActionResult cleanup_orphan_exports(RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        const auto files = owned_files(true);
        DoctorStoreActionResult outcome;
        for (const auto& file : files.value) {
            if (file.stage || is_link(file.path) || file.path.filename() == Path(control_.active_export_name)) continue;
            const auto removed = delete_owned_file(file.path);
            if (outcome) outcome = removed;
        }
        return note_runtime_failure(outcome ? files.action() : outcome, owner);
    }

    DoctorStoreActionResult rebuild_metadata(Reuse reuse, RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        DoctorStoreActionResult outcome;
        const auto remember = [&](const DoctorStoreActionResult& failure) {
            if (outcome) outcome = failure;
            note_runtime_failure(failure, owner);
        };
        remember(scan_events(reuse));
        remember(scan_performance(reuse));
        remember(enforce_retention());
        remember(enforce_raw_byte_cap());
        std::uint64_t size = 0;
        // 沒有匯出時不碰檔案系統，免得改掉呼叫端接著要回報的 GetLastError。
        if (!control_.active_export_name.empty()) open_regular(active_export_path(), &size);
        temp_bytes_ = size <= limits_.max_export_bytes ? size : 0;
        return outcome;
    }

    /** 一種紀錄檔的序號，由小到大；records 不見時忘掉所有分段，但不重用序號。 */
    DoctorStoreResult<std::set<std::uint64_t>> list_segments(Journal& journal) {
        if (!win32::plain_directory(folder(false))) {
            journal = {journal.kind, journal.ordinal};
            return win32_failure(ERROR_PATH_NOT_FOUND);
        }
        const auto files = owned_files(false);
        DoctorStoreResult<std::set<std::uint64_t>> ordinals = files.action();
        for (const auto& file : files.value)
            if (file.kind == journal.kind && !file.stage) ordinals.value.insert(file.ordinal);
        // 列舉失敗時保留上次掃描的結果；還沒掃描過的只有索引裡的摘要，沒有核對過不能留下。
        if (!ordinals.ok() && journal.ordinal == 0) journal.segments.clear();
        return ordinals;
    }

    DoctorStoreActionResult rescan(FileKind kind) {
        return kind == FileKind::Record ? scan_events(Reuse::Unchanged) : scan_performance(Reuse::Unchanged);
    }

    /** 檔案沒有變動、也不必取出內容的分段，直接把摘要接到 fresh；回傳新增的缺口，要重讀時沒有值。 */
    std::optional<std::uint64_t> reuse_segment(
        const Journal& known, std::uint64_t ordinal, Reuse reuse, const ExportWindow& wanted, Journal* fresh) const {
        const auto found = known.segments.find(ordinal);
        if (found == known.segments.end()) return {};
        const auto& segment = found->second;
        if (reuse == Reuse::Nothing || segment.written_at == 0 || (reuse == Reuse::Settled && !segment.settled) ||
            wanted.overlaps(segment.walls) || segment.bytes > limits_.max_raw_bytes ||
            !(file_stamp(segment_path(known.kind, ordinal)) == FileStamp{segment.bytes, segment.written_at}))
            return {};
        for (const auto& [stream, span] : segment.streams)
            if (!joins(known.kind, fresh->tails, stream, span)) return {};
        std::uint64_t gap = 0;
        for (const auto& [stream, span] : segment.streams) gap += join(known.kind, &fresh->tails, stream, span);
        fresh->segments[ordinal] = segment;
        fresh->bytes += segment.bytes;
        return gap;
    }

    /** 記下讀取前的寫入時間。 */
    static void remember_stamp(SegmentInfo* segment, const FileStamp& before) noexcept {
        segment->written_at = before.bytes == segment->bytes ? before.written_at : 0;
        segment->settled = segment->written_at != 0 && before.written_at + kSettleTicks <= now_ticks();
    }

    Path index_path() const { return folder(false) / kIndexName; }

    /** 用索引裡的摘要當作上次的掃描結果；檔案有沒有變動仍由接下來的掃描逐一核對。 */
    void load_index() {
        std::string bytes;
        IndexHeader header;
        std::uint32_t checksum = 0;
        if (!win32::plain_file(index_path()) || !read_file_bounded(index_path(), kMaximumIndexBytes, &bytes) ||
            bytes.size() < sizeof(header) + sizeof(checksum))
            return;
        const auto content = std::string_view(bytes).substr(0, bytes.size() - sizeof(checksum));
        if (!read_value(bytes, content.size(), &checksum) || checksum != crc32(content) ||
            !read_value(content, 0, &header) || header.magic != IndexHeader{}.magic ||
            header.version != IndexHeader{}.version || header.epoch != control_.epoch)
            return;
        index_stale_ = false;
        std::size_t offset = sizeof(header);
        const auto next = [&](auto* value) {
            return read_value(content, std::exchange(offset, offset + sizeof(*value)), value);
        };
        for (IndexSegment entry; header.segments != 0 && next(&entry); --header.segments) {
            SegmentInfo segment{entry.bytes, entry.walls, {}, entry.written_at, true, true};
            for (IndexStream stream; entry.streams != 0 && next(&stream); --entry.streams)
                segment.streams.emplace(stream.stream, stream.span);
            const bool settled = entry.written_at != 0 && entry.written_at + kSettleTicks <= header.created_at;
            if (entry.streams != 0 || !settled || entry.bytes > limits_.max_raw_bytes) {
                index_stale_ = true;
                continue;
            }
            auto& journal = entry.kind == static_cast<std::uint64_t>(FileKind::Record) ? events_ : performance_;
            journal.segments[entry.ordinal] = std::move(segment);
        }
    }

    /**
     * 把新封存的分段記進索引，下次開啟就不必重讀。索引只是可以重建的衍生資料，任何一步失敗都略過，
     * 不影響收集，也不改變狀態；內容和記憶體不符的分段留給下一次掃描處理。
     * 索引裡有已經過期的分段時一定要換掉，它的時間與序號才不會比紀錄留得更久。
     */
    void update_index() {
        index_due_ = 0;
        std::uint64_t fresh = 0;
        for (const auto* journal : {&events_, &performance_})
            for (const auto& [ordinal, segment] : journal->segments)
                if (ordinal != journal->ordinal && !segment.indexed) fresh += segment.bytes;
        if (!index_stale_ && (fresh == 0 || fresh < limits_.min_index_bytes)) return;
        IndexHeader header{IndexHeader{}.magic, IndexHeader{}.version, control_.epoch, now_ticks()};
        std::string entries;
        std::vector<SegmentInfo*> recorded;
        for (auto* journal : {&events_, &performance_})
            for (auto& [ordinal, segment] : journal->segments) {
                if (ordinal == journal->ordinal || !settle_segment(journal->kind, ordinal, &segment)) continue;
                append_value(&entries, IndexSegment{static_cast<std::uint64_t>(journal->kind), ordinal, segment.bytes,
                                                    segment.written_at, segment.walls, segment.streams.size()});
                for (const auto& [stream, span] : segment.streams) append_value(&entries, IndexStream{stream, span});
                recorded.push_back(&segment);
            }
        header.segments = recorded.size();
        std::string bytes;
        append_value(&bytes, header);
        bytes += entries;
        append_value(&bytes, crc32(bytes));
        if (recorded.empty() || bytes.size() > kMaximumIndexBytes ||
            !write_file_exact(index_path(), bytes, true)) {
            index_stale_ = index_stale_ && !delete_owned_file(index_path());
            return;
        }
        index_stale_ = false;
        for (auto* segment : recorded) segment->indexed = true;
    }

    /** 能不能記進索引：內容核對過、寫入已平息，而且確實到了磁碟；否則斷電後大小與時間相同，內容卻可能不同。 */
    bool settle_segment(FileKind kind, std::uint64_t ordinal, SegmentInfo* segment) const {
        if (segment->indexed) return true;
        const auto path = segment_path(kind, ordinal);
        const FileStamp stamp{segment->bytes, segment->written_at};
        if (stamp.written_at == 0 || !(file_stamp(path) == stamp)) return false;
        if (!segment->settled) {
            std::string bytes;
            if (!read_file_bounded(path, limits_.max_raw_bytes, &bytes)) return false;
            const auto content = summarize(kind, bytes);
            if (!content || !(content->walls == segment->walls) || !(content->streams == segment->streams))
                return false;
            remember_stamp(segment, stamp);
            if (!segment->settled) return false;
        }
        const auto file = win32::open_file(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
        return file && FlushFileBuffers(file.get());
    }

    /** 每一行都是本程式寫出的原樣、屬於目前世代時的摘要。 */
    std::optional<SegmentInfo> summarize(FileKind kind, std::string_view bytes) const {
        if (!bytes.empty() && bytes.back() != '\n') return {};
        SegmentInfo content{bytes.size()};
        doctor_event_detail::CanonicalEvents events;
        const auto accept = [&](const auto& record) {
            if (record.epoch != control_.epoch || !joins(kind, content.streams, stream_of(record), span_of(record)))
                return false;
            content.include(kind, record);
            return true;
        };
        for (std::string_view line; doctor_event_detail::next_line(&bytes, &line);) {
            DoctorPerformanceSample sample;
            bool canonical = false;
            const bool accepted = kind == FileKind::Record ? events.read(line) && accept(events.envelope().event)
                : doctor_performance_detail::decode_line(line, &sample, &canonical) ==
                    DoctorPerformanceFailure::None && canonical && accept(sample);
            if (!accepted) return {};
        }
        return content;
    }

    /** 換上新的掃描結果。索引記過的分段不在了或變了，索引就要換掉，它的時間與序號才不會比紀錄留得更久。 */
    void adopt(Journal& journal, Journal&& fresh) {
        for (const auto& [ordinal, before] : journal.segments) {
            if (!before.indexed) continue;
            const auto found = fresh.segments.find(ordinal);
            const bool same = found != fresh.segments.end() && found->second.bytes == before.bytes &&
                found->second.written_at == before.written_at && found->second.walls == before.walls &&
                found->second.streams == before.streams;
            if (same) found->second.indexed = true;
            else index_stale_ = true;
        }
        journal = std::move(fresh);
    }

    DoctorStoreActionResult scan_events(Reuse reuse, Harvest<DoctorEventRecord>* harvest = nullptr) {
        Harvest<DoctorEventRecord> nothing;
        if (!harvest) harvest = &nothing;
        const auto ordinals = list_segments(events_);
        if (!ordinals.ok()) return ordinals.action();
        Journal fresh{FileKind::Record};
        std::uint64_t ignored = 0;
        std::uint64_t observed_gap = 0;
        DoctorStoreActionResult failure;
        const auto remember = [&](const DoctorStoreActionResult& next) {
            if (failure) failure = next;
        };
        doctor_event_detail::CanonicalEvents canonical;
        for (const auto ordinal : ordinals.value) {
            const auto path = segment_path(FileKind::Record, ordinal);
            fresh.ordinal = ordinal;
            if (const auto gap = reuse_segment(events_, ordinal, reuse, harvest->window, &fresh)) {
                observed_gap += *gap;
                continue;
            }
            const auto stamp = file_stamp(path);
            std::string bytes;
            DoctorStoreActionResult read{DoctorStoreFailure::PermissionDenied};
            if (win32::plain_file(path)) read = read_file_bounded(path, limits_.max_raw_bytes, &bytes);
            if (!read) {
                remember(read);
                ++ignored;
                continue;
            }
            SegmentInfo segment{bytes.size()};
            remember_stamp(&segment, stamp);
            std::string valid_bytes;
            bool damaged = false;
            std::string_view rest = bytes;
            for (std::string_view line; doctor_event_detail::next_line(&rest, &line);) {
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                DoctorEventDecodeResult decoded;
                const auto* envelope = &canonical.envelope();
                if (!canonical.read(line)) {
                    decoded = DoctorEventCodec::decode_jsonl(line);
                    envelope = decoded.events.empty() ? nullptr : &decoded.events.front();
                }
                if (!envelope || envelope->event.epoch != control_.epoch) {
                    // 第一次遇到損壞的行才開始另外收集可以留下的內容。
                    if (!std::exchange(damaged, true)) valid_bytes = retained_before(bytes, line);
                    ++ignored;
                    ++observed_gap;
                    remember({decoded.failure == DoctorEventFailure::TornLine ? DoctorStoreFailure::TornTail
                                                                              : DoctorStoreFailure::InvalidSchema});
                    continue;
                }
                const auto& event = envelope->event;
                observed_gap += join(FileKind::Record, &fresh.tails, stream_of(event), span_of(event));
                segment.include(FileKind::Record, event);
                if (decoded.events.empty()) harvest->take(line, event);
                else harvest->take(DoctorEventCodec::encode_line(envelope->build, event).line, event);
                if (damaged) (valid_bytes += line) += '\n';
            }
            if (damaged) {
                const auto repaired = write_retained(path, valid_bytes);
                remember(repaired);
                if (repaired) segment.bytes = valid_bytes.size();
                segment.written_at = 0;
            }
            // 最後一行缺了換行時，下一次附加會和它黏在一起，不能沿用摘要。
            if (!bytes.empty() && bytes.back() != '\n') segment.written_at = 0;
            fresh.bytes += segment.bytes;
            if (!damaged || !valid_bytes.empty()) fresh.segments[ordinal] = std::move(segment);
        }
        adopt(events_, std::move(fresh));
        // A clean rescan must not erase evidence of a tail already repaired.
        observed_gap_ = std::max(observed_gap_, observed_gap);
        ignored_lines_ = std::max(ignored_lines_, ignored);
        if (!failure) set_runtime_failure(failure);
        return {};
    }

    DoctorStoreActionResult scan_performance(Reuse reuse, Harvest<DoctorPerformanceSample>* harvest = nullptr) {
        Harvest<DoctorPerformanceSample> nothing;
        if (!harvest) harvest = &nothing;
        const auto ordinals = list_segments(performance_);
        performance_failure_ = ordinals.action();
        if (!performance_failure_) return performance_failure_;
        Journal fresh{FileKind::Performance};
        for (const auto ordinal : ordinals.value) {
            fresh.ordinal = ordinal;
            if (reuse_segment(performance_, ordinal, reuse, harvest->window, &fresh)) continue;
            const auto scanned = scan_performance_segment(&fresh, harvest);
            if (performance_failure_) performance_failure_ = scanned;
        }
        adopt(performance_, std::move(fresh));
        return performance_failure_;
    }

    /** 讀取 journal 目前的分段；損壞的效能檔保留原樣，不像事件那樣就地修復。失敗時取出的內容不完整。 */
    DoctorStoreActionResult scan_performance_segment(Journal* journal, Harvest<DoctorPerformanceSample>* harvest) {
        auto& segment = journal->segments[journal->ordinal];
        const auto path = segment_path(FileKind::Performance, journal->ordinal);
        const auto stamp = file_stamp(path);
        if (!win32::plain_file(path)) return kAccessDenied;
        if (!open_regular(path, &segment.bytes)) return win32_failure(GetLastError());
        journal->bytes += segment.bytes;
        if (segment.bytes > limits_.max_raw_bytes) return {DoctorStoreFailure::TotalLimit};
        std::string bytes;
        const auto read = read_file_bounded(path, limits_.max_raw_bytes, &bytes);
        if (!read) return read;
        SegmentInfo content{bytes.size()};
        remember_stamp(&content, stamp);
        bool clean = bytes.find('\r') == std::string::npos;
        std::string_view rest = bytes;
        for (std::string_view line; clean && doctor_event_detail::next_line(&rest, &line);) {
            DoctorPerformanceSample sample;
            bool canonical = false;
            clean = doctor_performance_detail::decode_line(line, &sample, &canonical) ==
                    DoctorPerformanceFailure::None &&
                sample.epoch == control_.epoch &&
                joins(FileKind::Performance, content.streams, stream_of(sample), span_of(sample));
            if (!clean) break;
            content.include(FileKind::Performance, sample);
            if (canonical) harvest->take(line, sample);
            else harvest->take(DoctorPerformanceCodec::encode_line(sample).line, sample);
        }
        for (const auto& [stream, span] : content.streams)
            clean = clean && joins(FileKind::Performance, journal->tails, stream, span);
        if (clean && (bytes.empty() || bytes.back() == '\n') && segment.bytes == bytes.size()) {
            for (const auto& [stream, span] : content.streams)
                join(FileKind::Performance, &journal->tails, stream, span);
            segment = std::move(content);
            return {};
        }
        // 有問題的檔案重新逐筆判斷，決定失敗的原因與失敗之前的時間範圍。
        const auto decoded = decode_performance(bytes);
        for (const auto& sample : decoded.value) {
            if (sample.epoch != control_.epoch ||
                !joins(FileKind::Performance, journal->tails, stream_of(sample), span_of(sample)))
                return kInvalidSchema;
            join(FileKind::Performance, &journal->tails, stream_of(sample), span_of(sample));
            segment.include(FileKind::Performance, sample);
        }
        return decoded.action();
    }

    DoctorStoreActionResult enforce_retention() {
        if (events_.segments.empty() && performance_.segments.empty()) return {};
        if (!performance_failure_) return performance_failure_;
        const auto cutoff = std::max<std::int64_t>(0, clock_.wall_utc_ms() - limits_.max_age_ms);
        const auto expiring = [cutoff](const auto& entry) {
            return entry.second.walls.count != 0 && entry.second.walls.oldest < cutoff;
        };
        bool current = pending_.walls.oldest >= cutoff;
        for (const auto* journal : {&events_, &performance_})
            current = current && std::none_of(journal->segments.begin(), journal->segments.end(), expiring);
        if (current) return {};
        const auto written = flush();
        if (!written) return written;
        const auto outcome = remove_expired(cutoff);
        // 清理中途失敗時，已經刪掉的分段也不能留在索引裡。
        if (index_stale_) update_index();
        return outcome;
    }

    DoctorStoreActionResult remove_expired(std::int64_t cutoff) {
        for (auto* journal : {&events_, &performance_}) {
            // 先整段淘汰，再重寫跨過期限的分段。
            for (const bool expired : {true, false}) {
                DoctorStoreActionResult outcome;
                bool changed = false;
                std::vector<PendingPrune> events;
                // 重新掃描會換掉 segments，先複製一份再走訪。
                for (const auto& [ordinal, segment] : std::map(journal->segments)) {
                    // 整段淘汰後才掃描到的過期分段留到下次，這一輪只重寫跨過期限的。
                    if (segment.walls.count == 0 || segment.walls.oldest >= cutoff ||
                        (segment.walls.newest < cutoff) != expired)
                        continue;
                    if (expired && journal == &events_) {
                        events.push_back({ordinal, segment.walls.count});
                        continue;
                    }
                    outcome = expired ? remove_segment(*journal, ordinal, segment)
                                      : rewrite_segment(journal->kind, ordinal, cutoff + rewrite_slack_ms());
                    if (!outcome) break;
                    changed = true;
                }
                if (!events.empty()) outcome = prune_events(events);
                // 事件分段重寫失敗時直接回報，不重新掃描。
                if (changed && (outcome || journal == &performance_)) {
                    const auto refreshed = rescan(journal->kind);
                    if (outcome) outcome = refreshed;
                }
                if (!outcome) return outcome;
            }
        }
        return {};
    }

    /**
     * 期限跨過作用中的分段時，每過一瞬間就又有紀錄過期。重寫時連同接下來一分鐘內會過期的一起移除，
     * 重寫的頻率才不會隨附加次數增加；過期的紀錄仍然不會多留。期限以七天換算，測試用的短期限不受影響。
     */
    std::int64_t rewrite_slack_ms() const noexcept { return limits_.max_age_ms / (7 * 24 * 60); }

    static DoctorStoreActionResult write_retained(const Path& path, const std::string& retained) {
        return retained.empty() ? delete_owned_file(path) : replace_file_atomic(path, retained);
    }

    /** 只留下 cutoff 之後的紀錄；移除的事件計入缺口。 */
    DoctorStoreActionResult rewrite_segment(FileKind kind, std::uint64_t ordinal, std::int64_t cutoff) {
        const auto path = segment_path(kind, ordinal);
        std::string bytes;
        const auto loaded = read_file_bounded(path, limits_.max_raw_bytes, &bytes);
        if (!loaded) return loaded;
        std::string retained;
        std::uint64_t removed = 0;
        if (kind == FileKind::Performance) {
            auto [samples, failure, code] = decode_performance(bytes);
            for (const auto& sample : samples) {
                if (sample.epoch != control_.epoch) failure = DoctorStoreFailure::InvalidSchema;
                if (sample.wall_utc_ms >= cutoff) retained += DoctorPerformanceCodec::encode_line(sample).line + '\n';
            }
            if (failure != DoctorStoreFailure::None) return {failure, E_INVALIDARG};
            return write_retained(path, retained);
        }
        std::string_view rest = bytes;
        for (std::string_view line; doctor_event_detail::next_line(&rest, &line);) {
            const auto decoded = DoctorEventCodec::decode_jsonl(line);
            if (decoded.events.empty()) continue;
            if (decoded.events.front().event.wall_utc_ms < cutoff) ++removed;
            else (retained += line) += '\n';
        }
        const auto written = write_retained(path, retained);
        if (!written || removed == 0) return written;
        control_.sequence_gap += removed;
        return persist_control(control_);
    }

    DoctorStoreActionResult enforce_raw_byte_cap() {
        const auto recovered = resolve_pending_event_prune();
        if (!recovered || raw_bytes() <= limits_.max_raw_bytes) return recovered;
        if (!performance_failure_) return performance_failure_;
        // 只有事件時依分段序號淘汰，時鐘回撥也不會先丟掉較新的分段；
        // 混有效能取樣時才比時間。順序在開始時就固定，途中重新掃描到的分段留到下次。
        const bool by_time = !performance_.segments.empty();
        std::set<std::tuple<std::int64_t, FileKind, std::uint64_t>> ordered;
        for (const auto* journal : {&events_, &performance_})
            for (const auto& [ordinal, segment] : journal->segments)
                ordered.emplace(by_time ? segment.walls.oldest : 0, journal->kind, ordinal);
        if (ordered.empty()) return {DoctorStoreFailure::TotalLimit};
        DoctorStoreActionResult outcome;
        for (const auto& [wall_ms, kind, ordinal] : ordered) {
            if (!outcome || raw_bytes() <= limits_.max_raw_bytes) break;
            auto& journal = kind == FileKind::Record ? events_ : performance_;
            if (ordered.size() == 1 && journal.segments[ordinal].bytes > limits_.max_raw_bytes)
                return {DoctorStoreFailure::RecordTooLarge};
            // 清除中的事件分段直接刪檔：不寫待淘汰紀錄，位元組數等重新掃描再算。
            const bool clearing = control_.pending_clear && kind == FileKind::Record;
            outcome = remove_segment(journal, ordinal, clearing ? SegmentInfo{} : journal.segments[ordinal]);
        }
        for (const auto kind : {FileKind::Record, FileKind::Performance}) {
            const auto refreshed = rescan(kind);
            if (outcome) outcome = refreshed;
        }
        if (index_stale_ && !control_.pending_clear) update_index();
        if (outcome && raw_bytes() > limits_.max_raw_bytes) return {DoctorStoreFailure::TotalLimit};
        return outcome;
    }

    /** 建立下一個分段，內容是 bytes。 */
    DoctorStoreActionResult rotate(Journal& journal, std::string_view bytes) {
        const auto fault = inject(DoctorIoOperation::RotateRecord);
        if (!fault) return fault;
        if (journal.kind == FileKind::Record && journal.ordinal == std::numeric_limits<std::uint64_t>::max())
            return {DoctorStoreFailure::TotalLimit, E_BOUNDS};
        const auto path = segment_path(journal.kind, journal.ordinal + 1);
        const auto created = write_file_exact(path, bytes, false);
        if (!created) return created;
        // 前一個分段剛封存，等寫入平息才能記進索引。
        index_due_ = GetTickCount64() + kSettleTicks / 10'000 + 500;
        auto& segment = journal.segments[++journal.ordinal];
        segment.bytes = bytes.size();
        segment.written_at = file_stamp(path).written_at;
        journal.bytes += bytes.size();
        return {};
    }

    /** 這一筆不能收，但先前排進去的仍要寫出；寫出失敗時回報較早的失敗。 */
    DoctorStoreActionResult reject(const DoctorStoreActionResult& failure) {
        const auto earlier = flush();
        return set_runtime_failure(earlier ? failure : earlier);
    }

    /** 排進一行，分段滿了先輪替：事件先建立空的分段再附加，取樣直接以這一行建立分段。 */
    template <class Record>
    DoctorStoreActionResult write_line(Journal& journal, const Record& record, const std::string& line) {
        const bool event = journal.kind == FileKind::Record;
        auto written = pending_.journal == &journal ? DoctorStoreActionResult{} : flush();
        const bool full = journal.segments.empty() ||
            journal.segments.rbegin()->second.bytes + pending_.text.size() + line.size() > limits_.max_record_bytes;
        if (written && full) written = flush();
        if (written && event && full) written = rotate(journal, {});
        if (written) written = inject(DoctorIoOperation::AppendRecord);
        if (!written) return written;
        if (event || !full) {
            pending_.add(&journal, record, line);
            return written;
        }
        written = rotate(journal, line);
        if (!written) return written;
        include(journal, stream_of(record), span_of(record), record.wall_utc_ms);
        clear_runtime_failure();
        return written;
    }

    template <class Record>
    DoctorStoreActionResult store_line(Journal& journal, const Record& record, const std::string& line) {
        const auto cleanup = enforce_retention();
        if (!cleanup) return note_runtime_failure(cleanup);
        auto written = write_line(journal, record, line);
        if (!written) return reject(written);
        if (batching_ && raw_bytes() + pending_.text.size() <= limits_.max_raw_bytes) return {};
        written = flush();
        return written ? note_runtime_failure(enforce_raw_byte_cap()) : written;
    }

    void include(Journal& journal, const DoctorStreamId& stream, const StreamSpan& span, std::int64_t wall_ms) {
        auto& segment = journal.segments.rbegin()->second;
        segment.walls.include(wall_ms);
        // 檢查通過之後才發現磁碟上有更晚的取樣（外力附加）：不能把尾端往回推，這一段也要重讀。
        if (!joins(journal.kind, journal.tails, stream, span)) {
            segment.written_at = 0;
            return;
        }
        join(journal.kind, &segment.streams, stream, span);
        observed_gap_ += join(journal.kind, &journal.tails, stream, span);
    }

    /**
     * 一次寫出排好的行。合併寫入失敗時檔案已截回原樣，再逐行重試，
     * 磁碟上留下的內容與回報的失敗才會和逐筆寫入時相同。
     */
    DoctorStoreActionResult flush() {
        const auto lines = std::exchange(pending_, {});
        if (lines.entries.empty()) return {};
        auto& journal = *lines.journal;
        auto& [ordinal, segment] = *journal.segments.rbegin();
        const auto write = [&, path = segment_path(journal.kind, ordinal), &info = segment](std::string_view text) {
            const auto written = append_file(path, info.bytes, text, WriteFile, &info.written_at);
            if (!written) return written;
            info.settled = false;
            // 後面的分段不見時，索引記過的分段會重新變成作用中。
            index_stale_ |= std::exchange(info.indexed, false);
            info.bytes += text.size();
            journal.bytes += text.size();
            return written;
        };
        auto written = write(lines.text);
        const bool one_by_one =
            !written && written.failure != DoctorStoreFailure::TornTail && lines.entries.size() > 1;
        std::string_view rest = lines.text;
        for (const auto& line : lines.entries) {
            if (one_by_one) written = write(rest.substr(0, line.bytes));
            if (!written) break;
            rest.remove_prefix(line.bytes);
            include(journal, line.stream, line.span, line.wall_ms);
        }
        if (written) {
            clear_runtime_failure();
            if (index_due_ != 0 && GetTickCount64() >= index_due_) update_index();
            return written;
        }
        // Block further samples until a scan reconciles the on-disk tail.
        if (&journal == &performance_ && written.failure == DoctorStoreFailure::TornTail)
            performance_failure_ = written;
        return set_runtime_failure(written);
    }

    DoctorStoreActionResult delete_with_fault(const Path& path) {
        const auto fault = inject(DoctorIoOperation::DeleteOldRecord);
        return fault ? delete_owned_file(path) : fault;
    }

    /** 完成控制檔記下的淘汰：刪檔、把筆數計入缺口，再重新掃描。 */
    DoctorStoreActionResult resolve_pending_event_prune(RuntimeFailureOwner owner = RuntimeFailureOwner::None) {
        return resolve_pending_event_prune(owner, nullptr);
    }

    /** next 是接著要淘汰的分段；登記它和完成這一個合併成同一次寫入，控制檔隨時只記著一個沒做完的分段。 */
    DoctorStoreActionResult resolve_pending_event_prune(RuntimeFailureOwner owner, const PendingPrune* next) {
        if (control_.pending_event_ordinal == 0) return {};
        // 清除中的日誌不補完淘汰，接著就會刪掉所有檔案。
        if (control_.pending_clear)
            return note_runtime_failure({DoctorStoreFailure::InvalidSchema, E_INVALIDARG},
                                        RuntimeFailureOwner::PendingEvent);
        const auto removed = delete_with_fault(segment_path(FileKind::Record, control_.pending_event_ordinal));
        if (!removed) return note_runtime_failure(removed, RuntimeFailureOwner::PendingEvent);
        DoctorStoreActionResult registered;
        const auto persisted = update_control([&](auto& state) {
            state.sequence_gap += state.pending_event_count;
            static_cast<PendingPrune&>(state) = {};
            if (next) registered = register_prune(&state, *next);
        });
        note_runtime_failure(persisted, RuntimeFailureOwner::PendingEvent);
        if (persisted) clear_owned_runtime_failure(RuntimeFailureOwner::PendingEvent);
        const auto scanned = scan_events(Reuse::Unchanged);
        if (!persisted) return persisted;
        if (!scanned) return note_runtime_failure(scanned, owner);
        return note_runtime_failure(registered, RuntimeFailureOwner::PendingEvent);
    }

    /** 失敗時 state 不變。 */
    DoctorStoreActionResult register_prune(ControlState* state, const PendingPrune& prune) {
        if (prune.pending_event_count > std::numeric_limits<std::uint64_t>::max() - state->sequence_gap)
            return {DoctorStoreFailure::TotalLimit, E_BOUNDS};
        const auto fault = inject(DoctorIoOperation::PersistControl);
        if (fault) static_cast<PendingPrune&>(*state) = prune;
        return fault;
    }

    /**
     * 依序淘汰有事件的分段。先把序號與筆數寫進控制檔，中途當機時下次開啟才能補完並計入缺口。
     * 筆數是決定淘汰時的內容：檔案若已被外力刪除，遺失的事件仍要計入缺口。
     */
    DoctorStoreActionResult prune_events(const std::vector<PendingPrune>& prunes) {
        auto next = control_;
        auto outcome = register_prune(&next, prunes.front());
        if (outcome) outcome = adopt_control(std::move(next));
        note_runtime_failure(outcome, RuntimeFailureOwner::PendingEvent);
        for (std::size_t index = 1; outcome && index <= prunes.size(); ++index)
            outcome = resolve_pending_event_prune(
                RuntimeFailureOwner::None, index < prunes.size() ? &prunes[index] : nullptr);
        return outcome;
    }

    DoctorStoreActionResult remove_segment(Journal& journal, std::uint64_t ordinal, const SegmentInfo& segment) {
        if (journal.kind == FileKind::Record && segment.walls.count != 0)
            return prune_events({{ordinal, segment.walls.count}});
        const auto removed = delete_with_fault(segment_path(journal.kind, ordinal));
        if (!removed) return removed;
        journal.bytes -= segment.bytes;
        index_stale_ |= segment.indexed;
        journal.segments.erase(ordinal);
        return removed;
    }

    /** 刪掉所有紀錄與匯出，包括暫存檔；連結不是我們建立的，一律略過。 */
    bool delete_all_owned_files() {
        for (const bool exports : {false, true}) {
            if (!win32::plain_directory(folder(exports))) return false;
            const auto files = owned_files(exports);
            DoctorStoreActionResult outcome;
            for (const auto& file : files.value) {
                // 查不到屬性的紀錄檔不能當成連結略過，否則會誤報已清除。
                if (is_link(file.path) && (exports || present(file.path))) continue;
                outcome = delete_with_fault(file.path);
                if (!outcome) break;
            }
            if (outcome) outcome = files.action();
            if (outcome) continue;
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
        adopt_control(std::move(pending));
        return {DoctorStoreFailure::ClearIncomplete, failure.platform_result_code};
    }

    void complete_pending_clear() {
        if (delete_all_owned_files()) finish_clear();
    }

    /** 檔案都刪完後結束清除，記憶體回到剛開啟空白日誌的狀態。 */
    DoctorStoreActionResult finish_clear() {
        ControlState next;
        next.epoch = control_.epoch;
        next.enabled = control_.enabled;
        next.export_created_ms = control_.export_created_ms;
        next.active_export_name = control_.active_export_name;
        const auto written = adopt_control(std::move(next));
        if (!written) return written;
        events_ = {FileKind::Record};
        performance_ = {FileKind::Performance};
        temp_bytes_ = 0;
        observed_gap_ = 0;
        ignored_lines_ = 0;
        performance_failure_ = {};
        // 控制檔損壞或開啟步驟沒做完的日誌，清除後就能重新使用。
        pending_bootstrap_incomplete_ = false;
        control_load_invalid_ = false;
        clear_runtime_failure();
        return {};
    }

    Path active_export_path() const {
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

    Path next_export_path() const {
        auto name = L"doctor-export-" + unique_name();
        for (int attempt = 0; attempt < 16; ++attempt) {
            const auto path = folder(true) / (name + (attempt ? L"-" + std::to_wstring(attempt - 1) : L"") + L".zip");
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
        if (!written) return set_runtime_failure(written);
        temp_bytes_ = 0;
        loaded_export_ = {};
        return {};
    }

    DoctorStoreActionResult discard_export() {
        const auto removed = delete_owned_file(active_export_path());
        return removed ? forget_export() : set_runtime_failure(removed);
    }

    DoctorStoreActionResult finish_export() {
        const auto discarded = discard_export();
        if (discarded) clear_runtime_failure();
        return discarded;
    }

    DoctorStoreActionResult validate_snapshot(const DoctorExportSnapshot& snapshot) {
        if (snapshot.epoch != control_.epoch) return kEpochMismatch;
        const auto guard = operation_guard();
        if (!guard) return guard;
        if (control_.active_export_name.empty()) return {DoctorStoreFailure::ExportExpired};
        if (!is_active_export(snapshot)) return kInvalidArgument;
        if (active_export_expired()) {
            const auto expired = discard_export();
            return expired ? DoctorStoreActionResult{DoctorStoreFailure::ExportExpired} : expired;
        }
        return win32::plain_file(snapshot.archive) ? DoctorStoreActionResult{} : kInvalidArgument;
    }

    /**
     * 驗證待確認的匯出並放進 loaded_export_。檔案和上次驗證過的內容逐位元組相同時結果不會變，
     * 不必重新解析；有任何差異都走完整的驗證。
     */
    DoctorStoreActionResult load_export_snapshot(const DoctorExportSnapshot& snapshot) {
        auto outcome = validate_snapshot(snapshot);
        if (outcome && !loaded_export_.archive.empty() && file_equals(snapshot.archive, loaded_export_.archive))
            return outcome;
        LoadedDoctorExport loaded;
        if (outcome) outcome = read_file_bounded(snapshot.archive, limits_.max_export_bytes, &loaded.archive);
        if (!outcome) return outcome;

        std::map<std::string, std::string> entries;
        auto& manifest = loaded.manifest;
        DoctorIssueMark mark;
        // 缺少 manifest 或 mark 時內容是空的，解碼就會失敗；四個名稱以外的項目讓總數超過 4。
        if (!read_zip(loaded.archive, &entries) || entries.count(kEventsEntry) == 0 ||
            doctor_event_detail::read_object(entries[kManifestEntry], manifest_fields(manifest)) !=
                DoctorEventFailure::None ||
            doctor_event_detail::read_object(entries[kMarkEntry], mark_fields(mark)) != DoctorEventFailure::None ||
            !doctor_event_detail::valid_build(manifest.build) || manifest.epoch < 0 || manifest.created_at_ms < 0 ||
            manifest.expires_at_ms < manifest.created_at_ms || !valid_mark(mark))
            return kInvalidArgument;
        const auto& events = entries[kEventsEntry];
        const auto decoded = DoctorEventCodec::decode_jsonl(events);
        const auto samples = decode_performance(entries[kPerformanceEntry]);
        if ((!events.empty() && events.back() != '\n') || events.find('\r') != std::string::npos ||
            decoded.failure != DoctorEventFailure::None ||
            !samples.ok() || entries.size() != kMaximumZipEntries)
            return kInvalidArgument;

        loaded.window = export_window(mark);
        bool same_epoch = manifest.epoch == snapshot.epoch && mark.epoch == snapshot.epoch;
        bool contained = true;
        const auto check = [&](const auto& record) {
            same_epoch &= record.epoch == snapshot.epoch;
            contained &= loaded.window.contains(record.wall_utc_ms);
        };
        WallRange walls;
        for (const auto& envelope : decoded.events) {
            check(envelope.event);
            walls.include(envelope.event.wall_utc_ms);
        }
        for (const auto& sample : samples.value) check(sample);
        if (manifest.record_count != walls.count || manifest.oldest_retained_ms != walls.oldest_or_zero() ||
            manifest.newest_retained_ms != walls.newest)
            return kInvalidArgument;
        if (!same_epoch) return kEpochMismatch;
        if (!contained || manifest.created_at_ms != control_.export_created_ms ||
            manifest.expires_at_ms != saturating_add(control_.export_created_ms, limits_.export_ttl_ms))
            return kInvalidArgument;
        loaded_export_ = std::move(loaded);
        return {};
    }

    DoctorStoreActionResult operation_guard() {
        if (control_load_invalid_ || !doctor_event_detail::valid_build(build_))
            return runtime_failure_ ? kInvalidSchema : runtime_failure_;
        if (control_.pending_clear) return {DoctorStoreFailure::ClearIncomplete, control_.platform_result_code};
        if (control_.failure == DoctorStoreFailure::EpochCommitFailed)
            return {control_.failure, control_.platform_result_code};
        const auto recovered = resolve_pending_event_prune(
            pending_bootstrap_incomplete_ ? RuntimeFailureOwner::Bootstrap : RuntimeFailureOwner::None);
        if (!recovered || !pending_bootstrap_incomplete_) return recovered;
        // 上次開啟時沒補完淘汰，其餘的開啟步驟延到這裡才做。
        clear_owned_runtime_failure(RuntimeFailureOwner::Bootstrap);
        const auto cleaned = cleanup_orphan_exports(RuntimeFailureOwner::Bootstrap);
        const auto rebuilt = rebuild_metadata(Reuse::Settled, RuntimeFailureOwner::Bootstrap);
        update_index();
        pending_bootstrap_incomplete_ = !cleaned || !rebuilt;
        return cleaned ? rebuilt : cleaned;
    }

    DoctorStoreActionResult append_guard(std::int64_t epoch) {
        if (!control_.enabled || control_.pending_clear) return {DoctorStoreFailure::Disabled};
        const auto guard = operation_guard();
        return guard && epoch != control_.epoch ? kEpochMismatch : guard;
    }

    DoctorStoreActionResult read_guard(std::int64_t epoch) {
        if (epoch != control_.epoch) return kEpochMismatch;
        auto ready = operation_guard();
        if (ready) ready = enforce_retention();
        if (ready) ready = enforce_raw_byte_cap();
        return ready;
    }

    Path root_;
    DoctorBuildMetadata build_;
    const DoctorClock& clock_;
    DoctorStoreLimits limits_;
    DoctorIoFaults* io_faults_ = nullptr;
    ControlState control_;
    Journal events_{FileKind::Record};
    Journal performance_{FileKind::Performance};
    PendingLines pending_;
    bool batching_ = false;
    /** 什麼時候把新封存的分段記進索引（GetTickCount64）；0 代表沒有。 */
    std::uint64_t index_due_ = 0;
    /** 索引裡有不該再留著的內容。 */
    bool index_stale_ = false;
    std::uint64_t temp_bytes_ = 0;
    /** 目前匯出上次驗證過的內容；匯出結束就釋放。 */
    LoadedDoctorExport loaded_export_;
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
