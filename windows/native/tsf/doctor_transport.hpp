#ifndef BOSHIAMY_TSF_DOCTOR_TRANSPORT_HPP
#define BOSHIAMY_TSF_DOCTOR_TRANSPORT_HPP

#define WIN32_LEAN_AND_MEAN
#include "../win32.hpp"
#include <bcrypt.h>
#include <securityappcontainer.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <cstring>
#include <iterator>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace boshiamy::doctor {

inline constexpr std::uint32_t kProtocolVersion = 2;
inline constexpr std::uint32_t kSchemaVersion = 1;
inline constexpr std::size_t kScopeTokenCapacity = 8;
inline constexpr std::size_t kQueueCapacity = 256;
inline constexpr std::uint64_t kCollectorHeartbeatTimeoutMs = 5000;

enum class ScopeToken : std::uint32_t {
    Default = 0,
    Text = 1,
    Number = 2,
    Private = 3,
    Password = 4,
    Pin = 5,
    Unsupported = 6
};

enum class ScopeClass : std::uint32_t { Unknown = 0, Ordinary = 1, Sensitive = 2 };
enum class WriteResult : std::uint32_t { Written, Disabled, Full, Invalid };
enum class ReadResult : std::uint32_t { Read, Empty, Invalid };
enum class Event : std::uint32_t {
    Created = 1,
    ActivateBegin = 2,
    ActivateEnd = 3,
    KeySinkAdvice = 4,
    Focus = 5,
    TestDown = 6,
    KeyDown = 7,
    EditRequest = 8,
    EditApplied = 9,
    Deactivate = 10,
    ExtendedInterfaceQuery = 11,
    ShiftTestUp = 12,
    ShiftUp = 13,
    EngineAction = 14,
    CandidateUpdate = 15,
    CandidatePublish = 16,
    SettingsReload = 17,
    DictionaryLoad = 18
};

enum class HostKind : std::uint32_t {
    Other = 0,
    WindowsTerminal = 1,
    Conhost = 2,
    Code = 3,
    Chrome = 4,
    Notepad = 5,
    SearchHost = 6,
    MicrosoftStore = 7,
    WslHost = 8
};

struct ScopeObservation {
    std::int32_t query_result = E_UNEXPECTED;
    std::int32_t app_property_hr = E_PENDING;
    std::int32_t request_outer_hr = E_PENDING;
    std::int32_t request_inner_hr = E_PENDING;
    std::int32_t range_hr = E_PENDING;
    std::int32_t property_value_hr = E_PENDING;
    std::int32_t unpack_hr = E_PENDING;
    std::uint32_t variant_type = 0;
    std::uint32_t token_count = 0;
    bool context_available = false;
    bool context_disabled = false;
    bool truncated = false;
    std::array<ScopeToken, kScopeTokenCapacity> tokens{};
    std::array<std::uint32_t, kScopeTokenCapacity> raw_tokens{};
};

inline ScopeClass classify_scope(const ScopeObservation &scope) noexcept {
    if (!scope.context_available) return ScopeClass::Unknown;
    if (scope.context_disabled) return ScopeClass::Sensitive;
    if (FAILED(scope.query_result) || !scope.token_count || scope.token_count > kScopeTokenCapacity || scope.truncated)
        return ScopeClass::Unknown;
    auto result = ScopeClass::Ordinary;
    for (std::size_t i = 0; i < scope.token_count; ++i) {
        const auto token = scope.tokens[i];
        if (token >= ScopeToken::Private && token <= ScopeToken::Pin) return ScopeClass::Sensitive;
        if (token > ScopeToken::Number) result = ScopeClass::Unknown;
    }
    return result;
}

struct alignas(8) EventRecord {
    std::uint64_t producer_id = 0;
    std::uint64_t operation_id = 0;
    std::uint64_t sequence = 0;
    std::uint64_t monotonic_ns = 0;
    std::uint32_t schema_version = 0;
    std::uint32_t event_code = 0;
    std::uint32_t callback_source = 0;
    std::uint32_t scope = 0;
    std::int32_t result_code = E_PENDING;
    std::uint32_t duration_us = 0;
    std::uint32_t flags = 0;
    std::uint32_t reserved = 0;
};

static_assert(sizeof(EventRecord) == 64, "Doctor event ABI must stay 64 bytes");
static_assert(std::is_trivially_copyable_v<EventRecord>);
static_assert(std::is_standard_layout_v<EventRecord>);

struct ColdLoad {
    enum State : std::uint8_t { None, Pending, Done };

    std::uint64_t start_ns = 0;
    std::uint64_t end_ns = 0;
    std::int32_t result = E_PENDING;
    State state = State::None;
};

/** 共享記憶體裡的欄位範圍診斷；整塊以 32 位元字組搬移，欄位順序就是協定。 */
struct ScopeSummary {
    std::int32_t scope_query_hr = E_UNEXPECTED;
    std::int32_t scope_app_property_hr = E_PENDING;
    std::int32_t scope_request_outer_hr = E_PENDING;
    std::int32_t scope_request_inner_hr = E_PENDING;
    std::int32_t scope_range_hr = E_PENDING;
    std::int32_t scope_property_value_hr = E_PENDING;
    std::int32_t scope_unpack_hr = E_PENDING;
    std::uint32_t scope_variant_type = 0;
    std::uint32_t scope_token_count = 0;
    std::uint32_t scope_truncated = 0;
    std::array<std::uint32_t, kScopeTokenCapacity> scope_raw_tokens{};
};
inline constexpr std::size_t kScopeWords = 10 + kScopeTokenCapacity;
static_assert(sizeof(ScopeSummary) == kScopeWords * sizeof(LONG) && std::is_trivially_copyable_v<ScopeSummary>);

struct QueueSnapshot : ScopeSummary {
    bool valid = false;
    std::uint64_t epoch = 0;
    std::uint64_t heartbeat_ms = 0;
    std::uint64_t producer_id = 0;
    std::uint64_t process_creation = 0;
    std::uint32_t process_id = 0;
    std::uint32_t host_kind = 0;
    std::uint32_t integrity_rid = 0;
    std::uint32_t app_container = 0;
    std::int32_t token_result_hr = E_UNEXPECTED;
    std::uint32_t scope_class = 0;
    std::uint64_t events_written = 0;
    std::uint64_t dropped = 0;
    std::uint64_t queued = 0;
};

namespace detail {

inline constexpr std::uint64_t kStorageReady = 0x524f43444f435631ULL;
inline constexpr std::uint64_t kStorageInitializing = 0x494e49544f435631ULL;

/**
 * 建在共享記憶體上的多生產者有界佇列共用的原子操作；Control 與 Slot 的版面由各個佇列自己決定。
 * 寫入循序一致：先前寫好的內容一定先被其他程序看到，之後的讀取也不會提前。
 */
struct QueueAccess {
    static std::uint64_t load(volatile LONG64 &value) noexcept { return __atomic_load_n(&value, __ATOMIC_ACQUIRE); }
    static std::uint32_t load(volatile LONG &value) noexcept { return __atomic_load_n(&value, __ATOMIC_ACQUIRE); }
    static void store(volatile LONG64 &target, std::uint64_t value) noexcept {
        __atomic_store_n(&target, value, __ATOMIC_SEQ_CST);
    }
    static void store(volatile LONG &target, std::uint32_t value) noexcept {
        __atomic_store_n(&target, value, __ATOMIC_SEQ_CST);
    }
    static std::uint64_t increment(volatile LONG64 &target) noexcept { return InterlockedIncrement64(&target); }

    /** 目前值等於 expected 才換成 desired；回傳是否由這次呼叫換掉。 */
    static bool replace(volatile LONG64 &target, std::uint64_t expected, std::uint64_t desired) noexcept {
        return static_cast<std::uint64_t>(InterlockedCompareExchange64(&target, desired, expected)) == expected;
    }

    /** 寫入端佔用下一個位置；已滿或連續搶輸 16 次時回傳空指標。 */
    template <typename Control, typename Slot, std::size_t Capacity>
    static Slot *claim_write(Control &control, std::array<Slot, Capacity> &slots, std::uint64_t *position) noexcept {
        for (std::size_t attempt = 0; attempt < 16; ++attempt) {
            *position = load(control.write_index);
            if (*position - load(control.read_index) >= Capacity) break;
            Slot &slot = slots[*position % Capacity];
            const auto ahead = static_cast<std::int64_t>(load(slot.sequence) - *position);
            if (ahead < 0) break;
            if (!ahead && replace(control.write_index, *position, *position + 1)) return &slot;
        }
        return nullptr;
    }

    /** 讀取端佔用下一個寫好的位置；佇列已空或 attempts 用完時回傳空指標。 */
    template <typename Control, typename Slot, std::size_t Capacity>
    static Slot *claim_read(Control &control, std::array<Slot, Capacity> &slots, std::uint64_t *position,
                            std::size_t *attempts) noexcept {
        while (*attempts) {
            --*attempts;
            const auto write_position = load(control.write_index);
            *position = load(control.read_index);
            Slot &slot = slots[*position % Capacity];
            if (*position >= write_position || load(slot.sequence) != *position + 1) break;
            if (replace(control.read_index, *position, *position + 1)) return &slot;
        }
        return nullptr;
    }

    template <typename Control>
    static std::uint64_t queued_count(Control &control) noexcept {
        const auto write = load(control.write_index);
        const auto read = load(control.read_index);
        return write >= read ? write - read : 0;
    }

    /** 收集端在期限內更新過心跳；now 早於心跳時不採信。 */
    template <typename Control>
    static bool collector_alive(Control &control, std::uint64_t now_ms) noexcept {
        const auto heartbeat = load(control.heartbeat_ms);
        return heartbeat && now_ms >= heartbeat && now_ms - heartbeat <= kCollectorHeartbeatTimeoutMs;
    }
};

inline std::uint64_t read_i64(volatile LONG64 *value) noexcept { return QueueAccess::load(*value); }

inline HRESULT hresult_from_last_error() noexcept { return HRESULT_FROM_WIN32(GetLastError()); }

inline std::uint64_t ticks(const FILETIME &time) noexcept {
    return static_cast<std::uint64_t>(time.dwHighDateTime) << 32 | time.dwLowDateTime;
}

inline bool creation_stamp(HANDLE process, std::uint64_t *stamp) noexcept {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return false;
    *stamp = ticks(created);
    return true;
}

inline bool process_creation_stamp(std::uint64_t *stamp) noexcept { return creation_stamp(GetCurrentProcess(), stamp); }

inline bool process_creation_stamp(DWORD pid, std::uint64_t *stamp) noexcept {
    const win32::Handle process(pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr);
    return process && creation_stamp(process.get(), stamp);
}

inline HostKind host_kind() noexcept {
    static constexpr struct {
        const wchar_t *image;
        HostKind kind;
    } kHosts[] = {
        {L"WindowsTerminal.exe", HostKind::WindowsTerminal},
        {L"conhost.exe", HostKind::Conhost},
        {L"Code.exe", HostKind::Code},
        {L"wslhost.exe", HostKind::WslHost},
        {L"wsl.exe", HostKind::WslHost},
        {L"chrome.exe", HostKind::Chrome},
        {L"notepad.exe", HostKind::Notepad},
        {L"SearchHost.exe", HostKind::SearchHost},
        {L"SearchUI.exe", HostKind::SearchHost},
        {L"WinStore.App.exe", HostKind::MicrosoftStore},
        {L"MicrosoftStore.exe", HostKind::MicrosoftStore},
        {L"StoreExperienceHost.exe", HostKind::MicrosoftStore},
    };
    wchar_t path[2048]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, std::size(path));
    if (length >= std::size(path)) return HostKind::Other;
    const wchar_t *image = path + std::wstring_view(path, length).find_last_of(L"\\/") + 1;
    for (const auto &host : kHosts)
        if (CompareStringOrdinal(image, -1, host.image, -1, TRUE) == CSTR_EQUAL) return host.kind;
    return HostKind::Other;
}

inline std::uint64_t random_producer_id(std::uint64_t creation, DWORD pid) noexcept {
    std::uint64_t result = 0;
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&result), sizeof(result), BCRYPT_USE_SYSTEM_PREFERRED_RNG))
        result = creation ^ (static_cast<std::uint64_t>(pid) << 32) ^ GetTickCount64();
    result &= 0x7fffffffffffffffULL;
    return result ? result : 1;
}

inline std::wstring mapping_leaf(DWORD pid, std::uint64_t creation) {
    wchar_t name[96]{};
    std::swprintf(name, std::size(name), L"LiuKaiDoctorP0-%lu-%016llx", pid, creation);
    return name;
}

inline std::wstring local_mapping_name(DWORD pid, std::uint64_t creation) {
    return L"Local\\" + mapping_leaf(pid, creation);
}

inline std::wstring mutex_name(const std::wstring &user_sid) { return L"Global\\LiuKaiDoctorWriter-" + user_sid; }

/** 程序的權杖；失敗時為空，錯誤碼在 GetLastError。 */
inline win32::Handle process_token(HANDLE process = GetCurrentProcess(), DWORD access = TOKEN_QUERY) noexcept {
    HANDLE token = nullptr;
    OpenProcessToken(process, access, &token);
    return win32::Handle(token);
}

/** 固定大小的權杖資訊。 */
template <typename T>
HRESULT token_value(HANDLE token, TOKEN_INFORMATION_CLASS kind, T *value) noexcept {
    DWORD copied = 0;
    return GetTokenInformation(token, kind, value, sizeof(*value), &copied) ? S_OK : hresult_from_last_error();
}

struct TokenIdentity {
    std::uint32_t integrity_rid = 0;
    std::uint32_t app_container = 0;
    std::int32_t result_hr = E_UNEXPECTED;
};

inline TokenIdentity token_identity(HANDLE token) {
    if (!token || token == INVALID_HANDLE_VALUE) return {0, 0, E_INVALIDARG};
    const auto label = win32::token_information(token, TokenIntegrityLevel);
    if (label.empty()) return {0, 0, hresult_from_last_error()};
    TokenIdentity result;
    const PSID sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(label.data())->Label.Sid;
    const UCHAR count = *GetSidSubAuthorityCount(sid);
    if (!count) return result;
    result.integrity_rid = *GetSidSubAuthority(sid, count - 1);
    BOOL app_container = FALSE;
    result.result_hr = token_value(token, TokenIsAppContainer, &app_container);
    result.app_container = app_container != FALSE;
    return result;
}

inline TokenIdentity own_token_identity() {
    const auto token = process_token();
    return token ? token_identity(token.get()) : TokenIdentity{0, 0, hresult_from_last_error()};
}

/** TokenUser 與 TokenAppContainerSid 的第一個欄位都是 SID 指標；沒有時回傳空字串。 */
inline bool token_sid_text(HANDLE token, TOKEN_INFORMATION_CLASS kind, std::wstring *text) {
    const auto data = win32::token_information(token, kind);
    *text = data.empty() ? std::wstring() : win32::sid_text(*reinterpret_cast<const PSID *>(data.data()));
    return !text->empty();
}

inline bool token_user_sid(HANDLE token, std::wstring *text) { return token_sid_text(token, TokenUser, text); }

inline bool own_app_container_sid(std::wstring *text) {
    return token_sid_text(process_token().get(), TokenAppContainerSid, text);
}

inline bool own_user_sid(std::wstring *text) { return token_user_sid(process_token().get(), text); }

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
    const auto identity = token_identity(token);
    context.result = identity.result_hr;
    if (SUCCEEDED(context.result)) context.result = token_value(token, TokenSessionId, &context.session_id);
    if (SUCCEEDED(context.result)) context.result = token_value(token, TokenElevation, &elevation);
    if (SUCCEEDED(context.result) && !token_user_sid(token, &context.user_sid)) context.result = E_ACCESSDENIED;
    if (FAILED(context.result)) return context;
    context.elevated = elevation.TokenIsElevated;
    context.integrity_rid = identity.integrity_rid;
    context.app_container = identity.app_container;
    return context;
}

/** 互動工作階段裡沒有提升權限的同一位使用者。 */
template <typename Identity>
bool ordinary_same_user(const Identity &identity, const std::wstring &expected_sid, DWORD expected_session) noexcept {
    return !identity.user_sid.empty() && identity.user_sid == expected_sid && identity.session_id &&
        identity.session_id == expected_session && !identity.elevated && !identity.app_container &&
        identity.integrity_rid == SECURITY_MANDATORY_MEDIUM_RID;
}

inline bool normal_same_user(const TokenContext &context, const std::wstring &expected_sid, DWORD expected_session) {
    return SUCCEEDED(context.result) && ordinary_same_user(context, expected_sid, expected_session);
}

/** SYSTEM、LocalService 或 NetworkService。 */
inline bool service_account(const std::wstring &user_sid) noexcept {
    return user_sid == L"S-1-5-18" || user_sid == L"S-1-5-19" || user_sid == L"S-1-5-20";
}

inline std::vector<unsigned char> sid_bytes(PSID sid) {
    const auto *bytes = static_cast<const unsigned char *>(sid);
    return {bytes, bytes + GetLengthSid(sid)};
}

inline HRESULT token_sid_copy(HANDLE token, std::vector<unsigned char> *copy) {
    const auto user = win32::token_information(token, TokenUser);
    if (user.empty()) return hresult_from_last_error();
    *copy = sid_bytes(reinterpret_cast<const TOKEN_USER *>(user.data())->User.Sid);
    return S_OK;
}

inline HRESULT token_session_id(HANDLE token, DWORD *session_id) {
    return token_value(token, TokenSessionId, session_id);
}

inline HRESULT token_sid_and_session(HANDLE token, std::vector<unsigned char> *sid, DWORD *session_id) {
    const HRESULT result = token_sid_copy(token, sid);
    return FAILED(result) ? result : token_session_id(token, session_id);
}

inline HRESULT own_sid_and_session(std::vector<unsigned char> *sid, DWORD *session_id) {
    const auto token = process_token();
    return token ? token_sid_and_session(token.get(), sid, session_id) : hresult_from_last_error();
}

inline bool same_user_session(const std::vector<unsigned char> &left_sid, DWORD left_session,
                              const std::vector<unsigned char> &right_sid, DWORD right_session) noexcept {
    return !left_sid.empty() && left_sid == right_sid && left_session == right_session;
}

inline std::wstring mapping_security_sddl(const std::wstring &user_sid, const std::wstring &package_sid) {
    const auto owner = L"O:" + user_sid + L"D:P(A;;0x6;;;" + user_sid + L")";
    return package_sid.empty() ? owner : owner + L"(A;;0x20006;;;" + package_sid + L")";
}

inline HRESULT app_container_named_object_path(HANDLE token, std::wstring *path) {
    ULONG length = 0;
    if (!GetAppContainerNamedObjectPath(token, nullptr, 0, nullptr, &length) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return hresult_from_last_error();
    if (!length) return E_UNEXPECTED;
    // 多留一格：回傳長度可能含也可能不含結尾的 NUL。
    std::vector<wchar_t> buffer(length + 1);
    if (!GetAppContainerNamedObjectPath(token, nullptr, length, buffer.data(), &length))
        return hresult_from_last_error();
    *path = buffer.data();
    return S_OK;
}

struct TargetMappingIdentity {
    std::wstring name;
    std::vector<unsigned char> owner_sid;
    bool app_container = false;
};

inline HRESULT process_target_mapping(DWORD pid, std::uint64_t expected_creation, bool require_same_user_session,
                                      TargetMappingIdentity *identity) {
    if (!pid || !expected_creation) return E_INVALIDARG;
    *identity = {};
    const win32::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    std::uint64_t actual_creation = 0;
    if (!process || !creation_stamp(process.get(), &actual_creation)) return hresult_from_last_error();
    if (actual_creation != expected_creation) return HRESULT_FROM_WIN32(ERROR_RETRY);
    const auto token = process_token(process.get());
    if (!token) return hresult_from_last_error();

    DWORD session = 0;
    HRESULT result = token_sid_and_session(token.get(), &identity->owner_sid, &session);
    BOOL app_container = FALSE;
    if (SUCCEEDED(result)) result = token_value(token.get(), TokenIsAppContainer, &app_container);
    if (FAILED(result)) return result;
    identity->app_container = app_container != FALSE;

    if (require_same_user_session) {
        std::vector<unsigned char> own_sid;
        DWORD own_session = 0;
        result = own_sid_and_session(&own_sid, &own_session);
        if (FAILED(result)) return result;
        if (!same_user_session(own_sid, own_session, identity->owner_sid, session)) return E_ACCESSDENIED;
    }

    if (!identity->app_container || pid == GetCurrentProcessId()) {
        identity->name = local_mapping_name(pid, expected_creation);
        return S_OK;
    }
    std::wstring prefix;
    result = app_container_named_object_path(token.get(), &prefix);
    if (FAILED(result)) return result;
    if (prefix.empty() || prefix.back() != L'\\') prefix += L'\\';
    identity->name = prefix + mapping_leaf(pid, expected_creation);
    return S_OK;
}

inline HRESULT kernel_object_owner_sid(HANDLE object, std::vector<unsigned char> *sid_copy) {
    auto descriptor = win32::object_security(object, OWNER_SECURITY_INFORMATION);
    const PSID owner = descriptor.empty() ? nullptr : win32::SecurityParts(descriptor.data()).owner;
    if (!owner) return win32::last_hresult();
    *sid_copy = sid_bytes(owner);
    return S_OK;
}

/** 物件擁有者必須就是 expected，否則可能是別人搶先建立的同名物件。 */
inline HRESULT require_owner(HANDLE object, const std::vector<unsigned char> &expected) {
    std::vector<unsigned char> owner;
    const HRESULT result = kernel_object_owner_sid(object, &owner);
    return FAILED(result) || owner == expected ? result : E_ACCESSDENIED;
}

inline HRESULT open_mapping(const std::wstring &name, win32::Handle *mapping) noexcept {
    mapping->reset(OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL, FALSE, name.c_str()));
    return *mapping ? S_OK : hresult_from_last_error();
}

inline win32::View map_view(HANDLE mapping, std::size_t size) noexcept {
    return win32::View(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, size));
}

/** 建立具名共享記憶體；同一程序已經建好同名的區段時改為開啟它，existing 說明是哪一種。 */
inline HRESULT create_mapping(const std::wstring &name, SECURITY_ATTRIBUTES *security, std::size_t size,
                              win32::Handle *mapping, bool *existing) noexcept {
    mapping->reset();
    SetLastError(ERROR_SUCCESS);
    mapping->reset(CreateFileMappingW(INVALID_HANDLE_VALUE, security, PAGE_READWRITE, 0, static_cast<DWORD>(size),
                                      name.c_str()));
    const DWORD error = GetLastError();
    *existing = error == ERROR_ALREADY_EXISTS || (!*mapping && error == ERROR_ACCESS_DENIED);
    if (!*existing) return *mapping ? S_OK : HRESULT_FROM_WIN32(error);
    mapping->reset();
    return open_mapping(name, mapping);
}

} // namespace detail

struct UserSecurity : win32::Security {
    using Security::Security;

    static UserSecurity create_mapping() {
        const auto token = detail::process_token();
        if (!token) return UserSecurity(detail::hresult_from_last_error());
        std::wstring user_sid;
        std::wstring package_sid;
        BOOL app_container = FALSE;
        if (!detail::token_user_sid(token.get(), &user_sid) ||
            FAILED(detail::token_value(token.get(), TokenIsAppContainer, &app_container)) ||
            (app_container && !detail::token_sid_text(token.get(), TokenAppContainerSid, &package_sid)))
            return UserSecurity(E_ACCESSDENIED);
        return UserSecurity(detail::mapping_security_sddl(user_sid, package_sid));
    }

    static UserSecurity create_mutex() {
        const auto token = detail::process_token();
        if (!token) return UserSecurity(detail::hresult_from_last_error());
        std::wstring user_sid;
        if (!detail::token_user_sid(token.get(), &user_sid)) return UserSecurity(E_ACCESSDENIED);
        return UserSecurity(L"O:" + user_sid + L"D:P(A;;0x1f0001;;;" + user_sid + L")");
    }
};

template<std::size_t Capacity = kQueueCapacity, std::uint32_t Protocol = kProtocolVersion>
class SharedQueue : detail::QueueAccess {
public:
    struct Slot {
        volatile LONG64 sequence = 0;
        volatile LONG64 epoch = 0;
        volatile LONG accepted = 0;
        EventRecord record{};
    };

    struct Control {
        volatile LONG64 magic;
        volatile LONG protocol;
        volatile LONG capacity;
        volatile LONG64 epoch;
        volatile LONG enabled;
        volatile LONG64 heartbeat_ms;
        volatile LONG64 write_index;
        volatile LONG64 read_index;
        volatile LONG64 operation_index;
        volatile LONG64 events_written;
        volatile LONG64 dropped;
        volatile LONG64 producer_id;
        volatile LONG64 process_creation;
        volatile LONG process_id;
        volatile LONG host_kind;
        volatile LONG integrity_rid;
        volatile LONG app_container;
        volatile LONG token_result_hr;
        volatile LONG64 scope_generation;
        volatile LONG scope_class;
        volatile LONG scope[kScopeWords];
    };

    struct Storage {
        Control control{};
        std::array<Slot, Capacity> slots{};
    };

    static constexpr std::size_t storage_bytes() noexcept { return sizeof(Storage); }

    explicit SharedQueue(void *storage) noexcept
        : storage_(static_cast<Storage *>(storage)), control_(static_cast<Control *>(storage)) {
        static_assert(Capacity > 0 && offsetof(Storage, control) == 0);
        static_assert(sizeof(Storage) < 0x100000000ULL);
    }

    bool valid() const noexcept {
        return control_ && load(control_->magic) == detail::kStorageReady &&
            load(control_->protocol) == Protocol &&
            load(control_->capacity) == Capacity;
    }

    bool initialize_if_empty() noexcept {
        if (!control_) return false;
        // 只有新建、由系統清成零的區段 magic 才是零；其餘欄位因此不必再歸零。
        if (!replace(control_->magic, 0, detail::kStorageInitializing)) return valid();
        for (std::size_t i = 0; i < Capacity; ++i) store(storage_->slots[i].sequence, i);
        store(control_->protocol, Protocol);
        store(control_->capacity, Capacity);
        store_scope({});
        store(control_->magic, detail::kStorageReady);
        return true;
    }

    bool initialize(std::uint64_t epoch, bool enabled) noexcept {
        if (!initialize_if_empty()) return false;
        if (load(control_->epoch) != epoch) {
            set_enabled(false);
            store(control_->epoch, epoch);
            reclaim_obsolete_slots(epoch);
        }
        return refresh_heartbeat() && set_enabled(enabled);
    }

    bool set_enabled(bool enabled) noexcept {
        if (!valid()) return false;
        store(control_->enabled, enabled);
        return true;
    }

    bool refresh_heartbeat() noexcept {
        if (!valid()) return false;
        store(control_->heartbeat_ms, GetTickCount64());
        return true;
    }

    bool can_write() const noexcept {
        if (!valid() || !load(control_->enabled) || !collector_alive(*control_, GetTickCount64())) return false;
        const auto write = load(control_->write_index);
        const auto read = load(control_->read_index);
        return write >= read && write - read < Capacity;
    }

    std::uint64_t begin_operation() noexcept {
        if (!can_write()) return 0;
        const auto value = increment(control_->operation_index);
        return value ? value : increment(control_->operation_index);
    }

    WriteResult try_write(const EventRecord &record) noexcept {
        if (!valid()) return WriteResult::Invalid;
        const auto captured_epoch = load(control_->epoch);
        if (!load(control_->enabled)) return WriteResult::Disabled;
        if (!collector_alive(*control_, GetTickCount64())) {
            store(control_->enabled, 0);
            return WriteResult::Disabled;
        }

        std::uint64_t position = 0;
        Slot *slot = claim_write(*control_, storage_->slots, &position);
        if (!slot) {
            increment(control_->dropped);
            return WriteResult::Full;
        }
        slot->record = record;
        slot->record.sequence = position + 1;
        const bool still_current = load(control_->epoch) == captured_epoch && load(control_->enabled);
        store(slot->epoch, captured_epoch);
        store(slot->accepted, still_current);
        store(slot->sequence, position + 1);
        increment(still_current ? control_->events_written : control_->dropped);
        return still_current ? WriteResult::Written : WriteResult::Disabled;
    }

    ReadResult try_read(EventRecord *record, std::uint64_t *event_epoch = nullptr) noexcept {
        if (!valid()) return ReadResult::Invalid;
        std::uint64_t position = 0;
        std::size_t attempts = Capacity;
        while (Slot *slot = claim_read(*control_, storage_->slots, &position, &attempts)) {
            const auto slot_epoch = load(slot->epoch);
            const bool accepted = load(slot->accepted);
            const bool current = slot_epoch == load(control_->epoch);
            if (accepted && current) {
                *record = slot->record;
                if (event_epoch) *event_epoch = slot_epoch;
            } else if (accepted) {
                increment(control_->dropped);
            }
            store(slot->sequence, position + Capacity);
            if (accepted && current) return ReadResult::Read;
        }
        return ReadResult::Empty;
    }

    bool publish_identity(std::uint64_t producer_id, DWORD process_id, std::uint64_t process_creation, HostKind kind,
                          const detail::TokenIdentity &token) noexcept {
        if (!valid()) return false;
        replace(control_->producer_id, 0, producer_id);
        replace(control_->process_creation, 0, process_creation);
        store(control_->process_id, process_id);
        store(control_->host_kind, static_cast<std::uint32_t>(kind));
        store(control_->integrity_rid, token.integrity_rid);
        store(control_->app_container, token.app_container);
        store(control_->token_result_hr, token.result_hr);
        return true;
    }

    bool publish_scope(const ScopeObservation &scope) noexcept {
        if (!valid()) return false;
        const auto count = std::min<std::uint32_t>(scope.token_count, kScopeTokenCapacity);
        ScopeSummary summary{
            scope.query_result, scope.app_property_hr, scope.request_outer_hr, scope.request_inner_hr, scope.range_hr,
            scope.property_value_hr, scope.unpack_hr, scope.variant_type, count, scope.truncated, {}};
        std::copy_n(scope.raw_tokens.begin(), count, summary.scope_raw_tokens.begin());
        increment(control_->scope_generation);
        store(control_->scope_class, static_cast<std::uint32_t>(classify_scope(scope)));
        store_scope(summary);
        increment(control_->scope_generation);
        return true;
    }

    ScopeClass scope_class() const noexcept {
        return valid() ? static_cast<ScopeClass>(load(control_->scope_class)) : ScopeClass::Unknown;
    }

    std::uint64_t producer_id() const noexcept { return valid() ? load(control_->producer_id) : 0; }

    QueueSnapshot snapshot() const noexcept {
        QueueSnapshot result;
        if (!valid()) return result;
        for (std::size_t attempt = 0; attempt < 2; ++attempt) {
            const auto before = load(control_->scope_generation);
            if (before & 1) continue;
            result.epoch = load(control_->epoch);
            result.heartbeat_ms = load(control_->heartbeat_ms);
            result.producer_id = load(control_->producer_id);
            result.process_creation = load(control_->process_creation);
            result.process_id = load(control_->process_id);
            result.host_kind = load(control_->host_kind);
            result.integrity_rid = load(control_->integrity_rid);
            result.app_container = load(control_->app_container);
            result.token_result_hr = load(control_->token_result_hr);
            result.scope_class = load(control_->scope_class);
            std::uint32_t words[kScopeWords];
            for (std::size_t i = 0; i < kScopeWords; ++i) words[i] = load(control_->scope[i]);
            std::memcpy(static_cast<ScopeSummary *>(&result), words, sizeof(words));
            result.events_written = load(control_->events_written);
            result.dropped = load(control_->dropped);
            result.queued = queued_count(*control_);
            result.valid = before == load(control_->scope_generation);
            if (result.valid) break;
        }
        return result;
    }

private:
    Slot &slot_at(std::uint64_t position) const noexcept { return storage_->slots[position % Capacity]; }

    void store_scope(const ScopeSummary &summary) noexcept {
        std::uint32_t words[kScopeWords];
        std::memcpy(words, &summary, sizeof(words));
        for (std::size_t i = 0; i < kScopeWords; ++i) store(control_->scope[i], words[i]);
    }

    void reclaim_obsolete_slots(std::uint64_t current_epoch) noexcept {
        // 收集端可能在推進 read_index 之後、釋出槽位之前中止，留下永遠不會再被讀到的槽位。
        if (const auto reserved = load(control_->read_index)) {
            Slot &slot = slot_at(reserved - 1);
            if (load(slot.sequence) == reserved && load(slot.epoch) != current_epoch &&
                replace(slot.sequence, reserved, reserved - 1 + Capacity) && load(slot.accepted))
                increment(control_->dropped);
        }
        for (std::size_t attempt = 0; attempt < Capacity; ++attempt) {
            const auto position = load(control_->read_index);
            if (position >= load(control_->write_index)) return;
            Slot &slot = slot_at(position);
            if (load(slot.sequence) != position + 1 || load(slot.epoch) == current_epoch) return;
            const bool accepted = load(slot.accepted);
            if (!replace(control_->read_index, position, position + 1)) continue;
            if (accepted) increment(control_->dropped);
            store(slot.sequence, position + Capacity);
        }
    }

    Storage *storage_;
    Control *control_;
};

inline std::uint64_t monotonic_nanoseconds() noexcept {
    LARGE_INTEGER frequency{};
    LARGE_INTEGER counter{};
    if (!QueryPerformanceFrequency(&frequency) || !frequency.QuadPart || !QueryPerformanceCounter(&counter)) return 0;
    const std::uint64_t now = counter.QuadPart;
    const std::uint64_t rate = frequency.QuadPart;
    return now / rate * 1000000000ULL + now % rate * 1000000000ULL / rate;
}

template<typename Loader>
auto measure_cold_load(ColdLoad &load, Loader &&loader) noexcept {
    decltype(loader()) result{};
    load.start_ns = monotonic_nanoseconds();
    try {
        result = loader();
    } catch (...) {
    }
    load.end_ns = monotonic_nanoseconds();
    load.result = result ? S_OK : E_FAIL;
    load.state = ColdLoad::State::Pending;
    return result;
}

inline std::optional<EventRecord> make_cold_load_record(const ColdLoad &load) noexcept {
    if (load.state != ColdLoad::State::Pending || load.end_ns < load.start_ns) return std::nullopt;
    if (load.result != S_OK && load.result != E_FAIL) return std::nullopt;
    const auto duration_us = (load.end_ns - load.start_ns) / 1000;
    if (duration_us > (std::numeric_limits<std::uint32_t>::max)()) return std::nullopt;

    EventRecord record{};
    record.monotonic_ns = load.end_ns;
    record.schema_version = kSchemaVersion;
    record.event_code = static_cast<std::uint32_t>(Event::DictionaryLoad);
    record.scope = static_cast<std::uint32_t>(ScopeClass::Unknown);
    record.result_code = load.result;
    record.duration_us = static_cast<std::uint32_t>(duration_us);
    return record;
}

/** 單一程序的事件佇列映射；生產端與收集端共用的擁有權與錯誤碼。 */
class QueueMapping {
public:
    using Queue = SharedQueue<kQueueCapacity>;

    HRESULT last_hr() const noexcept { return last_hr_; }

protected:
    bool fail(HRESULT result) noexcept {
        close();
        last_hr_ = result;
        return false;
    }

    bool map_view() noexcept {
        view_ = detail::map_view(mapping_.get(), Queue::storage_bytes());
        return view_ != nullptr;
    }

    void close() noexcept {
        view_.reset();
        mapping_.reset();
    }

    Queue queue() const noexcept { return Queue(view_.get()); }

    win32::Handle mapping_;
    win32::View view_;
    HRESULT last_hr_ = E_UNEXPECTED;
};

class ProcessProducer : public QueueMapping {
public:
    bool ensure() noexcept {
        if (view_) return true;
        try {
            return open();
        } catch (...) {
            return fail(E_OUTOFMEMORY);
        }
    }

    bool can_write() const noexcept { return queue().can_write(); }

    std::uint64_t begin_operation() noexcept { return queue().begin_operation(); }

    std::uint64_t begin_per_key_operation(ScopeClass scope) noexcept {
        return scope == ScopeClass::Ordinary ? begin_operation() : 0;
    }

    WriteResult try_write(EventRecord record) noexcept {
        if (!view_) return WriteResult::Disabled;
        record.producer_id = producer_id();
        record.sequence = 0;
        record.schema_version = kSchemaVersion;
        return queue().try_write(record);
    }

    void publish_scope(const ScopeObservation &scope) noexcept { queue().publish_scope(scope); }
    ScopeClass scope_class() const noexcept { return queue().scope_class(); }
    std::uint64_t producer_id() const noexcept { return queue().producer_id(); }
    std::uint64_t process_creation() const noexcept { return process_creation_; }

private:
    bool open() {
        const DWORD process_id = GetCurrentProcessId();
        if (!detail::process_creation_stamp(&process_creation_)) return fail(detail::hresult_from_last_error());
        const auto name = detail::local_mapping_name(process_id, process_creation_);
        auto security = UserSecurity::create_mapping();
        if (FAILED(security.result)) return fail(security.result);

        bool existing = false;
        const HRESULT created = detail::create_mapping(
            name, &security.attributes, Queue::storage_bytes(), &mapping_, &existing);
        if (FAILED(created)) return fail(created);

        std::vector<unsigned char> own_sid;
        DWORD own_session = 0;
        HRESULT owner = detail::own_sid_and_session(&own_sid, &own_session);
        if (SUCCEEDED(owner)) owner = detail::require_owner(mapping_.get(), own_sid);
        if (FAILED(owner)) return fail(owner);
        if (!map_view()) return fail(detail::hresult_from_last_error());

        auto shared = queue();
        if (!existing && !shared.initialize_if_empty()) return fail(E_UNEXPECTED);
        for (std::size_t attempt = 0; !shared.valid() && attempt < 32; ++attempt) SwitchToThread();
        if (!shared.valid()) return fail(HRESULT_FROM_WIN32(ERROR_BAD_FORMAT));
        if (!shared.publish_identity(detail::random_producer_id(process_creation_, process_id), process_id,
                                     process_creation_, detail::host_kind(), detail::own_token_identity()))
            return fail(E_UNEXPECTED);
        const auto snapshot = shared.snapshot();
        if (snapshot.process_id != process_id || snapshot.process_creation != process_creation_)
            return fail(HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
        last_hr_ = S_OK;
        return true;
    }

    std::uint64_t process_creation_ = 0;
};

class ProcessCollectorView : public QueueMapping {
public:
    explicit ProcessCollectorView(DWORD process_id, std::uint64_t process_creation,
                                  bool require_same_user_session = true) noexcept
        : process_id_(process_id), process_creation_(process_creation),
          require_same_user_session_(require_same_user_session) {}

    bool open() {
        close();
        mapping_open_hr_ = owner_hr_ = E_PENDING;
        detail::TargetMappingIdentity identity;
        target_hr_ = detail::process_target_mapping(
            process_id_, process_creation_, require_same_user_session_, &identity);
        if (FAILED(target_hr_)) return fail(target_hr_);
        mapping_open_hr_ = detail::open_mapping(identity.name, &mapping_);
        if (FAILED(mapping_open_hr_)) return fail(mapping_open_hr_);
        if (!map_view()) return fail(detail::hresult_from_last_error());
        owner_hr_ = detail::require_owner(mapping_.get(), identity.owner_sid);
        if (FAILED(owner_hr_)) return fail(owner_hr_);
        const auto state = snapshot();
        if (!state.valid || state.process_id != process_id_ || state.process_creation != process_creation_)
            return fail(HRESULT_FROM_WIN32(ERROR_BAD_FORMAT));
        last_hr_ = S_OK;
        return true;
    }

    bool initialize(std::uint64_t epoch, bool enabled) noexcept { return queue().initialize(epoch, enabled); }
    bool refresh_heartbeat() noexcept { return queue().refresh_heartbeat(); }
    bool disable() noexcept { return queue().set_enabled(false); }
    ReadResult read(EventRecord *record, std::uint64_t *epoch = nullptr) noexcept {
        return queue().try_read(record, epoch);
    }
    QueueSnapshot snapshot() const noexcept { return queue().snapshot(); }

    HRESULT target_hr() const noexcept { return target_hr_; }
    HRESULT mapping_open_hr() const noexcept { return mapping_open_hr_; }
    HRESULT owner_hr() const noexcept { return owner_hr_; }

private:
    DWORD process_id_;
    std::uint64_t process_creation_;
    bool require_same_user_session_;
    HRESULT target_hr_ = E_PENDING;
    HRESULT mapping_open_hr_ = E_PENDING;
    HRESULT owner_hr_ = E_PENDING;
};

} // namespace boshiamy::doctor

#endif
