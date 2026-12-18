#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#ifndef FSCTL_SET_REPARSE_POINT
#define FSCTL_SET_REPARSE_POINT 0x000900a4U
#endif

#include "../doctor_performance.hpp"
#include "../doctor_store.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

using namespace boshiamy::doctor;
using boshiamy::doctor::doctor_store_detail::ControlState;
using boshiamy::doctor::doctor_store_detail::crc32;
using boshiamy::doctor::doctor_store_detail::decode_control;
using boshiamy::doctor::doctor_store_detail::encode_control;

namespace {

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << __func__ << ':' << __LINE__ << ": CHECK failed: "      \
                      << #condition << '\n';                                    \
            return 1;                                                           \
        }                                                                       \
    } while (false)

constexpr std::int64_t kStartWallMs = 1'764'057'600'000;
constexpr std::int64_t kStartMonotonicNs = 9'000'000'000;

const DoctorBuildMetadata kBuild{
    "0.1.0",
    "e045f978eb52001abc8b632482a6f4536cbdf2ab",
};

class TempDirectory {
public:
    TempDirectory() {
        wchar_t temporary[MAX_PATH]{};
        if (!GetTempPathW(static_cast<DWORD>(std::size(temporary)), temporary))
            throw std::runtime_error("GetTempPathW failed");
        std::error_code error;
        base_ = fs::weakly_canonical(fs::path(temporary), error);
        if (error || !base_.is_absolute())
            throw std::runtime_error("Invalid test temp root");
        for (unsigned attempt = 0; attempt != 32; ++attempt) {
            const auto candidate = base_ /
                (L"liu-kai-doctor-performance-store-" +
                    std::to_wstring(GetCurrentProcessId()) + L"-" +
                    std::to_wstring(GetTickCount64()) + L"-" +
                    std::to_wstring(counter()));
            if (fs::create_directory(candidate, error)) {
                path_ = candidate;
                return;
            }
            error.clear();
        }
        throw std::runtime_error("Cannot create an owned test temp directory");
    }

    ~TempDirectory() {
        std::error_code error;
        const auto resolved = fs::weakly_canonical(path_, error);
        if (error || !resolved.is_absolute() ||
            resolved.parent_path() != base_ ||
            resolved.filename().wstring().rfind(
                L"liu-kai-doctor-performance-store-", 0) != 0)
            return;
        fs::remove_all(resolved, error);
    }

    const fs::path &path() const noexcept {
        return path_;
    }

private:
    static std::uint64_t counter() noexcept {
        static volatile LONG64 next = 0;
        return static_cast<std::uint64_t>(InterlockedIncrement64(&next));
    }

    fs::path base_;
    fs::path path_;
};

class ManualDoctorClock final : public DoctorClock {
public:
    ManualDoctorClock(
        std::int64_t wall_ms = kStartWallMs,
        std::int64_t monotonic_ns = kStartMonotonicNs)
        : wall_ms_(wall_ms), monotonic_ns_(monotonic_ns) {}

    std::int64_t wall_utc_ms() const override {
        return wall_ms_;
    }

    std::int64_t monotonic_ns() const override {
        return monotonic_ns_;
    }

    void advance(std::int64_t milliseconds) noexcept {
        wall_ms_ += milliseconds;
        monotonic_ns_ += milliseconds * 1'000'000;
    }

private:
    std::int64_t wall_ms_;
    std::int64_t monotonic_ns_;
};

class ScriptedDoctorIoFaults final : public DoctorIoFaults {
public:
    void fail_next(
        DoctorIoOperation operation,
        DoctorStoreFailure failure,
        std::int32_t platform_result_code = 0) {
        pending_[operation].push_back(
            DoctorIoFault{failure, platform_result_code});
    }

    void succeed_next(
        DoctorIoOperation operation,
        std::size_t count = 1) {
        successful_[operation] += count;
    }

    std::optional<DoctorIoFault> before(
        DoctorIoOperation operation) override {
        const auto successful = successful_.find(operation);
        if (successful != successful_.end() &&
            successful->second != 0) {
            --successful->second;
            return std::nullopt;
        }
        const auto found = pending_.find(operation);
        if (found == pending_.end() || found->second.empty())
            return std::nullopt;
        const auto fault = found->second.front();
        found->second.pop_front();
        return fault;
    }

private:
    std::map<DoctorIoOperation, std::deque<DoctorIoFault>> pending_;
    std::map<DoctorIoOperation, std::size_t> successful_;
};

class SecondPersistDirectoryBarrier final : public DoctorIoFaults {
public:
    explicit SecondPersistDirectoryBarrier(fs::path barrier_path)
        : barrier_path_(std::move(barrier_path)) {}

    ~SecondPersistDirectoryBarrier() override {
        if (!created_)
            return;
        std::error_code error;
        fs::remove(barrier_path_, error);
    }

    std::optional<DoctorIoFault> before(
        DoctorIoOperation operation) override {
        if (operation == DoctorIoOperation::PersistControl) {
            ++persist_calls_;
            if (persist_calls_ == 2) {
                std::error_code error;
                created_ = fs::create_directory(barrier_path_, error);
                creation_error_ = error;
            }
        }
        return std::nullopt;
    }

    std::size_t persist_calls() const noexcept {
        return persist_calls_;
    }

    bool created() const noexcept {
        return created_;
    }

    std::error_code creation_error() const noexcept {
        return creation_error_;
    }

    bool release() {
        if (!created_)
            return false;
        std::error_code error;
        if (!fs::remove(barrier_path_, error) || error)
            return false;
        created_ = false;
        return true;
    }

private:
    fs::path barrier_path_;
    std::size_t persist_calls_ = 0;
    bool created_ = false;
    std::error_code creation_error_;
};

class OwnedNoDeleteShareHandle final {
public:
    ~OwnedNoDeleteShareHandle() {
        reset();
    }

    bool open(const fs::path &path) {
        reset();
        handle_ = CreateFileW(
            path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            error_ = GetLastError();
            return false;
        }
        return true;
    }

    DWORD error() const noexcept {
        return error_;
    }

    void reset() noexcept {
        if (handle_ != INVALID_HANDLE_VALUE)
            CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
        error_ = ERROR_SUCCESS;
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    DWORD error_ = ERROR_SUCCESS;
};

struct StoreContext {
    explicit StoreContext(
        fs::path root_path,
        DoctorStoreLimits configured_limits = DoctorStoreLimits::defaults())
        : root(std::move(root_path)), limits(configured_limits) {}

    std::unique_ptr<DoctorStore> open() {
        return DoctorStore::open(root, kBuild, clock, limits, &faults);
    }

    fs::path root;
    ManualDoctorClock clock;
    DoctorStoreLimits limits;
    ScriptedDoctorIoFaults faults;
};

DoctorEventRecord event_record(
    const DoctorStore &store,
    std::int64_t sequence,
    const ManualDoctorClock &clock,
    std::int64_t wall_ms = -1) {
    return DoctorEventRecord{
        42,
        7,
        store.status().epoch,
        1'000 + sequence,
        sequence,
        clock.monotonic_ns() + sequence,
        wall_ms < 0 ? clock.wall_utc_ms() : wall_ms,
        480,
        DoctorEventCode::Touch,
        DoctorCallbackSource::KeyAction,
        DoctorInputScope::Ordinary,
        DoctorEventMode::Liu,
        DoctorEventPhase::Touch,
        true,
        true,
        DoctorResultCode::Ok,
        1,
        500 + sequence,
        1,
        true,
        std::nullopt,
        std::nullopt,
    };
}

DoctorPerformanceSample performance_sample(
    const DoctorStore &store,
    std::int64_t sequence,
    const ManualDoctorClock &clock,
    std::int64_t wall_ms = -1) {
    DoctorPerformanceSample sample;
    sample.producer_id = 42;
    sample.session_id = 7;
    sample.epoch = store.status().epoch;
    sample.sequence = sequence;
    sample.monotonic_start_ns =
        clock.monotonic_ns() + sequence * 1'000;
    sample.monotonic_end_ns =
        sample.monotonic_start_ns + 1'000;
    sample.wall_utc_ms =
        wall_ms < 0 ? clock.wall_utc_ms() : wall_ms;
    sample.cpu_delta_100ns = 25 + sequence;
    sample.private_bytes = 4'096 + sequence;
    sample.working_set_bytes = 8'192 + sequence;
    return sample;
}

bool same_sample(
    const DoctorPerformanceSample &left,
    const DoctorPerformanceSample &right) {
    return left.producer_id == right.producer_id &&
        left.session_id == right.session_id &&
        left.epoch == right.epoch &&
        left.sequence == right.sequence &&
        left.monotonic_start_ns == right.monotonic_start_ns &&
        left.monotonic_end_ns == right.monotonic_end_ns &&
        left.wall_utc_ms == right.wall_utc_ms &&
        left.cpu_delta_100ns == right.cpu_delta_100ns &&
        left.private_bytes == right.private_bytes &&
        left.working_set_bytes == right.working_set_bytes &&
        left.missing_mask == right.missing_mask;
}

std::string read_bytes(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

bool write_bytes(const fs::path &path, const std::string &bytes) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error)
        return false;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return output.good();
}

bool append_bytes(const fs::path &path, const std::string &bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::app);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return output.good();
}

struct BinaryControlFixture {
    std::uint32_t version = 1;
    std::uint32_t flags = 0;
    std::int64_t epoch = 0;
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;
    std::int64_t export_created_ms = 0;
    std::uint64_t sequence_gap = 0;
    std::string active_export_name;
    std::uint64_t pending_event_ordinal = 0;
    std::uint64_t pending_event_count = 0;
};

void fixture_put_u32(std::string *bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift != 32; shift += 8)
        bytes->push_back(static_cast<char>((value >> shift) & 0xffU));
}

void fixture_put_u64(std::string *bytes, std::uint64_t value) {
    for (unsigned shift = 0; shift != 64; shift += 8)
        bytes->push_back(static_cast<char>((value >> shift) & 0xffULL));
}

void fixture_put_i32(std::string *bytes, std::int32_t value) {
    fixture_put_u32(bytes, static_cast<std::uint32_t>(value));
}

void fixture_put_i64(std::string *bytes, std::int64_t value) {
    fixture_put_u64(bytes, static_cast<std::uint64_t>(value));
}

bool fixture_read_u32(
    std::string_view bytes,
    std::size_t offset,
    std::uint32_t *value) noexcept {
    if (offset > bytes.size() || bytes.size() - offset < 4)
        return false;
    std::uint32_t result = 0;
    for (unsigned index = 0; index != 4; ++index) {
        result |= static_cast<std::uint32_t>(
            static_cast<unsigned char>(bytes[offset + index])) <<
            (index * 8);
    }
    *value = result;
    return true;
}

bool fixture_read_u64(
    std::string_view bytes,
    std::size_t offset,
    std::uint64_t *value) noexcept {
    if (offset > bytes.size() || bytes.size() - offset < 8)
        return false;
    std::uint64_t result = 0;
    for (unsigned index = 0; index != 8; ++index) {
        result |= static_cast<std::uint64_t>(
            static_cast<unsigned char>(bytes[offset + index])) <<
            (index * 8);
    }
    *value = result;
    return true;
}

std::string binary_control_bytes(
    const BinaryControlFixture &control) {
    std::string bytes;
    bytes.reserve(68 + control.active_export_name.size());
    fixture_put_u32(&bytes, 0x43444b4cU);
    fixture_put_u32(&bytes, control.version);
    fixture_put_u32(&bytes, control.flags);
    fixture_put_i64(&bytes, control.epoch);
    fixture_put_u32(
        &bytes, static_cast<std::uint32_t>(control.failure));
    fixture_put_i32(&bytes, control.platform_result_code);
    fixture_put_i64(&bytes, control.export_created_ms);
    fixture_put_u32(
        &bytes,
        static_cast<std::uint32_t>(control.sequence_gap & 0xffffffffULL));
    fixture_put_u32(
        &bytes,
        static_cast<std::uint32_t>(control.sequence_gap >> 32));
    fixture_put_u32(
        &bytes,
        static_cast<std::uint32_t>(control.active_export_name.size()));
    bytes += control.active_export_name;
    if (control.version == 2) {
        fixture_put_u64(&bytes, control.pending_event_ordinal);
        fixture_put_u64(&bytes, control.pending_event_count);
    }
    fixture_put_u32(&bytes, crc32(bytes));
    return bytes;
}

struct RawControlSnapshot {
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::int64_t epoch = 0;
    std::uint64_t sequence_gap = 0;
    std::uint64_t pending_event_ordinal = 0;
    std::uint64_t pending_event_count = 0;
    std::int64_t export_created_ms = 0;
    std::string active_export_name;
};

bool inspect_raw_control(
    std::string_view bytes,
    RawControlSnapshot *snapshot) noexcept {
    if (bytes.size() < 52 || bytes.size() > 4096)
        return false;
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::uint32_t name_size = 0;
    std::uint32_t gap_low = 0;
    std::uint32_t gap_high = 0;
    std::uint32_t stored_crc = 0;
    std::uint64_t epoch = 0;
    std::uint64_t export_created_ms = 0;
    if (!fixture_read_u32(bytes, 0, &magic) ||
        !fixture_read_u32(bytes, 4, &version) ||
        !fixture_read_u32(bytes, 8, &flags) ||
        !fixture_read_u64(bytes, 12, &epoch) ||
        !fixture_read_u64(bytes, 28, &export_created_ms) ||
        !fixture_read_u32(bytes, 36, &gap_low) ||
        !fixture_read_u32(bytes, 40, &gap_high) ||
        !fixture_read_u32(bytes, 44, &name_size) ||
        magic != 0x43444b4cU ||
        (version != 1 && version != 2) ||
        name_size > 4096)
        return false;
    const std::size_t pending_offset =
        48 + static_cast<std::size_t>(name_size);
    const std::size_t crc_offset =
        pending_offset + (version == 2 ? 16 : 0);
    if (bytes.size() != crc_offset + 4 ||
        !fixture_read_u32(bytes, crc_offset, &stored_crc) ||
        stored_crc != crc32(bytes.substr(0, crc_offset)))
        return false;
    snapshot->version = version;
    snapshot->flags = flags;
    snapshot->epoch = static_cast<std::int64_t>(epoch);
    snapshot->sequence_gap =
        static_cast<std::uint64_t>(gap_low) |
        (static_cast<std::uint64_t>(gap_high) << 32);
    snapshot->pending_event_ordinal = 0;
    snapshot->pending_event_count = 0;
    snapshot->export_created_ms =
        static_cast<std::int64_t>(export_created_ms);
    if (version == 2 &&
        (!fixture_read_u64(
             bytes, pending_offset,
             &snapshot->pending_event_ordinal) ||
         !fixture_read_u64(
             bytes, pending_offset + 8,
             &snapshot->pending_event_count)))
        return false;
    snapshot->active_export_name.assign(
        bytes.data() + 48, bytes.data() + 48 + name_size);
    return true;
}

std::vector<std::string> path_bytes(
    const std::vector<fs::path> &paths) {
    std::vector<std::string> result;
    result.reserve(paths.size());
    for (const auto &path : paths)
        result.push_back(read_bytes(path));
    return result;
}

std::vector<fs::path> performance_files(const fs::path &root) {
    std::vector<fs::path> paths;
    std::error_code error;
    const auto records = root / "records";
    if (!fs::is_directory(records, error))
        return paths;
    for (fs::directory_iterator current(records, error), end;
        !error && current != end;
        current.increment(error)) {
        const auto name = current->path().filename().string();
        if (name.rfind("doctor-performance-", 0) == 0 &&
            name.size() > std::string_view("doctor-performance-.jsonl").size() &&
            name.substr(name.size() - 6) == ".jsonl")
            paths.push_back(current->path());
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

std::vector<fs::path> event_files(const fs::path &root) {
    std::vector<fs::path> paths;
    std::error_code error;
    const auto records = root / "records";
    if (!fs::is_directory(records, error))
        return paths;
    for (fs::directory_iterator current(records, error), end;
        !error && current != end;
        current.increment(error)) {
        const auto name = current->path().filename().string();
        if (name.rfind("doctor-record-", 0) == 0 &&
            name.substr(name.size() - 6) == ".jsonl")
            paths.push_back(current->path());
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

std::uint64_t owned_raw_bytes(const fs::path &root) {
    std::uint64_t result = 0;
    for (const auto &path : event_files(root))
        result += static_cast<std::uint64_t>(fs::file_size(path));
    for (const auto &path : performance_files(root))
        result += static_cast<std::uint64_t>(fs::file_size(path));
    return result;
}

std::uint16_t read_u16(const std::string &bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(
        static_cast<unsigned char>(bytes[offset]) |
        (static_cast<unsigned char>(bytes[offset + 1]) << 8));
}

std::uint32_t read_u32(const std::string &bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(
        static_cast<unsigned char>(bytes[offset])) |
        (static_cast<std::uint32_t>(
            static_cast<unsigned char>(bytes[offset + 1])) << 8) |
        (static_cast<std::uint32_t>(
            static_cast<unsigned char>(bytes[offset + 2])) << 16) |
        (static_cast<std::uint32_t>(
            static_cast<unsigned char>(bytes[offset + 3])) << 24);
}

std::uint32_t checksum(const std::string &bytes) {
    std::uint32_t value = 0xffffffffU;
    for (const unsigned char byte : bytes) {
        value ^= byte;
        for (int bit = 0; bit != 8; ++bit)
            value = (value >> 1) ^
                ((value & 1U) ? 0xedb88320U : 0U);
    }
    return ~value;
}

struct ZipEntry {
    std::string bytes;
    std::uint16_t method = 0;
};

bool create_directory_junction(
    const fs::path &link,
    const fs::path &target) {
    if (!CreateDirectoryW(link.c_str(), nullptr))
        return false;
    const auto substitute =
        std::wstring(L"\\??\\") + target.wstring();
    const auto printable = target.wstring();
    const auto path_characters =
        substitute.size() + 1 + printable.size() + 1;
    const std::size_t data_size =
        sizeof(std::uint16_t) * 4 +
        path_characters * sizeof(wchar_t);
    const std::size_t total_size =
        sizeof(std::uint32_t) + sizeof(std::uint16_t) * 2 +
        data_size;
    if (data_size > std::numeric_limits<std::uint16_t>::max())
        return false;
    std::vector<unsigned char> bytes(total_size, 0);
    std::size_t offset = 0;
    const auto append_16 = [&](std::uint16_t value) {
        for (unsigned index = 0; index != 2; ++index)
            bytes[offset++] =
                static_cast<unsigned char>((value >> (index * 8)) & 0xffU);
    };
    for (unsigned index = 0; index != 4; ++index)
        bytes[offset++] = static_cast<unsigned char>(
            (IO_REPARSE_TAG_MOUNT_POINT >> (index * 8)) & 0xffU);
    append_16(static_cast<std::uint16_t>(data_size));
    append_16(0);
    append_16(0);
    append_16(static_cast<std::uint16_t>(
        substitute.size() * sizeof(wchar_t)));
    append_16(static_cast<std::uint16_t>(
        (substitute.size() + 1) * sizeof(wchar_t)));
    append_16(static_cast<std::uint16_t>(
        printable.size() * sizeof(wchar_t)));
    std::memcpy(
        bytes.data() + offset,
        substitute.data(),
        substitute.size() * sizeof(wchar_t));
    offset += (substitute.size() + 1) * sizeof(wchar_t);
    std::memcpy(
        bytes.data() + offset,
        printable.data(),
        printable.size() * sizeof(wchar_t));
    HANDLE handle = CreateFileW(
        link.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(link.c_str());
        return false;
    }
    DWORD transferred = 0;
    const BOOL created = DeviceIoControl(
        handle,
        FSCTL_SET_REPARSE_POINT,
        bytes.data(),
        static_cast<DWORD>(bytes.size()),
        nullptr,
        0,
        &transferred,
        nullptr);
    CloseHandle(handle);
    if (!created) {
        RemoveDirectoryW(link.c_str());
        return false;
    }
    return true;
}

bool parse_zip(
    const std::string &bytes,
    std::map<std::string, ZipEntry> *entries) {
    entries->clear();
    if (bytes.size() < 22)
        return false;
    const auto end = bytes.size() - 22;
    if (read_u32(bytes, end) != 0x06054b50U)
        return false;
    const auto count = read_u16(bytes, end + 10);
    const auto central_size = read_u32(bytes, end + 12);
    const auto central_offset = read_u32(bytes, end + 16);
    if (read_u16(bytes, end + 4) != 0 ||
        read_u16(bytes, end + 6) != 0 ||
        read_u16(bytes, end + 8) != count ||
        static_cast<std::uint64_t>(central_offset) + central_size != end)
        return false;
    std::size_t cursor = central_offset;
    for (std::uint16_t index = 0; index != count; ++index) {
        if (cursor > bytes.size() || bytes.size() - cursor < 46 ||
            read_u32(bytes, cursor) != 0x02014b50U)
            return false;
        const auto method = read_u16(bytes, cursor + 10);
        const auto crc = read_u32(bytes, cursor + 16);
        const auto compressed = read_u32(bytes, cursor + 20);
        const auto uncompressed = read_u32(bytes, cursor + 24);
        const auto name_size = read_u16(bytes, cursor + 28);
        const auto extra_size = read_u16(bytes, cursor + 30);
        const auto comment_size = read_u16(bytes, cursor + 32);
        const auto local_offset = read_u32(bytes, cursor + 42);
        if (cursor + 46 + name_size + extra_size + comment_size >
                bytes.size() ||
            static_cast<std::size_t>(local_offset) + 30 > bytes.size())
            return false;
        const auto name =
            bytes.substr(cursor + 46, name_size);
        if (read_u32(bytes, local_offset) != 0x04034b50U ||
            read_u16(bytes, local_offset + 8) != method ||
            read_u16(bytes, local_offset + 26) != name_size)
            return false;
        const auto local_extra = read_u16(bytes, local_offset + 28);
        const auto data_offset =
            static_cast<std::size_t>(local_offset) +
            30 + name_size + local_extra;
        if (data_offset > bytes.size() ||
            bytes.size() - data_offset < compressed ||
            compressed != uncompressed ||
            bytes.substr(local_offset + 30, name_size) != name)
            return false;
        const auto data = bytes.substr(data_offset, compressed);
        if (checksum(data) != crc ||
            !entries->emplace(
                name, ZipEntry{std::move(data), method}).second)
            return false;
        cursor += 46 + name_size + extra_size + comment_size;
    }
    return cursor == central_offset + central_size &&
        entries->size() == count;
}

std::string event_line(const DoctorEventRecord &record) {
    const auto encoded = DoctorEventCodec::encode_line(kBuild, record);
    return encoded.failure == DoctorEventFailure::None
        ? encoded.line + '\n'
        : std::string{};
}

std::string performance_line(const DoctorPerformanceSample &sample);

struct SharedCapFixture {
    fs::path root;
    ManualDoctorClock clock;
    DoctorStoreLimits limits = DoctorStoreLimits::defaults();
    std::vector<fs::path> events;
    std::vector<fs::path> performance;
    std::vector<std::string> event_bytes;
    std::vector<std::string> performance_bytes;
    std::string control_bytes;
    std::int64_t epoch = 0;
    TempDirectory temporary;

    bool prepare() {
        root = temporary.path() / "store";
        auto sizing_store =
            DoctorStore::open(
                root, kBuild, clock, limits);
        if (!sizing_store)
            return false;
        const auto first_event = event_line(
            event_record(*sizing_store, 1, clock));
        const auto second_event = event_line(
            event_record(*sizing_store, 2, clock));
        const auto first_performance = performance_line(
            performance_sample(*sizing_store, 1, clock));
        const auto second_performance = performance_line(
            performance_sample(*sizing_store, 2, clock));
        if (first_event.empty() ||
            second_event.empty() ||
            first_performance.empty() ||
            second_performance.empty())
            return false;
        limits.max_record_bytes =
            std::max(
                std::max(first_event.size(), second_event.size()),
                std::max(
                    first_performance.size(),
                    second_performance.size())) +
            1;
        sizing_store.reset();

        auto store = DoctorStore::open(
            root, kBuild, clock, limits);
        if (!store ||
            !store->enable().ok() ||
            !store->append(
                event_record(
                    *store, 1, clock, kStartWallMs)).ok() ||
            !store->append(
                performance_sample(
                    *store, 1, clock, kStartWallMs + 1)).ok() ||
            !store->append(
                event_record(
                    *store, 2, clock, kStartWallMs + 2)).ok() ||
            !store->append(
                performance_sample(
                    *store, 2, clock, kStartWallMs + 3)).ok())
            return false;
        epoch = store->status().epoch;
        store.reset();

        events = event_files(root);
        performance = performance_files(root);
        if (events.size() != 2 || performance.size() != 2)
            return false;
        event_bytes = path_bytes(events);
        performance_bytes = path_bytes(performance);
        std::error_code size_error;
        const auto retained_event_size =
            fs::file_size(events.back(), size_error);
        if (size_error)
            return false;
        const auto retained_performance_size =
            fs::file_size(performance.back(), size_error);
        if (size_error)
            return false;
        limits.max_raw_bytes =
            retained_event_size + retained_performance_size;
        control_bytes =
            read_bytes(root / "doctor-control-v1.bin");
        RawControlSnapshot control;
        return !control_bytes.empty() &&
            inspect_raw_control(control_bytes, &control) &&
            control.sequence_gap == 0 &&
            control.pending_event_ordinal == 0 &&
            control.pending_event_count == 0;
    }

    std::unique_ptr<DoctorStore> open(
        DoctorIoFaults *faults = nullptr) {
        return DoctorStore::open(
            root, kBuild, clock, limits, faults);
    }

    bool files_unchanged() const {
        return event_files(root) == events &&
            performance_files(root) == performance &&
            path_bytes(events) == event_bytes &&
            path_bytes(performance) == performance_bytes;
    }
};

bool raw_control_has_single_pending(
    const fs::path &root,
    std::int64_t epoch) {
    RawControlSnapshot control;
    return inspect_raw_control(
            read_bytes(root / "doctor-control-v1.bin"),
            &control) &&
        control.version == 2 &&
        control.epoch == epoch &&
        (control.flags & 2U) == 0 &&
        control.sequence_gap == 0 &&
        control.pending_event_ordinal != 0 &&
        control.pending_event_count == 1;
}

bool shared_cap_committed_once(
    SharedCapFixture &fixture,
    DoctorStore &store) {
    const auto records = store.read_records();
    const auto samples = store.read_performance_samples();
    const auto events = event_files(fixture.root);
    const auto performance = performance_files(fixture.root);
    RawControlSnapshot control;
    if (!records.ok() ||
        records.value.size() != 1 ||
        !samples.ok() ||
        samples.value.size() != 1 ||
        store.status().failure != DoctorStoreFailure::None ||
        store.status().sequence_gap != 1 ||
        store.status().epoch != fixture.epoch ||
        !store.status().enabled ||
        fs::exists(fixture.events.front()) ||
        events != std::vector<fs::path>{fixture.events.back()} ||
        performance !=
            std::vector<fs::path>{fixture.performance.back()} ||
        read_bytes(fixture.events.back()) != fixture.event_bytes.back() ||
        read_bytes(fixture.performance.back()) !=
            fixture.performance_bytes.back() ||
        !inspect_raw_control(
            read_bytes(
                fixture.root / "doctor-control-v1.bin"),
            &control))
        return false;
    return control.version == 2 &&
        control.epoch == fixture.epoch &&
        (control.flags & 2U) == 0 &&
        control.sequence_gap == 1 &&
        control.pending_event_ordinal == 0 &&
        control.pending_event_count == 0;
}

std::string performance_line(const DoctorPerformanceSample &sample) {
    const auto encoded = DoctorPerformanceCodec::encode_line(sample);
    return encoded.failure == DoctorPerformanceFailure::None
        ? encoded.line + '\n'
        : std::string{};
}

struct FixtureExportSeed {
    DoctorExportSnapshot snapshot;
    std::string bytes;
    std::uint64_t size = 0;
};

bool prepare_fixture_export(
    DoctorStore &store,
    FixtureExportSeed *seed) {
    const auto mark = store.mark_issue(
        kStartWallMs + 1,
        DoctorExportWindow{3, 2});
    if (!mark.ok())
        return false;
    const auto snapshot = store.prepare_export(mark.value);
    if (!snapshot.ok())
        return false;
    std::error_code error;
    const auto size = fs::file_size(
        snapshot.value.archive, error);
    if (error)
        return false;
    const auto bytes = read_bytes(snapshot.value.archive);
    if (bytes.empty() ||
        size != static_cast<std::uintmax_t>(bytes.size()))
        return false;
    seed->snapshot = snapshot.value;
    seed->bytes = bytes;
    seed->size = static_cast<std::uint64_t>(size);
    return true;
}

int typed_append_read_and_lifecycle() {
    TempDirectory temporary;
    StoreContext context(temporary.path());
    auto store = context.open();
    auto measured_zero =
        performance_sample(*store, 1, context.clock);
    measured_zero.cpu_delta_100ns = 0;
    measured_zero.private_bytes = 0;
    measured_zero.working_set_bytes = 0;
    CHECK(store->append(measured_zero).failure ==
        DoctorStoreFailure::Disabled);
    CHECK(store->enable().ok());
    measured_zero.epoch = store->status().epoch;
    CHECK(store->append(measured_zero).ok());

    auto missing_cpu =
        performance_sample(*store, 2, context.clock);
    missing_cpu.cpu_delta_100ns = 0;
    missing_cpu.missing_mask = static_cast<std::uint32_t>(
        DoctorPerformanceMissing::Cpu);
    CHECK(store->append(missing_cpu).ok());

    const auto read = store->read_performance_samples();
    CHECK(read.ok());
    CHECK(read.value.size() == 2);
    CHECK(same_sample(read.value[0], measured_zero));
    CHECK(same_sample(read.value[1], missing_cpu));
    CHECK(read.value[0].cpu_delta_100ns_present());
    CHECK(read.value[0].cpu_delta_100ns == 0);
    CHECK(!read.value[1].cpu_delta_100ns_present());
    CHECK(read.value[1].cpu_delta_100ns == 0);

    const auto files = performance_files(context.root);
    CHECK(files.size() == 1);
    const auto raw = read_bytes(files.front());
    CHECK(raw == performance_line(measured_zero) +
        performance_line(missing_cpu));
    const auto decoded = DoctorPerformanceCodec::decode_jsonl(raw);
    CHECK(decoded.failure == DoctorPerformanceFailure::None);
    CHECK(decoded.samples.size() == 2);
    CHECK(decoded.samples[0].missing_mask == 0);
    CHECK(decoded.samples[1].missing_mask ==
        static_cast<std::uint32_t>(DoctorPerformanceMissing::Cpu));
    CHECK(raw.find("candidate") == std::string::npos);
    CHECK(raw.find("input") == std::string::npos);
    CHECK(raw.find(temporary.path().string()) == std::string::npos);

    auto wrong_epoch =
        performance_sample(*store, 3, context.clock);
    ++wrong_epoch.epoch;
    CHECK(store->append(wrong_epoch).failure ==
        DoctorStoreFailure::EpochMismatch);
    CHECK(store->read_performance_samples(wrong_epoch.epoch).failure ==
        DoctorStoreFailure::EpochMismatch);
    CHECK(store->disable().ok());
    CHECK(store->append(
        performance_sample(*store, 3, context.clock)).failure ==
        DoctorStoreFailure::Disabled);
    CHECK(store->read_performance_samples().value.size() == 2);

    store.reset();
    store = context.open();
    CHECK(!store->status().enabled);
    CHECK(store->read_performance_samples().value.size() == 2);
    CHECK(store->clear().ok());
    CHECK(store->read_performance_samples().value.empty());
    CHECK(store->status().raw_bytes == 0);
    CHECK(performance_files(context.root).empty());
    return 0;
}

int shared_cap_and_ttl_cover_both_raw_kinds() {
    const auto defaults = DoctorStoreLimits::defaults();
    CHECK(defaults.max_raw_bytes == 32ULL * 1024 * 1024);
    CHECK(defaults.max_age_ms == 7LL * 24 * 60 * 60 * 1'000);
    CHECK(defaults.max_export_bytes == 32ULL * 1024 * 1024);
    CHECK(defaults.max_raw_and_temp_bytes == 64ULL * 1024 * 1024);

    TempDirectory quota_temporary;
    StoreContext sizing(quota_temporary.path());
    auto sizing_store = sizing.open();
    const auto event_bytes =
        event_line(event_record(*sizing_store, 1, sizing.clock));
    const auto resource_bytes = performance_line(
        performance_sample(*sizing_store, 1, sizing.clock));
    CHECK(!event_bytes.empty() && !resource_bytes.empty());

    DoctorStoreLimits limits = DoctorStoreLimits::defaults();
    limits.max_record_bytes =
        std::max(event_bytes.size(), resource_bytes.size()) + 1;
    limits.max_raw_bytes =
        std::max<std::uint64_t>(event_bytes.size(), resource_bytes.size()) + 1;
    TempDirectory temporary;
    StoreContext context(temporary.path(), limits);
    auto store = context.open();
    CHECK(store->enable().ok());
    CHECK(store->append(
        event_record(*store, 1, context.clock)).ok());
    context.clock.advance(10);
    CHECK(store->append(
        performance_sample(*store, 1, context.clock)).ok());
    CHECK(event_files(context.root).empty());
    CHECK(performance_files(context.root).size() == 1);
    CHECK(store->status().raw_bytes <= limits.max_raw_bytes);

    context.clock.advance(10);
    CHECK(store->append(
        event_record(*store, 2, context.clock)).ok());
    CHECK(!event_files(context.root).empty());
    CHECK(performance_files(context.root).empty());
    CHECK(store->read_records().value.size() == 1);
    CHECK(store->read_performance_samples().value.empty());
    CHECK(store->status().raw_bytes <= limits.max_raw_bytes);
    store.reset();

    store = context.open();
    CHECK(store->status().raw_bytes <= limits.max_raw_bytes);
    CHECK(store->read_records().value.size() == 1);
    CHECK(store->read_performance_samples().value.empty());

    DoctorStoreLimits ttl_limits = DoctorStoreLimits::defaults();
    ttl_limits.max_age_ms = 1'000;
    TempDirectory ttl_temporary;
    StoreContext ttl(ttl_temporary.path(), ttl_limits);
    auto retained = ttl.open();
    CHECK(retained->enable().ok());
    CHECK(retained->append(
        event_record(*retained, 1, ttl.clock)).ok());
    CHECK(retained->append(
        performance_sample(*retained, 1, ttl.clock)).ok());
    CHECK(retained->status().raw_bytes > 0);
    ttl.clock.advance(1'001);
    CHECK(retained->read_records().value.empty());
    CHECK(retained->read_performance_samples().value.empty());
    CHECK(retained->status().raw_bytes == 0);
    CHECK(event_files(ttl.root).empty());
    CHECK(performance_files(ttl.root).empty());
    retained.reset();
    retained = ttl.open();
    CHECK(retained->status().raw_bytes == 0);
    CHECK(retained->read_performance_samples().value.empty());
    return 0;
}

int corrupt_resources_are_visible_and_blocked() {
    TempDirectory torn_temporary;
    StoreContext torn(torn_temporary.path());
    auto store = torn.open();
    CHECK(store->enable().ok());
    CHECK(store->append(
        performance_sample(*store, 1, torn.clock)).ok());
    const auto torn_file = performance_files(torn.root).front();
    CHECK(append_bytes(torn_file, "{\"schemaVersion\":1,"));
    const auto torn_bytes = read_bytes(torn_file);
    store.reset();
    store = torn.open();
    const auto torn_read = store->read_performance_samples();
    CHECK(torn_read.failure == DoctorStoreFailure::TornTail);
    CHECK(store->status().failure == DoctorStoreFailure::TornTail);
    CHECK(store->status().raw_bytes == torn_bytes.size());
    CHECK(read_bytes(torn_file) == torn_bytes);
    const auto blocked = store->append(
        performance_sample(*store, 2, torn.clock));
    CHECK(!blocked.ok());
    const auto mark = store->mark_issue(torn.clock.wall_utc_ms());
    CHECK(mark.ok());
    CHECK(store->prepare_export(mark.value).failure ==
        DoctorStoreFailure::TornTail);
    CHECK(store->clear().ok());
    CHECK(performance_files(torn.root).empty());

    for (const auto mutation : {false, true}) {
        TempDirectory temporary;
        StoreContext context(temporary.path());
        store = context.open();
        CHECK(store->enable().ok());
        auto sample = performance_sample(*store, 1, context.clock);
        CHECK(store->append(sample).ok());
        auto bad = DoctorPerformanceCodec::encode_line(sample).line;
        if (!mutation) {
            const std::string version = "\"schemaVersion\":1";
            CHECK(bad.find(version) != std::string::npos);
            bad.replace(
                bad.find(version), version.size(),
                "\"schemaVersion\":2");
        } else {
            bad.insert(bad.size() - 1, ",\"text\":\"forbidden\"");
        }
        const auto path = performance_files(context.root).front();
        CHECK(write_bytes(path, bad + "\n"));
        store.reset();
        store = context.open();
        const auto invalid = store->read_performance_samples();
        CHECK(invalid.failure == DoctorStoreFailure::InvalidSchema);
        CHECK(store->status().failure ==
            DoctorStoreFailure::InvalidSchema);
        CHECK(read_bytes(path) == bad + "\n");
    }
    return 0;
}

int performance_append_io_scales_with_payload() {
    TempDirectory temporary;
    StoreContext context(temporary.path());
    auto store = context.open();
    CHECK(store->enable().ok());
    const auto first = performance_sample(*store, 1, context.clock);
    CHECK(store->append(first).ok());
    const auto first_line = performance_line(first);
    // Size the segment so the last record brings it close to the rotation limit.
    constexpr int count = 97;
    context.limits.max_record_bytes = count * performance_line(
        performance_sample(*store, count, context.clock)).size();
    store.reset();
    store = context.open();
    std::string payload;
    // Isolate appends within one segment from rotation, startup and readback.
    IO_COUNTERS before{}, after{};
    CHECK(GetProcessIoCounters(GetCurrentProcess(), &before));
    for (int i = 2; i <= count; ++i) {
        const auto sample = performance_sample(*store, i, context.clock);
        CHECK(store->append(sample).ok());
        payload += performance_line(sample);
    }
    CHECK(GetProcessIoCounters(GetCurrentProcess(), &after));
    const auto bytes_read = after.ReadTransferCount - before.ReadTransferCount;
    const auto bytes_written = after.WriteTransferCount - before.WriteTransferCount;
    std::cout << "performance append bytes: payload=" << payload.size()
              << " read=" << bytes_read << " written=" << bytes_written << '\n';
    const auto files = performance_files(context.root);
    CHECK(files.size() == 1);
    CHECK(read_bytes(files.front()) == first_line + payload);
    CHECK(payload.size() >= context.limits.max_record_bytes * 9 / 10);
    store.reset();
    store = context.open();
    CHECK(store->read_performance_samples().value.size() == count);
    // Allow incidental process I/O, but not a read/rewrite of every prefix.
    const auto budget = payload.size() * 3 + 4096;
    CHECK(bytes_read <= budget);
    CHECK(bytes_written <= budget);
    return 0;
}

BOOL WINAPI write_partial_then_fail(
    HANDLE file, LPCVOID data, DWORD count, LPDWORD written, LPOVERLAPPED overlap) {
    if (!WriteFile(file, data, count / 2, written, overlap)) return FALSE;
    SetLastError(ERROR_DISK_FULL);
    return FALSE;
}

int append_faults_are_fail_closed_and_restart_safe() {
    TempDirectory temporary;
    StoreContext context(temporary.path());
    auto store = context.open();
    CHECK(store->enable().ok());
    const auto first =
        performance_sample(*store, 1, context.clock);
    CHECK(store->append(first).ok());
    const auto path = performance_files(context.root).front();
    const auto original = read_bytes(path);
    const auto raw_before = store->status().raw_bytes;

    // Leave a real partial line on disk before reporting a failed WriteFile.
    const auto partial = doctor_store_detail::append_file(
        path, original.size(), "partial\n", write_partial_then_fail);
    CHECK(partial.failure == DoctorStoreFailure::DiskFull);
    CHECK(read_bytes(path) == original);
    store.reset();
    store = context.open();
    CHECK(store->read_performance_samples().ok());
    CHECK(store->read_performance_samples().value.size() == 1);

    context.faults.fail_next(
        DoctorIoOperation::AppendRecord,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    const auto injected = store->append(
        performance_sample(*store, 2, context.clock));
    CHECK(injected.failure == DoctorStoreFailure::DiskFull);
    CHECK(store->status().failure == DoctorStoreFailure::DiskFull);
    CHECK(store->status().raw_bytes == raw_before);
    CHECK(read_bytes(path) == original);
    store.reset();
    store = context.open();
    CHECK(store->read_performance_samples().ok());
    CHECK(store->read_performance_samples().value.size() == 1);

    auto next = performance_sample(*store, 2, context.clock);
    const auto reader = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(reader != INVALID_HANDLE_VALUE);
    const auto blocked = store->append(next);
    CHECK(CloseHandle(reader));
    CHECK(blocked.failure == DoctorStoreFailure::PermissionDenied);
    CHECK(blocked.platform_result_code ==
        static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION)));
    CHECK(read_bytes(path) == original);
    CHECK(store->status().raw_bytes == raw_before);
    const auto alias = context.root / L"alias.jsonl";
    CHECK(CreateHardLinkW(alias.c_str(), path.c_str(), nullptr));
    CHECK(!store->append(next).ok());
    CHECK(read_bytes(alias) == original);
    CHECK(DeleteFileW(alias.c_str()));
    CHECK(write_bytes(path, original + "partial"));
    CHECK(!store->append(next).ok());
    CHECK(read_bytes(path) == original + "partial");
    CHECK(store->status().raw_bytes == raw_before);
    CHECK(write_bytes(path, original));
    CHECK(store->append(next).ok());
    CHECK(store->read_performance_samples().value.size() == 2);
    store.reset();
    store = context.open();
    CHECK(store->read_performance_samples().value.size() == 2);
    return 0;
}

int clear_pending_disable_and_owned_files_are_accurate() {
    TempDirectory temporary;
    StoreContext context(temporary.path());
    auto store = context.open();
    CHECK(store->enable().ok());
    CHECK(store->append(
        event_record(*store, 1, context.clock)).ok());
    CHECK(store->append(
        performance_sample(*store, 1, context.clock)).ok());
    CHECK(write_bytes(
        context.root / "records" / "foreign-user.jsonl",
        "foreign canary"));
    const auto foreign = context.root / "records" / "foreign-user.jsonl";
    const auto stage =
        context.root / "records" /
        "doctor-performance-999999.jsonl.tmp";
    CHECK(write_bytes(stage, "owned staging canary"));

    const auto old_epoch = store->status().epoch;
    context.faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    CHECK(store->clear().failure ==
        DoctorStoreFailure::ClearIncomplete);
    CHECK(store->status().epoch == old_epoch + 1);
    CHECK(store->status().pending_clear);
    CHECK(store->read_performance_samples().failure ==
        DoctorStoreFailure::ClearIncomplete);
    CHECK(store->append(
        performance_sample(*store, 1, context.clock)).failure ==
        DoctorStoreFailure::Disabled);
    CHECK(store->clear().ok());
    CHECK(!store->status().pending_clear);
    CHECK(store->read_records().value.empty());
    CHECK(store->read_performance_samples().value.empty());
    CHECK(!fs::exists(stage));
    CHECK(read_bytes(foreign) == "foreign canary");

    CHECK(store->append(
        performance_sample(*store, 1, context.clock)).ok());
    CHECK(store->disable().ok());
    CHECK(store->append(
        performance_sample(*store, 2, context.clock)).failure ==
        DoctorStoreFailure::Disabled);
    CHECK(store->read_performance_samples().value.size() == 1);
    CHECK(store->clear().ok());
    CHECK(read_bytes(foreign) == "foreign canary");
    CHECK(performance_files(context.root).empty());
    return 0;
}

int reparse_resource_is_never_followed_or_deleted() {
    TempDirectory temporary;
    StoreContext context(temporary.path());
    auto store = context.open();
    CHECK(store->enable().ok());
    const auto outside = temporary.path() / "outside-performance";
    std::error_code error;
    CHECK(fs::create_directory(outside, error));
    CHECK(!error);
    const auto sentinel = outside / "sentinel.jsonl";
    const auto sample = performance_sample(*store, 1, context.clock);
    CHECK(write_bytes(sentinel, performance_line(sample)));
    const auto link =
        context.root / "records" /
        "doctor-performance-999999.jsonl";
    const bool linked = create_directory_junction(link, outside);
    const DWORD link_error = linked ? ERROR_SUCCESS : GetLastError();
    if (!linked) {
        std::cerr << "Required performance junction fixture unavailable; "
            "Win32 error " << link_error << '\n';
        return 1;
    }
    store.reset();
    store = context.open();
    const auto read = store->read_performance_samples();
    CHECK(!read.ok());
    CHECK(read_bytes(sentinel) == performance_line(sample));
    CHECK(store->clear().ok());
    const auto attributes = GetFileAttributesW(link.c_str());
    CHECK(attributes != INVALID_FILE_ATTRIBUTES);
    CHECK(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
    CHECK(read_bytes(sentinel) == performance_line(sample));
    return 0;
}

int optional_zip_entry_is_strict_and_windows_are_fixed() {
    TempDirectory temporary;
    StoreContext context(temporary.path());
    auto store = context.open();
    CHECK(store->enable().ok());
    const auto selected = context.clock.wall_utc_ms();
    CHECK(write_bytes(
        context.root / "records" / "foreign-user.jsonl",
        "{\"candidate-code\":\"canary-candidate\",\"input-text\":"
        "\"canary-input\",\"path\":\"private\"}\n"));

    CHECK(store->append(
        event_record(*store, 1, context.clock, selected)).ok());
    auto measured =
        performance_sample(*store, 1, context.clock, selected - 250);
    measured.cpu_delta_100ns = 0;
    CHECK(store->append(measured).ok());
    auto missing =
        performance_sample(*store, 2, context.clock, selected + 250);
    missing.working_set_bytes = 0;
    missing.missing_mask = static_cast<std::uint32_t>(
        DoctorPerformanceMissing::WorkingSet);
    CHECK(store->append(missing).ok());
    CHECK(store->append(performance_sample(
        *store, 3, context.clock, selected - 251)).ok());
    CHECK(store->append(performance_sample(
        *store, 4, context.clock, selected + 251)).ok());

    const auto mark =
        store->mark_issue(selected, DoctorExportWindow{250, 250});
    CHECK(mark.ok());
    const auto snapshot = store->prepare_export(mark.value);
    CHECK(snapshot.ok());
    const auto frozen = read_bytes(snapshot.value.archive);
    std::map<std::string, ZipEntry> entries;
    CHECK(parse_zip(frozen, &entries));
    const std::set<std::string> names{
        "doctor/manifest-v1.json",
        "doctor/mark-v1.json",
        "doctor/events-v1.jsonl",
        "doctor/performance-v1.jsonl",
    };
    std::set<std::string> actual_names;
    for (const auto &entry : entries)
        actual_names.insert(entry.first);
    CHECK(actual_names == names);
    CHECK(entries.at("doctor/events-v1.jsonl").bytes ==
        event_line(event_record(*store, 1, context.clock, selected)));
    CHECK(entries.at("doctor/manifest-v1.json").bytes.find(
        "\"recordCount\":1") != std::string::npos);
    CHECK(entries.at("doctor/manifest-v1.json").bytes.find(
        "performance") == std::string::npos);
    const auto performance_bytes =
        entries.at("doctor/performance-v1.jsonl").bytes;
    CHECK(performance_bytes.back() == '\n');
    const auto decoded =
        DoctorPerformanceCodec::decode_jsonl(performance_bytes);
    CHECK(decoded.failure == DoctorPerformanceFailure::None);
    CHECK(decoded.samples.size() == 2);
    CHECK(decoded.samples[0].cpu_delta_100ns == 0);
    CHECK(decoded.samples[0].cpu_delta_100ns_present());
    CHECK(decoded.samples[1].is_missing(
        DoctorPerformanceMissing::WorkingSet));
    CHECK(performance_bytes.find("candidate") == std::string::npos);
    CHECK(performance_bytes.find("candidate-code") == std::string::npos);
    CHECK(performance_bytes.find("input-text") == std::string::npos);
    CHECK(performance_bytes.find(temporary.path().string()) ==
        std::string::npos);

    CHECK(store->append(performance_sample(
        *store, 5, context.clock, selected)).ok());
    CHECK(read_bytes(snapshot.value.archive) == frozen);
    const auto preview = store->preview_export(snapshot.value);
    CHECK(preview.ok());
    CHECK(preview.value.record_count == 1);
    CHECK(read_bytes(snapshot.value.archive) == frozen);

    context.faults.fail_next(
        DoctorIoOperation::SaveExport,
        DoctorStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    const auto destination = context.root / "saved-performance.zip";
    CHECK(store->save_export(
        snapshot.value, destination).failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(store->read_performance_samples().value.size() == 5);
    CHECK(fs::exists(snapshot.value.archive));
    CHECK(!fs::exists(destination));
    CHECK(store->save_export(snapshot.value, destination).ok());
    CHECK(read_bytes(destination) == frozen);
    CHECK(read_bytes(destination).find("candidate-code") ==
        std::string::npos);

    const auto second_mark = store->mark_issue(selected);
    CHECK(second_mark.ok());
    const auto second = store->prepare_export(second_mark.value);
    CHECK(second.ok());
    const auto raw_before_cancel =
        store->read_performance_samples().value.size();
    CHECK(store->cancel_export(second.value).ok());
    CHECK(!fs::exists(second.value.archive));
    CHECK(store->read_performance_samples().value.size() ==
        raw_before_cancel);
    return 0;
}

int legacy_zip_and_optional_corruption_are_strict() {
    TempDirectory legacy_temporary;
    StoreContext legacy(legacy_temporary.path());
    auto store = legacy.open();
    CHECK(store->enable().ok());
    CHECK(store->append(
        event_record(*store, 1, legacy.clock)).ok());
    const auto legacy_mark =
        store->mark_issue(legacy.clock.wall_utc_ms());
    CHECK(legacy_mark.ok());
    const auto legacy_snapshot =
        store->prepare_export(legacy_mark.value);
    CHECK(legacy_snapshot.ok());
    std::map<std::string, ZipEntry> legacy_entries;
    CHECK(parse_zip(
        read_bytes(legacy_snapshot.value.archive), &legacy_entries));
    CHECK(legacy_entries.size() == 3);
    CHECK(legacy_entries.count("doctor/manifest-v1.json") == 1);
    CHECK(legacy_entries.count("doctor/mark-v1.json") == 1);
    CHECK(legacy_entries.count("doctor/events-v1.jsonl") == 1);

    const auto repo_root =
        fs::absolute(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path())
            .lexically_normal();
    const auto contract = read_bytes(
        repo_root / "shared" / "testdata" / "doctor-v1" /
        "export-contract.zip");
    CHECK(!contract.empty());
    CHECK(write_bytes(legacy_snapshot.value.archive, contract));
    CHECK(store->preview_export(legacy_snapshot.value).ok());
    CHECK(store->cancel_export(legacy_snapshot.value).ok());

    TempDirectory temporary;
    StoreContext context(temporary.path());
    store = context.open();
    CHECK(store->enable().ok());
    const auto sample =
        performance_sample(*store, 1, context.clock);
    CHECK(store->append(sample).ok());
    const auto mark = store->mark_issue(context.clock.wall_utc_ms());
    CHECK(mark.ok());
    const auto snapshot = store->prepare_export(mark.value);
    CHECK(snapshot.ok());
    std::map<std::string, ZipEntry> parsed;
    CHECK(parse_zip(read_bytes(snapshot.value.archive), &parsed));

    auto malformed_line =
        DoctorPerformanceCodec::encode_line(sample).line;
    malformed_line.insert(
        malformed_line.size() - 1,
        ",\"inputText\":\"forbidden-canary\"");
    auto malformed_entries =
        std::vector<doctor_store_detail::ZipEntry>{
            {"doctor/manifest-v1.json",
                parsed.at("doctor/manifest-v1.json").bytes},
            {"doctor/mark-v1.json",
                parsed.at("doctor/mark-v1.json").bytes},
            {"doctor/events-v1.jsonl",
                parsed.at("doctor/events-v1.jsonl").bytes},
            {"doctor/performance-v1.jsonl",
                malformed_line + "\n"},
        };
    CHECK(write_bytes(
        snapshot.value.archive,
        doctor_store_detail::make_zip(malformed_entries)));
    CHECK(!store->preview_export(snapshot.value).ok());
    const auto rejected = context.root / "malformed-resource.zip";
    CHECK(!store->save_export(snapshot.value, rejected).ok());
    CHECK(!fs::exists(rejected));

    CHECK(write_bytes(
        snapshot.value.archive,
        doctor_store_detail::make_zip({
            {"doctor/manifest-v1.json",
                parsed.at("doctor/manifest-v1.json").bytes},
            {"doctor/mark-v1.json",
                parsed.at("doctor/mark-v1.json").bytes},
            {"doctor/events-v1.jsonl",
                parsed.at("doctor/events-v1.jsonl").bytes},
            {"doctor/performance-v1.jsonl",
                DoctorPerformanceCodec::encode_line(sample).line},
        })));
    CHECK(!store->preview_export(snapshot.value).ok());

    auto wrong_epoch = sample;
    ++wrong_epoch.epoch;
    CHECK(write_bytes(
        snapshot.value.archive,
        doctor_store_detail::make_zip({
            {"doctor/manifest-v1.json",
                parsed.at("doctor/manifest-v1.json").bytes},
            {"doctor/mark-v1.json",
                parsed.at("doctor/mark-v1.json").bytes},
            {"doctor/events-v1.jsonl",
                parsed.at("doctor/events-v1.jsonl").bytes},
            {"doctor/performance-v1.jsonl",
                performance_line(wrong_epoch)},
        })));
    CHECK(store->preview_export(snapshot.value).failure ==
        DoctorStoreFailure::EpochMismatch);

    auto outside_window = sample;
    outside_window.wall_utc_ms =
        kStartWallMs + 30'001;
    CHECK(write_bytes(
        snapshot.value.archive,
        doctor_store_detail::make_zip({
            {"doctor/manifest-v1.json",
                parsed.at("doctor/manifest-v1.json").bytes},
            {"doctor/mark-v1.json",
                parsed.at("doctor/mark-v1.json").bytes},
            {"doctor/events-v1.jsonl",
                parsed.at("doctor/events-v1.jsonl").bytes},
            {"doctor/performance-v1.jsonl",
                performance_line(outside_window)},
        })));
    CHECK(!store->preview_export(snapshot.value).ok());

    CHECK(write_bytes(
        snapshot.value.archive,
        doctor_store_detail::make_zip({
            {"doctor/manifest-v1.json",
                parsed.at("doctor/manifest-v1.json").bytes},
            {"doctor/mark-v1.json",
                parsed.at("doctor/mark-v1.json").bytes},
            {"doctor/events-v1.jsonl",
                parsed.at("doctor/events-v1.jsonl").bytes},
            {"doctor/performance.jsonl",
                parsed.at("doctor/performance-v1.jsonl").bytes},
        })));
    CHECK(!store->preview_export(snapshot.value).ok());
    return 0;
}

int neon_shared_cap_partial_failures_are_retryable() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    DoctorStoreLimits generation_limits = DoctorStoreLimits::defaults();
    ManualDoctorClock generation_clock;
    auto sizing_store =
        DoctorStore::open(
            root, kBuild, generation_clock, generation_limits);
    const auto first_event =
        event_line(event_record(
            *sizing_store, 1, generation_clock));
    const auto second_event =
        event_line(event_record(
            *sizing_store, 2, generation_clock));
    const auto first_performance = performance_line(
        performance_sample(
            *sizing_store, 1, generation_clock));
    const auto second_performance = performance_line(
        performance_sample(
            *sizing_store, 2, generation_clock));
    CHECK(!first_event.empty() && !second_event.empty());
    CHECK(!first_performance.empty() && !second_performance.empty());
    generation_limits.max_record_bytes =
        std::max(
            std::max(first_event.size(), second_event.size()),
            std::max(
                first_performance.size(), second_performance.size())) +
        1;
    sizing_store.reset();
    StoreContext context(root, generation_limits);
    auto store = context.open();
    CHECK(store->enable().ok());
    CHECK(store->append(
        event_record(*store, 1, context.clock,
            kStartWallMs)).ok());
    CHECK(store->append(performance_sample(
        *store, 1, context.clock, kStartWallMs + 1)).ok());
    CHECK(store->append(
        event_record(*store, 2, context.clock,
            kStartWallMs + 2)).ok());
    CHECK(store->append(performance_sample(
        *store, 2, context.clock, kStartWallMs + 3)).ok());
    CHECK(event_files(context.root).size() == 2);
    CHECK(performance_files(context.root).size() == 2);
    store.reset();

    const auto events = event_files(context.root);
    const auto resources = performance_files(context.root);
    const std::vector<std::pair<std::int64_t, fs::path>> ordered{
        {kStartWallMs, events[0]},
        {kStartWallMs + 1, resources[0]},
        {kStartWallMs + 2, events[1]},
        {kStartWallMs + 3, resources[1]},
    };
    auto constrained = generation_limits;
    constrained.max_raw_bytes =
        fs::file_size(ordered[2].second) +
        fs::file_size(ordered[3].second);
    ScriptedDoctorIoFaults prune_faults;
    prune_faults.succeed_next(
        DoctorIoOperation::DeleteOldRecord);
    prune_faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    store = DoctorStore::open(
        context.root, kBuild, context.clock, constrained,
        &prune_faults);
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(!fs::exists(ordered[0].second));
    CHECK(fs::exists(ordered[1].second));
    const auto recovered = store->read_records();
    CHECK(recovered.ok());
    CHECK(recovered.value.size() == 1);
    CHECK(!fs::exists(ordered[1].second));
    CHECK(store->status().sequence_gap == 1);
    CHECK(store->status().raw_bytes <= constrained.max_raw_bytes);
    store.reset();

    TempDirectory persist_temporary;
    const auto persist_root = persist_temporary.path() / "store";
    DoctorStoreLimits persist_limits = DoctorStoreLimits::defaults();
    ManualDoctorClock persist_clock;
    auto persist_sizing =
        DoctorStore::open(
            persist_root, kBuild, persist_clock, persist_limits);
    const auto persist_event_size = std::max(
        event_line(event_record(
            *persist_sizing, 1, persist_clock)).size(),
        event_line(event_record(
            *persist_sizing, 2, persist_clock)).size());
    persist_limits.max_record_bytes = persist_event_size + 1;
    persist_sizing.reset();
    auto persist_store = DoctorStore::open(
        persist_root, kBuild, persist_clock, persist_limits);
    CHECK(persist_store->enable().ok());
    CHECK(persist_store->append(
        event_record(*persist_store, 1, persist_clock,
            kStartWallMs)).ok());
    CHECK(persist_store->append(performance_sample(
        *persist_store, 1, persist_clock,
        kStartWallMs + 1)).ok());
    CHECK(persist_store->append(
        event_record(*persist_store, 2, persist_clock,
            kStartWallMs + 2)).ok());
    persist_store.reset();
    const auto retained_event =
        event_files(persist_root).back();
    const auto retained_resource =
        performance_files(persist_root).front();
    persist_limits.max_raw_bytes =
        fs::file_size(retained_event) +
        fs::file_size(retained_resource);
    const auto persist_events_before =
        event_files(persist_root);
    const auto persist_performance_before =
        performance_files(persist_root);
    const auto persist_event_bytes_before =
        path_bytes(persist_events_before);
    const auto persist_performance_bytes_before =
        path_bytes(persist_performance_before);
    const auto persist_control_before =
        read_bytes(
            persist_root / "doctor-control-v1.bin");
    ScriptedDoctorIoFaults persist_faults;
    persist_faults.fail_next(
        DoctorIoOperation::PersistControl,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    persist_store = DoctorStore::open(
        persist_root, kBuild, persist_clock, persist_limits,
        &persist_faults);
    CHECK(persist_store->status().failure ==
        DoctorStoreFailure::DiskFull);
    CHECK(persist_store->status().sequence_gap == 0);
    CHECK(event_files(persist_root) ==
        persist_events_before);
    CHECK(performance_files(persist_root) ==
        persist_performance_before);
    CHECK(path_bytes(persist_events_before) ==
        persist_event_bytes_before);
    CHECK(path_bytes(persist_performance_before) ==
        persist_performance_bytes_before);
    CHECK(read_bytes(
        persist_root / "doctor-control-v1.bin") ==
            persist_control_before);
    persist_store.reset();
    persist_store = DoctorStore::open(
        persist_root, kBuild, persist_clock, persist_limits);
    CHECK(persist_store->status().sequence_gap == 1);
    CHECK(persist_store->read_records().value.size() == 1);
    CHECK(persist_store->read_performance_samples().value.size() == 1);
    return 0;
}

int doctor_control_v1_and_v2_binary_contract() {
    BinaryControlFixture legacy;
    legacy.version = 1;
    legacy.flags = 1;
    legacy.epoch = 17;
    legacy.export_created_ms = 1'764'057'600'001;
    legacy.sequence_gap = 9;
    const auto legacy_bytes = binary_control_bytes(legacy);
    CHECK(legacy_bytes.size() == 52);

    ControlState legacy_control;
    CHECK(decode_control(legacy_bytes, &legacy_control));
    CHECK(legacy_control.enabled);
    CHECK(!legacy_control.pending_clear);
    CHECK(legacy_control.epoch == legacy.epoch);
    CHECK(legacy_control.failure == DoctorStoreFailure::None);
    CHECK(legacy_control.platform_result_code == 0);
    CHECK(legacy_control.export_created_ms ==
        legacy.export_created_ms);
    CHECK(legacy_control.sequence_gap ==
        legacy.sequence_gap);
    CHECK(legacy_control.active_export_name ==
        legacy.active_export_name);

    TempDirectory temporary;
    const auto root = temporary.path() / "legacy-store";
    std::error_code create_error;
    CHECK(fs::create_directories(root, create_error));
    CHECK(!create_error);
    CHECK(write_bytes(
        root / "doctor-control-v1.bin", legacy_bytes));
    ManualDoctorClock clock;
    auto store =
        DoctorStore::open(
            root,
            kBuild,
            clock,
            DoctorStoreLimits::defaults());
    CHECK(store->status().enabled);
    CHECK(store->status().epoch == legacy.epoch);
    CHECK(store->status().sequence_gap == legacy.sequence_gap);
    const auto first_reopen_bytes =
        read_bytes(root / "doctor-control-v1.bin");
    RawControlSnapshot first_reopen_control;
    CHECK(inspect_raw_control(
        first_reopen_bytes, &first_reopen_control));
    CHECK(first_reopen_control.export_created_ms ==
        legacy.export_created_ms);
    CHECK(first_reopen_control.active_export_name ==
        legacy.active_export_name);
    store.reset();
    store =
        DoctorStore::open(
            root,
            kBuild,
            clock,
            DoctorStoreLimits::defaults());
    CHECK(store->status().enabled);
    CHECK(store->status().epoch == legacy.epoch);
    CHECK(store->status().sequence_gap == legacy.sequence_gap);
    const auto second_reopen_bytes =
        read_bytes(root / "doctor-control-v1.bin");
    RawControlSnapshot second_reopen_control;
    CHECK(inspect_raw_control(
        second_reopen_bytes, &second_reopen_control));
    CHECK(second_reopen_control.export_created_ms ==
        legacy.export_created_ms);
    CHECK(second_reopen_control.active_export_name ==
        legacy.active_export_name);

    BinaryControlFixture version_two = legacy;
    version_two.version = 2;
    version_two.pending_event_ordinal = 0;
    version_two.pending_event_count = 0;
    const auto version_two_bytes =
        binary_control_bytes(version_two);
    CHECK(version_two_bytes.size() == 68);
    ControlState version_two_control;
    CHECK(decode_control(
        version_two_bytes, &version_two_control));
    CHECK(version_two_control.enabled ==
        legacy_control.enabled);
    CHECK(version_two_control.epoch ==
        legacy_control.epoch);
    CHECK(version_two_control.sequence_gap ==
        legacy_control.sequence_gap);
    CHECK(version_two_control.export_created_ms ==
        legacy_control.export_created_ms);
    CHECK(version_two_control.active_export_name ==
        legacy_control.active_export_name);
    CHECK(encode_control(version_two_control) ==
        version_two_bytes);

    BinaryControlFixture pending = version_two;
    pending.sequence_gap = 11;
    pending.pending_event_ordinal = 37;
    pending.pending_event_count = 4;
    const auto pending_bytes = binary_control_bytes(pending);
    ControlState pending_control;
    CHECK(decode_control(pending_bytes, &pending_control));
    CHECK(pending_control.enabled);
    CHECK(pending_control.epoch == pending.epoch);
    CHECK(pending_control.sequence_gap ==
        pending.sequence_gap);
    CHECK(pending_control.export_created_ms ==
        pending.export_created_ms);
    CHECK(pending_control.active_export_name ==
        pending.active_export_name);
    CHECK(encode_control(pending_control) == pending_bytes);
    RawControlSnapshot raw;
    CHECK(inspect_raw_control(pending_bytes, &raw));
    CHECK(raw.pending_event_ordinal == 37);
    CHECK(raw.pending_event_count == 4);
    return 0;
}

int malformed_doctor_controls_are_rejected_without_data_loss() {
    StoreContext setup_temp(
        TempDirectory().path() / "store");
    auto seed =
        setup_temp.open();
    CHECK(seed->enable().ok());
    CHECK(seed->append(
        event_record(
            *seed, 1, setup_temp.clock, kStartWallMs)).ok());
    CHECK(seed->append(
        performance_sample(
            *seed, 1, setup_temp.clock, kStartWallMs + 1)).ok());
    const auto root = setup_temp.root;
    const auto epoch = seed->status().epoch;
    const auto events = event_files(root);
    const auto performance = performance_files(root);
    const auto event_data = path_bytes(events);
    const auto performance_data = path_bytes(performance);
    CHECK(events.size() == 1);
    CHECK(performance.size() == 1);
    seed.reset();

    BinaryControlFixture valid;
    valid.version = 2;
    valid.flags = 1;
    valid.epoch = epoch;
    const auto valid_bytes = binary_control_bytes(valid);

    std::string bad_crc = valid_bytes;
    bad_crc[12] ^= 1;

    std::string short_bytes = valid_bytes;
    short_bytes.resize(short_bytes.size() - 1);
    std::string long_bytes = valid_bytes;
    long_bytes.push_back('\0');

    BinaryControlFixture bad_version = valid;
    bad_version.version = 3;
    BinaryControlFixture bad_flags = valid;
    bad_flags.flags = 4;
    BinaryControlFixture ordinal_only = valid;
    ordinal_only.pending_event_ordinal = 1;
    ordinal_only.pending_event_count = 0;
    BinaryControlFixture count_only = valid;
    count_only.pending_event_ordinal = 0;
    count_only.pending_event_count = 1;
    BinaryControlFixture pending_clear = valid;
    pending_clear.flags = 3;
    pending_clear.pending_event_ordinal = 1;
    pending_clear.pending_event_count = 1;
    BinaryControlFixture overflow = valid;
    overflow.sequence_gap =
        std::numeric_limits<std::uint64_t>::max();
    overflow.pending_event_ordinal = 1;
    overflow.pending_event_count = 1;

    const std::vector<std::string> invalid{
        bad_crc,
        short_bytes,
        long_bytes,
        binary_control_bytes(bad_version),
        binary_control_bytes(bad_flags),
        binary_control_bytes(ordinal_only),
        binary_control_bytes(count_only),
        binary_control_bytes(pending_clear),
        binary_control_bytes(overflow),
    };
    for (const auto &bytes : invalid) {
        ControlState decoded;
        CHECK(!decode_control(bytes, &decoded));
        CHECK(write_bytes(
            root / "doctor-control-v1.bin", bytes));
        auto invalid_store = setup_temp.open();
        CHECK(invalid_store->status().failure ==
            DoctorStoreFailure::InvalidSchema);
        const auto records = invalid_store->read_records();
        const auto samples =
            invalid_store->read_performance_samples();
        CHECK(!records.ok());
        CHECK(records.failure ==
            DoctorStoreFailure::InvalidSchema);
        CHECK(!samples.ok());
        CHECK(samples.failure ==
            DoctorStoreFailure::InvalidSchema);
        CHECK(event_files(root) == events);
        CHECK(performance_files(root) == performance);
        CHECK(path_bytes(events) == event_data);
        CHECK(path_bytes(performance) == performance_data);
        CHECK(read_bytes(
            root / "doctor-control-v1.bin") == bytes);
        invalid_store.reset();
    }
    return 0;
}

int cap_first_persist_failure_never_deletes_data() {
    SharedCapFixture same_instance;
    CHECK(same_instance.prepare());
    ScriptedDoctorIoFaults same_faults;
    same_faults.fail_next(
        DoctorIoOperation::PersistControl,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    auto store = same_instance.open(&same_faults);
    CHECK(store->status().enabled);
    CHECK(store->status().failure ==
        DoctorStoreFailure::DiskFull);
    CHECK(store->status().platform_result_code ==
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    CHECK(store->status().sequence_gap == 0);
    CHECK(same_instance.files_unchanged());
    CHECK(read_bytes(
        same_instance.root /
            "doctor-control-v1.bin") ==
        same_instance.control_bytes);
    CHECK(store->read_records().ok());
    CHECK(shared_cap_committed_once(
        same_instance, *store));
    store.reset();
    store = same_instance.open();
    CHECK(shared_cap_committed_once(
        same_instance, *store));

    SharedCapFixture independent_reopen;
    CHECK(independent_reopen.prepare());
    ScriptedDoctorIoFaults reopen_faults;
    reopen_faults.fail_next(
        DoctorIoOperation::PersistControl,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    store = independent_reopen.open(&reopen_faults);
    CHECK(store->status().failure ==
        DoctorStoreFailure::DiskFull);
    CHECK(store->status().sequence_gap == 0);
    CHECK(independent_reopen.files_unchanged());
    CHECK(read_bytes(
        independent_reopen.root /
            "doctor-control-v1.bin") ==
        independent_reopen.control_bytes);
    store.reset();
    store = independent_reopen.open();
    CHECK(shared_cap_committed_once(
        independent_reopen, *store));
    store.reset();
    store = independent_reopen.open();
    CHECK(shared_cap_committed_once(
        independent_reopen, *store));
    return 0;
}

int real_first_persist_directory_barrier_is_retryable() {
    const auto run = [](bool independent_reopen) -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        const auto barrier =
            fixture.root / "doctor-control-v1.bin.tmp";
        std::error_code create_error;
        CHECK(fs::create_directory(
            barrier, create_error));
        CHECK(!create_error);
        CHECK(fs::is_directory(barrier));
        std::error_code empty_error;
        CHECK(fs::is_empty(barrier, empty_error));
        CHECK(!empty_error);

        auto store = fixture.open();
        CHECK(store->status().failure !=
            DoctorStoreFailure::None);
        CHECK(store->status().platform_result_code != 0);
        CHECK(store->status().enabled);
        CHECK(store->status().sequence_gap == 0);
        CHECK(fixture.files_unchanged());
        CHECK(fs::is_directory(barrier));
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") ==
            fixture.control_bytes);

        std::error_code remove_error;
        CHECK(fs::remove(barrier, remove_error));
        CHECK(!remove_error);
        if (independent_reopen) {
            store.reset();
            store = fixture.open();
        } else {
            CHECK(store->read_records().ok());
        }
        CHECK(shared_cap_committed_once(
            fixture, *store));
        store.reset();
        store = fixture.open();
        CHECK(shared_cap_committed_once(
            fixture, *store));
        return 0;
    };
    CHECK(run(false) == 0);
    CHECK(run(true) == 0);
    return 0;
}

int pending_delete_failures_preserve_an_event_until_recovery() {
    const auto injected = [](bool independent_reopen) -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        ScriptedDoctorIoFaults faults;
        faults.fail_next(
            DoctorIoOperation::DeleteOldRecord,
            DoctorStoreFailure::PermissionDenied,
            static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
        auto store = fixture.open(&faults);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(store->status().platform_result_code ==
            static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
        CHECK(store->status().sequence_gap == 0);
        CHECK(fixture.files_unchanged());
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") !=
            fixture.control_bytes);
        if (independent_reopen) {
            store.reset();
            store = fixture.open();
        } else {
            CHECK(store->read_records().ok());
        }
        CHECK(shared_cap_committed_once(
            fixture, *store));
        store.reset();
        store = fixture.open();
        CHECK(shared_cap_committed_once(
            fixture, *store));
        return 0;
    };
    CHECK(injected(false) == 0);
    CHECK(injected(true) == 0);

    const auto locked = [](bool independent_reopen) -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        OwnedNoDeleteShareHandle handle;
        CHECK(handle.open(fixture.events.front()));
        auto store = fixture.open();
        CHECK(store->status().failure !=
            DoctorStoreFailure::None);
        CHECK(store->status().platform_result_code != 0);
        CHECK(store->status().sequence_gap == 0);
        CHECK(fixture.files_unchanged());
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") !=
            fixture.control_bytes);
        if (independent_reopen) {
            store.reset();
            handle.reset();
            store = fixture.open();
        } else {
            handle.reset();
            CHECK(store->read_records().ok());
        }
        CHECK(shared_cap_committed_once(
            fixture, *store));
        store.reset();
        store = fixture.open();
        CHECK(shared_cap_committed_once(
            fixture, *store));
        return 0;
    };
    CHECK(locked(false) == 0);
    CHECK(locked(true) == 0);
    return 0;
}

int pending_bootstrap_after_open_failure() {
    SharedCapFixture fixture;
    CHECK(fixture.prepare());
    CHECK(fixture.events.size() == 2);
    CHECK(fixture.performance.size() == 2);

    auto healthy_limits = fixture.limits;
    healthy_limits.max_raw_bytes =
        DoctorStoreLimits::defaults().max_raw_bytes;
    auto store = DoctorStore::open(
        fixture.root,
        kBuild,
        fixture.clock,
        healthy_limits);
    CHECK(store);
    CHECK(store->status().enabled);
    CHECK(store->status().collecting);
    CHECK(store->status().failure ==
        DoctorStoreFailure::None);
    CHECK(store->status().epoch == fixture.epoch);
    CHECK(store->status().sequence_gap == 0);
    CHECK(store->status().raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(fixture.files_unchanged());

    const auto selected = kStartWallMs + 1;
    const auto mark = store->mark_issue(
        selected, DoctorExportWindow{3, 2});
    CHECK(mark.ok());
    const auto snapshot = store->prepare_export(mark.value);
    CHECK(snapshot.ok());
    const auto archive_bytes =
        read_bytes(snapshot.value.archive);
    const auto archive_size =
        static_cast<std::uint64_t>(
            fs::file_size(snapshot.value.archive));
    CHECK(!archive_bytes.empty());
    CHECK(archive_size == archive_bytes.size());
    CHECK(store->status().failure ==
        DoctorStoreFailure::None);
    CHECK(store->status().raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(store->status().temp_bytes == archive_size);
    CHECK(store->status().temp_bytes > 0);

    std::map<std::string, ZipEntry> archive_entries;
    CHECK(parse_zip(archive_bytes, &archive_entries));
    CHECK(archive_entries.size() == 4);
    const std::set<std::string> archive_names{
        "doctor/manifest-v1.json",
        "doctor/mark-v1.json",
        "doctor/events-v1.jsonl",
        "doctor/performance-v1.jsonl",
    };
    std::set<std::string> actual_archive_names;
    for (const auto &entry : archive_entries)
        actual_archive_names.insert(entry.first);
    CHECK(actual_archive_names == archive_names);
    CHECK(archive_entries.at(
        "doctor/events-v1.jsonl").bytes ==
            fixture.event_bytes.front() +
            fixture.event_bytes.back());
    CHECK(archive_entries.at(
        "doctor/performance-v1.jsonl").bytes ==
            fixture.performance_bytes.front() +
            fixture.performance_bytes.back());
    const auto initial_preview =
        store->preview_export(snapshot.value);
    CHECK(initial_preview.ok());
    CHECK(initial_preview.value.record_count == 2);
    CHECK(initial_preview.value.sequence_gap == 0);

    const auto healthy_control_bytes =
        read_bytes(
            fixture.root / "doctor-control-v1.bin");
    RawControlSnapshot healthy_control;
    CHECK(inspect_raw_control(
        healthy_control_bytes,
        &healthy_control));
    CHECK(healthy_control.version == 2);
    CHECK((healthy_control.flags & 1U) != 0);
    CHECK(healthy_control.epoch == fixture.epoch);
    CHECK(healthy_control.sequence_gap == 0);
    CHECK(healthy_control.pending_event_ordinal == 0);
    CHECK(healthy_control.pending_event_count == 0);
    CHECK(healthy_control.active_export_name ==
        snapshot.value.archive.filename().string());
    CHECK(healthy_control.export_created_ms ==
        fixture.clock.wall_utc_ms());

    const auto first_sample = performance_sample(
        *store, 1, fixture.clock, kStartWallMs + 1);
    const auto second_sample = performance_sample(
        *store, 2, fixture.clock, kStartWallMs + 3);
    const auto third_sample = performance_sample(
        *store, 3, fixture.clock, kStartWallMs + 4);
    CHECK(performance_line(first_sample) ==
        fixture.performance_bytes.front());
    CHECK(performance_line(second_sample) ==
        fixture.performance_bytes.back());
    const auto third_sample_bytes =
        performance_line(third_sample);
    CHECK(!third_sample_bytes.empty());

    const auto first_event_size =
        static_cast<std::uint64_t>(
            fs::file_size(fixture.events.front()));
    const auto second_event_size =
        static_cast<std::uint64_t>(
            fs::file_size(fixture.events.back()));
    const auto first_performance_size =
        static_cast<std::uint64_t>(
            fs::file_size(fixture.performance.front()));
    const auto second_performance_size =
        static_cast<std::uint64_t>(
            fs::file_size(fixture.performance.back()));
    const auto third_sample_size =
        static_cast<std::uint64_t>(
            third_sample_bytes.size());
    const auto retained_after_first_eviction =
        second_event_size +
        first_performance_size +
        second_performance_size;
    const auto retained_after_third_append =
        second_event_size +
        second_performance_size +
        third_sample_size;
    auto tight_limits = healthy_limits;
    tight_limits.max_raw_bytes = std::max(
        retained_after_first_eviction,
        retained_after_third_append);
    const auto seed_raw_bytes =
        owned_raw_bytes(fixture.root);
    CHECK(seed_raw_bytes ==
        first_event_size +
        retained_after_first_eviction);
    CHECK(tight_limits.max_raw_bytes < seed_raw_bytes);
    CHECK(tight_limits.max_raw_bytes <
        retained_after_first_eviction + third_sample_size);
    CHECK(first_event_size <= tight_limits.max_raw_bytes);
    CHECK(second_event_size <= tight_limits.max_raw_bytes);
    CHECK(first_performance_size <= tight_limits.max_raw_bytes);
    CHECK(second_performance_size <= tight_limits.max_raw_bytes);
    CHECK(third_sample_size <= tight_limits.max_raw_bytes);
    store.reset();

    const auto denied_result =
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    ScriptedDoctorIoFaults pending_faults;
    pending_faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        denied_result);
    auto pending_store = DoctorStore::open(
        fixture.root,
        kBuild,
        fixture.clock,
        tight_limits,
        &pending_faults);
    CHECK(pending_store);
    CHECK(pending_store->status().enabled);
    CHECK(pending_store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(pending_store->status().platform_result_code ==
        denied_result);
    CHECK(pending_store->status().epoch == fixture.epoch);
    CHECK(pending_store->status().sequence_gap == 0);
    CHECK(!pending_store->status().collecting);
    CHECK(fs::exists(fixture.events.front()));
    CHECK(read_bytes(fixture.events.front()) ==
        fixture.event_bytes.front());
    CHECK(fixture.files_unchanged());
    CHECK(owned_raw_bytes(fixture.root) == seed_raw_bytes);
    CHECK(read_bytes(snapshot.value.archive) == archive_bytes);
    CHECK(fs::file_size(snapshot.value.archive) == archive_size);
    CHECK(pending_store->status().raw_bytes == seed_raw_bytes);
    CHECK(pending_store->status().temp_bytes == archive_size);
    CHECK(raw_control_has_single_pending(
        fixture.root, fixture.epoch));

    const auto pending_control_bytes =
        read_bytes(
            fixture.root / "doctor-control-v1.bin");
    RawControlSnapshot pending_control;
    CHECK(inspect_raw_control(
        pending_control_bytes, &pending_control));
    CHECK(pending_control_bytes !=
        healthy_control_bytes);
    CHECK(pending_control.version == 2);
    CHECK((pending_control.flags & 1U) != 0);
    CHECK((pending_control.flags & 2U) == 0);
    CHECK(pending_control.epoch == fixture.epoch);
    CHECK(pending_control.sequence_gap == 0);
    CHECK(fixture.events.front().filename().string() ==
        "doctor-record-1.jsonl");
    CHECK(pending_control.pending_event_ordinal == 1);
    CHECK(pending_control.pending_event_count == 1);
    CHECK(pending_control.export_created_ms ==
        healthy_control.export_created_ms);
    CHECK(pending_control.active_export_name ==
        healthy_control.active_export_name);
    pending_store.reset();

    ScriptedDoctorIoFaults reopen_faults;
    reopen_faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        denied_result);
    store = DoctorStore::open(
        fixture.root,
        kBuild,
        fixture.clock,
        tight_limits,
        &reopen_faults);
    CHECK(store);
    CHECK(store->status().enabled);
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(store->status().platform_result_code ==
        denied_result);
    CHECK(store->status().epoch == fixture.epoch);
    CHECK(store->status().sequence_gap == 0);
    CHECK(!store->status().collecting);
    CHECK(fixture.files_unchanged());
    CHECK(owned_raw_bytes(fixture.root) == seed_raw_bytes);
    CHECK(read_bytes(snapshot.value.archive) == archive_bytes);
    CHECK(read_bytes(
        fixture.root / "doctor-control-v1.bin") ==
            pending_control_bytes);

    CHECK(store->enable().ok());
    const auto recovered_status = store->status();
    CHECK(recovered_status.failure ==
        DoctorStoreFailure::None);
    CHECK(recovered_status.collecting);
    CHECK(recovered_status.enabled);
    CHECK(recovered_status.epoch == fixture.epoch);
    CHECK(recovered_status.sequence_gap == 1);
    CHECK(recovered_status.raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(recovered_status.raw_bytes > 0);
    CHECK(recovered_status.temp_bytes == archive_size);
    CHECK(recovered_status.temp_bytes > 0);
    CHECK(!fs::exists(fixture.events.front()));
    CHECK(event_files(fixture.root) ==
        std::vector<fs::path>{fixture.events.back()});
    CHECK(read_bytes(fixture.events.back()) ==
        fixture.event_bytes.back());
    CHECK(performance_files(fixture.root) ==
        fixture.performance);
    CHECK(path_bytes(fixture.performance) ==
        fixture.performance_bytes);
    CHECK(read_bytes(snapshot.value.archive) == archive_bytes);
    RawControlSnapshot recovered_control;
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &recovered_control));
    CHECK(recovered_control.version == 2);
    CHECK(recovered_control.epoch == fixture.epoch);
    CHECK(recovered_control.sequence_gap == 1);
    CHECK(recovered_control.pending_event_ordinal == 0);
    CHECK(recovered_control.pending_event_count == 0);
    CHECK(recovered_control.active_export_name ==
        healthy_control.active_export_name);
    CHECK(recovered_control.export_created_ms ==
        healthy_control.export_created_ms);

    CHECK(store->append(third_sample).ok());
    const auto third_performance_path =
        fixture.performance.front().parent_path() /
        "doctor-performance-3.jsonl";
    const std::vector<fs::path> retained_performance_files{
        fixture.performance.back(),
        third_performance_path,
    };
    CHECK(event_files(fixture.root) ==
        std::vector<fs::path>{fixture.events.back()});
    CHECK(read_bytes(fixture.events.back()) ==
        fixture.event_bytes.back());
    CHECK(!fs::exists(fixture.performance.front()));
    CHECK(performance_files(fixture.root) ==
        retained_performance_files);
    CHECK(read_bytes(fixture.performance.back()) ==
        fixture.performance_bytes.back());
    CHECK(read_bytes(third_performance_path) ==
        third_sample_bytes);
    CHECK(store->status().raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(store->status().raw_bytes <=
        tight_limits.max_raw_bytes);
    CHECK(store->status().temp_bytes == archive_size);
    CHECK(store->status().sequence_gap == 1);

    const auto records = store->read_records();
    CHECK(records.ok());
    CHECK(records.value.size() == 1);
    CHECK(event_line(records.value.front()) ==
        fixture.event_bytes.back());
    const auto samples =
        store->read_performance_samples();
    CHECK(samples.ok());
    CHECK(samples.value.size() == 2);
    CHECK(same_sample(
        samples.value.front(), second_sample));
    CHECK(same_sample(
        samples.value.back(), third_sample));
    CHECK(store->status().raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(store->status().raw_bytes <=
        tight_limits.max_raw_bytes);
    CHECK(store->status().temp_bytes == archive_size);
    CHECK(store->status().sequence_gap == 1);

    CHECK(read_bytes(snapshot.value.archive) ==
        archive_bytes);
    std::map<std::string, ZipEntry> retained_entries;
    CHECK(parse_zip(
        read_bytes(snapshot.value.archive),
        &retained_entries));
    CHECK(retained_entries.size() ==
        archive_entries.size());
    for (const auto &entry : archive_entries) {
        CHECK(retained_entries.at(entry.first).bytes ==
            entry.second.bytes);
        CHECK(retained_entries.at(entry.first).method ==
            entry.second.method);
    }
    const auto retained_preview =
        store->preview_export(snapshot.value);
    CHECK(retained_preview.ok());
    CHECK(retained_preview.value.record_count == 2);
    CHECK(retained_preview.value.sequence_gap == 0);
    const auto second_mark =
        store->mark_issue(kStartWallMs + 4);
    CHECK(second_mark.ok());
    const auto duplicate =
        store->prepare_export(second_mark.value);
    CHECK(duplicate.failure ==
        DoctorStoreFailure::ExportExists);
    CHECK(read_bytes(snapshot.value.archive) ==
        archive_bytes);
    store.reset();

    store = DoctorStore::open(
        fixture.root,
        kBuild,
        fixture.clock,
        tight_limits);
    CHECK(store);
    CHECK(store->status().failure ==
        DoctorStoreFailure::None);
    CHECK(store->status().enabled);
    CHECK(store->status().collecting);
    CHECK(store->status().epoch == fixture.epoch);
    CHECK(store->status().sequence_gap == 1);
    CHECK(store->status().raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(store->status().raw_bytes <=
        tight_limits.max_raw_bytes);
    CHECK(store->status().temp_bytes == archive_size);
    CHECK(event_files(fixture.root) ==
        std::vector<fs::path>{fixture.events.back()});
    CHECK(read_bytes(fixture.events.back()) ==
        fixture.event_bytes.back());
    CHECK(performance_files(fixture.root) ==
        retained_performance_files);
    const auto reopened_records = store->read_records();
    CHECK(reopened_records.ok());
    CHECK(reopened_records.value.size() == 1);
    CHECK(event_line(reopened_records.value.front()) ==
        fixture.event_bytes.back());
    const auto reopened_samples =
        store->read_performance_samples();
    CHECK(reopened_samples.ok());
    CHECK(reopened_samples.value.size() == 2);
    CHECK(same_sample(
        reopened_samples.value.front(), second_sample));
    CHECK(same_sample(
        reopened_samples.value.back(), third_sample));
    CHECK(store->status().raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(store->status().temp_bytes == archive_size);
    CHECK(read_bytes(snapshot.value.archive) ==
        archive_bytes);
    CHECK(store->preview_export(
        snapshot.value).ok());
    return 0;
}

int control_staging_error_does_not_own_later_append_failure() {
    const auto denied_result =
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));

    {
        TempDirectory temporary;
        StoreContext context(temporary.path());
        auto store = context.open();
        CHECK(store->enable().ok());
        CHECK(store->append(
            event_record(
                *store, 1, context.clock,
                kStartWallMs)).ok());
        CHECK(store->append(
            performance_sample(
                *store, 1, context.clock,
                kStartWallMs + 1)).ok());
        const auto event_paths = event_files(context.root);
        const auto performance_paths =
            performance_files(context.root);
        const auto event_data = path_bytes(event_paths);
        const auto performance_data =
            path_bytes(performance_paths);
        context.faults.fail_next(
            DoctorIoOperation::AppendRecord,
            DoctorStoreFailure::PermissionDenied,
            denied_result);
        const auto appended = store->append(
            performance_sample(
                *store, 2, context.clock,
                kStartWallMs + 2));
        CHECK(appended.failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(appended.platform_result_code ==
            denied_result);
        CHECK(event_files(context.root) == event_paths);
        CHECK(performance_files(context.root) ==
            performance_paths);
        CHECK(path_bytes(event_paths) == event_data);
        CHECK(path_bytes(performance_paths) ==
            performance_data);
        const auto read = store->read_records();
        CHECK(read.ok());
        CHECK(read.value.size() == 1);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(store->status().platform_result_code ==
            denied_result);
    }

    SharedCapFixture fixture;
    CHECK(fixture.prepare());
    const auto barrier =
        fixture.root / "doctor-control-v1.bin.tmp";
    std::error_code create_error;
    CHECK(fs::create_directory(
        barrier, create_error));
    CHECK(!create_error);
    CHECK(fs::is_directory(barrier));
    ScriptedDoctorIoFaults faults;
    auto store = fixture.open(&faults);
    CHECK(store);
    CHECK(store->status().enabled);
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(store->status().platform_result_code ==
        denied_result);
    CHECK(store->status().sequence_gap == 0);
    CHECK(fixture.files_unchanged());
    CHECK(read_bytes(
        fixture.root / "doctor-control-v1.bin") ==
            fixture.control_bytes);
    RawControlSnapshot initial_control;
    CHECK(inspect_raw_control(
        fixture.control_bytes, &initial_control));
    CHECK(initial_control.pending_event_ordinal == 0);
    CHECK(initial_control.pending_event_count == 0);

    std::error_code remove_error;
    CHECK(fs::remove(barrier, remove_error));
    CHECK(!remove_error);
    const auto event_paths = event_files(fixture.root);
    const auto performance_paths =
        performance_files(fixture.root);
    const auto event_data = path_bytes(event_paths);
    const auto performance_data =
        path_bytes(performance_paths);
    faults.fail_next(
        DoctorIoOperation::AppendRecord,
        DoctorStoreFailure::PermissionDenied,
        denied_result);
    const auto appended = store->append(
        performance_sample(
            *store, 3, fixture.clock,
            kStartWallMs + 4));
    CHECK(appended.failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(appended.platform_result_code ==
        denied_result);
    CHECK(event_files(fixture.root) == event_paths);
    CHECK(performance_files(fixture.root) ==
        performance_paths);
    CHECK(path_bytes(event_paths) == event_data);
    CHECK(path_bytes(performance_paths) ==
        performance_data);
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(store->status().platform_result_code ==
        denied_result);

    const auto recovered = store->read_records();
    CHECK(recovered.ok());
    CHECK(recovered.value.size() == 1);
    CHECK(event_line(recovered.value.front()) ==
        fixture.event_bytes.back());
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(store->status().platform_result_code ==
        denied_result);
    CHECK(!fs::exists(fixture.events.front()));
    CHECK(!fs::exists(fixture.performance.front()));
    CHECK(store->status().sequence_gap == 1);
    CHECK(store->status().raw_bytes ==
        owned_raw_bytes(fixture.root));
    RawControlSnapshot recovered_control;
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &recovered_control));
    CHECK(recovered_control.epoch == fixture.epoch);
    CHECK(recovered_control.sequence_gap == 1);
    CHECK(recovered_control.pending_event_ordinal == 0);
    CHECK(recovered_control.pending_event_count == 0);
    return 0;
}

int pending_retry_preserves_repaired_tail_state() {
    {
        TempDirectory temporary;
        StoreContext context(temporary.path());
        auto store = context.open();
        CHECK(store->enable().ok());
        const auto event = event_record(
            *store, 1, context.clock,
            kStartWallMs);
        CHECK(store->append(event).ok());
        const auto path =
            event_files(context.root).front();
        const auto prefix = read_bytes(path);
        CHECK(append_bytes(
            path, "{\"schemaVersion\":1,"));
        const auto repaired = store->read_records();
        CHECK(repaired.ok());
        CHECK(repaired.value.size() == 1);
        CHECK(event_line(repaired.value.front()) ==
            prefix);
        CHECK(read_bytes(path) == prefix);
        CHECK(store->status().failure ==
            DoctorStoreFailure::TornTail);
        CHECK(store->status().platform_result_code == 0);
        CHECK(store->status().ignored_lines == 1);
        CHECK(store->read_records().ok());
        CHECK(store->status().failure ==
            DoctorStoreFailure::TornTail);
        CHECK(store->status().ignored_lines == 1);
    }

    SharedCapFixture fixture;
    CHECK(fixture.prepare());
    ScriptedDoctorIoFaults faults;
    faults.succeed_next(
        DoctorIoOperation::PersistControl);
    faults.fail_next(
        DoctorIoOperation::PersistControl,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    auto store = fixture.open(&faults);
    CHECK(store);
    CHECK(store->status().failure ==
        DoctorStoreFailure::DiskFull);
    CHECK(store->status().platform_result_code ==
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    CHECK(store->status().sequence_gap == 0);
    CHECK(!fs::exists(fixture.events.front()));
    CHECK(event_files(fixture.root) ==
        std::vector<fs::path>{fixture.events.back()});
    CHECK(read_bytes(fixture.events.back()) ==
        fixture.event_bytes.back());
    CHECK(path_bytes(fixture.performance) ==
        fixture.performance_bytes);
    CHECK(raw_control_has_single_pending(
        fixture.root, fixture.epoch));

    const auto pending_bytes =
        read_bytes(
            fixture.root / "doctor-control-v1.bin");
    CHECK(append_bytes(
        fixture.events.back(),
        "{\"schemaVersion\":1,"));
    CHECK(read_bytes(fixture.events.back()) ==
        fixture.event_bytes.back() +
        "{\"schemaVersion\":1,");
    faults.fail_next(
        DoctorIoOperation::PersistControl,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    const auto retry = store->read_records();
    CHECK(retry.failure ==
        DoctorStoreFailure::DiskFull);
    CHECK(retry.platform_result_code ==
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    CHECK(read_bytes(fixture.events.back()) ==
        fixture.event_bytes.back());
    CHECK(read_bytes(
        fixture.root / "doctor-control-v1.bin") ==
            pending_bytes);
    CHECK(store->status().failure ==
        DoctorStoreFailure::TornTail);
    CHECK(store->status().platform_result_code == 0);
    CHECK(store->status().ignored_lines == 1);
    CHECK(store->status().sequence_gap == 1);

    const auto recovered = store->read_records();
    CHECK(recovered.ok());
    CHECK(recovered.value.size() == 1);
    CHECK(event_line(recovered.value.front()) ==
        fixture.event_bytes.back());
    RawControlSnapshot recovered_control;
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &recovered_control));
    CHECK(recovered_control.epoch == fixture.epoch);
    CHECK(recovered_control.sequence_gap == 1);
    CHECK(recovered_control.pending_event_ordinal == 0);
    CHECK(recovered_control.pending_event_count == 0);
    CHECK(store->status().sequence_gap == 2);
    CHECK(store->status().ignored_lines == 1);
    CHECK(store->status().failure ==
        DoctorStoreFailure::TornTail);
    CHECK(store->status().platform_result_code == 0);
    return 0;
}

int ttl_failure_durable_gap_survives_reopen() {
    const auto run =
        [](bool fail_persist_control) -> int {
        TempDirectory temporary;
        const auto root = temporary.path() / "store";
        DoctorStoreLimits limits =
            DoctorStoreLimits::defaults();
        limits.max_age_ms = 1'000;
        ManualDoctorClock sizing_clock;
        auto sizing_store =
            DoctorStore::open(
                root, kBuild, sizing_clock, limits);
        const auto first =
            event_line(event_record(
                *sizing_store, 1, sizing_clock,
                kStartWallMs));
        const auto second =
            event_line(event_record(
                *sizing_store, 2, sizing_clock,
                kStartWallMs + 1));
        const auto retained =
            event_line(event_record(
                *sizing_store, 3, sizing_clock,
                kStartWallMs + 1'001));
        CHECK(!first.empty());
        CHECK(!second.empty());
        CHECK(!retained.empty());
        limits.max_record_bytes =
            std::max(
                std::max(first.size(), second.size()),
                retained.size()) +
            1;
        sizing_store.reset();

        StoreContext context(root, limits);
        auto store = context.open();
        CHECK(store->enable().ok());
        const auto first_record = event_record(
            *store, 1, context.clock,
            kStartWallMs);
        const auto second_record = event_record(
            *store, 2, context.clock,
            kStartWallMs + 1);
        const auto retained_record = event_record(
            *store, 3, context.clock,
            kStartWallMs + 1'001);
        CHECK(store->append(first_record).ok());
        CHECK(store->append(second_record).ok());
        CHECK(store->append(retained_record).ok());
        const auto paths = event_files(root);
        CHECK(paths.size() == 3);
        const std::vector<std::string> expected_record_bytes{
            event_line(first_record),
            event_line(second_record),
            event_line(retained_record),
        };
        CHECK(path_bytes(paths) == expected_record_bytes);
        const auto foreign = root / "records" /
            "foreign-user.jsonl";
        const std::string foreign_bytes =
            "foreign canary";
        CHECK(write_bytes(foreign, foreign_bytes));
        const auto epoch = store->status().epoch;

        context.clock.advance(1'002);
        const auto expected_result =
            fail_persist_control
                ? static_cast<std::int32_t>(
                    HRESULT_FROM_WIN32(ERROR_DISK_FULL))
                : static_cast<std::int32_t>(
                    HRESULT_FROM_WIN32(
                        ERROR_ACCESS_DENIED));
        const auto expected_failure =
            fail_persist_control
                ? DoctorStoreFailure::DiskFull
                : DoctorStoreFailure::PermissionDenied;
        if (fail_persist_control) {
            context.faults.fail_next(
                DoctorIoOperation::PersistControl,
                expected_failure,
                expected_result);
        } else {
            context.faults.succeed_next(
                DoctorIoOperation::DeleteOldRecord);
            context.faults.fail_next(
                DoctorIoOperation::DeleteOldRecord,
                expected_failure,
                expected_result);
        }
        const auto failed = store->read_records();
        CHECK(failed.failure == expected_failure);
        CHECK(failed.platform_result_code ==
            expected_result);
        CHECK(read_bytes(foreign) == foreign_bytes);
        CHECK(read_bytes(paths.back()) ==
            event_line(retained_record));
        if (!fail_persist_control) {
            CHECK(!fs::exists(paths.front()));
            CHECK(fs::exists(paths[1]));
        }
        store.reset();

        store = DoctorStore::open(
            root, kBuild, context.clock, limits);
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::None);
        CHECK(store->status().enabled);
        CHECK(store->status().epoch == epoch);
        CHECK(store->status().sequence_gap == 2);
        CHECK(event_files(root) ==
            std::vector<fs::path>{paths.back()});
        CHECK(read_bytes(paths.back()) ==
            event_line(retained_record));
        CHECK(read_bytes(foreign) == foreign_bytes);
        RawControlSnapshot recovered_control;
        CHECK(inspect_raw_control(
            read_bytes(
                root / "doctor-control-v1.bin"),
            &recovered_control));
        CHECK(recovered_control.epoch == epoch);
        CHECK(recovered_control.sequence_gap == 2);
        CHECK(recovered_control.pending_event_ordinal == 0);
        CHECK(recovered_control.pending_event_count == 0);
        const auto read = store->read_records();
        CHECK(read.ok());
        CHECK(read.value.size() == 1);
        CHECK(event_line(read.value.front()) ==
            event_line(retained_record));
        CHECK(store->status().sequence_gap == 2);
        store.reset();

        store = DoctorStore::open(
            root, kBuild, context.clock, limits);
        CHECK(store->status().failure ==
            DoctorStoreFailure::None);
        CHECK(store->status().epoch == epoch);
        CHECK(store->status().sequence_gap == 2);
        CHECK(event_files(root) ==
            std::vector<fs::path>{paths.back()});
        CHECK(read_bytes(foreign) == foreign_bytes);
        CHECK(inspect_raw_control(
            read_bytes(
                root / "doctor-control-v1.bin"),
            &recovered_control));
        CHECK(recovered_control.sequence_gap == 2);
        CHECK(recovered_control.pending_event_ordinal == 0);
        CHECK(recovered_control.pending_event_count == 0);
        return 0;
    };
    CHECK(run(false) == 0);
    CHECK(run(true) == 0);
    return 0;
}

int deferred_bootstrap_retry_uses_current_action_result() {
    const auto denied_result =
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    const auto repaired_tail =
        [&denied_result]() -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        auto healthy_limits = fixture.limits;
        healthy_limits.max_raw_bytes =
            DoctorStoreLimits::defaults().max_raw_bytes;
        auto store = DoctorStore::open(
            fixture.root,
            kBuild,
            fixture.clock,
            healthy_limits);
        CHECK(store);
        FixtureExportSeed export_seed;
        CHECK(prepare_fixture_export(
            *store, &export_seed));
        CHECK(store->status().temp_bytes ==
            export_seed.size);
        store.reset();

        ScriptedDoctorIoFaults initial_faults;
        initial_faults.fail_next(
            DoctorIoOperation::DeleteOldRecord,
            DoctorStoreFailure::PermissionDenied,
            denied_result);
        store = DoctorStore::open(
            fixture.root,
            kBuild,
            fixture.clock,
            fixture.limits,
            &initial_faults);
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        CHECK(fixture.files_unchanged());
        CHECK(read_bytes(
            export_seed.snapshot.archive) ==
                export_seed.bytes);
        store.reset();

        CHECK(append_bytes(
            fixture.events.back(),
            "{\"schemaVersion\":1,"));
        const auto torn_bytes =
            fixture.event_bytes.back() +
            "{\"schemaVersion\":1,";
        CHECK(read_bytes(fixture.events.back()) ==
            torn_bytes);

        ScriptedDoctorIoFaults reopen_faults;
        reopen_faults.fail_next(
            DoctorIoOperation::DeleteOldRecord,
            DoctorStoreFailure::PermissionDenied,
            denied_result);
        store = DoctorStore::open(
            fixture.root,
            kBuild,
            fixture.clock,
            fixture.limits,
            &reopen_faults);
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(store->status().platform_result_code ==
            denied_result);
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        CHECK(fs::exists(fixture.events.front()));
        CHECK(read_bytes(fixture.events.back()) ==
            torn_bytes);

        const auto records = store->read_records();
        CHECK(records.ok());
        CHECK(records.value.size() == 1);
        CHECK(event_line(records.value.front()) ==
            fixture.event_bytes.back());
        CHECK(read_bytes(fixture.events.back()) ==
            fixture.event_bytes.back());
        CHECK(!fs::exists(fixture.events.front()));
        CHECK(store->status().failure ==
            DoctorStoreFailure::TornTail);
        CHECK(store->status().platform_result_code == 0);
        CHECK(store->status().ignored_lines == 1);
        CHECK(store->status().sequence_gap == 2);
        CHECK(!store->status().collecting);

        const auto remaining_events = event_files(
            fixture.root);
        const std::vector<fs::path> expected_events{
            fixture.events.back(),
        };
        CHECK(remaining_events == expected_events);
        const auto samples =
            store->read_performance_samples();
        CHECK(samples.ok());
        CHECK(samples.value.size() == 1);
        CHECK(performance_line(samples.value.front()) ==
            fixture.performance_bytes.back());
        const auto remaining_performance =
            performance_files(fixture.root);
        const std::vector<fs::path> expected_performance{
            fixture.performance.back(),
        };
        CHECK(remaining_performance ==
            expected_performance);
        CHECK(store->status().raw_bytes ==
            owned_raw_bytes(fixture.root));
        CHECK(store->status().raw_bytes <=
            fixture.limits.max_raw_bytes);
        CHECK(store->status().temp_bytes ==
            export_seed.size);
        CHECK(read_bytes(
            export_seed.snapshot.archive) ==
                export_seed.bytes);
        CHECK(store->preview_export(
            export_seed.snapshot).ok());

        const auto repeated = store->read_records();
        CHECK(repeated.ok());
        CHECK(repeated.value.size() == 1);
        CHECK(store->status().failure ==
            DoctorStoreFailure::TornTail);
        CHECK(store->status().ignored_lines == 1);
        RawControlSnapshot control;
        CHECK(inspect_raw_control(
            read_bytes(
                fixture.root / "doctor-control-v1.bin"),
            &control));
        CHECK(control.epoch == fixture.epoch);
        CHECK(control.sequence_gap == 1);
        CHECK(control.pending_event_ordinal == 0);
        CHECK(control.pending_event_count == 0);
        CHECK(control.active_export_name ==
            export_seed.snapshot.archive.filename().string());

        CHECK(store->disable().ok());
        CHECK(!store->status().enabled);
        CHECK(!store->status().collecting);
        return 0;
    };
    const auto transient_retry =
        [&denied_result]() -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        auto healthy_limits = fixture.limits;
        healthy_limits.max_raw_bytes =
            DoctorStoreLimits::defaults().max_raw_bytes;
        auto store = DoctorStore::open(
            fixture.root,
            kBuild,
            fixture.clock,
            healthy_limits);
        CHECK(store);
        FixtureExportSeed export_seed;
        CHECK(prepare_fixture_export(
            *store, &export_seed));
        store.reset();

        ScriptedDoctorIoFaults initial_faults;
        initial_faults.fail_next(
            DoctorIoOperation::DeleteOldRecord,
            DoctorStoreFailure::PermissionDenied,
            denied_result);
        store = DoctorStore::open(
            fixture.root,
            kBuild,
            fixture.clock,
            fixture.limits,
            &initial_faults);
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        store.reset();

        ScriptedDoctorIoFaults reopen_faults;
        reopen_faults.fail_next(
            DoctorIoOperation::DeleteOldRecord,
            DoctorStoreFailure::PermissionDenied,
            denied_result);
        store = DoctorStore::open(
            fixture.root,
            kBuild,
            fixture.clock,
            fixture.limits,
            &reopen_faults);
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));

        reopen_faults.succeed_next(
            DoctorIoOperation::DeleteOldRecord);
        reopen_faults.fail_next(
            DoctorIoOperation::DeleteOldRecord,
            DoctorStoreFailure::PermissionDenied,
            denied_result);
        const auto failed = store->read_records();
        CHECK(failed.failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(failed.platform_result_code ==
            denied_result);
        CHECK(!fs::exists(fixture.events.front()));
        CHECK(performance_files(fixture.root) ==
            fixture.performance);
        RawControlSnapshot first_retry_control;
        CHECK(inspect_raw_control(
            read_bytes(
                fixture.root / "doctor-control-v1.bin"),
            &first_retry_control));
        CHECK(first_retry_control.epoch ==
            fixture.epoch);
        CHECK(first_retry_control.sequence_gap == 1);
        CHECK(first_retry_control.pending_event_ordinal == 0);
        CHECK(first_retry_control.pending_event_count == 0);

        const auto recovered = store->read_records();
        CHECK(recovered.ok());
        CHECK(recovered.value.size() == 1);
        CHECK(event_line(recovered.value.front()) ==
            fixture.event_bytes.back());
        const auto samples =
            store->read_performance_samples();
        CHECK(samples.ok());
        CHECK(samples.value.size() == 1);
        CHECK(performance_line(samples.value.front()) ==
            fixture.performance_bytes.back());
        CHECK(!fs::exists(fixture.performance.front()));
        CHECK(store->status().failure ==
            DoctorStoreFailure::None);
        CHECK(store->status().collecting);
        CHECK(store->status().epoch == fixture.epoch);
        CHECK(store->status().sequence_gap == 1);
        CHECK(store->status().raw_bytes ==
            owned_raw_bytes(fixture.root));
        CHECK(store->status().raw_bytes <=
            fixture.limits.max_raw_bytes);
        CHECK(store->status().temp_bytes ==
            export_seed.size);
        CHECK(read_bytes(
            export_seed.snapshot.archive) ==
                export_seed.bytes);
        CHECK(store->preview_export(
            export_seed.snapshot).ok());
        CHECK(store->enable().ok());

        RawControlSnapshot recovered_control;
        CHECK(inspect_raw_control(
            read_bytes(
                fixture.root / "doctor-control-v1.bin"),
            &recovered_control));
        CHECK(recovered_control.epoch ==
            fixture.epoch);
        CHECK(recovered_control.sequence_gap == 1);
        CHECK(recovered_control.pending_event_ordinal == 0);
        CHECK(recovered_control.pending_event_count == 0);
        CHECK(recovered_control.active_export_name ==
            export_seed.snapshot.archive.filename().string());
        return 0;
    };

    const auto warning_result = repaired_tail();
    const auto retry_result = transient_retry();
    return warning_result == 0 && retry_result == 0
        ? 0
        : 1;
}

int orphan_enumeration_generic_result() {
    class OwnedShareZeroDirectoryHandle final {
    public:
        explicit OwnedShareZeroDirectoryHandle(
            const fs::path &path)
            : handle_(CreateFileW(
                path.c_str(),
                FILE_LIST_DIRECTORY,
                0,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS,
                nullptr)) {}

        ~OwnedShareZeroDirectoryHandle() {
            close();
        }

        bool valid() const noexcept {
            return handle_ != INVALID_HANDLE_VALUE;
        }

        void close() noexcept {
            if (handle_ == INVALID_HANDLE_VALUE)
                return;
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }

    private:
        HANDLE handle_ = INVALID_HANDLE_VALUE;
    };

    const auto denied_result =
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    SharedCapFixture fixture;
    CHECK(fixture.prepare());

    ScriptedDoctorIoFaults setup_faults;
    setup_faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        denied_result);
    auto store = fixture.open(&setup_faults);
    CHECK(store);
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(store->status().platform_result_code ==
        denied_result);
    CHECK(raw_control_has_single_pending(
        fixture.root, fixture.epoch));
    CHECK(fixture.files_unchanged());
    store.reset();

    setup_faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        denied_result);
    store = fixture.open(&setup_faults);
    CHECK(store);
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(store->status().platform_result_code ==
        denied_result);
    CHECK(raw_control_has_single_pending(
        fixture.root, fixture.epoch));
    CHECK(fixture.files_unchanged());
    RawControlSnapshot pending_control;
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &pending_control));
    CHECK(pending_control.active_export_name.empty());

    const auto temp = fixture.root / "temp";
    CHECK(fs::is_directory(temp));
    const auto orphan =
        temp / "doctor-export-dead-beef.zip";
    const auto foreign = temp / "foreign.keep";
    const std::string orphan_bytes = "owned orphan payload";
    const std::string foreign_bytes = "foreign payload";
    CHECK(write_bytes(orphan, orphan_bytes));
    CHECK(write_bytes(foreign, foreign_bytes));

    OwnedShareZeroDirectoryHandle directory_handle(temp);
    CHECK(directory_handle.valid());
    const auto attributes =
        GetFileAttributesW(temp.c_str());
    CHECK(attributes != INVALID_FILE_ATTRIBUTES);
    CHECK((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    CHECK((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0);

    std::error_code enumeration_error;
    {
        fs::directory_iterator probe(
            temp, enumeration_error);
        (void)probe;
    }
    std::cout
        << "PRE orphan-enumeration-generic-result"
        << " category=" << enumeration_error.category().name()
        << " value=" << enumeration_error.value() << '\n';
    CHECK(enumeration_error);
    CHECK(enumeration_error.category() ==
        std::generic_category());
    CHECK(enumeration_error.value() == 22);

    const auto records_while_held =
        store->read_records();
    const auto samples_while_held =
        store->read_performance_samples();
    std::cout
        << "RESULT orphan-enumeration-generic-result"
        << " read-records failure="
        << static_cast<std::int32_t>(
            records_while_held.failure)
        << " platform="
        << records_while_held.platform_result_code << '\n';
    std::cout
        << "RESULT orphan-enumeration-generic-result"
        << " read-performance-samples failure="
        << static_cast<std::int32_t>(
            samples_while_held.failure)
        << " platform="
        << samples_while_held.platform_result_code << '\n';

    CHECK(records_while_held.failure ==
        DoctorStoreFailure::IoError);
    CHECK(records_while_held.platform_result_code ==
        static_cast<std::int32_t>(E_FAIL));
    CHECK(samples_while_held.failure ==
        DoctorStoreFailure::IoError);
    CHECK(samples_while_held.platform_result_code ==
        static_cast<std::int32_t>(E_FAIL));
    const auto failed_status = store->status();
    CHECK(failed_status.failure ==
        DoctorStoreFailure::IoError);
    CHECK(failed_status.platform_result_code ==
        static_cast<std::int32_t>(E_FAIL));
    CHECK(!failed_status.collecting);
    CHECK(failed_status.epoch == fixture.epoch);
    CHECK(fs::exists(orphan));
    CHECK(read_bytes(orphan) == orphan_bytes);
    CHECK(read_bytes(foreign) == foreign_bytes);

    directory_handle.close();
    std::error_code released_error;
    {
        fs::directory_iterator released_probe(
            temp, released_error);
        (void)released_probe;
    }
    CHECK(!released_error);

    CHECK(shared_cap_committed_once(
        fixture, *store));
    CHECK(!fs::exists(orphan));
    CHECK(read_bytes(foreign) == foreign_bytes);
    const auto recovered_status = store->status();
    CHECK(recovered_status.failure ==
        DoctorStoreFailure::None);
    CHECK(recovered_status.platform_result_code == 0);
    CHECK(recovered_status.collecting);
    CHECK(recovered_status.epoch == fixture.epoch);

    CHECK(shared_cap_committed_once(
        fixture, *store));
    CHECK(!fs::exists(orphan));
    CHECK(read_bytes(foreign) == foreign_bytes);
    CHECK(store->status().failure ==
        DoctorStoreFailure::None);
    CHECK(store->status().platform_result_code == 0);
    CHECK(store->status().sequence_gap == 1);
    CHECK(store->status().collecting);
    CHECK(store->status().epoch == fixture.epoch);
    return 0;
}

int append_cleanup_failure_preserves_inner_error_state() {
    const auto denied_result =
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    const auto run_without_warning =
        [&denied_result](bool append_performance) -> int {
        TempDirectory temporary;
        const auto root = temporary.path() / "store";
        DoctorStoreLimits limits =
            DoctorStoreLimits::defaults();
        limits.max_age_ms = 1'000;
        ManualDoctorClock sizing_clock;
        auto sizing_store =
            DoctorStore::open(
                root, kBuild, sizing_clock, limits);
        CHECK(sizing_store);
        const auto first_event =
            event_line(event_record(
                *sizing_store, 1, sizing_clock,
                kStartWallMs));
        const auto second_event =
            event_line(event_record(
                *sizing_store, 2, sizing_clock,
                kStartWallMs + 1'001));
        const auto first_sample =
            performance_line(performance_sample(
                *sizing_store, 1, sizing_clock,
                kStartWallMs + 1'001));
        CHECK(!first_event.empty());
        CHECK(!second_event.empty());
        CHECK(!first_sample.empty());
        limits.max_record_bytes =
            std::max(
                std::max(
                    first_event.size(),
                    second_event.size()),
                first_sample.size()) +
            1;
        sizing_store.reset();

        StoreContext context(root, limits);
        auto store = context.open();
        CHECK(store);
        CHECK(store->enable().ok());
        const auto expired = event_record(
            *store, 1, context.clock,
            kStartWallMs);
        CHECK(store->append(expired).ok());
        const auto expired_path =
            event_files(context.root).front();
        const auto expired_bytes =
            read_bytes(expired_path);
        context.clock.advance(1'001);
        const auto next_event = event_record(
            *store, 2, context.clock,
            context.clock.wall_utc_ms());
        const auto next_sample = performance_sample(
            *store, 1, context.clock,
            context.clock.wall_utc_ms());
        context.faults.fail_next(
            DoctorIoOperation::DeleteOldRecord,
            DoctorStoreFailure::PermissionDenied,
            denied_result);
        const auto appended =
            append_performance
                ? store->append(next_sample)
                : store->append(next_event);
        CHECK(appended.failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(appended.platform_result_code ==
            denied_result);
        CHECK(read_bytes(expired_path) ==
            expired_bytes);
        CHECK(raw_control_has_single_pending(
            context.root, store->status().epoch));

        const auto recovered = store->read_records();
        CHECK(recovered.ok());
        CHECK(recovered.value.empty());
        CHECK(!fs::exists(expired_path));
        CHECK(store->status().failure ==
            DoctorStoreFailure::None);
        CHECK(store->status().platform_result_code == 0);
        CHECK(store->status().collecting);
        CHECK(store->status().sequence_gap == 1);
        CHECK(store->status().raw_bytes ==
            owned_raw_bytes(context.root));
        RawControlSnapshot recovered_control;
        CHECK(inspect_raw_control(
            read_bytes(
                context.root / "doctor-control-v1.bin"),
            &recovered_control));
        CHECK(recovered_control.sequence_gap == 1);
        CHECK(recovered_control.pending_event_ordinal == 0);
        CHECK(recovered_control.pending_event_count == 0);

        if (append_performance) {
            CHECK(store->append(next_sample).ok());
            const auto samples =
                store->read_performance_samples();
            CHECK(samples.ok());
            CHECK(samples.value.size() == 1);
            CHECK(same_sample(
                samples.value.front(), next_sample));
            CHECK(performance_files(
                context.root).size() == 1);
        } else {
            CHECK(store->append(next_event).ok());
            const auto records =
                store->read_records();
            CHECK(records.ok());
            CHECK(records.value.size() == 1);
            CHECK(event_line(records.value.front()) ==
                event_line(next_event));
            CHECK(event_files(context.root).size() == 1);
        }
        CHECK(store->status().failure ==
            DoctorStoreFailure::None);
        CHECK(store->status().collecting);
        CHECK(store->status().sequence_gap == 1);
        CHECK(store->status().raw_bytes ==
            owned_raw_bytes(context.root));
        return 0;
    };
    const auto repaired_tail =
        []() -> int {
        TempDirectory temporary;
        const auto root = temporary.path() / "store";
        DoctorStoreLimits limits =
            DoctorStoreLimits::defaults();
        limits.max_age_ms = 1'000;
        ManualDoctorClock sizing_clock;
        auto sizing_store =
            DoctorStore::open(
                root, kBuild, sizing_clock, limits);
        CHECK(sizing_store);
        const auto first =
            event_line(event_record(
                *sizing_store, 1, sizing_clock,
                kStartWallMs));
        const auto second =
            event_line(event_record(
                *sizing_store, 2, sizing_clock,
                kStartWallMs + 1'000));
        const auto third =
            event_line(event_record(
                *sizing_store, 3, sizing_clock,
                kStartWallMs + 1'002));
        CHECK(!first.empty());
        CHECK(!second.empty());
        CHECK(!third.empty());
        limits.max_record_bytes =
            std::max(
                std::max(first.size(), second.size()),
                third.size()) +
            1;
        sizing_store.reset();

        StoreContext context(root, limits);
        auto store = context.open();
        CHECK(store);
        CHECK(store->enable().ok());
        const auto first_record = event_record(
            *store, 1, context.clock,
            kStartWallMs);
        CHECK(store->append(first_record).ok());
        context.clock.advance(1'000);
        const auto retained_record = event_record(
            *store, 2, context.clock,
            kStartWallMs + 1'000);
        CHECK(store->append(retained_record).ok());
        const auto paths = event_files(context.root);
        CHECK(paths.size() == 2);
        const auto retained_prefix =
            read_bytes(paths.back());
        CHECK(retained_prefix ==
            event_line(retained_record));
        CHECK(append_bytes(
            paths.back(),
            "{\"schemaVersion\":1,"));
        CHECK(read_bytes(paths.back()) ==
            retained_prefix +
            "{\"schemaVersion\":1,");
        context.clock.advance(2);

        context.faults.succeed_next(
            DoctorIoOperation::PersistControl);
        context.faults.fail_next(
            DoctorIoOperation::PersistControl,
            DoctorStoreFailure::DiskFull,
            static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
        const auto appended = store->append(
            event_record(
                *store, 3, context.clock,
                kStartWallMs + 1'002));
        CHECK(appended.failure ==
            DoctorStoreFailure::DiskFull);
        CHECK(appended.platform_result_code ==
            static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
        CHECK(!fs::exists(paths.front()));
        CHECK(read_bytes(paths.back()) ==
            retained_prefix);
        CHECK(raw_control_has_single_pending(
            context.root, store->status().epoch));
        CHECK(store->status().failure ==
            DoctorStoreFailure::TornTail);
        CHECK(store->status().platform_result_code == 0);
        CHECK(store->status().ignored_lines == 1);
        CHECK(store->status().sequence_gap == 1);

        const auto recovered =
            store->read_records();
        CHECK(recovered.ok());
        CHECK(recovered.value.size() == 1);
        CHECK(event_line(recovered.value.front()) ==
            retained_prefix);
        CHECK(read_bytes(paths.back()) ==
            retained_prefix);
        CHECK(store->status().failure ==
            DoctorStoreFailure::TornTail);
        CHECK(store->status().platform_result_code == 0);
        CHECK(store->status().ignored_lines == 1);
        CHECK(store->status().sequence_gap == 2);
        CHECK(!store->status().collecting);
        RawControlSnapshot control;
        CHECK(inspect_raw_control(
            read_bytes(
                context.root / "doctor-control-v1.bin"),
            &control));
        CHECK(control.sequence_gap == 1);
        CHECK(control.pending_event_ordinal == 0);
        CHECK(control.pending_event_count == 0);
        return 0;
    };

    const auto event_result =
        run_without_warning(false);
    const auto performance_result =
        run_without_warning(true);
    const auto tail_result =
        repaired_tail();
    return event_result == 0 &&
        performance_result == 0 &&
        tail_result == 0
        ? 0
        : 1;
}

int staging_slot_preserves_parallel_cleanup_and_epoch_failure() {
    const auto denied_result =
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    const auto isolated_cleanup =
        [&denied_result]() -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        const auto record_stage =
            fixture.root / "records" /
            "doctor-record-99.jsonl.tmp";
        std::error_code error;
        CHECK(fs::create_directory(
            record_stage, error));
        CHECK(!error);
        CHECK(fs::is_directory(record_stage));

        auto store = fixture.open();
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(store->status().platform_result_code ==
            denied_result);
        CHECK(!store->status().collecting);
        CHECK(fs::is_directory(record_stage));
        CHECK(store->status().sequence_gap == 1);
        const auto records = store->read_records();
        CHECK(records.ok());
        CHECK(records.value.size() == 1);
        CHECK(event_line(records.value.front()) ==
            fixture.event_bytes.back());
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(store->status().platform_result_code ==
            denied_result);
        CHECK(!store->status().collecting);
        CHECK(fs::is_directory(record_stage));
        CHECK(!fs::exists(fixture.performance.front()));
        CHECK(read_bytes(
            fixture.performance.back()) ==
                fixture.performance_bytes.back());
        CHECK(store->status().raw_bytes ==
            owned_raw_bytes(fixture.root));
        RawControlSnapshot control;
        CHECK(inspect_raw_control(
            read_bytes(
                fixture.root / "doctor-control-v1.bin"),
            &control));
        CHECK(control.sequence_gap == 1);
        CHECK(control.pending_event_ordinal == 0);
        CHECK(control.pending_event_count == 0);
        return 0;
    };
    const auto overlapping_cleanup =
        [&denied_result]() -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        const auto control_stage =
            fixture.root / "doctor-control-v1.bin.tmp";
        const auto record_stage =
            fixture.root / "records" /
            "doctor-record-99.jsonl.tmp";
        std::error_code error;
        CHECK(fs::create_directory(
            control_stage, error));
        CHECK(!error);
        CHECK(fs::create_directory(
            record_stage, error));
        CHECK(!error);
        CHECK(fs::is_directory(control_stage));
        CHECK(fs::is_directory(record_stage));

        auto store = fixture.open();
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(store->status().platform_result_code ==
            denied_result);
        CHECK(!store->status().collecting);
        CHECK(store->status().sequence_gap == 0);
        CHECK(fixture.files_unchanged());
        CHECK(fs::is_directory(control_stage));
        CHECK(fs::is_directory(record_stage));
        CHECK(read_bytes(
            fixture.root / "doctor-control-v1.bin") ==
                fixture.control_bytes);

        error.clear();
        CHECK(fs::remove(control_stage, error));
        CHECK(!error);
        const auto records = store->read_records();
        CHECK(records.ok());
        CHECK(records.value.size() == 1);
        CHECK(event_line(records.value.front()) ==
            fixture.event_bytes.back());
        CHECK(!fs::exists(control_stage));
        CHECK(fs::is_directory(record_stage));
        CHECK(!fs::exists(fixture.events.front()));
        CHECK(!fs::exists(fixture.performance.front()));
        CHECK(read_bytes(
            fixture.performance.back()) ==
                fixture.performance_bytes.back());
        CHECK(store->status().failure ==
            DoctorStoreFailure::PermissionDenied);
        CHECK(store->status().platform_result_code ==
            denied_result);
        CHECK(!store->status().collecting);
        CHECK(store->status().sequence_gap == 1);
        CHECK(store->status().raw_bytes ==
            owned_raw_bytes(fixture.root));
        CHECK(store->status().raw_bytes <=
            fixture.limits.max_raw_bytes);
        RawControlSnapshot control;
        CHECK(inspect_raw_control(
            read_bytes(
                fixture.root / "doctor-control-v1.bin"),
            &control));
        CHECK(control.epoch == fixture.epoch);
        CHECK(control.sequence_gap == 1);
        CHECK(control.pending_event_ordinal == 0);
        CHECK(control.pending_event_count == 0);
        return 0;
    };
    const auto epoch_control =
        []() -> int {
        TempDirectory temporary;
        StoreContext context(temporary.path());
        auto store = context.open();
        CHECK(store);
        CHECK(store->enable().ok());
        CHECK(store->append(
            event_record(
                *store, 1, context.clock,
                kStartWallMs)).ok());
        const auto paths = event_files(context.root);
        CHECK(paths.size() == 1);
        const auto original =
            read_bytes(paths.front());
        const auto epoch = store->status().epoch;
        const auto disk_full =
            static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_DISK_FULL));
        context.faults.fail_next(
            DoctorIoOperation::CommitEpoch,
            DoctorStoreFailure::DiskFull,
            disk_full);
        const auto cleared = store->clear();
        CHECK(cleared.failure ==
            DoctorStoreFailure::EpochCommitFailed);
        CHECK(cleared.platform_result_code ==
            disk_full);
        CHECK(store->status().failure ==
            DoctorStoreFailure::EpochCommitFailed);
        CHECK(read_bytes(paths.front()) == original);
        store.reset();

        const auto control_stage =
            context.root / "doctor-control-v1.bin.tmp";
        std::error_code error;
        CHECK(fs::create_directory(
            control_stage, error));
        CHECK(!error);
        store = context.open();
        CHECK(store);
        CHECK(store->status().failure ==
            DoctorStoreFailure::EpochCommitFailed);
        CHECK(store->status().platform_result_code ==
            disk_full);
        CHECK(store->status().epoch == epoch);
        CHECK(!store->status().enabled);
        CHECK(!store->status().collecting);
        CHECK(!store->status().has_retained_range);
        CHECK(fs::is_directory(control_stage));
        CHECK(read_bytes(paths.front()) == original);

        const auto read = store->read_records();
        CHECK(read.failure ==
            DoctorStoreFailure::EpochCommitFailed);
        CHECK(read.platform_result_code == disk_full);
        CHECK(store->status().failure ==
            DoctorStoreFailure::EpochCommitFailed);
        CHECK(!store->status().has_retained_range);
        return 0;
    };

    const auto isolated_result =
        isolated_cleanup();
    const auto overlap_result =
        overlapping_cleanup();
    const auto epoch_result =
        epoch_control();
    return isolated_result == 0 &&
        overlap_result == 0 &&
        epoch_result == 0
        ? 0
        : 1;
}

int second_control_persist_failures_are_transactional() {
    const auto injected = [](bool independent_reopen) -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        ScriptedDoctorIoFaults faults;
        faults.succeed_next(
            DoctorIoOperation::PersistControl);
        faults.fail_next(
            DoctorIoOperation::PersistControl,
            DoctorStoreFailure::DiskFull,
            static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
        auto store = fixture.open(&faults);
        CHECK(store->status().failure ==
            DoctorStoreFailure::DiskFull);
        CHECK(store->status().platform_result_code ==
            static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
        CHECK(store->status().sequence_gap == 0);
        CHECK(!fs::exists(fixture.events.front()));
        CHECK(read_bytes(fixture.events.back()) ==
            fixture.event_bytes.back());
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") !=
            fixture.control_bytes);
        if (independent_reopen) {
            store.reset();
            store = fixture.open();
        } else {
            CHECK(store->read_records().ok());
        }
        CHECK(shared_cap_committed_once(
            fixture, *store));
        const auto committed_control = read_bytes(
            fixture.root / "doctor-control-v1.bin");
        CHECK(store->read_records().ok());
        CHECK(store->status().sequence_gap == 1);
        store.reset();
        store = fixture.open();
        CHECK(shared_cap_committed_once(
            fixture, *store));
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") ==
            committed_control);
        return 0;
    };
    CHECK(injected(false) == 0);
    CHECK(injected(true) == 0);

    const auto real_barrier =
        [](bool independent_reopen) -> int {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        SecondPersistDirectoryBarrier faults(
            fixture.root / "doctor-control-v1.bin.tmp");
        auto store = fixture.open(&faults);
        CHECK(faults.persist_calls() == 2);
        CHECK(faults.created());
        CHECK(!faults.creation_error());
        CHECK(store->status().failure !=
            DoctorStoreFailure::None);
        CHECK(store->status().platform_result_code != 0);
        CHECK(store->status().sequence_gap == 0);
        CHECK(!fs::exists(fixture.events.front()));
        CHECK(read_bytes(fixture.events.back()) ==
            fixture.event_bytes.back());
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        if (independent_reopen)
            store.reset();
        CHECK(faults.release());
        if (independent_reopen)
            store = fixture.open();
        else
            CHECK(store->read_records().ok());
        CHECK(shared_cap_committed_once(
            fixture, *store));
        const auto committed_control = read_bytes(
            fixture.root / "doctor-control-v1.bin");
        CHECK(store->read_records().ok());
        CHECK(store->status().sequence_gap == 1);
        store.reset();
        store = fixture.open();
        CHECK(shared_cap_committed_once(
            fixture, *store));
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") ==
            committed_control);
        return 0;
    };
    CHECK(real_barrier(false) == 0);
    CHECK(real_barrier(true) == 0);
    return 0;
}

int postcommit_bootstrap_scan_owner_recovers_status() {
    class RenameRecordsBeforePersist final : public DoctorIoFaults {
    public:
        RenameRecordsBeforePersist(
            fs::path records_directory,
            fs::path unavailable_directory,
            fs::path pending_event)
            : records_directory_(std::move(records_directory)),
              unavailable_directory_(std::move(unavailable_directory)),
              pending_event_(std::move(pending_event)) {}

        ~RenameRecordsBeforePersist() override {
            if (!renamed_)
                return;
            std::error_code error;
            fs::rename(
                unavailable_directory_, records_directory_, error);
        }

        std::optional<DoctorIoFault> before(
            DoctorIoOperation operation) override {
            if (operation != DoctorIoOperation::PersistControl ||
                attempted_)
                return std::nullopt;
            attempted_ = true;
            std::error_code error;
            const bool records_ready =
                fs::is_directory(records_directory_, error);
            if (error)
                return std::nullopt;
            const bool temp_ready = fs::is_directory(
                records_directory_.parent_path() / "temp", error);
            tree_ready_ =
                !error && records_ready && temp_ready;
            if (!tree_ready_)
                return std::nullopt;
            pending_event_deleted_ =
                !fs::exists(pending_event_, error);
            if (error || !pending_event_deleted_)
                return std::nullopt;
            fs::rename(
                records_directory_,
                unavailable_directory_,
                error);
            renamed_ = !error;
            return std::nullopt;
        }

        bool attempted() const noexcept {
            return attempted_;
        }

        bool tree_ready() const noexcept {
            return tree_ready_;
        }

        bool pending_event_deleted() const noexcept {
            return pending_event_deleted_;
        }

        bool renamed() const noexcept {
            return renamed_;
        }

        bool restore() {
            if (!renamed_)
                return false;
            std::error_code error;
            fs::rename(
                unavailable_directory_,
                records_directory_,
                error);
            if (error)
                return false;
            renamed_ = false;
            return true;
        }

    private:
        fs::path records_directory_;
        fs::path unavailable_directory_;
        fs::path pending_event_;
        bool attempted_ = false;
        bool tree_ready_ = false;
        bool pending_event_deleted_ = false;
        bool renamed_ = false;
    };

    SharedCapFixture fixture;
    CHECK(fixture.prepare());
    ScriptedDoctorIoFaults pending_faults;
    pending_faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    auto pending_store = fixture.open(&pending_faults);
    CHECK(pending_store);
    CHECK(pending_store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(raw_control_has_single_pending(
        fixture.root, fixture.epoch));
    CHECK(fs::exists(fixture.events.front()));
    pending_store.reset();

    const auto records_directory =
        fixture.root / "records";
    const auto unavailable_directory =
        fixture.root /
        "records-postcommit-bootstrap-scan-owner";
    RenameRecordsBeforePersist faults(
        records_directory,
        unavailable_directory,
        fixture.events.front());
    auto store = fixture.open(&faults);
    CHECK(store);
    CHECK(faults.attempted());
    CHECK(faults.tree_ready());
    CHECK(faults.pending_event_deleted());
    CHECK(faults.renamed());
    CHECK(!fs::exists(records_directory));
    CHECK(fs::is_directory(unavailable_directory));
    CHECK(store->status().failure ==
        DoctorStoreFailure::IoError);
    CHECK(!store->status().collecting);
    RawControlSnapshot committed_control;
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &committed_control));
    CHECK(committed_control.version == 2);
    CHECK(committed_control.epoch == fixture.epoch);
    CHECK(committed_control.sequence_gap == 1);
    CHECK(committed_control.pending_event_ordinal == 0);
    CHECK(committed_control.pending_event_count == 0);

    CHECK(faults.restore());
    CHECK(fs::is_directory(records_directory));
    CHECK(!fs::exists(unavailable_directory));
    const auto records = store->read_records();
    CHECK(records.ok());
    CHECK(records.value.size() == 1);
    CHECK(event_line(records.value.front()) ==
        fixture.event_bytes.back());
    CHECK(event_files(fixture.root) ==
        std::vector<fs::path>{fixture.events.back()});
    CHECK(read_bytes(fixture.events.back()) ==
        fixture.event_bytes.back());
    CHECK(performance_files(fixture.root) ==
        std::vector<fs::path>{fixture.performance.back()});
    const auto recovered = store->status();
    CHECK(recovered.enabled);
    CHECK(recovered.epoch == fixture.epoch);
    CHECK(recovered.sequence_gap == 1);
    CHECK(recovered.raw_bytes ==
        owned_raw_bytes(fixture.root));
    CHECK(recovered.raw_bytes <= fixture.limits.max_raw_bytes);
    CHECK(recovered.has_retained_range);
    CHECK(recovered.oldest_retained_ms == kStartWallMs + 2);
    CHECK(recovered.newest_retained_ms == kStartWallMs + 3);
    CHECK(recovered.failure == DoctorStoreFailure::None);
    CHECK(recovered.collecting);
    return 0;
}

int unresolved_pending_blocks_incomplete_reads_and_appends() {
    {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        OwnedNoDeleteShareHandle handle;
        CHECK(handle.open(fixture.events.front()));
        auto store = fixture.open();
        CHECK(store->status().failure !=
            DoctorStoreFailure::None);
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        const auto held_failure = store->status().failure;
        const auto held_platform =
            store->status().platform_result_code;
        const auto held_control = read_bytes(
            fixture.root / "doctor-control-v1.bin");

        const auto records = store->read_records();
        const auto samples =
            store->read_performance_samples();
        const auto appended = store->append(
            event_record(
                *store, 3, fixture.clock,
                kStartWallMs + 4));
        CHECK(!records.ok());
        CHECK(records.failure == held_failure);
        CHECK(records.platform_result_code ==
            held_platform);
        CHECK(!samples.ok());
        CHECK(samples.failure == held_failure);
        CHECK(samples.platform_result_code ==
            held_platform);
        CHECK(!appended.ok());
        CHECK(appended.failure == held_failure);
        CHECK(appended.platform_result_code ==
            held_platform);
        CHECK(fixture.files_unchanged());
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") ==
            held_control);
        handle.reset();
        CHECK(store->read_records().ok());
        CHECK(shared_cap_committed_once(
            fixture, *store));
    }

    {
        SharedCapFixture fixture;
        CHECK(fixture.prepare());
        SecondPersistDirectoryBarrier faults(
            fixture.root / "doctor-control-v1.bin.tmp");
        auto store = fixture.open(&faults);
        CHECK(faults.persist_calls() == 2);
        CHECK(faults.created());
        CHECK(store->status().failure !=
            DoctorStoreFailure::None);
        CHECK(store->status().sequence_gap == 0);
        CHECK(raw_control_has_single_pending(
            fixture.root, fixture.epoch));
        const auto held_failure = store->status().failure;
        const auto held_platform =
            store->status().platform_result_code;
        const auto held_control = read_bytes(
            fixture.root / "doctor-control-v1.bin");
        const auto held_events = event_files(fixture.root);
        const auto held_performance =
            performance_files(fixture.root);
        const auto held_event_bytes =
            path_bytes(held_events);
        const auto held_performance_bytes =
            path_bytes(held_performance);

        const auto records = store->read_records();
        const auto samples =
            store->read_performance_samples();
        const auto appended = store->append(
            event_record(
                *store, 3, fixture.clock,
                kStartWallMs + 4));
        CHECK(!records.ok());
        CHECK(records.failure == held_failure);
        CHECK(records.platform_result_code ==
            held_platform);
        CHECK(!samples.ok());
        CHECK(samples.failure == held_failure);
        CHECK(samples.platform_result_code ==
            held_platform);
        CHECK(!appended.ok());
        CHECK(appended.failure == held_failure);
        CHECK(appended.platform_result_code ==
            held_platform);
        CHECK(event_files(fixture.root) == held_events);
        CHECK(performance_files(fixture.root) ==
            held_performance);
        CHECK(path_bytes(held_events) ==
            held_event_bytes);
        CHECK(path_bytes(held_performance) ==
            held_performance_bytes);
        CHECK(read_bytes(
            fixture.root /
                "doctor-control-v1.bin") ==
            held_control);
        CHECK(faults.release());
        CHECK(store->read_records().ok());
        CHECK(shared_cap_committed_once(
            fixture, *store));
    }
    return 0;
}

int pending_eviction_is_cleared_with_a_new_epoch() {
    SharedCapFixture fixture;
    CHECK(fixture.prepare());
    ScriptedDoctorIoFaults faults;
    faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    auto store = fixture.open(&faults);
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    CHECK(raw_control_has_single_pending(
        fixture.root, fixture.epoch));
    const auto old_candidate = fixture.events.front();
    const auto old_event_path_bytes =
        read_bytes(old_candidate);
    const auto foreign =
        fixture.root / "records" / "doctor-foreign.jsonl";
    const std::string foreign_bytes =
        "{\"owned\":\"by-someone-else\"}\n";
    CHECK(write_bytes(foreign, foreign_bytes));

    CHECK(store->clear().ok());
    CHECK(store->status().enabled);
    CHECK(store->status().collecting);
    CHECK(store->status().epoch > fixture.epoch);
    CHECK(store->status().sequence_gap == 0);
    CHECK(store->status().failure ==
        DoctorStoreFailure::None);
    CHECK(event_files(fixture.root).empty());
    CHECK(performance_files(fixture.root).empty());
    CHECK(fs::exists(foreign));
    CHECK(read_bytes(foreign) == foreign_bytes);
    RawControlSnapshot cleared;
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &cleared));
    CHECK(cleared.version == 2);
    CHECK((cleared.flags & 2U) == 0);
    CHECK(cleared.sequence_gap == 0);
    CHECK(cleared.pending_event_ordinal == 0);
    CHECK(cleared.pending_event_count == 0);

    const auto new_epoch = store->status().epoch;
    store.reset();
    store = fixture.open();
    CHECK(store->status().enabled);
    CHECK(store->status().collecting);
    CHECK(store->status().epoch == new_epoch);
    CHECK(store->status().sequence_gap == 0);
    CHECK(event_files(fixture.root).empty());
    CHECK(performance_files(fixture.root).empty());
    CHECK(read_bytes(foreign) == foreign_bytes);
    CHECK(store->enable().ok());
    const auto replacement =
        event_record(
            *store, 1, fixture.clock,
            kStartWallMs + 10);
    const auto replacement_bytes = event_line(replacement);
    CHECK(!replacement_bytes.empty());
    CHECK(store->append(replacement).ok());
    const auto replacements =
        event_files(fixture.root);
    CHECK(replacements.size() == 1);
    CHECK(replacements.front() == old_candidate);
    CHECK(read_bytes(replacements.front()) ==
        replacement_bytes);
    CHECK(read_bytes(old_candidate) !=
        old_event_path_bytes);
    CHECK(store->read_records().ok());
    CHECK(store->read_records().value.size() == 1);
    CHECK(store->status().sequence_gap == 0);
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &cleared));
    CHECK(cleared.version == 2);
    CHECK(cleared.epoch == new_epoch);
    CHECK(cleared.sequence_gap == 0);
    CHECK(cleared.pending_event_ordinal == 0);
    CHECK(cleared.pending_event_count == 0);

    store.reset();
    store = fixture.open();
    CHECK(store->status().enabled);
    CHECK(store->status().epoch == new_epoch);
    CHECK(store->status().sequence_gap == 0);
    CHECK(event_files(fixture.root) == replacements);
    CHECK(read_bytes(old_candidate) ==
        replacement_bytes);
    CHECK(read_bytes(foreign) == foreign_bytes);
    CHECK(store->read_records().ok());
    CHECK(store->read_records().value.size() == 1);
    CHECK(inspect_raw_control(
        read_bytes(
            fixture.root / "doctor-control-v1.bin"),
        &cleared));
    CHECK(cleared.sequence_gap == 0);
    CHECK(cleared.pending_event_ordinal == 0);
    CHECK(cleared.pending_event_count == 0);
    return 0;
}

int neon_performance_retention_failures_are_authoritative() {
    TempDirectory sizing_temporary;
    ManualDoctorClock sizing_clock;
    auto sizing_store =
        DoctorStore::open(
            sizing_temporary.path() / "store",
            kBuild,
            sizing_clock);
    const auto sample_line_size =
        performance_line(performance_sample(
            *sizing_store, 1, sizing_clock)).size();
    sizing_store.reset();
    DoctorStoreLimits limits = DoctorStoreLimits::defaults();
    limits.max_age_ms = 1'000;
    limits.max_record_bytes = sample_line_size * 2 + 1;
    TempDirectory temporary;
    StoreContext context(temporary.path(), limits);
    auto store = context.open();
    CHECK(store->enable().ok());
    CHECK(store->append(performance_sample(
        *store, 1, context.clock, kStartWallMs)).ok());
    CHECK(store->append(performance_sample(
        *store, 2, context.clock, kStartWallMs)).ok());
    CHECK(store->append(performance_sample(
        *store, 3, context.clock, kStartWallMs + 50)).ok());
    CHECK(store->append(performance_sample(
        *store, 4, context.clock, kStartWallMs + 1'000)).ok());
    auto files = performance_files(context.root);
    CHECK(files.size() == 2);
    const auto expired = files[0];
    const auto mixed = files[1];
    auto mixed_stage = mixed;
    mixed_stage += ".tmp";
    std::error_code error;
    CHECK(fs::create_directory(mixed_stage, error));
    CHECK(!error);
    context.clock.advance(1'100);

    const auto failed = store->read_performance_samples();
    CHECK(!failed.ok());
    CHECK(!fs::exists(expired));
    CHECK(store->status().raw_bytes == fs::file_size(mixed));
    CHECK(read_bytes(mixed).find("\"sequence\":3") != std::string::npos);
    CHECK(fs::remove(mixed_stage, error));
    CHECK(!error);
    const auto retained =
        store->read_performance_samples();
    CHECK(retained.ok());
    CHECK(retained.value.size() == 1);
    CHECK(retained.value.front().sequence == 4);
    CHECK(store->status().raw_bytes == fs::file_size(mixed));
    return 0;
}

int neon_performance_rewrite_refuses_torn_and_crlf() {
    for (const bool crlf : {false, true}) {
        DoctorStoreLimits limits = DoctorStoreLimits::defaults();
        limits.max_age_ms = 1'000;
        limits.max_record_bytes = 64 * 1024;
        TempDirectory temporary;
        StoreContext context(temporary.path(), limits);
        auto store = context.open();
        CHECK(store->enable().ok());
        CHECK(store->append(performance_sample(
            *store, 1, context.clock, kStartWallMs)).ok());
        CHECK(store->append(performance_sample(
            *store, 2, context.clock,
            kStartWallMs + 1'000)).ok());
        const auto file =
            performance_files(context.root).front();
        auto bytes = read_bytes(file);
        if (crlf) {
            const auto newline = bytes.find('\n');
            CHECK(newline != std::string::npos);
            bytes.insert(newline, "\r");
        } else if (!bytes.empty() && bytes.back() == '\n') {
            bytes.pop_back();
        }
        CHECK(write_bytes(file, bytes));
        context.clock.advance(1'100);
        const auto rejected =
            store->read_performance_samples();
        CHECK(rejected.failure ==
            (crlf ? DoctorStoreFailure::InvalidSchema
                  : DoctorStoreFailure::TornTail));
        CHECK(read_bytes(file) == bytes);
    }
    return 0;
}

int neon_performance_scan_keeps_first_failure() {
    TempDirectory temporary;
    StoreContext context(temporary.path());
    auto store = context.open();
    CHECK(store->enable().ok());
    const auto outside = temporary.path() / "outside-performance";
    std::error_code error;
    CHECK(fs::create_directory(outside, error));
    CHECK(!error);
    const auto junction =
        context.root / "records" /
        "doctor-performance-1.jsonl";
    CHECK(create_directory_junction(junction, outside));
    auto wrong_epoch =
        performance_sample(*store, 1, context.clock);
    ++wrong_epoch.epoch;
    CHECK(write_bytes(
        context.root / "records" /
            "doctor-performance-2.jsonl",
        performance_line(wrong_epoch)));
    store.reset();
    store = context.open();
    const auto read = store->read_performance_samples();
    CHECK(read.failure == DoctorStoreFailure::PermissionDenied);
    CHECK(read.platform_result_code ==
        static_cast<std::int32_t>(E_ACCESSDENIED));
    CHECK(store->status().failure ==
        DoctorStoreFailure::PermissionDenied);
    const auto attributes = GetFileAttributesW(junction.c_str());
    CHECK(attributes != INVALID_FILE_ATTRIBUTES);
    CHECK(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
    return 0;
}

using Test = int (*)();

struct TestCase {
    const char *name;
    Test run;
};

} // namespace

int main(int argc, char *argv[]) {
    const TestCase tests[] = {
        {"typed-append-read-lifecycle", typed_append_read_and_lifecycle},
        {"shared-cap-ttl", shared_cap_and_ttl_cover_both_raw_kinds},
        {"corrupt-resource-fail-closed", corrupt_resources_are_visible_and_blocked},
        {"performance-append-linear-io", performance_append_io_scales_with_payload},
        {"append-fault-restart", append_faults_are_fail_closed_and_restart_safe},
        {"clear-pending-owned-files", clear_pending_disable_and_owned_files_are_accurate},
        {"reparse-never-followed", reparse_resource_is_never_followed_or_deleted},
        {"optional-zip-fixed-snapshot", optional_zip_entry_is_strict_and_windows_are_fixed},
        {"legacy-zip-corruption", legacy_zip_and_optional_corruption_are_strict},
        {"neon-shared-cap-partial", neon_shared_cap_partial_failures_are_retryable},
        {"neon-retention-authority", neon_performance_retention_failures_are_authoritative},
        {"neon-rewrite-strictness", neon_performance_rewrite_refuses_torn_and_crlf},
        {"neon-first-failure", neon_performance_scan_keeps_first_failure},
        {"control-v1-v2-binary", doctor_control_v1_and_v2_binary_contract},
        {"control-malformed-fail-closed", malformed_doctor_controls_are_rejected_without_data_loss},
        {"cap-first-persist-order", cap_first_persist_failure_never_deletes_data},
        {"first-persist-os-barrier", real_first_persist_directory_barrier_is_retryable},
        {"pending-delete-failures", pending_delete_failures_preserve_an_event_until_recovery},
        {"pending-bootstrap-after-open-failure", pending_bootstrap_after_open_failure},
        {"control-staging-error-ownership", control_staging_error_does_not_own_later_append_failure},
        {"pending-retry-repaired-tail-state", pending_retry_preserves_repaired_tail_state},
        {"ttl-failure-durable-gap", ttl_failure_durable_gap_survives_reopen},
        {"deferred-bootstrap-retry-result", deferred_bootstrap_retry_uses_current_action_result},
        {"orphan-enumeration-generic-result", orphan_enumeration_generic_result},
        {"append-cleanup-error-state", append_cleanup_failure_preserves_inner_error_state},
        {"staging-overlap-error-state", staging_slot_preserves_parallel_cleanup_and_epoch_failure},
        {"second-control-persist-failures", second_control_persist_failures_are_transactional},
        {"postcommit-bootstrap-scan-owner", postcommit_bootstrap_scan_owner_recovers_status},
        {"pending-blocks-incomplete-io", unresolved_pending_blocks_incomplete_reads_and_appends},
        {"pending-clear-new-epoch", pending_eviction_is_cleared_with_a_new_epoch},
    };

    if (argc != 1 &&
        (argc != 3 ||
            std::string_view(argv[1]) != "--case")) {
        std::cerr << "usage: doctor_performance_store_tests "
            "[--case <name>]\n";
        return EXIT_FAILURE;
    }
    const bool select_case = argc == 3;
    const std::string_view selected =
        select_case ? std::string_view(argv[2])
                   : std::string_view{};
    bool selected_found = false;
    int failures = 0;
    std::size_t run_count = 0;
    for (const auto &test : tests) {
        if (select_case && selected != test.name)
            continue;
        selected_found = true;
        ++run_count;
        std::cout << "RUN " << test.name << '\n';
        const auto result = test.run();
        if (result == 0) {
            std::cout << "PASS " << test.name << '\n';
        } else {
            std::cerr << "FAIL " << test.name << '\n';
            ++failures;
        }
    }
    if (select_case && !selected_found) {
        std::cerr << "Unknown case: " << selected << '\n';
        return EXIT_FAILURE;
    }
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "PASS " << run_count << " tests\n";
    return EXIT_SUCCESS;
}
