#ifndef LIUKAI_WINDOWS_ANALYSIS_TRANSPORT_HPP
#define LIUKAI_WINDOWS_ANALYSIS_TRANSPORT_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include "analysis_records.hpp"
#include "tsf/doctor_transport.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace boshiamy::analysis {

inline constexpr std::size_t kAnalysisQueueCapacity = 64;
inline constexpr std::size_t kAnalysisBatchCapacity = 16;
inline constexpr std::uint64_t kAnalysisBatchIntervalMs = 250;
inline constexpr std::uint64_t kAnalysisHeartbeatTimeoutMs = 5'000;
inline constexpr std::size_t kAnalysisCodeByteCapacity = 256;
inline constexpr std::size_t kAnalysisMaximumSidCodeUnits = 184;
inline constexpr std::size_t kAnalysisPublisherCapacity = 16;
inline constexpr std::size_t kAnalysisStorageAlignment = 4096;
inline constexpr std::uint32_t kAnalysisTransportProtocol = 2;
inline constexpr std::uint32_t kInvalidAnalysisPublisherSlot =
    0xffffffffu;

enum class AnalysisWriteResult : std::uint32_t {
    Written,
    Disabled,
    Full,
    Invalid,
};

enum class AnalysisReadResult : std::uint32_t {
    Read,
    Empty,
    Invalid,
};

struct AnalysisIdentityFacts {
    DWORD process_id = 0;
    std::uint64_t process_creation = 0;
    DWORD session_id = 0;
    std::uint32_t integrity_rid = 0;
    bool elevated = false;
    bool app_container = false;
    std::int32_t token_result_hr =
        static_cast<std::int32_t>(E_UNEXPECTED);
    std::wstring user_sid;
};

class AnalysisIdentityPolicy {
public:
    static bool qualified(
        const AnalysisIdentityFacts& candidate,
        const AnalysisIdentityFacts& host) noexcept {
        return candidate.token_result_hr ==
                static_cast<std::int32_t>(S_OK) &&
            candidate.process_id != 0 &&
            candidate.process_creation != 0 &&
            candidate.session_id != 0 &&
            candidate.session_id == host.session_id &&
            candidate.integrity_rid ==
                static_cast<std::uint32_t>(
                    SECURITY_MANDATORY_MEDIUM_RID) &&
            !candidate.elevated &&
            !candidate.app_container &&
            !candidate.user_sid.empty() &&
            sid_equal(candidate.user_sid, host.user_sid) &&
            !system_sid(candidate.user_sid);
    }

    static bool same_sid(
        const std::wstring& left,
        const std::wstring& right) noexcept {
        return sid_equal(left, right);
    }

private:
    static bool sid_equal(
        const std::wstring& left,
        const std::wstring& right) noexcept {
        return !left.empty() &&
            left.size() == right.size() &&
            CompareStringOrdinal(
                left.c_str(),
                static_cast<int>(left.size()),
                right.c_str(),
                static_cast<int>(right.size()),
                FALSE) == CSTR_EQUAL;
    }

    static bool system_sid(const std::wstring& sid) noexcept {
        return sid == L"S-1-5-18" ||
            sid == L"S-1-5-19" ||
            sid == L"S-1-5-20";
    }
};

enum class AnalysisPublisherState : std::uint8_t {
    Free = 0,
    UnknownInactive = 1,
    UnknownFocused = 2,
    SensitiveInactive = 3,
    SensitiveFocused = 4,
    OrdinaryInactive = 5,
    OrdinaryFocused = 6,
    Terminal = 15,
};

inline bool analysis_publisher_owner_state(
    AnalysisPublisherState state) noexcept {
    switch (state) {
    case AnalysisPublisherState::UnknownInactive:
    case AnalysisPublisherState::UnknownFocused:
    case AnalysisPublisherState::SensitiveInactive:
    case AnalysisPublisherState::SensitiveFocused:
    case AnalysisPublisherState::OrdinaryInactive:
    case AnalysisPublisherState::OrdinaryFocused:
        return true;
    case AnalysisPublisherState::Free:
    case AnalysisPublisherState::Terminal:
    default:
        return false;
    }
}

struct AnalysisPublisherToken {
    std::uint32_t slot_index = kInvalidAnalysisPublisherSlot;
    std::uint64_t word = 0;

    bool valid() const noexcept {
        if (slot_index >= kAnalysisPublisherCapacity) return false;
        const auto state = static_cast<AnalysisPublisherState>(
            word & 0x0fULL);
        return analysis_publisher_owner_state(state);
    }
};

struct AnalysisCaptureContext {
    std::int64_t generation = 0;
    AnalysisPublisherToken publisher;
    bool present = false;

    bool valid() const noexcept {
        return present && publisher.valid();
    }
};

struct AnalysisQueuedObservation {
    std::int64_t generation = 0;
    std::uint64_t publisher_word = 0;
    std::uint32_t kind = 0;
    std::uint32_t reason = 0;
    std::uint32_t code_kind = 0;
    std::uint32_t language = 0;
    std::uint32_t code_available = 0;
    std::uint32_t code_length = 0;
    std::uint32_t unavailable = 0;
    std::uint32_t publisher_index =
        kInvalidAnalysisPublisherSlot;
    std::uint32_t reserved = 0;
    char code_bytes[kAnalysisCodeByteCapacity]{};
};

namespace analysis_transport_detail {

inline constexpr LONG64 kStorageReady =
    0x524f43594c414e41LL;
inline constexpr LONG64 kStorageInitializing =
    0x494e495453414e41LL;
inline constexpr std::uint64_t kPublisherStateBits = 4;
inline constexpr std::uint64_t kPublisherStateMask =
    (1ULL << kPublisherStateBits) - 1;
inline constexpr std::uint64_t kPublisherGenerationMaximum =
    (1ULL << 60) - 1;

inline std::uint64_t read_i64(volatile LONG64* value) noexcept {
    return static_cast<std::uint64_t>(
        __atomic_load_n(value, __ATOMIC_ACQUIRE));
}

inline LONG read_i32(volatile LONG* value) noexcept {
    return __atomic_load_n(value, __ATOMIC_ACQUIRE);
}

inline AnalysisPublisherState publisher_state(
    std::uint64_t word) noexcept {
    return static_cast<AnalysisPublisherState>(
        word & kPublisherStateMask);
}

inline std::uint64_t publisher_generation(
    std::uint64_t word) noexcept {
    return word >> kPublisherStateBits;
}

inline std::uint64_t publisher_word(
    std::uint64_t generation,
    AnalysisPublisherState state) noexcept {
    return (generation << kPublisherStateBits) |
        static_cast<std::uint64_t>(state);
}

inline std::uint64_t next_publisher_word(
    std::uint64_t expected,
    AnalysisPublisherState state) noexcept {
    const auto generation = publisher_generation(expected);
    if (generation >= kPublisherGenerationMaximum) {
        return publisher_word(
            kPublisherGenerationMaximum,
            AnalysisPublisherState::Terminal);
    }
    return publisher_word(generation + 1, state);
}

inline bool compare_exchange_publisher(
    volatile LONG64* slot,
    std::uint64_t expected,
    std::uint64_t desired,
    std::uint64_t* published) noexcept {
    if (!slot || !published) return false;
    const auto observed =
        static_cast<std::uint64_t>(
            InterlockedCompareExchange64(
                slot,
                static_cast<LONG64>(desired),
                static_cast<LONG64>(expected)));
    if (observed != expected) return false;
    *published = desired;
    return true;
}

inline AnalysisPublisherState publisher_state(
    const doctor::ScopeObservation& scope,
    bool focused) noexcept {
    switch (doctor::classify_scope(scope)) {
    case doctor::ScopeClass::Ordinary:
        return focused
            ? AnalysisPublisherState::OrdinaryFocused
            : AnalysisPublisherState::OrdinaryInactive;
    case doctor::ScopeClass::Sensitive:
        return focused
            ? AnalysisPublisherState::SensitiveFocused
            : AnalysisPublisherState::SensitiveInactive;
    case doctor::ScopeClass::Unknown:
    default:
        return focused
            ? AnalysisPublisherState::UnknownFocused
            : AnalysisPublisherState::UnknownInactive;
    }
}

inline HRESULT last_hresult() noexcept {
    const DWORD error = GetLastError();
    return error == ERROR_SUCCESS
        ? S_OK
        : HRESULT_FROM_WIN32(error);
}

inline bool mapping_size_exact(
    HANDLE mapping,
    std::size_t expected) noexcept {
    if (!mapping || mapping == INVALID_HANDLE_VALUE ||
        expected == 0 ||
        expected % kAnalysisStorageAlignment != 0) {
        return false;
    }
    void* exact = MapViewOfFile(
        mapping,
        FILE_MAP_READ,
        0,
        0,
        expected);
    if (!exact) return false;
    UnmapViewOfFile(exact);
    // Windows rounds a section reservation to pages; expected is therefore
    // page-aligned so this request crosses into a distinct physical extent
    // whenever the section is larger than the declared transport size.
    void* oversized = MapViewOfFile(
        mapping,
        FILE_MAP_READ,
        0,
        0,
        expected + 1);
    if (oversized) {
        UnmapViewOfFile(oversized);
        return false;
    }
    return true;
}

inline bool mapped_view_size_at_least(
    const void* view,
    std::size_t expected) noexcept {
    MEMORY_BASIC_INFORMATION information{};
    const auto copied = VirtualQuery(
        view, &information, sizeof(information));
    return copied == sizeof(information) &&
        expected != 0 &&
        information.State == MEM_COMMIT &&
        information.Type == MEM_MAPPED &&
        information.RegionSize >= expected &&
        information.Protect == PAGE_READWRITE;
}

inline bool valid_code_key(const ObservationKey& key) noexcept {
    try {
        detail::validate_observation_key(key);
        if (key.code_snapshot &&
            key.code_snapshot->size() > kAnalysisCodeByteCapacity) {
            return false;
        }
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

inline bool encode_key(
    const ObservationKey& key,
    AnalysisQueuedObservation* output) noexcept {
    if (!output || !valid_code_key(key)) return false;
    *output = AnalysisQueuedObservation{};
    output->kind = static_cast<std::uint32_t>(key.kind);
    output->reason = static_cast<std::uint32_t>(key.reason);
    output->code_kind = static_cast<std::uint32_t>(key.code_kind);
    output->language = static_cast<std::uint32_t>(key.language);
    if (key.code_snapshot) {
        output->code_available = 1;
        output->code_length =
            static_cast<std::uint32_t>(key.code_snapshot->size());
        std::memcpy(
            output->code_bytes,
            key.code_snapshot->data(),
            key.code_snapshot->size());
    } else if (key.unavailable_reason) {
        output->unavailable =
            static_cast<std::uint32_t>(*key.unavailable_reason);
    } else {
        return false;
    }
    return true;
}

inline bool decode_key(
    const AnalysisQueuedObservation& queued,
    ObservationKey* output) noexcept {
    if (!output ||
        queued.code_available > 1 ||
        queued.code_length > kAnalysisCodeByteCapacity ||
        (queued.code_available != 0 &&
            queued.unavailable != 0) ||
        (queued.code_available == 0 &&
            queued.code_length != 0) ||
        (queued.code_available != 0 &&
            queued.unavailable != 0)) {
        return false;
    }
    if (!detail::valid_observation_kind(
            static_cast<ObservationKind>(queued.kind)) ||
        !detail::valid_observation_reason(
            static_cast<ObservationReason>(queued.reason)) ||
        !detail::valid_code_kind(
            static_cast<CodeKind>(queued.code_kind)) ||
        !detail::valid_language(
            static_cast<Language>(queued.language)) ||
        (queued.code_available == 0 &&
            !detail::valid_unavailable_reason(
                static_cast<CodeUnavailableReason>(queued.unavailable)))) {
        return false;
    }
    try {
        ObservationKey key{
            static_cast<ObservationKind>(queued.kind),
            static_cast<ObservationReason>(queued.reason),
            static_cast<CodeKind>(queued.code_kind),
            static_cast<Language>(queued.language),
            std::nullopt,
            std::nullopt,
        };
        if (queued.code_available != 0) {
            key.code_snapshot = std::string(
                queued.code_bytes,
                queued.code_length);
        } else {
            key.unavailable_reason =
                static_cast<CodeUnavailableReason>(
                    queued.unavailable);
        }
        detail::validate_observation_key(key);
        *output = std::move(key);
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

inline std::wstring mapping_leaf(
    DWORD process_id,
    std::uint64_t process_creation) {
    wchar_t buffer[96]{};
    const int length = std::swprintf(
        buffer,
        sizeof(buffer) / sizeof(buffer[0]),
        L"LiuKaiAnalysis-%lu-%016llx",
        static_cast<unsigned long>(process_id),
        static_cast<unsigned long long>(process_creation));
    return length > 0
        ? std::wstring(buffer, static_cast<std::size_t>(length))
        : std::wstring();
}

inline AnalysisIdentityFacts process_identity(DWORD process_id) {
    AnalysisIdentityFacts result;
    result.process_id = process_id;
    if (process_id == 0) {
        result.token_result_hr =
            static_cast<std::int32_t>(E_INVALIDARG);
        return result;
    }
    HANDLE process = OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (!process) {
        result.token_result_hr =
            static_cast<std::int32_t>(last_hresult());
        return result;
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(
            process, &created, &exited, &kernel, &user)) {
        result.token_result_hr =
            static_cast<std::int32_t>(last_hresult());
        CloseHandle(process);
        return result;
    }
    ULARGE_INTEGER creation{};
    creation.LowPart = created.dwLowDateTime;
    creation.HighPart = created.dwHighDateTime;
    result.process_creation = creation.QuadPart;

    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
        result.token_result_hr =
            static_cast<std::int32_t>(last_hresult());
        CloseHandle(process);
        return result;
    }
    CloseHandle(process);

    std::vector<unsigned char> owner;
    const HRESULT owner_result =
        doctor::detail::token_sid_copy(token, &owner);
    const HRESULT session_result =
        SUCCEEDED(owner_result)
            ? doctor::detail::token_session_id(
                token, &result.session_id)
            : owner_result;
    const auto token_identity =
        doctor::detail::token_identity(token);
    TOKEN_ELEVATION elevation{};
    DWORD copied = 0;
    const BOOL elevation_read = GetTokenInformation(
        token,
        TokenElevation,
        &elevation,
        sizeof(elevation),
        &copied);
    std::wstring sid;
    const bool sid_read = doctor::detail::token_user_sid(token, &sid);
    CloseHandle(token);

    if (FAILED(session_result) ||
        token_identity.result_hr !=
            static_cast<std::int32_t>(S_OK) ||
        !elevation_read ||
        !sid_read) {
        result.token_result_hr =
            static_cast<std::int32_t>(
                FAILED(session_result)
                    ? session_result
                    : (!elevation_read || !sid_read
                        ? last_hresult()
                        : token_identity.result_hr));
        return result;
    }
    result.integrity_rid = token_identity.integrity_rid;
    result.app_container = token_identity.app_container != 0;
    result.elevated = elevation.TokenIsElevated != 0;
    result.user_sid = std::move(sid);
    result.token_result_hr = static_cast<std::int32_t>(S_OK);
    return result;
}

inline bool descriptor_owner_sid(
    PSECURITY_DESCRIPTOR descriptor,
    const std::wstring& expected_sid) {
    if (!descriptor || expected_sid.empty()) return false;
    PSID owner = nullptr;
    BOOL defaulted = FALSE;
    if (!GetSecurityDescriptorOwner(
            descriptor, &owner, &defaulted) ||
        !owner) {
        return false;
    }
    wchar_t* text = nullptr;
    if (!ConvertSidToStringSidW(owner, &text) || !text) return false;
    const bool equal =
        AnalysisIdentityPolicy::same_sid(
            expected_sid, std::wstring(text));
    LocalFree(text);
    return equal;
}

inline bool descriptor_exact_mapping_dacl(
    PSECURITY_DESCRIPTOR descriptor,
    const std::wstring& expected_sid) {
    if (!descriptor || expected_sid.empty()) return false;
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(
            descriptor, &control, &revision) ||
        (control & SE_DACL_PROTECTED) == 0) {
        return false;
    }
    PACL dacl = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    if (!GetSecurityDescriptorDacl(
            descriptor, &present, &dacl, &defaulted) ||
        !present || !dacl || dacl->AceCount != 1) {
        return false;
    }
    void* raw = nullptr;
    if (!GetAce(dacl, 0, &raw) || !raw) return false;
    const auto* header = static_cast<ACE_HEADER*>(raw);
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE ||
        header->AceSize < sizeof(ACCESS_ALLOWED_ACE)) {
        return false;
    }
    const auto* ace =
        static_cast<ACCESS_ALLOWED_ACE*>(raw);
    if ((ace->Header.AceFlags & INHERITED_ACE) != 0 ||
        ace->Mask != (FILE_MAP_READ | FILE_MAP_WRITE)) {
        return false;
    }
    wchar_t* sid_text = nullptr;
    if (!ConvertSidToStringSidW(
            const_cast<DWORD*>(&ace->SidStart),
            &sid_text) ||
        !sid_text) {
        return false;
    }
    const bool expected =
        AnalysisIdentityPolicy::same_sid(
            std::wstring(sid_text), expected_sid);
    LocalFree(sid_text);
    return expected;
}

inline bool descriptor_medium_label(
    PSECURITY_DESCRIPTOR descriptor) {
    PACL labels = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    if (!GetSecurityDescriptorSacl(
            descriptor, &present, &labels, &defaulted) ||
        !present || !labels || labels->AceCount != 1) {
        return false;
    }
    void* raw = nullptr;
    if (!GetAce(labels, 0, &raw) || !raw) return false;
    const auto* header = static_cast<ACE_HEADER*>(raw);
    if (header->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE ||
        header->AceSize < sizeof(SYSTEM_MANDATORY_LABEL_ACE)) {
        return false;
    }
    const auto* label =
        static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(raw);
    PSID sid = const_cast<DWORD*>(&label->SidStart);
    const SID_IDENTIFIER_AUTHORITY mandatory =
        SECURITY_MANDATORY_LABEL_AUTHORITY;
    const UCHAR count = *GetSidSubAuthorityCount(sid);
    return IsValidSid(sid) &&
        count == 1 &&
        std::memcmp(
            GetSidIdentifierAuthority(sid),
            &mandatory,
            sizeof(mandatory)) == 0 &&
        *GetSidSubAuthority(sid, 0) ==
            SECURITY_MANDATORY_MEDIUM_RID &&
        (label->Mask & SYSTEM_MANDATORY_LABEL_NO_WRITE_UP) != 0;
}

}  // namespace analysis_transport_detail

inline std::wstring analysis_mapping_name(
    DWORD process_id,
    std::uint64_t process_creation) {
    const auto leaf = analysis_transport_detail::mapping_leaf(
        process_id, process_creation);
    return leaf.empty() ? std::wstring() : L"Local\\" + leaf;
}

inline AnalysisIdentityFacts analysis_own_identity() {
    return analysis_transport_detail::process_identity(
        GetCurrentProcessId());
}

class AnalysisMappingSecurity {
public:
    AnalysisMappingSecurity() = default;
    AnalysisMappingSecurity(const AnalysisMappingSecurity&) = delete;
    AnalysisMappingSecurity& operator=(
        const AnalysisMappingSecurity&) = delete;

    AnalysisMappingSecurity(
        AnalysisMappingSecurity&& other) noexcept
        : attributes(other.attributes),
          descriptor(other.descriptor),
          result(other.result) {
        other.descriptor = nullptr;
        other.result = E_UNEXPECTED;
    }

    AnalysisMappingSecurity& operator=(
        AnalysisMappingSecurity&& other) noexcept {
        if (this == &other) return *this;
        if (descriptor) LocalFree(descriptor);
        attributes = other.attributes;
        descriptor = other.descriptor;
        result = other.result;
        other.descriptor = nullptr;
        other.result = E_UNEXPECTED;
        return *this;
    }

    ~AnalysisMappingSecurity() {
        if (descriptor) LocalFree(descriptor);
    }

    static AnalysisMappingSecurity create(
        const std::wstring& user_sid) {
        AnalysisMappingSecurity security;
        if (user_sid.empty()) {
            security.result = E_ACCESSDENIED;
            return security;
        }
        const std::wstring sddl =
            L"D:P(A;;0x6;;;" + user_sid +
            L")S:(ML;;NW;;;ME)";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(),
                SDDL_REVISION_1,
                &security.descriptor,
                nullptr)) {
            security.result =
                analysis_transport_detail::last_hresult();
            return security;
        }
        security.attributes.nLength =
            sizeof(security.attributes);
        security.attributes.lpSecurityDescriptor =
            security.descriptor;
        security.attributes.bInheritHandle = FALSE;
        security.result = S_OK;
        return security;
    }

    SECURITY_ATTRIBUTES attributes{};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    HRESULT result = E_UNEXPECTED;
};

inline bool analysis_mapping_security_valid(
    HANDLE mapping,
    const std::wstring& expected_owner_sid) {
    if (!mapping || mapping == INVALID_HANDLE_VALUE ||
        expected_owner_sid.empty()) {
        return false;
    }
    DWORD needed = 0;
    const SECURITY_INFORMATION requested =
        OWNER_SECURITY_INFORMATION |
        DACL_SECURITY_INFORMATION |
        LABEL_SECURITY_INFORMATION;
    if (!GetKernelObjectSecurity(
            mapping, requested, nullptr, 0, &needed)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            needed == 0) {
            return false;
        }
    }
    std::vector<unsigned char> bytes(needed);
    if (!GetKernelObjectSecurity(
            mapping,
            requested,
            bytes.data(),
            static_cast<DWORD>(bytes.size()),
            &needed)) {
        return false;
    }
    PSECURITY_DESCRIPTOR descriptor =
        reinterpret_cast<PSECURITY_DESCRIPTOR>(bytes.data());
    return analysis_transport_detail::descriptor_owner_sid(
            descriptor, expected_owner_sid) &&
        analysis_transport_detail::descriptor_exact_mapping_dacl(
            descriptor, expected_owner_sid) &&
        analysis_transport_detail::descriptor_medium_label(descriptor);
}

class AnalysisQueue {
public:
    struct Slot {
        volatile LONG64 sequence = 0;
        volatile LONG accepted = 0;
        AnalysisQueuedObservation observation{};
    };

    struct alignas(8) PublisherSlot {
        volatile LONG64 word = 0;
    };

    struct Control {
        volatile LONG64 magic = 0;
        volatile LONG protocol = 0;
        volatile LONG capacity = 0;
        volatile LONG64 storage_size = 0;
        volatile LONG64 enabled = 0;
        volatile LONG64 generation = 0;
        volatile LONG64 heartbeat_ms = 0;
        volatile LONG64 write_index = 0;
        volatile LONG64 read_index = 0;
        volatile LONG64 dropped = 0;
        volatile LONG process_id = 0;
        volatile LONG64 process_creation = 0;
        volatile LONG identity_generation = 0;
        volatile LONG sid_code_units = 0;
        wchar_t user_sid[kAnalysisMaximumSidCodeUnits]{};
        volatile LONG publisher_capacity = 0;
        volatile LONG reserved = 0;
    };

    struct alignas(kAnalysisStorageAlignment) Storage {
        Control control{};
        alignas(8) std::array<
            PublisherSlot, kAnalysisPublisherCapacity> publishers{};
        std::array<Slot, kAnalysisQueueCapacity> slots{};
    };

    static_assert(ATOMIC_LLONG_LOCK_FREE == 2,
        "Analysis transport requires lock-free 64-bit atomics.");
    static_assert(sizeof(wchar_t) == 2,
        "Analysis transport requires Windows wchar_t.");
    static_assert(sizeof(Control) == 472,
        "Analysis transport control ABI changed.");
    static_assert(sizeof(Slot) == 328,
        "Analysis transport ring ABI changed.");
    static_assert(alignof(Storage) ==
            kAnalysisStorageAlignment,
        "Analysis transport storage alignment changed.");
    static_assert(sizeof(Storage) == 24576,
        "Analysis transport storage ABI changed.");
    static_assert(alignof(PublisherSlot) == 8,
        "Analysis publisher slots require 8-byte alignment.");
    static_assert(offsetof(Storage, control) == 0,
        "Analysis transport control must begin at offset zero.");
    static_assert(
        offsetof(Control, storage_size) == 16,
        "Analysis transport storage size offset changed.");
    static_assert(
        offsetof(Storage, publishers) % 8 == 0,
        "Analysis publisher array must be 8-byte aligned.");
    static_assert(
        offsetof(Storage, publishers) == 472 &&
            offsetof(Storage, slots) == 600,
        "Analysis transport storage offsets changed.");
    static_assert(sizeof(Storage) %
            kAnalysisStorageAlignment == 0,
        "Analysis transport storage must occupy whole pages.");

    static constexpr std::size_t storage_bytes() noexcept {
        return sizeof(Storage);
    }

    static constexpr std::size_t capacity() noexcept {
        return kAnalysisQueueCapacity;
    }

    explicit AnalysisQueue(void* storage) noexcept
        : storage_(storage
            ? static_cast<Storage*>(storage)
            : nullptr) {}

    bool valid() const noexcept {
        // Physical section extent is checked before mapping; this validates
        // the logical size declared by the transport header.
        return storage_ &&
            analysis_transport_detail::read_i64(
                &storage_->control.magic) ==
                static_cast<std::uint64_t>(
                    analysis_transport_detail::kStorageReady) &&
            static_cast<std::uint32_t>(
                analysis_transport_detail::read_i32(
                    &storage_->control.protocol)) ==
                kAnalysisTransportProtocol &&
            static_cast<std::uint32_t>(
                analysis_transport_detail::read_i32(
                    &storage_->control.capacity)) ==
                static_cast<std::uint32_t>(
                    kAnalysisQueueCapacity) &&
            static_cast<std::uint64_t>(
                analysis_transport_detail::read_i64(
                    &storage_->control.storage_size)) ==
                storage_bytes() &&
            static_cast<std::uint32_t>(
                analysis_transport_detail::read_i32(
                    &storage_->control.publisher_capacity)) ==
                static_cast<std::uint32_t>(
                    kAnalysisPublisherCapacity);
    }

    bool initialize_if_empty() noexcept {
        return initialize_created(0, 0, std::wstring());
    }

    bool initialize_created(
        DWORD process_id,
        std::uint64_t process_creation,
        const std::wstring& user_sid) noexcept {
        if ((!process_id &&
                (process_creation != 0 || !user_sid.empty())) ||
            (process_id &&
                (process_creation == 0 ||
                    user_sid.empty())) ||
            user_sid.size() > kAnalysisMaximumSidCodeUnits) {
            return false;
        }
        if (!storage_) return false;
        const auto current =
            analysis_transport_detail::read_i64(
                &storage_->control.magic);
        if (current ==
                static_cast<std::uint64_t>(
                    analysis_transport_detail::kStorageReady)) {
            return valid();
        }
        if (current != 0) return false;
        if (InterlockedCompareExchange64(
                &storage_->control.magic,
                analysis_transport_detail::kStorageInitializing,
                0) != 0) {
            return false;
        }
        for (std::size_t index = 0;
                index < kAnalysisPublisherCapacity;
                ++index) {
            InterlockedExchange64(
                &storage_->publishers[index].word, 0);
        }
        for (std::size_t index = 0;
                index < kAnalysisQueueCapacity;
                ++index) {
            InterlockedExchange64(
                &storage_->slots[index].sequence,
                static_cast<LONG64>(index));
            InterlockedExchange(
                &storage_->slots[index].accepted, 0);
            storage_->slots[index].observation =
                AnalysisQueuedObservation{};
        }
        InterlockedExchange(
            &storage_->control.protocol,
            static_cast<LONG>(
                kAnalysisTransportProtocol));
        InterlockedExchange(
            &storage_->control.capacity,
            static_cast<LONG>(
                kAnalysisQueueCapacity));
        InterlockedExchange64(
            &storage_->control.storage_size,
            static_cast<LONG64>(storage_bytes()));
        InterlockedExchange64(
            &storage_->control.enabled, 0);
        InterlockedExchange64(
            &storage_->control.generation, 0);
        InterlockedExchange64(
            &storage_->control.heartbeat_ms, 0);
        InterlockedExchange64(
            &storage_->control.write_index, 0);
        InterlockedExchange64(
            &storage_->control.read_index, 0);
        InterlockedExchange64(
            &storage_->control.dropped, 0);
        InterlockedExchange(
            &storage_->control.process_id,
            static_cast<LONG>(process_id));
        InterlockedExchange64(
            &storage_->control.process_creation,
            static_cast<LONG64>(process_creation));
        std::wmemset(
            storage_->control.user_sid,
            0,
            kAnalysisMaximumSidCodeUnits);
        if (!user_sid.empty()) {
            std::wmemcpy(
                storage_->control.user_sid,
                user_sid.c_str(),
                user_sid.size());
        }
        InterlockedExchange(
            &storage_->control.sid_code_units,
            static_cast<LONG>(user_sid.size()));
        InterlockedExchange(
            &storage_->control.identity_generation, 2);
        InterlockedExchange(
            &storage_->control.publisher_capacity,
            static_cast<LONG>(
                kAnalysisPublisherCapacity));
        InterlockedExchange(
            &storage_->control.reserved, 0);
        MemoryBarrier();
        InterlockedExchange64(
            &storage_->control.magic,
            analysis_transport_detail::kStorageReady);
        return true;
    }

    bool publish_identity(
        DWORD process_id,
        std::uint64_t process_creation,
        const std::wstring& user_sid) noexcept {
        if (!valid() ||
            process_id == 0 ||
            process_creation == 0 ||
            user_sid.empty() ||
            user_sid.size() >
                kAnalysisMaximumSidCodeUnits) {
            return false;
        }
        InterlockedIncrement(
            &storage_->control.identity_generation);
        InterlockedExchange(
            &storage_->control.process_id,
            static_cast<LONG>(process_id));
        InterlockedExchange64(
            &storage_->control.process_creation,
            static_cast<LONG64>(process_creation));
        std::wmemset(
            storage_->control.user_sid,
            0,
            kAnalysisMaximumSidCodeUnits);
        std::wmemcpy(
            storage_->control.user_sid,
            user_sid.c_str(),
            user_sid.size());
        InterlockedExchange(
            &storage_->control.sid_code_units,
            static_cast<LONG>(user_sid.size()));
        MemoryBarrier();
        InterlockedIncrement(
            &storage_->control.identity_generation);
        return true;
    }

    bool identity_valid(
        DWORD process_id,
        std::uint64_t process_creation,
        const std::wstring& user_sid) const {
        if (!valid()) return false;
        const LONG before =
            analysis_transport_detail::read_i32(
                &storage_->control.identity_generation);
        if (before & 1) return false;
        const DWORD actual_pid =
            static_cast<DWORD>(
                analysis_transport_detail::read_i32(
                    &storage_->control.process_id));
        const auto actual_creation =
            analysis_transport_detail::read_i64(
                &storage_->control.process_creation);
        const LONG sid_units =
            analysis_transport_detail::read_i32(
                &storage_->control.sid_code_units);
        if (sid_units < 0 ||
            static_cast<std::size_t>(sid_units) >
                kAnalysisMaximumSidCodeUnits) {
            return false;
        }
        const std::wstring actual_sid(
            storage_->control.user_sid,
            static_cast<std::size_t>(sid_units));
        const LONG after =
            analysis_transport_detail::read_i32(
                &storage_->control.identity_generation);
        return before == after &&
            actual_pid == process_id &&
            actual_creation == process_creation &&
            AnalysisIdentityPolicy::same_sid(
                actual_sid, user_sid);
    }

    bool publish_permit(
        std::int64_t generation,
        bool enabled,
        std::uint64_t heartbeat_ms) noexcept {
        if (!valid() || generation <= 0) return false;
        InterlockedExchange64(
            &storage_->control.enabled, 0);
        InterlockedExchange64(
            &storage_->control.generation,
            static_cast<LONG64>(generation));
        InterlockedExchange64(
            &storage_->control.heartbeat_ms,
            static_cast<LONG64>(heartbeat_ms));
        InterlockedExchange64(
            &storage_->control.enabled,
            enabled ? 1 : 0);
        return true;
    }

    bool disable() noexcept {
        return valid() &&
            InterlockedExchange64(
                &storage_->control.enabled, 0) >= 0;
    }

    bool refresh_heartbeat(
        std::uint64_t heartbeat_ms) noexcept {
        return valid() &&
            InterlockedExchange64(
                &storage_->control.heartbeat_ms,
                static_cast<LONG64>(heartbeat_ms)) >= 0;
    }

    bool claim_publisher(
        const doctor::ScopeObservation& scope,
        bool focused,
        AnalysisPublisherToken* output) noexcept {
        return claim_publisher(
            analysis_transport_detail::publisher_state(
                scope, focused),
            output);
    }

    bool claim_publisher(
        AnalysisPublisherState desired,
        AnalysisPublisherToken* output) noexcept {
        if (!output) return false;
        *output = AnalysisPublisherToken{};
        if (!valid() ||
            !analysis_publisher_owner_state(desired)) {
            return false;
        }
        for (std::size_t index = 0;
                index < kAnalysisPublisherCapacity;
                ++index) {
            const auto expected =
                analysis_transport_detail::read_i64(
                    &storage_->publishers[index].word);
            if (analysis_transport_detail::publisher_state(
                    expected) !=
                AnalysisPublisherState::Free) {
                continue;
            }
            const auto next =
                analysis_transport_detail::next_publisher_word(
                    expected, desired);
#if defined(BOSHIAMY_ANALYSIS_TRANSPORT_TESTING)
            if (pre_claim_cas_test_hook_) {
                pre_claim_cas_test_hook_(
                    pre_claim_cas_test_context_,
                    index,
                    expected,
                    next);
            }
#endif
            std::uint64_t published = 0;
            if (!analysis_transport_detail::
                    compare_exchange_publisher(
                        &storage_->publishers[index].word,
                        expected,
                        next,
                        &published)) {
                continue;
            }
            if (analysis_transport_detail::publisher_state(
                    published) ==
                AnalysisPublisherState::Terminal) {
                continue;
            }
            output->slot_index =
                static_cast<std::uint32_t>(index);
            output->word = published;
            return true;
        }
        return false;
    }

    bool update_publisher(
        AnalysisPublisherToken* token,
        const doctor::ScopeObservation& scope,
        bool focused) noexcept {
        return update_publisher(
            token,
            analysis_transport_detail::publisher_state(
                scope, focused));
    }

    bool update_publisher(
        AnalysisPublisherToken* token,
        AnalysisPublisherState desired) noexcept {
        if (!token) return false;
        if (!valid() ||
            !token->valid() ||
            !analysis_publisher_owner_state(desired)) {
            return false;
        }
        const auto expected = token->word;
        const auto next =
            analysis_transport_detail::next_publisher_word(
                expected, desired);
        const auto observed =
            static_cast<std::uint64_t>(
                InterlockedCompareExchange64(
                    &storage_->publishers[token->slot_index].word,
                    static_cast<LONG64>(next),
                    static_cast<LONG64>(expected)));
        if (observed != expected) {
            *token = AnalysisPublisherToken{};
            return false;
        }
        token->word = next;
        return analysis_transport_detail::publisher_state(next) !=
            AnalysisPublisherState::Terminal;
    }

    bool release_publisher(
        AnalysisPublisherToken* token) noexcept {
        if (!token) return false;
        if (!valid() || !token->valid()) return false;
        const auto expected = token->word;
        const auto next =
            analysis_transport_detail::next_publisher_word(
                expected, AnalysisPublisherState::Free);
        const auto observed =
            static_cast<std::uint64_t>(
                InterlockedCompareExchange64(
                    &storage_->publishers[token->slot_index].word,
                    static_cast<LONG64>(next),
                    static_cast<LONG64>(expected)));
        *token = AnalysisPublisherToken{};
        return observed == expected;
    }

    AnalysisCaptureContext capture(
        const AnalysisPublisherToken& publisher,
        std::uint64_t now_ms) const noexcept {
        AnalysisCaptureContext result;
        if (!valid() ||
            !publisher.valid() ||
            analysis_transport_detail::read_i64(
                &storage_->control.enabled) == 0) {
            return result;
        }
        const auto slot = publisher.slot_index;
        const auto publisher_before =
            analysis_transport_detail::read_i64(
                &storage_->publishers[slot].word);
        if (publisher_before != publisher.word ||
            analysis_transport_detail::publisher_state(
                publisher_before) !=
                AnalysisPublisherState::OrdinaryFocused) {
            return result;
        }
        const auto heartbeat =
            analysis_transport_detail::read_i64(
                &storage_->control.heartbeat_ms);
        const auto generation =
            analysis_transport_detail::read_i64(
                &storage_->control.generation);
        if (heartbeat == 0 ||
            now_ms < heartbeat ||
            now_ms - heartbeat >
                kAnalysisHeartbeatTimeoutMs ||
            generation == 0 ||
            generation >
                static_cast<std::uint64_t>(
                    (std::numeric_limits<
                        std::int64_t>::max)()) ||
            analysis_transport_detail::read_i64(
                &storage_->control.enabled) == 0 ||
            analysis_transport_detail::read_i64(
                &storage_->publishers[slot].word) !=
                publisher_before) {
            return result;
        }
        result.generation =
            static_cast<std::int64_t>(generation);
        result.publisher = publisher;
        result.present = true;
        return result;
    }

    AnalysisWriteResult offer(
        const AnalysisCaptureContext& context,
        const ObservationKey& key) noexcept {
        return offer(context, key, GetTickCount64());
    }

    AnalysisWriteResult offer(
        const AnalysisCaptureContext& context,
        const ObservationKey& key,
        std::uint64_t now_ms) noexcept {
        if (!valid() || !context.valid()) {
            return AnalysisWriteResult::Invalid;
        }
        AnalysisQueuedObservation encoded;
        if (!analysis_transport_detail::encode_key(
                key, &encoded)) {
            return AnalysisWriteResult::Invalid;
        }
        if (!capture_current(context, now_ms)) {
            return AnalysisWriteResult::Disabled;
        }
        encoded.generation = context.generation;
        encoded.publisher_word =
            context.publisher.word;
        encoded.publisher_index =
            context.publisher.slot_index;

        auto position =
            analysis_transport_detail::read_i64(
                &storage_->control.write_index);
        for (std::size_t attempt = 0;
                attempt < 16;
                ++attempt) {
            const auto read_position =
                analysis_transport_detail::read_i64(
                    &storage_->control.read_index);
            if (position < read_position ||
                position - read_position >=
                    kAnalysisQueueCapacity) {
                InterlockedIncrement64(
                    &storage_->control.dropped);
                return AnalysisWriteResult::Full;
            }
            Slot& slot =
                storage_->slots[
                    static_cast<std::size_t>(
                        position % kAnalysisQueueCapacity)];
            const auto sequence =
                analysis_transport_detail::read_i64(
                    &slot.sequence);
            const auto difference =
                static_cast<std::int64_t>(
                    static_cast<LONG64>(sequence) -
                    static_cast<LONG64>(position));
            if (difference < 0) {
                InterlockedIncrement64(
                    &storage_->control.dropped);
                return AnalysisWriteResult::Full;
            }
            if (difference > 0) {
                position =
                    analysis_transport_detail::read_i64(
                        &storage_->control.write_index);
                continue;
            }
            if (InterlockedCompareExchange64(
                    &storage_->control.write_index,
                    static_cast<LONG64>(position + 1),
                    static_cast<LONG64>(position)) !=
                static_cast<LONG64>(position)) {
                position =
                    analysis_transport_detail::read_i64(
                        &storage_->control.write_index);
                continue;
            }
            slot.observation = encoded;
            const bool still_current =
                capture_current(context, now_ms);
            InterlockedExchange(
                &slot.accepted,
                still_current ? 1 : 0);
            MemoryBarrier();
            InterlockedExchange64(
                &slot.sequence,
                static_cast<LONG64>(position + 1));
            if (!still_current) {
                InterlockedIncrement64(
                    &storage_->control.dropped);
                return AnalysisWriteResult::Disabled;
            }
            return AnalysisWriteResult::Written;
        }
        InterlockedIncrement64(
            &storage_->control.dropped);
        return AnalysisWriteResult::Full;
    }

    AnalysisReadResult read(
        AnalysisQueuedObservation* output,
        std::uint64_t now_ms) noexcept {
        if (!output || !valid()) {
            return AnalysisReadResult::Invalid;
        }
        for (std::size_t attempt = 0;
                attempt < kAnalysisQueueCapacity;
                ++attempt) {
            const auto write_position =
                analysis_transport_detail::read_i64(
                    &storage_->control.write_index);
            const auto position =
                analysis_transport_detail::read_i64(
                    &storage_->control.read_index);
            if (position >= write_position) {
                return AnalysisReadResult::Empty;
            }
            Slot& slot =
                storage_->slots[
                    static_cast<std::size_t>(
                        position % kAnalysisQueueCapacity)];
            const auto sequence =
                analysis_transport_detail::read_i64(
                    &slot.sequence);
            if (sequence != position + 1) {
                return AnalysisReadResult::Empty;
            }
            if (InterlockedCompareExchange64(
                    &storage_->control.read_index,
                    static_cast<LONG64>(position + 1),
                    static_cast<LONG64>(position)) !=
                static_cast<LONG64>(position)) {
                continue;
            }
            const AnalysisQueuedObservation queued =
                slot.observation;
            const bool accepted =
                analysis_transport_detail::read_i32(
                    &slot.accepted) != 0;
            MemoryBarrier();
            InterlockedExchange64(
                &slot.sequence,
                static_cast<LONG64>(
                    position + kAnalysisQueueCapacity));
            if (!accepted) continue;
            if (queued.publisher_index >=
                    kAnalysisPublisherCapacity ||
                queued.reserved != 0) {
                InterlockedIncrement64(
                    &storage_->control.dropped);
                return AnalysisReadResult::Invalid;
            }
            AnalysisCaptureContext captured;
            captured.generation = queued.generation;
            captured.publisher.slot_index =
                queued.publisher_index;
            captured.publisher.word =
                queued.publisher_word;
            captured.present = true;
            if (!capture_current(captured, now_ms)) {
                InterlockedIncrement64(
                    &storage_->control.dropped);
                continue;
            }
            *output = queued;
            return AnalysisReadResult::Read;
        }
        return AnalysisReadResult::Empty;
    }

    bool discard_all(std::uint64_t* dropped_delta = nullptr) noexcept {
        if (!valid()) return false;
        if (dropped_delta) *dropped_delta = 0;
        AnalysisQueuedObservation ignored{};
        const auto before =
            analysis_transport_detail::read_i64(
                &storage_->control.dropped);
        for (std::size_t count = 0;
                count < kAnalysisQueueCapacity * 2;
                ++count) {
            if (read(&ignored, 0) ==
                AnalysisReadResult::Empty) {
                break;
            }
        }
        if (dropped_delta) {
            const auto after =
                analysis_transport_detail::read_i64(
                    &storage_->control.dropped);
            *dropped_delta =
                after >= before ? after - before : 0;
        }
        return true;
    }

    std::uint64_t dropped() const noexcept {
        return valid()
            ? analysis_transport_detail::read_i64(
                &storage_->control.dropped)
            : 0;
    }

    std::uint64_t queued() const noexcept {
        if (!valid()) return 0;
        const auto write =
            analysis_transport_detail::read_i64(
                &storage_->control.write_index);
        const auto read =
            analysis_transport_detail::read_i64(
                &storage_->control.read_index);
        return write >= read ? write - read : 0;
    }

#if defined(BOSHIAMY_ANALYSIS_TRANSPORT_TESTING)
    using PreClaimCasTestHook = void (*)(
        void*,
        std::size_t,
        std::uint64_t,
        std::uint64_t) noexcept;

    void set_pre_claim_cas_test_hook(
        PreClaimCasTestHook hook,
        void* context) noexcept {
        pre_claim_cas_test_hook_ = hook;
        pre_claim_cas_test_context_ = context;
    }
#endif

private:
    bool capture_current(
        const AnalysisCaptureContext& context,
        std::uint64_t now_ms) const noexcept {
        if (!context.valid() ||
            !valid() ||
            analysis_transport_detail::read_i64(
                &storage_->control.enabled) == 0) {
            return false;
        }
        const auto slot_index =
            context.publisher.slot_index;
        if (slot_index >= kAnalysisPublisherCapacity) {
            return false;
        }
        const auto publisher_word =
            analysis_transport_detail::read_i64(
                &storage_->publishers[slot_index].word);
        if (publisher_word != context.publisher.word ||
            analysis_transport_detail::publisher_state(
                publisher_word) !=
                AnalysisPublisherState::OrdinaryFocused) {
            return false;
        }
        const auto heartbeat =
            analysis_transport_detail::read_i64(
                &storage_->control.heartbeat_ms);
        if (heartbeat == 0 ||
            now_ms < heartbeat ||
            now_ms - heartbeat >
                kAnalysisHeartbeatTimeoutMs ||
            context.generation <= 0 ||
            analysis_transport_detail::read_i64(
                &storage_->control.generation) !=
                static_cast<std::uint64_t>(
                    context.generation) ||
            analysis_transport_detail::read_i64(
                &storage_->publishers[slot_index].word) !=
                publisher_word ||
            analysis_transport_detail::read_i64(
                &storage_->control.enabled) == 0) {
            return false;
        }
        return true;
    }

    Storage* storage_ = nullptr;
#if defined(BOSHIAMY_ANALYSIS_TRANSPORT_TESTING)
    PreClaimCasTestHook pre_claim_cas_test_hook_ = nullptr;
    void* pre_claim_cas_test_context_ = nullptr;
#endif
};

inline bool decode_analysis_observation(
    const AnalysisQueuedObservation& queued,
    ObservationKey* output) noexcept {
    return analysis_transport_detail::decode_key(
        queued, output);
}

class AnalysisProducer {
public:
    AnalysisProducer() = default;
    AnalysisProducer(const AnalysisProducer&) = delete;
    AnalysisProducer& operator=(
        const AnalysisProducer&) = delete;

    ~AnalysisProducer() { close(true); }

    bool ensure() noexcept {
        if (activation_checked_) {
            return ready();
        }
        activation_checked_ = true;
        try {
            identity_ = analysis_own_identity();
            if (!AnalysisIdentityPolicy::qualified(
                    identity_, identity_)) {
                qualified_ = false;
                last_hr_ =
                    identity_.token_result_hr ==
                            static_cast<std::int32_t>(S_OK)
                        ? E_ACCESSDENIED
                        : static_cast<HRESULT>(
                            identity_.token_result_hr);
                return false;
            }
            const auto name = analysis_mapping_name(
                identity_.process_id,
                identity_.process_creation);
            if (name.empty()) {
                last_hr_ = E_OUTOFMEMORY;
                return false;
            }
            auto security =
                AnalysisMappingSecurity::create(
                    identity_.user_sid);
            if (FAILED(security.result)) {
                last_hr_ = security.result;
                return false;
            }
            SetLastError(ERROR_SUCCESS);
            mapping_ = CreateFileMappingW(
                INVALID_HANDLE_VALUE,
                &security.attributes,
                PAGE_READWRITE,
                0,
                static_cast<DWORD>(
                    AnalysisQueue::storage_bytes()),
                name.c_str());
            const DWORD create_error = GetLastError();
            bool adopt_existing =
                create_error == ERROR_ALREADY_EXISTS ||
                (!mapping_ &&
                    create_error == ERROR_ACCESS_DENIED);
            if (!mapping_ && !adopt_existing) {
                last_hr_ =
                    analysis_transport_detail::last_hresult();
                close(false);
                return false;
            }
            if (mapping_ &&
                create_error != ERROR_SUCCESS &&
                !adopt_existing) {
                last_hr_ =
                    HRESULT_FROM_WIN32(create_error);
                close(false);
                return false;
            }
            if (adopt_existing) {
                if (mapping_) {
                    CloseHandle(mapping_);
                    mapping_ = nullptr;
                }
                mapping_ = OpenFileMappingW(
                    FILE_MAP_READ |
                        FILE_MAP_WRITE |
                        READ_CONTROL,
                    FALSE,
                    name.c_str());
                if (!mapping_) {
                    last_hr_ =
                        analysis_transport_detail::last_hresult();
                    return false;
                }
            }
            if (!analysis_transport_detail::mapping_size_exact(
                    mapping_,
                    AnalysisQueue::storage_bytes())) {
                last_hr_ =
                    HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                close(false);
                return false;
            }
            view_ = MapViewOfFile(
                mapping_,
                FILE_MAP_READ | FILE_MAP_WRITE,
                0,
                0,
                AnalysisQueue::storage_bytes());
            if (!view_) {
                last_hr_ =
                    analysis_transport_detail::last_hresult();
                close(false);
                return false;
            }
            mapped_view_owned_ = true;
            if (!analysis_transport_detail::mapped_view_size_at_least(
                    view_,
                    AnalysisQueue::storage_bytes())) {
                last_hr_ =
                    HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                close(false);
                return false;
            }
            if (!analysis_mapping_security_valid(
                    mapping_, identity_.user_sid)) {
                last_hr_ = E_ACCESSDENIED;
                close(false);
                return false;
            }
            AnalysisQueue queue(view_);
            if (adopt_existing) {
                if (!queue.valid()) {
                    last_hr_ =
                        HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                    close(false);
                    return false;
                }
            }
            if (adopt_existing &&
                !queue.identity_valid(
                    identity_.process_id,
                    identity_.process_creation,
                    identity_.user_sid)) {
                last_hr_ =
                    HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                close(false);
                return false;
            }
            if (!adopt_existing &&
                !queue.initialize_created(
                    identity_.process_id,
                    identity_.process_creation,
                    identity_.user_sid)) {
                last_hr_ =
                    E_UNEXPECTED;
                close(false);
                return false;
            }
            return claim_initial();
        } catch (const std::bad_alloc&) {
            qualified_ = false;
            last_hr_ = E_OUTOFMEMORY;
            close(false);
            return false;
        }
    }

    bool ensure(AnalysisQueue::Storage* storage) noexcept {
        if (activation_checked_) {
            return ready() &&
                view_ == storage &&
                !mapping_;
        }
        activation_checked_ = true;
        view_ = storage;
        if (!storage ||
            !AnalysisQueue(view_).valid()) {
            last_hr_ =
                HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
            view_ = nullptr;
            return false;
        }
        return claim_initial();
    }

    AnalysisCaptureContext capture() const noexcept {
        return ready()
            ? AnalysisQueue(view_).capture(
                publisher_, GetTickCount64())
            : AnalysisCaptureContext{};
    }

    AnalysisWriteResult offer(
        const AnalysisCaptureContext& context,
        const ObservationKey& observation) noexcept {
        return ready()
            ? AnalysisQueue(view_).offer(
                context, observation)
            : AnalysisWriteResult::Disabled;
    }

    bool publish_scope(
        const doctor::ScopeObservation& scope) noexcept {
        if (!ready()) {
            if (!activation_checked_) {
                scope_class_ =
                    doctor::classify_scope(scope);
            }
            return false;
        }
        if (!AnalysisQueue(view_).update_publisher(
                &publisher_, scope, focused_)) {
            last_hr_ =
                HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
            close(false);
            return false;
        }
        scope_class_ = doctor::classify_scope(scope);
        return true;
    }

    bool publish_focus(bool focused) noexcept {
        if (!ready()) {
            if (!activation_checked_) {
                focused_ = focused;
            }
            return false;
        }
        if (!AnalysisQueue(view_).update_publisher(
                &publisher_,
                doctor_scope_observation(),
                focused)) {
            last_hr_ =
                HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
            close(false);
            return false;
        }
        focused_ = focused;
        return true;
    }

    const AnalysisIdentityFacts& identity() const noexcept {
        return identity_;
    }

    std::uint64_t process_creation() const noexcept {
        return identity_.process_creation;
    }

    bool qualified() const noexcept { return qualified_; }
    HRESULT last_hr() const noexcept { return last_hr_; }

    void deactivate() noexcept {
        close(true);
        activation_checked_ = false;
        identity_ = AnalysisIdentityFacts{};
        scope_class_ = doctor::ScopeClass::Unknown;
        focused_ = false;
        last_hr_ = E_UNEXPECTED;
    }

private:
    bool ready() const noexcept {
        return qualified_ &&
            view_ &&
            publisher_.valid();
    }

    doctor::ScopeObservation doctor_scope_observation()
        const noexcept {
        doctor::ScopeObservation scope{};
        switch (scope_class_) {
        case doctor::ScopeClass::Ordinary:
            scope.context_available = true;
            scope.query_result =
                static_cast<std::int32_t>(S_OK);
            scope.token_count = 1;
            scope.tokens[0] =
                doctor::ScopeToken::Default;
            break;
        case doctor::ScopeClass::Sensitive:
            scope.context_available = true;
            scope.query_result =
                static_cast<std::int32_t>(S_OK);
            scope.token_count = 1;
            scope.tokens[0] =
                doctor::ScopeToken::Private;
            break;
        case doctor::ScopeClass::Unknown:
        default:
            break;
        }
        return scope;
    }

    bool claim_initial() noexcept {
        if (!view_ ||
            !AnalysisQueue(view_).claim_publisher(
                doctor_scope_observation(),
                focused_,
                &publisher_)) {
            last_hr_ =
                HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
            close(false);
            return false;
        }
        qualified_ = true;
        last_hr_ = S_OK;
        return true;
    }

    void close(bool release_publisher) noexcept {
        if (view_ &&
            publisher_.valid() &&
            release_publisher) {
            (void)AnalysisQueue(view_).release_publisher(
                &publisher_);
        }
        publisher_ = AnalysisPublisherToken{};
        if (mapped_view_owned_ && view_) UnmapViewOfFile(view_);
        if (mapping_) CloseHandle(mapping_);
        view_ = nullptr;
        mapped_view_owned_ = false;
        mapping_ = nullptr;
        qualified_ = false;
    }

    bool activation_checked_ = false;
    bool qualified_ = false;
    AnalysisIdentityFacts identity_{};
    AnalysisPublisherToken publisher_{};
    doctor::ScopeClass scope_class_ =
        doctor::ScopeClass::Unknown;
    bool focused_ = false;
    HANDLE mapping_ = nullptr;
    void* view_ = nullptr;
    bool mapped_view_owned_ = false;
    HRESULT last_hr_ = E_UNEXPECTED;
};

class AnalysisCollectorView {
public:
    AnalysisCollectorView(
        DWORD process_id,
        std::uint64_t process_creation) noexcept
        : process_id_(process_id),
          process_creation_(process_creation) {}

    AnalysisCollectorView(const AnalysisCollectorView&) = delete;
    AnalysisCollectorView& operator=(
        const AnalysisCollectorView&) = delete;

    ~AnalysisCollectorView() { close(); }

    bool open() noexcept {
        close();
        last_hr_ = E_UNEXPECTED;
        try {
            const auto host = analysis_own_identity();
            const auto target =
                analysis_transport_detail::process_identity(
                    process_id_);
            if (target.process_creation !=
                    process_creation_ ||
                !AnalysisIdentityPolicy::qualified(
                    target, host)) {
                last_hr_ = E_ACCESSDENIED;
                return false;
            }
            const auto name = analysis_mapping_name(
                process_id_, process_creation_);
            if (name.empty()) {
                last_hr_ = E_OUTOFMEMORY;
                return false;
            }
            mapping_ = OpenFileMappingW(
                FILE_MAP_READ |
                    FILE_MAP_WRITE |
                    READ_CONTROL,
                FALSE,
                name.c_str());
            if (!mapping_) {
                last_hr_ =
                    analysis_transport_detail::last_hresult();
                return false;
            }
            if (!analysis_transport_detail::mapping_size_exact(
                    mapping_,
                    AnalysisQueue::storage_bytes())) {
                last_hr_ =
                    HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                close();
                return false;
            }
            view_ = MapViewOfFile(
                mapping_,
                FILE_MAP_READ | FILE_MAP_WRITE,
                0,
                0,
                AnalysisQueue::storage_bytes());
            if (!view_) {
                last_hr_ =
                    analysis_transport_detail::last_hresult();
                close();
                return false;
            }
            if (!analysis_transport_detail::mapped_view_size_at_least(
                    view_,
                    AnalysisQueue::storage_bytes())) {
                last_hr_ =
                    HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                close();
                return false;
            }
            if (!analysis_mapping_security_valid(
                    mapping_, target.user_sid)) {
                last_hr_ = E_ACCESSDENIED;
                close();
                return false;
            }
            AnalysisQueue queue(view_);
            if (!queue.valid()) {
                last_hr_ =
                    HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                close();
                return false;
            }
            if (!queue.identity_valid(
                    process_id_,
                    process_creation_,
                    target.user_sid)) {
                last_hr_ =
                    HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
                close();
                return false;
            }
            last_hr_ = S_OK;
            return true;
        } catch (const std::bad_alloc&) {
            last_hr_ = E_OUTOFMEMORY;
            close();
            return false;
        }
    }

    bool publish_permit(
        std::int64_t generation,
        bool enabled,
        std::uint64_t heartbeat_ms) noexcept {
        return view_ &&
            AnalysisQueue(view_).publish_permit(
                generation, enabled, heartbeat_ms);
    }

    bool refresh_heartbeat(
        std::uint64_t heartbeat_ms) noexcept {
        return view_ &&
            AnalysisQueue(view_).refresh_heartbeat(
                heartbeat_ms);
    }

    bool disable() noexcept {
        return view_ && AnalysisQueue(view_).disable();
    }

    AnalysisReadResult read(
        AnalysisQueuedObservation* output,
        std::uint64_t now_ms) noexcept {
        return view_
            ? AnalysisQueue(view_).read(output, now_ms)
            : AnalysisReadResult::Invalid;
    }

    bool discard_all() noexcept {
        return view_ &&
            AnalysisQueue(view_).discard_all();
    }

    std::uint64_t dropped() const noexcept {
        return view_ ? AnalysisQueue(view_).dropped() : 0;
    }

    std::uint64_t queued() const noexcept {
        return view_ ? AnalysisQueue(view_).queued() : 0;
    }

    HRESULT last_hr() const noexcept { return last_hr_; }

private:
    void close() noexcept {
        if (view_) UnmapViewOfFile(view_);
        if (mapping_) CloseHandle(mapping_);
        view_ = nullptr;
        mapping_ = nullptr;
    }

    DWORD process_id_ = 0;
    std::uint64_t process_creation_ = 0;
    HANDLE mapping_ = nullptr;
    void* view_ = nullptr;
    HRESULT last_hr_ = E_UNEXPECTED;
};

}  // namespace boshiamy::analysis

#endif
