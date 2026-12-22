#ifndef BOSHIAMY_WINDOWS_DOCTOR_HOST_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_HOST_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <tlhelp32.h>

#include "build_info.hpp"
#include "doctor_paths.hpp"
#include "doctor_runtime.hpp"
#include "analysis_host.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace boshiamy::doctor {

inline constexpr std::uint32_t kDoctorHostProtocolMagic = 0x4c4b4448U;
inline constexpr std::uint16_t kDoctorHostProtocolVersion = 1;
inline constexpr std::size_t kDoctorHostMaximumPathCodeUnits = 1024;
inline constexpr const wchar_t kDoctorHostRunValueName[] = L"LiuKaiDoctorCollector";
inline constexpr const wchar_t kDoctorHostProductRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
inline constexpr const wchar_t kDoctorMaintenanceStopUpgradeArgument[] = L"--doctor-maintenance-stop-upgrade";
inline constexpr const wchar_t kDoctorMaintenanceStopRemovalArgument[] = L"--doctor-maintenance-stop-removal";
inline constexpr const wchar_t kDoctorMaintenanceResumeArgument[] = L"--doctor-maintenance-resume";

enum class DoctorHostMaintenanceAction : std::uint32_t {
    StopForUpgrade = 1,
    StopForRemoval = 2,
    ResumeAfterUpgrade = 3,
};

enum class DoctorHostCommand : std::uint32_t {
    Status = 1,
    Enable = 2,
    Disable = 3,
    Mark = 4,
    Prepare = 5,
    Preview = 6,
    Save = 7,
    Cancel = 8,
    Clear = 9,
    StopForUpgrade = 10,
    StopForRemoval = 11,
    ResumeForUpgrade = 12,
};

enum class DoctorHostClientFailure : std::uint32_t {
    None = 0,
    EndpointUnavailable = 1,
    AccessDenied = 2,
    EndpointUntrusted = 3,
    OwnerConflict = 4,
    Timeout = 5,
    Disconnect = 6,
    ProtocolRejected = 7,
    InvalidRequest = 8,
    ProcessStartFailed = 9,
};

enum class DoctorHostProtocolFailure : std::uint32_t {
    None = 0,
    Magic = 1,
    Version = 2,
    Size = 3,
    Reserved = 4,
    Command = 5,
    Snapshot = 6,
    Destination = 7,
    Reply = 8,
};

enum class DoctorHostExitCode : int {
    Success = 0,
    Error = 1,
    OwnerConflict = 2,
};

// 全部是 8 位元組欄位，因此直接放進下面的管線訊息。
struct DoctorHostMark {
    std::int64_t epoch = 0;
    std::int64_t action_time_ms = 0;
    std::int64_t selected_issue_time_ms = 0;
    std::int64_t before_ms = 0;
    std::int64_t after_ms = 0;
};

struct DoctorHostSnapshot {
    std::int64_t epoch = 0;
    std::uint64_t handle = 0;
};

struct DoctorHostRequest {
    DoctorHostCommand command = DoctorHostCommand::Status;
    DoctorHostMark mark{};
    DoctorHostSnapshot snapshot{};
    std::wstring destination;
};

struct DoctorHostReply {
    DoctorHostProtocolFailure protocol_failure = DoctorHostProtocolFailure::None;
    DoctorStoreFailure failure = DoctorStoreFailure::None;
    std::int32_t platform_result_code = 0;
    DoctorStoreState status{};
    DoctorHostMark mark{};
    DoctorHostSnapshot snapshot{};
    DoctorExportPreview preview{};
};

struct DoctorHostClientResult {
    DoctorHostClientFailure failure = DoctorHostClientFailure::None;
    std::int32_t platform_result_code = 0;
    DoctorHostReply reply{};
    DWORD server_pid = 0;
};

class DoctorHostEndpoint {
public:
    static std::wstring pipe_name(const std::wstring &user_sid, const std::wstring &scope = {}) {
        return L"\\\\.\\pipe\\LiuKaiDoctorHost-" + user_sid + (scope.empty() ? L"" : L"-" + scope);
    }
};

#pragma pack(push, 1)
struct DoctorHostWireHeader {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t reserved;
    std::uint32_t total_bytes;
};

struct DoctorHostWireState {
    std::uint8_t enabled;
    std::uint8_t collecting;
    std::uint8_t pending_clear;
    std::uint8_t reserved;
    std::int64_t epoch;
    DoctorStoreFailure failure;
    std::int32_t platform_result_code;
    std::uint64_t raw_bytes;
    std::uint64_t temp_bytes;
    std::uint64_t sequence_gap;
    std::uint64_t ignored_lines;
    std::uint8_t producer_limit_reached;
    std::uint8_t has_retained_range;
    std::int64_t oldest_retained_ms;
    std::int64_t newest_retained_ms;
};

struct DoctorHostWirePreview {
    std::int64_t epoch;
    std::uint64_t record_count;
    std::uint64_t sequence_gap;
    std::int64_t missing_before_ms;
    std::int64_t missing_after_ms;
};

struct DoctorHostWireRequest {
    DoctorHostWireHeader header;
    std::uint32_t command;
    std::uint32_t reserved;
    DoctorHostMark mark;
    DoctorHostSnapshot snapshot;
    std::uint32_t destination_code_units;
    std::uint32_t destination_reserved;
    wchar_t destination[kDoctorHostMaximumPathCodeUnits];
};

struct DoctorHostWireReply {
    DoctorHostWireHeader header;
    DoctorHostProtocolFailure protocol_failure;
    std::uint32_t store_failure;
    std::int32_t platform_result_code;
    DoctorHostWireState status;
    DoctorHostMark mark;
    DoctorHostSnapshot snapshot;
    DoctorHostWirePreview preview;
};
#pragma pack(pop)

static_assert(sizeof(wchar_t) == 2, "Doctor host protocol requires UTF-16");
static_assert(sizeof(DoctorHostWireRequest) == 2132 && sizeof(DoctorHostWireReply) == 190,
              "Doctor host messages must keep their layout");

namespace doctor_host_detail {

namespace analysis_wire = analysis::analysis_host_detail;

inline constexpr DWORD kPipeIoTimeoutMs = 4'000;
inline constexpr DWORD kIoPollMs = 25;
inline constexpr DWORD kAttachRefreshMs = 1'000;
inline constexpr DWORD kMaintenanceTimeoutMs = 8'000;
inline constexpr DWORD kMaximumImagePath = 32768;

struct ProducerIdentity {
    DWORD process_id = 0;
    std::uint64_t process_creation = 0;
};

struct HostOptions {
    std::filesystem::path root;
    DoctorBuildMetadata build;
    std::filesystem::path settings_exe_path;
    std::wstring run_key_path;
    std::uint32_t idle_timeout_ms = 60'000;
    std::vector<ProducerIdentity> producer_attachments;
    bool test_environment = false;
    std::wstring endpoint_scope;
};

class SystemDoctorClock final : public DoctorClock {
public:
    std::int64_t wall_utc_ms() const override {
        constexpr std::int64_t kUnixEpochTicks = 116444736000000000;
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        return std::max<std::int64_t>(static_cast<std::int64_t>(detail::ticks(now)) - kUnixEpochTicks, 0) / 10000;
    }

    std::int64_t monotonic_ns() const override {
        const auto now = monotonic_nanoseconds();
        return now ? now : GetTickCount64() * 1'000'000;
    }
};

inline std::filesystem::path canonical_path(const std::filesystem::path &path) {
    std::error_code error;
    const auto canonical = path.empty() ? path : std::filesystem::weakly_canonical(path, error);
    return error || !canonical.is_absolute() ? std::filesystem::path() : canonical;
}

inline bool same_path(const std::filesystem::path &left, const std::filesystem::path &right) {
    const auto left_name = canonical_path(left).wstring();
    const auto right_name = canonical_path(right).wstring();
    return !left_name.empty() &&
        CompareStringOrdinal(left_name.c_str(), -1, right_name.c_str(), -1, TRUE) == CSTR_EQUAL;
}

inline std::filesystem::path current_executable_path() {
    std::wstring image(kMaximumImagePath, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, image.data(), kMaximumImagePath);
    image.resize(length < kMaximumImagePath ? length : 0);
    return canonical_path(image);
}

/** 程序映像的原始路徑；失敗時為空，錯誤碼在 GetLastError。 */
inline std::wstring process_image(HANDLE process) {
    std::wstring image(kMaximumImagePath, L'\0');
    DWORD length = kMaximumImagePath;
    image.resize(QueryFullProcessImageNameW(process, 0, image.data(), &length) ? length : 0);
    return image;
}

struct TokenContext {
    std::wstring user_sid;
    DWORD session_id = 0;
    bool elevated = true;
    std::uint32_t integrity_rid = 0;
    bool app_container = true;
    HRESULT result = E_UNEXPECTED;
};

/** 一次讀出判斷程序身分所需的權杖內容；任何一項讀不到就是失敗。 */
inline TokenContext token_context(HANDLE token) {
    TokenContext context;
    TOKEN_ELEVATION elevation{};
    const auto identity = detail::token_identity(token);
    context.result = identity.result_hr;
    if (SUCCEEDED(context.result)) context.result = detail::token_session_id(token, &context.session_id);
    if (SUCCEEDED(context.result)) context.result = detail::token_value(token, TokenElevation, &elevation);
    if (SUCCEEDED(context.result) && !detail::token_user_sid(token, &context.user_sid)) context.result = E_ACCESSDENIED;
    if (FAILED(context.result)) return context;
    context.elevated = elevation.TokenIsElevated;
    context.integrity_rid = identity.integrity_rid;
    context.app_container = identity.app_container;
    return context;
}

/** 互動工作階段裡沒有提升權限的同一位使用者。 */
inline bool normal_same_user(const TokenContext &context, const std::wstring &expected_sid, DWORD expected_session) {
    return SUCCEEDED(context.result) && !context.user_sid.empty() && context.user_sid == expected_sid &&
        context.session_id && context.session_id == expected_session && !context.elevated &&
        !context.app_container && context.integrity_rid == SECURITY_MANDATORY_MEDIUM_RID;
}

/** SYSTEM、LocalService 或 NetworkService。 */
inline bool service_account(const std::wstring &user_sid) {
    return user_sid == L"S-1-5-18" || user_sid == L"S-1-5-19" || user_sid == L"S-1-5-20";
}

/** 管線另一端的程序：執行檔、使用者與工作階段都必須和自己這一端相同。 */
struct ProcessIdentity {
    win32::Handle process;
    bool normal_medium = false;

    bool open(DWORD process_id, const std::filesystem::path &expected_executable, bool require_normal_medium) {
        process.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, process_id));
        if (!process || !same_path(process_image(process.get()), expected_executable)) return false;
        const auto peer = token_context(detail::process_token(process.get()).get());
        const auto own = token_context(detail::process_token().get());
        normal_medium = peer.integrity_rid == SECURITY_MANDATORY_MEDIUM_RID && !peer.elevated;
        return SUCCEEDED(peer.result) && SUCCEEDED(own.result) && !peer.app_container &&
            peer.integrity_rid >= SECURITY_MANDATORY_MEDIUM_RID && (normal_medium || !require_normal_medium) &&
            peer.user_sid == own.user_sid && peer.session_id == own.session_id;
    }
};

struct PipeSecurity : UserSecurity {
    bool create(const std::wstring &user_sid) {
        UserSecurity::operator=(UserSecurity(
            L"O:" + user_sid + L"D:P(A;;0x12019f;;;" + user_sid + L")(A;;0x12019f;;;SY)S:(ML;;NW;;;ME)"));
        return SUCCEEDED(result);
    }
};

inline bool pipe_security_valid(HANDLE pipe, const std::wstring &user_sid) {
    PipeSecurity expected;
    return expected.create(user_sid) && doctor_runtime_detail::last_dacl_matches(pipe, expected.descriptor, true);
}

inline bool maintenance_host_command(DoctorHostCommand command) { return command >= DoctorHostCommand::StopForUpgrade; }

template <typename T>
bool all_zero(const T &value) {
    const T empty{};
    return !std::memcmp(&value, &empty, sizeof(value));
}

template <typename Wire>
DoctorHostWireHeader wire_header(const Wire &wire) {
    return {kDoctorHostProtocolMagic, kDoctorHostProtocolVersion, 0, sizeof(wire)};
}

inline DoctorHostProtocolFailure request_failure(const DoctorHostWireRequest &wire) {
    if (wire.header.magic != kDoctorHostProtocolMagic) return DoctorHostProtocolFailure::Magic;
    if (wire.header.version != kDoctorHostProtocolVersion) return DoctorHostProtocolFailure::Version;
    if (wire.header.total_bytes != sizeof(wire)) return DoctorHostProtocolFailure::Size;
    if (wire.header.reserved || wire.reserved || wire.destination_reserved) return DoctorHostProtocolFailure::Reserved;
    const auto command = static_cast<DoctorHostCommand>(wire.command);
    if (command < DoctorHostCommand::Status || command > DoctorHostCommand::ResumeForUpgrade)
        return DoctorHostProtocolFailure::Command;

    // 只有 Save 帶路徑；路徑中間不可有 NUL，後面必須全部是零。
    const auto *end = std::end(wire.destination);
    const auto *stop = std::find(wire.destination, end, L'\0');
    if (stop - wire.destination != wire.destination_code_units || std::count(stop, end, L'\0') != end - stop ||
        (command == DoctorHostCommand::Save) != (stop != wire.destination))
        return DoctorHostProtocolFailure::Destination;

    const bool uses_mark = command == DoctorHostCommand::Mark || command == DoctorHostCommand::Prepare;
    const bool uses_snapshot = command >= DoctorHostCommand::Preview && command <= DoctorHostCommand::Cancel;
    if ((!uses_mark && !all_zero(wire.mark)) ||
        (uses_snapshot ? wire.snapshot.epoch < 0 || !wire.snapshot.handle : !all_zero(wire.snapshot)))
        return DoctorHostProtocolFailure::Snapshot;
    return DoctorHostProtocolFailure::None;
}

inline bool encode_request_wire(const DoctorHostRequest &request, DoctorHostWireRequest *wire) {
    *wire = {};
    if (request.destination.size() > kDoctorHostMaximumPathCodeUnits) return false;
    wire->header = wire_header(*wire);
    wire->command = static_cast<std::uint32_t>(request.command);
    wire->mark = request.mark;
    wire->snapshot = request.snapshot;
    wire->destination_code_units = request.destination.size();
    request.destination.copy(wire->destination, kDoctorHostMaximumPathCodeUnits);
    return request_failure(*wire) == DoctorHostProtocolFailure::None;
}

inline DoctorHostProtocolFailure decode_request_wire(
    const unsigned char *bytes, std::size_t size, DoctorHostRequest *request) {
    DoctorHostWireRequest wire;
    if (size != sizeof(wire)) return DoctorHostProtocolFailure::Size;
    std::memcpy(&wire, bytes, sizeof(wire));
    const auto failure = request_failure(wire);
    if (failure == DoctorHostProtocolFailure::None)
        *request = {static_cast<DoctorHostCommand>(wire.command), wire.mark, wire.snapshot,
                    std::wstring(wire.destination, wire.destination_code_units)};
    return failure;
}

inline DoctorHostWireReply encode_reply_wire(const DoctorHostReply &reply) {
    DoctorHostWireReply wire{};
    const auto &state = reply.status;
    const auto &preview = reply.preview;
    wire.header = wire_header(wire);
    wire.protocol_failure = reply.protocol_failure;
    wire.store_failure = static_cast<std::uint32_t>(reply.failure);
    wire.platform_result_code = reply.platform_result_code;
    wire.status = {state.enabled, state.collecting, state.pending_clear, 0, state.epoch, state.failure,
                   state.platform_result_code, state.raw_bytes, state.temp_bytes, state.sequence_gap,
                   state.ignored_lines, state.producer_limit_reached, state.has_retained_range,
                   state.oldest_retained_ms, state.newest_retained_ms};
    wire.mark = reply.mark;
    wire.snapshot = reply.snapshot;
    wire.preview = {preview.epoch, preview.record_count, preview.sequence_gap, preview.missing_before_ms,
                    preview.missing_after_ms};
    return wire;
}

inline bool decode_reply_wire(const unsigned char *bytes, std::size_t size, DoctorHostReply *reply) {
    DoctorHostWireReply wire;
    if (size != sizeof(wire)) return false;
    std::memcpy(&wire, bytes, sizeof(wire));
    const auto header = wire_header(wire);
    const auto store_failure = static_cast<DoctorStoreFailure>(wire.store_failure);
    const auto &state = wire.status;
    const auto &preview = wire.preview;
    if (std::memcmp(&wire.header, &header, sizeof(header)) || store_failure > DoctorStoreFailure::RecordTooLarge ||
        wire.protocol_failure > DoctorHostProtocolFailure::Reply || state.enabled > 1 || state.collecting > 1 ||
        state.pending_clear > 1 || state.reserved || state.producer_limit_reached > 1 ||
        state.has_retained_range > 1 || state.failure > DoctorStoreFailure::RecordTooLarge ||
        state.oldest_retained_ms < 0 || state.newest_retained_ms < state.oldest_retained_ms ||
        (!state.has_retained_range && state.newest_retained_ms))
        return false;
    *reply = {wire.protocol_failure, store_failure, wire.platform_result_code,
              {state.enabled != 0, state.collecting != 0, state.pending_clear != 0, state.epoch, state.failure,
               state.platform_result_code, state.raw_bytes, state.temp_bytes, state.sequence_gap, state.ignored_lines,
               state.producer_limit_reached != 0, state.has_retained_range != 0, state.oldest_retained_ms,
               state.newest_retained_ms},
              wire.mark, wire.snapshot,
              {preview.epoch, static_cast<std::size_t>(preview.record_count), preview.sequence_gap,
               preview.missing_before_ms, preview.missing_after_ms}};
    return true;
}

inline bool options_valid(const HostOptions &options) {
    return options.root.is_absolute() && options.settings_exe_path.is_absolute() && !options.run_key_path.empty() &&
        doctor_event_detail::valid_build(options.build);
}

inline std::wstring test_writer_scope(const HostOptions &options) {
    if (!options.test_environment) return {};
    std::uint64_t hash = 1469598103934665603ULL;
    for (const wchar_t unit : canonical_path(options.root).wstring()) hash = (hash ^ unit) * 1099511628211ULL;
    wchar_t text[17]{};
    std::swprintf(text, std::size(text), L"%016llx", hash);
    return text;
}

/** 不認得的動作對應到 Status；呼叫端把它當成無效要求。 */
inline DoctorHostCommand maintenance_command(DoctorHostMaintenanceAction action) {
    switch (action) {
    case DoctorHostMaintenanceAction::StopForUpgrade:
        return DoctorHostCommand::StopForUpgrade;
    case DoctorHostMaintenanceAction::StopForRemoval:
        return DoctorHostCommand::StopForRemoval;
    case DoctorHostMaintenanceAction::ResumeAfterUpgrade:
        return DoctorHostCommand::ResumeForUpgrade;
    }
    return DoctorHostCommand::Status;
}

inline bool maintenance_process_token_valid() {
    const auto own = token_context(detail::process_token().get());
    return normal_same_user(own, own.user_sid, own.session_id) && !service_account(own.user_sid);
}

inline DoctorStoreActionResult registry_result(LSTATUS error) {
    if (error == ERROR_SUCCESS) return {};
    const bool denied = error == ERROR_ACCESS_DENIED || error == ERROR_PRIVILEGE_NOT_HELD;
    return {denied ? DoctorStoreFailure::PermissionDenied : DoctorStoreFailure::IoError, HRESULT_FROM_WIN32(error)};
}

inline DoctorStoreActionResult set_run_value(const HostOptions &options) {
    const auto executable = options.settings_exe_path.wstring();
    if (executable.find(L'"') != std::wstring::npos) return doctor_runtime_detail::kInvalidArgument;
    const auto value = L"\"" + executable + L"\" --doctor-collector";
    HKEY key = nullptr;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, options.run_key_path.c_str(), 0, nullptr,
                                     REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr);
    const win32::Key owned(key);
    if (status == ERROR_SUCCESS)
        status = RegSetValueExW(key, kDoctorHostRunValueName, 0, REG_SZ, reinterpret_cast<const BYTE *>(value.c_str()),
                                static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    return registry_result(status);
}

inline DoctorStoreActionResult remove_run_value(const HostOptions &options) {
    HKEY key = nullptr;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, options.run_key_path.c_str(), 0, KEY_SET_VALUE, &key);
    const win32::Key owned(key);
    if (status == ERROR_SUCCESS) status = RegDeleteValueW(key, kDoctorHostRunValueName);
    return registry_result(status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : status);
}

inline DWORD remaining_ms(std::uint64_t deadline) {
    const auto now = GetTickCount64();
    return now >= deadline ? 0 : static_cast<DWORD>(std::min<std::uint64_t>(deadline - now, MAXDWORD));
}

inline void cancel_pending_io(HANDLE handle, OVERLAPPED *operation) noexcept {
    CancelIoEx(handle, operation);
    // OVERLAPPED and its buffers remain owned until Windows acknowledges
    // cancellation; a fixed sleep does not establish that lifetime boundary.
    DWORD transferred = 0;
    GetOverlappedResult(handle, operation, &transferred, TRUE);
}

/** 每次等候前呼叫：主執行緒藉此繼續收集，回傳 false 則放棄等待。 */
using IdleWork = std::function<bool()>;

/** 執行一次重疊 I/O 並等到完成、逾時或放棄；回傳 Win32 錯誤碼，後兩者都是 ERROR_TIMEOUT。 */
template <typename Start>
DWORD pipe_io(HANDLE pipe, DWORD timeout_ms, const IdleWork &idle, DWORD *transferred, Start start) {
    const win32::Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) return GetLastError();
    OVERLAPPED operation{};
    operation.hEvent = event.get();
    if (start(&operation)) return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    if (error != ERROR_IO_PENDING) return error;
    const auto deadline = GetTickCount64() + timeout_ms;
    DWORD wait = WAIT_TIMEOUT;
    while (wait == WAIT_TIMEOUT && (!idle || idle())) {
        wait = WaitForSingleObject(event.get(), std::min(kIoPollMs, remaining_ms(deadline)));
        if (wait == WAIT_OBJECT_0)
            return GetOverlappedResult(pipe, &operation, transferred, FALSE) ? ERROR_SUCCESS : GetLastError();
        if (GetTickCount64() >= deadline) break;
    }
    const DWORD failure = wait == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT;
    cancel_pending_io(pipe, &operation);
    return failure;
}

/** 讀一則訊息；比 capacity 長時回傳 ERROR_MORE_DATA，bytes 維持 capacity 大小。 */
inline DWORD read_pipe(HANDLE pipe, std::size_t capacity, DWORD timeout_ms, std::vector<unsigned char> *bytes,
                       const IdleWork &idle = {}) {
    bytes->resize(capacity);
    DWORD transferred = 0;
    const DWORD error = pipe_io(pipe, timeout_ms, idle, &transferred, [&](OVERLAPPED *operation) {
        return ReadFile(pipe, bytes->data(), static_cast<DWORD>(capacity), &transferred, operation);
    });
    if (error == ERROR_SUCCESS) bytes->resize(transferred);
    return error;
}

inline DWORD write_pipe(HANDLE pipe, const void *bytes, std::size_t size, DWORD timeout_ms,
                        const IdleWork &idle = {}) {
    DWORD transferred = 0;
    const DWORD error = pipe_io(pipe, timeout_ms, idle, &transferred, [&](OVERLAPPED *operation) {
        return WriteFile(pipe, bytes, static_cast<DWORD>(size), &transferred, operation);
    });
    return error == ERROR_SUCCESS && transferred != size ? ERROR_WRITE_FAULT : error;
}

inline bool create_pipe(const std::wstring &name, SECURITY_ATTRIBUTES *security, std::size_t output_bytes,
                        std::size_t input_bytes, win32::Handle *pipe) {
    *pipe = win32::own(CreateNamedPipeW(
        name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, static_cast<DWORD>(output_bytes),
        static_cast<DWORD>(input_bytes), 100, security));
    return *pipe != nullptr;
}

/** 準備好等待用戶端預覽、儲存或取消的匯出；用戶端程序結束時由主機代為取消。 */
template <typename Snapshot>
struct SnapshotLease {
    Snapshot snapshot;
    std::uint64_t handle;
    win32::Handle client;

    bool abandoned() const noexcept { return WaitForSingleObject(client.get(), 0) == WAIT_OBJECT_0; }
};

class DoctorHostOwner {
public:
    enum class Mode : std::uint32_t { Once = 1, Collector = 2 };

    DoctorHostOwner(HostOptions options, Mode mode) : options_(std::move(options)), mode_(mode) {}
    DoctorHostOwner(const DoctorHostOwner &) = delete;

    ~DoctorHostOwner() {
        stop_ = true;
        if (analysis_thread_.joinable()) analysis_thread_.join();
        if (active_snapshot_) holder_->cancel(active_snapshot_->snapshot);
        if (active_analysis_) cancel_analysis();
    }

    DoctorHostExitCode run() {
        if (!options_valid(options_)) return DoctorHostExitCode::Error;
        options_.settings_exe_path = canonical_path(options_.settings_exe_path);
        std::wstring user_sid;
        if (options_.settings_exe_path.empty() || !detail::own_user_sid(&user_sid)) return DoctorHostExitCode::Error;
        auto opened = DoctorRuntimeHolder::open_with_analysis(
            options_.root, options_.root.parent_path() / L"analysis", options_.build, clock_,
            DoctorStoreLimits::defaults(), nullptr, DoctorRuntimeHolder::kMaximumAttachments,
            test_writer_scope(options_));
        if (!opened.ok())
            return opened.platform_result_code == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)
                ? DoctorHostExitCode::OwnerConflict
                : DoctorHostExitCode::Error;
        holder_ = std::move(opened.holder);
        if (!holder_->recover_pending_export().ok()) return DoctorHostExitCode::Error;

        for (const auto &producer : options_.producer_attachments) {
            const bool attached = holder_->attach(producer.process_id, producer.process_creation).ok();
            if (!holder_->analysis_attach(producer.process_id, producer.process_creation) && !attached)
                return DoctorHostExitCode::Error;
        }
        if (mode_ == Mode::Collector && !holder_->any_enabled()) return DoctorHostExitCode::Success;

        PipeSecurity security;
        analysis::AnalysisHostPipeSecurity analysis_security;
        if (!security.create(user_sid) || !analysis_security.create(user_sid) ||
            !create_pipe(DoctorHostEndpoint::pipe_name(user_sid, options_.endpoint_scope), &security.attributes,
                         sizeof(DoctorHostWireReply) + 1, sizeof(DoctorHostWireRequest) + 1, &pipe_) ||
            !create_pipe(analysis::AnalysisHostEndpoint::pipe_name(user_sid, options_.endpoint_scope),
                         &analysis_security.attributes,
                         sizeof(analysis::AnalysisHostWireReply) + analysis::kAnalysisMaxBytes,
                         sizeof(analysis::AnalysisHostWireRequest) + 1, &analysis_pipe_))
            return DoctorHostExitCode::Error;

        const IdleWork until_stopped = [this] {
            maintain();
            return !stop_;
        };
        analysis_thread_ = std::thread(&DoctorHostOwner::analysis_server_main, this);
        maintain();
        while (!stop_) {
            ProcessIdentity client;
            if (!accept_client(pipe_.get(), false, &client, until_stopped)) continue;
            const bool answered = answer_request(&client);
            DisconnectNamedPipe(pipe_.get());
            if (answered) maintain();
        }
        return DoctorHostExitCode::Success;
    }

private:
    using AnalysisCommand = analysis::AnalysisHostCommand;
    using AnalysisOutcome = analysis::AnalysisControlOutcome;
    using AnalysisFailure = analysis::AnalysisStoreFailure;

    analysis::AnalysisControllerReply cancel_analysis() {
        analysis::AnalysisControllerRequest request;
        request.command = AnalysisCommand::Cancel;
        request.snapshot = active_analysis_->snapshot;
        return holder_->analysis_execute(request);
    }

    void request_stop() {
        stop_after_pending_export_ = true;
        stop_ = true;
    }

    /** 兩種收集都已停用，沒有等待中的匯出，也沒有需要重試的分析控制。 */
    bool nothing_pending_locked() {
        return !active_snapshot_ && !active_analysis_ && !holder_->any_enabled() &&
            !analysis_control_retry_pending_ && holder_->analysis_status().failure == AnalysisFailure::None;
    }

    void maintain() {
        const auto now = GetTickCount64();
        if (now - last_discovery_ms_ >= kAttachRefreshMs) {
            discover_producers();
            last_discovery_ms_ = GetTickCount64();
        }
        holder_->drain();
        holder_->analysis_drain();
        holder_->heartbeat();
        holder_->sample_resources();
        const std::lock_guard lock(host_control_mutex_);
        if (active_snapshot_ && active_snapshot_->abandoned() && holder_->cancel(active_snapshot_->snapshot).ok())
            active_snapshot_.reset();
        if (active_analysis_ && active_analysis_->abandoned() && cancel_analysis().acked()) active_analysis_.reset();
        const bool idle = mode_ == Mode::Once && now - last_activity_ms_ >= options_.idle_timeout_ms;
        if ((idle || stop_after_pending_export_) && nothing_pending_locked()) stop_ = true;
    }

    void discover_producers() {
        const bool attach_doctor = holder_->status().collecting;
        const auto analysis_state = holder_->analysis_status();
        const bool attach_analysis = analysis_state.enabled && analysis_state.collecting;
        if (!attach_doctor && !attach_analysis) return;
        const auto snapshot = win32::own(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL found = snapshot && Process32FirstW(snapshot.get(), &entry); found;
             found = Process32NextW(snapshot.get(), &entry)) {
            std::uint64_t creation = 0;
            if (!detail::process_creation_stamp(entry.th32ProcessID, &creation) || !creation) continue;
            if (attach_doctor) holder_->attach(entry.th32ProcessID, creation);
            if (attach_analysis) holder_->analysis_attach(entry.th32ProcessID, creation);
        }
    }

    /** 等到一個通過身分檢查的用戶端；失敗時管線已回到可連線狀態。 */
    bool accept_client(HANDLE pipe, bool require_normal_medium, ProcessIdentity *client, const IdleWork &idle) {
        DWORD ignored = 0;
        const DWORD error = pipe_io(pipe, INFINITE, idle, &ignored, [pipe](OVERLAPPED *operation) {
            return ConnectNamedPipe(pipe, operation);
        });
        if (error != ERROR_SUCCESS && error != ERROR_PIPE_CONNECTED) {
            if (stop_) return false;
            DisconnectNamedPipe(pipe);
            Sleep(kIoPollMs);
            return false;
        }
        DWORD process_id = 0;
        if (GetNamedPipeClientProcessId(pipe, &process_id) &&
            client->open(process_id, options_.settings_exe_path, require_normal_medium))
            return true;
        DisconnectNamedPipe(pipe);
        return false;
    }

    void analysis_server_main() noexcept {
        const HANDLE pipe = analysis_pipe_.get();
        try {
            while (!stop_) {
                ProcessIdentity client;
                if (!accept_client(pipe, true, &client, [this] { return !stop_; })) continue;
                const bool stopping = answer_analysis(&client);
                DisconnectNamedPipe(pipe);
                if (!stopping) continue;
                const std::lock_guard lock(host_control_mutex_);
                stop_after_pending_export_ = true;
            }
        } catch (...) {
            stop_ = true;
        }
    }

    /** 回傳主機是否該在這次回覆送達後停止。 */
    bool answer_analysis(ProcessIdentity *client) {
        const HANDLE pipe = analysis_pipe_.get();
        std::vector<unsigned char> bytes;
        if (read_pipe(pipe, sizeof(analysis::AnalysisHostWireRequest) + 1, kPipeIoTimeoutMs, &bytes) != ERROR_SUCCESS)
            return false;
        analysis::AnalysisHostRequest request;
        analysis::AnalysisHostReply reply;
        bool stopping = false;
        reply.protocol_failure = analysis_wire::decode_request_wire(bytes.data(), bytes.size(), &request);
        if (reply.protocol_failure == analysis::AnalysisHostProtocolFailure::None) {
            const std::lock_guard lock(host_control_mutex_);
            process_analysis_request(request, client, &reply);
            last_activity_ms_ = GetTickCount64();
            stopping = reply.outcome == AnalysisOutcome::Ack && !holder_->any_enabled() &&
                (request.command == AnalysisCommand::Disable || request.command == AnalysisCommand::ClearAndDisable);
        } else {
            reply.failure = AnalysisFailure::InvalidContent;
            reply.platform_result_code = E_INVALIDARG;
            reply.status = holder_->analysis_status();
        }
        if (!analysis_wire::encode_reply_wire(reply, &bytes) ||
            write_pipe(pipe, bytes.data(), bytes.size(), kPipeIoTimeoutMs) != ERROR_SUCCESS)
            return false;
        read_pipe(pipe, 1, kPipeIoTimeoutMs, &bytes);
        return stopping;
    }

    static void report_analysis(const DoctorStoreActionResult &result, analysis::AnalysisHostReply *reply) {
        if (result.ok()) return;
        reply->outcome = AnalysisOutcome::Failure;
        reply->failure = result.failure == DoctorStoreFailure::PermissionDenied ? AnalysisFailure::PermissionDenied
            : result.failure == DoctorStoreFailure::InvalidSchema               ? AnalysisFailure::InvalidContent
                                                                                : AnalysisFailure::IoError;
        reply->platform_result_code = result.platform_result_code;
    }

    void process_analysis_request(const analysis::AnalysisHostRequest &request, ProcessIdentity *client,
                                  analysis::AnalysisHostReply *reply) {
        if (stop_) {
            reply->outcome = AnalysisOutcome::Busy;
            reply->platform_result_code = HRESULT_FROM_WIN32(ERROR_OPERATION_ABORTED);
            reply->status = holder_->analysis_status();
            return;
        }
        const auto executed = holder_->analysis_execute(analysis_wire::controller_request(request));
        *reply = analysis_wire::host_reply(executed);
        const auto command = request.command;
        const bool disables = command == AnalysisCommand::Disable || command == AnalysisCommand::ClearAndDisable;
        const bool enables = command == AnalysisCommand::Enable;
        if (reply->outcome == AnalysisOutcome::Ack) {
            if (command == AnalysisCommand::Prepare)
                active_analysis_ = {reply->snapshot, reply->snapshot.handle, std::move(client->process)};
            if (disables && !holder_->status().enabled) report_analysis(remove_run_value(options_), reply);
            if (enables) {
                const auto registered = set_run_value(options_);
                report_analysis(registered, reply);
                if (registered.ok()) {
                    stop_after_pending_export_ = false;
                } else {
                    analysis::AnalysisControllerRequest disable;
                    disable.command = AnalysisCommand::Disable;
                    holder_->analysis_execute(disable);
                }
            }
        }
        reply->status = holder_->analysis_status();
        if (enables || disables) analysis_control_retry_pending_ = reply->outcome != AnalysisOutcome::Ack;
        if (executed.acked() && (command == AnalysisCommand::Save || command == AnalysisCommand::Cancel ||
                                 command == AnalysisCommand::ClearAndDisable))
            active_analysis_.reset();
    }

    /** 回傳是否收到完整要求並已嘗試回覆。 */
    bool answer_request(ProcessIdentity *client) {
        const HANDLE pipe = pipe_.get();
        const IdleWork maintaining = [this] {
            maintain();
            return true;
        };
        std::vector<unsigned char> bytes;
        const DWORD read = read_pipe(pipe, sizeof(DoctorHostWireRequest) + 1, kPipeIoTimeoutMs, &bytes, maintaining);
        // 太長的訊息仍要回覆：bytes 比要求大一個位元組，解碼會得到 Size。
        if (read != ERROR_SUCCESS && read != ERROR_MORE_DATA) return false;
        DoctorHostRequest request;
        DoctorHostReply reply;
        reply.protocol_failure = decode_request_wire(bytes.data(), bytes.size(), &request);
        if (maintenance_host_command(request.command) && !client->normal_medium) {
            report(doctor_runtime_detail::failed(E_ACCESSDENIED), &reply);
        } else if (reply.protocol_failure == DoctorHostProtocolFailure::None) {
            const std::lock_guard lock(host_control_mutex_);
            process_request(request, client, &reply);
            last_activity_ms_ = GetTickCount64();
        }
        reply.status = holder_->status();
        const auto wire = encode_reply_wire(reply);
        if (write_pipe(pipe, &wire, sizeof(wire), kPipeIoTimeoutMs, maintaining) == ERROR_SUCCESS) {
            // Write completion only queues the reply; wait boundedly for
            // client close so DisconnectNamedPipe cannot discard it.
            read_pipe(pipe, 1, kPipeIoTimeoutMs, &bytes, maintaining);
        } else if (request.command == DoctorHostCommand::ResumeForUpgrade) {
            const std::lock_guard lock(host_control_mutex_);
            remove_run_value(options_);
            request_stop();
        }
        return true;
    }

    template <typename Result>
    static bool report(const Result &result, DoctorHostReply *reply) {
        reply->failure = result.failure;
        reply->platform_result_code = result.platform_result_code;
        return result.ok();
    }

    void stop_for_maintenance(DoctorHostReply *reply) {
        if (active_snapshot_) {
            if (!report(holder_->cancel(active_snapshot_->snapshot), reply)) return;
            active_snapshot_.reset();
        }
        if (active_analysis_) {
            const auto cancelled = cancel_analysis();
            if (!cancelled.acked()) {
                reply->failure = DoctorStoreFailure::IoError;
                reply->platform_result_code =
                    cancelled.platform_result_code ? cancelled.platform_result_code : E_UNEXPECTED;
                return;
            }
            active_analysis_.reset();
        }
        if (report(remove_run_value(options_), reply)) request_stop();
    }

    void resume_after_upgrade(DoctorHostReply *reply) {
        const auto status = holder_->status();
        const auto analysis_status = holder_->analysis_status();
        if (status.failure != DoctorStoreFailure::None || status.pending_clear ||
            analysis_status.failure != AnalysisFailure::None) {
            // An unreadable store is not an explicit disabled consent state.
            // Keep the original failure visible and do not leave a new owner
            // or a stale autostart value after an unsuccessful resume.
            remove_run_value(options_);
            reply->failure = status.failure != DoctorStoreFailure::None ? status.failure
                                                                        : DoctorStoreFailure::ClearIncomplete;
            reply->platform_result_code =
                status.platform_result_code ? status.platform_result_code : analysis_status.platform_result_code;
            return request_stop();
        }
        const bool enabled = status.enabled || analysis_status.enabled;
        const bool updated = report(enabled ? set_run_value(options_) : remove_run_value(options_), reply);
        stop_ = stop_after_pending_export_ = !enabled || !updated;
    }

    /** 要求指的是目前世代、而且正是等待中的那一份匯出。 */
    bool resolve_snapshot(const DoctorHostSnapshot &snapshot, DoctorHostReply *reply) {
        if (snapshot.epoch != holder_->status().epoch)
            reply->failure = DoctorStoreFailure::EpochMismatch;
        else if (!active_snapshot_ || active_snapshot_->snapshot.epoch != snapshot.epoch ||
                 active_snapshot_->handle != snapshot.handle)
            reply->failure = DoctorStoreFailure::ExportExpired;
        return reply->failure == DoctorStoreFailure::None;
    }

    void process_request(const DoctorHostRequest &request, ProcessIdentity *client, DoctorHostReply *reply) {
        if (stop_ && request.command != DoctorHostCommand::Status) {
            report(doctor_runtime_detail::failed(HRESULT_FROM_WIN32(ERROR_OPERATION_ABORTED)), reply);
            return;
        }
        const auto &mark = request.mark;
        switch (request.command) {
        case DoctorHostCommand::Status:
            break;
        case DoctorHostCommand::Enable:
            if (!report(holder_->enable(), reply)) break;
            if (report(set_run_value(options_), reply)) stop_after_pending_export_ = false;
            else holder_->disable();
            break;
        case DoctorHostCommand::Disable:
            if (!report(holder_->disable(), reply)) break;
            if (!holder_->analysis_status().enabled) report(remove_run_value(options_), reply);
            stop_after_pending_export_ = true;
            if (nothing_pending_locked()) stop_ = true;
            break;
        case DoctorHostCommand::StopForUpgrade:
        case DoctorHostCommand::StopForRemoval:
            stop_for_maintenance(reply);
            break;
        case DoctorHostCommand::ResumeForUpgrade:
            resume_after_upgrade(reply);
            break;
        case DoctorHostCommand::Mark: {
            const auto marked = holder_->mark(mark.selected_issue_time_ms, mark.before_ms, mark.after_ms);
            if (!report(marked, reply)) break;
            const auto &value = marked.value;
            reply->mark = {value.epoch, value.action_time_ms, value.selected_issue_time_ms, value.window.before_ms,
                           value.window.after_ms};
            break;
        }
        case DoctorHostCommand::Prepare: {
            const auto prepared = mark.action_time_ms || mark.epoch
                ? holder_->prepare(DoctorIssueMark{mark.epoch, mark.action_time_ms, mark.selected_issue_time_ms,
                                                   {mark.before_ms, mark.after_ms}})
                : holder_->prepare(mark.selected_issue_time_ms, mark.before_ms, mark.after_ms);
            if (!report(prepared, reply)) break;
            const auto handle = detail::random_producer_id(GetTickCount64(), GetCurrentProcessId());
            active_snapshot_ = {prepared.value, handle, std::move(client->process)};
            reply->snapshot = {prepared.value.epoch, handle};
            break;
        }
        case DoctorHostCommand::Preview: {
            if (!resolve_snapshot(request.snapshot, reply)) break;
            const auto previewed = holder_->preview(active_snapshot_->snapshot);
            if (report(previewed, reply)) reply->preview = previewed.value;
            break;
        }
        case DoctorHostCommand::Save:
            if (resolve_snapshot(request.snapshot, reply) &&
                report(holder_->save(active_snapshot_->snapshot, request.destination), reply))
                active_snapshot_.reset();
            break;
        case DoctorHostCommand::Cancel:
            if (resolve_snapshot(request.snapshot, reply) &&
                report(holder_->cancel(active_snapshot_->snapshot), reply))
                active_snapshot_.reset();
            break;
        case DoctorHostCommand::Clear:
            if (report(holder_->clear(), reply)) active_snapshot_.reset();
            break;
        }
    }

    HostOptions options_;
    Mode mode_;
    SystemDoctorClock clock_;
    std::unique_ptr<DoctorRuntimeHolder> holder_;
    win32::Handle pipe_;
    win32::Handle analysis_pipe_;
    std::thread analysis_thread_;
    std::optional<SnapshotLease<DoctorExportSnapshot>> active_snapshot_;
    std::optional<SnapshotLease<analysis::AnalysisControllerSnapshot>> active_analysis_;
    std::mutex host_control_mutex_;
    std::atomic<bool> stop_after_pending_export_{false};
    std::atomic<bool> analysis_control_retry_pending_{false};
    std::uint64_t last_discovery_ms_ = 0;
    std::atomic<std::uint64_t> last_activity_ms_{GetTickCount64()};
    std::atomic<bool> stop_{false};
};

// 順序與 environment_host_options 的讀取順序相同；只有最後一個可以不存在。
inline constexpr const wchar_t *kTestVariables[] = {
    L"LIUKAI_DOCTOR_HOST_TEST_ROOT",    L"LIUKAI_DOCTOR_HOST_TEST_VERSION", L"LIUKAI_DOCTOR_HOST_TEST_COMMIT",
    L"LIUKAI_DOCTOR_HOST_TEST_EXE",     L"LIUKAI_DOCTOR_HOST_TEST_RUN_KEY", L"LIUKAI_DOCTOR_HOST_TEST_IDLE_MS",
    L"LIUKAI_DOCTOR_HOST_TEST_ENDPOINT_SCOPE"};
inline constexpr std::wstring_view kTestVariablePrefix = L"LIUKAI_DOCTOR_HOST_TEST_";

/** 目前的環境，但測試變數改成這份選項的內容。 */
inline std::vector<wchar_t> test_environment_block(const HostOptions &options) {
    std::vector<wchar_t> result;
    const auto append = [&result](std::wstring_view entry) {
        result.insert(result.end(), entry.begin(), entry.end());
        result.push_back(L'\0');
    };
    LPWCH inherited = GetEnvironmentStringsW();
    for (const wchar_t *next = inherited; next && *next;) {
        const std::wstring_view entry(next);
        if (entry.substr(0, kTestVariablePrefix.size()) != kTestVariablePrefix) append(entry);
        next += entry.size() + 1;
    }
    if (inherited) FreeEnvironmentStringsW(inherited);
    const std::wstring values[] = {
        options.root.wstring(), win32::to_wide(options.build.version), win32::to_wide(options.build.source_commit),
        options.settings_exe_path.wstring(), options.run_key_path, std::to_wstring(options.idle_timeout_ms),
        options.endpoint_scope};
    for (std::size_t i = 0; i < std::size(values); ++i)
        if (!values[i].empty()) append(std::wstring(kTestVariables[i]) + L"=" + values[i]);
    result.push_back(L'\0');
    return result;
}

inline bool environment_host_options(HostOptions *options) {
    std::wstring values[std::size(kTestVariables)];
    for (std::size_t i = 0; i < std::size(values); ++i) {
        values[i].resize(kMaximumImagePath);
        const DWORD length = GetEnvironmentVariableW(kTestVariables[i], values[i].data(), kMaximumImagePath);
        values[i].resize(length < kMaximumImagePath ? length : 0);
        if (values[i].empty() && i + 1 < std::size(values)) return false;
    }
    const auto idle_text = win32::to_utf8(values[5]);
    const auto *idle_end = idle_text.data() + idle_text.size();
    std::uint32_t idle = 0;
    const auto parsed = std::from_chars(idle_text.data(), idle_end, idle);
    if (parsed.ec != std::errc() || parsed.ptr != idle_end) return false;
    *options = {values[0], {win32::to_utf8(values[1]), win32::to_utf8(values[2])}, values[3], values[4], idle, {}, true,
                values[6]};
    return options_valid(*options);
}

inline STARTUPINFOW hidden_startup() {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    return startup;
}

inline bool start_once_process(const HostOptions &options) {
    const auto application = options.settings_exe_path.wstring();
    if (application.find(L'"') != std::wstring::npos) return false;
    auto command = L"\"" + application + L"\" --doctor-once";
    std::vector<wchar_t> environment;
    if (options.test_environment) environment = test_environment_block(options);
    auto startup = hidden_startup();
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(application.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        options.test_environment ? environment.data() : nullptr, nullptr, &startup, &process))
        return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

/** Doctor 與分析端點共用連線流程，只有這些地方不同。 */
struct ClientEndpoint {
    std::wstring name;
    std::wstring user_sid;
    bool (*security_valid)(HANDLE, const std::wstring &);
    bool require_normal_medium;
    /** 不自動啟動主機時，端點不存在就立即回報，而不是等到期限。 */
    bool fail_when_absent;
    std::size_t reply_bytes;
};

/** 連線、確認主機身分、送出要求並讀回原始回覆；失敗時原因已填入 result。 */
template <typename Result, typename Wire>
bool exchange(const HostOptions &options, const ClientEndpoint &endpoint, const Wire &request, std::uint64_t deadline,
              bool auto_start, ProcessIdentity *server, std::vector<unsigned char> *reply, Result *result) {
    using Failure = decltype(result->failure);
    const auto fail = [result](Failure failure, HRESULT code = S_OK) {
        result->failure = failure;
        result->platform_result_code = code;
        return false;
    };
    const auto executable = canonical_path(options.settings_exe_path);
    if (executable.empty()) return fail(Failure::InvalidRequest);
    win32::Handle pipe;
    bool started = false;
    while (!(pipe = win32::open_file(endpoint.name, GENERIC_READ | GENERIC_WRITE | READ_CONTROL, 0, OPEN_EXISTING,
                                     FILE_FLAG_OVERLAPPED))) {
        const DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED) return fail(Failure::AccessDenied, E_ACCESSDENIED);
        const bool absent = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        if (absent && !auto_start && endpoint.fail_when_absent)
            return fail(Failure::EndpointUnavailable, HRESULT_FROM_WIN32(error));
        if (absent && auto_start && !std::exchange(started, true) && !start_once_process(options))
            return fail(Failure::ProcessStartFailed, detail::hresult_from_last_error());
        if (GetTickCount64() >= deadline) return fail(Failure::EndpointUnavailable);
        WaitNamedPipeW(endpoint.name.c_str(), std::min<DWORD>(remaining_ms(deadline), 50));
    }

    DWORD server_pid = 0;
    if (!endpoint.security_valid(pipe.get(), endpoint.user_sid) ||
        !GetNamedPipeServerProcessId(pipe.get(), &server_pid) ||
        !server->open(server_pid, executable, endpoint.require_normal_medium))
        return fail(Failure::EndpointUntrusted, E_ACCESSDENIED);
    result->server_pid = server_pid;
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(pipe.get(), &mode, nullptr, nullptr))
        return fail(Failure::Disconnect, detail::hresult_from_last_error());
    DWORD error = write_pipe(pipe.get(), &request, sizeof(request), remaining_ms(deadline));
    if (error == ERROR_SUCCESS) error = read_pipe(pipe.get(), endpoint.reply_bytes, remaining_ms(deadline), reply);
    if (error == ERROR_SUCCESS) return true;
    return fail(error == ERROR_TIMEOUT          ? Failure::Timeout
                    : error == ERROR_ACCESS_DENIED ? Failure::AccessDenied
                                                   : Failure::Disconnect);
}

inline analysis::AnalysisHostClientResult analysis_request_internal(
    const HostOptions &options, const analysis::AnalysisHostRequest &request, DWORD timeout_ms,
    bool auto_start_if_absent) {
    using Failure = analysis::AnalysisHostClientFailure;
    analysis::AnalysisHostClientResult result;
    result.failure = Failure::InvalidRequest;
    analysis::AnalysisHostWireRequest wire{};
    std::wstring user_sid;
    if (!analysis_wire::encode_request_wire(request, &wire) || !detail::own_user_sid(&user_sid)) return result;
    const ClientEndpoint endpoint{
        analysis::AnalysisHostEndpoint::pipe_name(user_sid, options.endpoint_scope), user_sid,
        analysis::analysis_host_object_security_valid, true, true,
        sizeof(analysis::AnalysisHostWireReply) + analysis::kAnalysisMaxBytes};
    ProcessIdentity server;
    std::vector<unsigned char> bytes;
    if (!exchange(options, endpoint, wire, GetTickCount64() + timeout_ms, auto_start_if_absent, &server, &bytes,
                  &result))
        return result;
    const bool accepted = analysis_wire::decode_reply_wire(bytes.data(), bytes.size(), &result.reply) &&
        result.reply.protocol_failure == analysis::AnalysisHostProtocolFailure::None;
    result.failure = accepted ? Failure::None : Failure::ProtocolRejected;
    if (accepted) result.platform_result_code = result.reply.platform_result_code;
    return result;
}

/** Doctor 已停用時，主機仍可能為了分析收集而繼續執行。 */
inline bool kept_by_analysis(const HostOptions &options, const ProcessIdentity &server, std::uint64_t deadline) {
    if (WaitForSingleObject(server.process.get(), 0) == WAIT_OBJECT_0) return false;
    const auto status = analysis_request_internal(options, {}, remaining_ms(deadline), false);
    return status.failure == analysis::AnalysisHostClientFailure::None &&
        status.reply.outcome == analysis::AnalysisControlOutcome::Ack && status.reply.status.enabled;
}

inline DoctorHostClientResult request_internal(
    const HostOptions &options, const DoctorHostRequest &request, DWORD timeout_ms, bool auto_start_if_absent) {
    DoctorHostClientResult result;
    result.failure = DoctorHostClientFailure::InvalidRequest;
    DoctorHostWireRequest wire;
    std::wstring user_sid;
    if (!encode_request_wire(request, &wire) || !detail::own_user_sid(&user_sid)) return result;
    const auto deadline = GetTickCount64() + timeout_ms;
    const bool maintenance = maintenance_host_command(request.command);
    const ClientEndpoint endpoint{DoctorHostEndpoint::pipe_name(user_sid, options.endpoint_scope), user_sid,
                                  pipe_security_valid, maintenance, false, sizeof(DoctorHostWireReply)};
    ProcessIdentity server;
    std::vector<unsigned char> bytes;
    if (!exchange(options, endpoint, wire, deadline, auto_start_if_absent, &server, &bytes, &result)) return result;
    const auto &reply = result.reply;
    if (!decode_reply_wire(bytes.data(), bytes.size(), &result.reply)) {
        result.failure = DoctorHostClientFailure::Disconnect;
        return result;
    }
    if (reply.protocol_failure != DoctorHostProtocolFailure::None) {
        result.failure = DoctorHostClientFailure::ProtocolRejected;
        return result;
    }
    result.failure = DoctorHostClientFailure::None;
    result.platform_result_code = reply.platform_result_code;

    // 主機該結束時等它真的結束，安裝程式才能安全換掉執行檔。
    const bool succeeded = reply.failure == DoctorStoreFailure::None;
    const bool exits = request.command == DoctorHostCommand::ResumeForUpgrade
        ? !succeeded || (!reply.status.enabled && !kept_by_analysis(options, server, deadline))
        : maintenance && succeeded;
    if (!exits) return result;
    const DWORD wait = WaitForSingleObject(server.process.get(), remaining_ms(deadline));
    if (wait == WAIT_OBJECT_0) return result;
    result.platform_result_code =
        wait == WAIT_FAILED ? detail::hresult_from_last_error() : HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    result.failure = wait == WAIT_FAILED ? DoctorHostClientFailure::Disconnect : DoctorHostClientFailure::Timeout;
    return result;
}

inline HostOptions product_host_options() {
    return {doctor_directory(), {build_info::product_version, build_info::source_commit}, current_executable_path(),
            kDoctorHostProductRunKey};
}

inline int run_owner(const HostOptions &options, DoctorHostOwner::Mode mode) {
    auto result = DoctorHostExitCode::Error;
    try {
        result = DoctorHostOwner(options, mode).run();
    } catch (...) {
    }
    return static_cast<int>(result);
}

inline int run_maintenance(const HostOptions &options, DoctorHostMaintenanceAction action, DWORD timeout_ms) {
    bool succeeded = false;
    try {
        DoctorHostRequest request;
        request.command = maintenance_command(action);
        if (maintenance_process_token_valid() && maintenance_host_command(request.command)) {
            const auto result = request_internal(options, request, timeout_ms, true);
            succeeded = result.failure == DoctorHostClientFailure::None &&
                result.reply.failure == DoctorStoreFailure::None;
        }
    } catch (...) {
    }
    return static_cast<int>(succeeded ? DoctorHostExitCode::Success : DoctorHostExitCode::Error);
}

} // namespace doctor_host_detail

namespace doctor_host {

using Mode = doctor_host_detail::DoctorHostOwner::Mode;

inline int run_once() {
    return doctor_host_detail::run_owner(doctor_host_detail::product_host_options(), Mode::Once);
}

inline int run_collector() {
    return doctor_host_detail::run_owner(doctor_host_detail::product_host_options(), Mode::Collector);
}

inline int run_maintenance(DoctorHostMaintenanceAction action) {
    return doctor_host_detail::run_maintenance(
        doctor_host_detail::product_host_options(), action, doctor_host_detail::kMaintenanceTimeoutMs);
}

inline DoctorHostClientResult request(const DoctorHostRequest &request, DWORD timeout_ms, bool auto_start_if_absent) {
    return doctor_host_detail::request_internal(
        doctor_host_detail::product_host_options(), request, timeout_ms, auto_start_if_absent);
}

inline analysis::AnalysisHostClientResult analysis_request(
    const analysis::AnalysisHostRequest &request, DWORD timeout_ms, bool auto_start_if_absent) {
    return doctor_host_detail::analysis_request_internal(
        doctor_host_detail::product_host_options(), request, timeout_ms, auto_start_if_absent);
}

} // namespace doctor_host

#ifdef BOSHIAMY_DOCTOR_HOST_TESTING
using DoctorHostTestProducer = doctor_host_detail::ProducerIdentity;

namespace doctor_host_test {

using doctor_host::Mode;

struct Options : doctor_host_detail::HostOptions {
    Options() {
        idle_timeout_ms = 30'000;
        test_environment = true;
    }
};

inline int run_once(const Options &options) { return doctor_host_detail::run_owner(options, Mode::Once); }
inline int run_collector(const Options &options) { return doctor_host_detail::run_owner(options, Mode::Collector); }

inline int run_owner_from_environment(Mode mode) {
    Options options;
    return doctor_host_detail::environment_host_options(&options) ? doctor_host_detail::run_owner(options, mode)
                                                                  : static_cast<int>(DoctorHostExitCode::Error);
}
inline int run_once_from_environment() { return run_owner_from_environment(Mode::Once); }
inline int run_collector_from_environment() { return run_owner_from_environment(Mode::Collector); }

inline int run_maintenance_from_environment(DoctorHostMaintenanceAction action) {
    Options options;
    return doctor_host_detail::environment_host_options(&options)
        ? doctor_host_detail::run_maintenance(options, action, doctor_host_detail::kMaintenanceTimeoutMs)
        : static_cast<int>(DoctorHostExitCode::Error);
}

inline DoctorHostClientResult request(
    const Options &options, const DoctorHostRequest &request, DWORD timeout_ms, bool auto_start_if_absent) {
    return doctor_host_detail::request_internal(options, request, timeout_ms, auto_start_if_absent);
}

inline DoctorHostClientResult maintenance_request(
    const Options &options, DoctorHostMaintenanceAction action, DWORD timeout_ms) {
    DoctorHostRequest value;
    value.command = doctor_host_detail::maintenance_command(action);
    return request(options, value, timeout_ms, true);
}

inline analysis::AnalysisHostClientResult analysis_request(
    const Options &options, const analysis::AnalysisHostRequest &request, DWORD timeout_ms,
    bool auto_start_if_absent) {
    return doctor_host_detail::analysis_request_internal(options, request, timeout_ms, auto_start_if_absent);
}

inline bool encode_wire_request(const DoctorHostRequest &request, DoctorHostWireRequest *wire) {
    return doctor_host_detail::encode_request_wire(request, wire);
}

} // namespace doctor_host_test
#endif

} // namespace boshiamy::doctor

#endif
