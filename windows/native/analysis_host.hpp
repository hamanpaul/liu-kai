#ifndef LIUKAI_WINDOWS_ANALYSIS_HOST_HPP
#define LIUKAI_WINDOWS_ANALYSIS_HOST_HPP

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include "analysis_controller.hpp"

#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace boshiamy::analysis {

inline constexpr std::uint32_t kAnalysisHostProtocolMagic =
    0x4b48414cUL;
inline constexpr std::uint16_t kAnalysisHostProtocolVersion = 1;
inline constexpr std::size_t kAnalysisHostMaximumTextBytes = 256;
inline constexpr std::size_t
    kAnalysisHostMaximumDestinationCodeUnits = 1024;

using AnalysisHostCommand = AnalysisControllerCommand;

enum class AnalysisHostClientFailure : std::uint32_t {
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

enum class AnalysisHostProtocolFailure : std::uint32_t {
    None = 0,
    Magic = 1,
    Version = 2,
    Size = 3,
    Command = 4,
    Content = 5,
    Snapshot = 6,
    Reply = 7,
};

struct AnalysisHostRequest {
    AnalysisHostCommand command =
        AnalysisHostCommand::Status;
    std::int64_t generation = 0;
    PairKey pair{};
    PairCategory category = PairCategory::UNKNOWN;
    ObservationKey observation{};
    AnalysisControllerSnapshot snapshot{};
    std::wstring destination;
};

struct AnalysisHostReply {
    AnalysisHostProtocolFailure protocol_failure =
        AnalysisHostProtocolFailure::None;
    AnalysisControlOutcome outcome =
        AnalysisControlOutcome::Failure;
    AnalysisStoreFailure failure =
        AnalysisStoreFailure::None;
    std::int32_t platform_result_code = 0;
    AnalysisControllerStatus status{};
    AnalysisControllerSnapshot snapshot{};
    ClearResult clear_result = ClearResult::CLEARED;
    std::string preview_tsv;
    std::uint64_t preview_pair_count = 0;
    std::uint64_t preview_observation_count = 0;
};

struct AnalysisHostClientResult {
    AnalysisHostClientFailure failure =
        AnalysisHostClientFailure::None;
    std::int32_t platform_result_code = 0;
    AnalysisHostReply reply{};
    DWORD server_pid = 0;
};

class AnalysisHostEndpoint {
public:
    static std::wstring pipe_name(
        const std::wstring& user_sid,
        const std::wstring& scope = {}) {
        return user_sid.empty()
            ? std::wstring()
            : L"\\\\.\\pipe\\LiuKaiAnalysisHost-" +
                user_sid +
                (scope.empty()
                    ? std::wstring()
                    : L"-" + scope);
    }
};

#pragma pack(push, 1)
struct AnalysisHostWireHeader {
    std::uint32_t magic = 0;
    std::uint16_t version = 0;
    std::uint32_t total_bytes = 0;
};

struct AnalysisHostWireSnapshot {
    std::int64_t generation = 0;
    std::uint64_t handle = 0;
};

struct AnalysisHostWireRequest {
    AnalysisHostWireHeader header{};
    std::uint32_t command = 0;
    std::int64_t generation = 0;
    std::uint32_t category = 0;
    std::uint32_t observation_kind = 0;
    std::uint32_t observation_reason = 0;
    std::uint32_t code_kind = 0;
    std::uint32_t language = 0;
    std::uint32_t code_available = 0;
    std::uint32_t unavailable = 0;
    AnalysisHostWireSnapshot snapshot{};
    std::uint32_t wrong_bytes = 0;
    std::uint32_t correct_bytes = 0;
    std::uint32_t code_bytes = 0;
    std::uint32_t destination_code_units = 0;
    char wrong[kAnalysisHostMaximumTextBytes]{};
    char correct[kAnalysisHostMaximumTextBytes]{};
    char code[kAnalysisHostMaximumTextBytes]{};
    wchar_t destination[
        kAnalysisHostMaximumDestinationCodeUnits]{};
};

struct AnalysisHostWireStatus {
    std::uint8_t enabled = 0;
    std::uint8_t collecting = 0;
    std::int64_t generation = 0;
    std::uint32_t failure = 0;
    std::int32_t platform_result_code = 0;
    std::uint64_t attachment_count = 0;
    std::uint64_t queued = 0;
    std::uint64_t dropped = 0;
};

struct AnalysisHostWireReply {
    AnalysisHostWireHeader header{};
    AnalysisHostProtocolFailure protocol_failure =
        AnalysisHostProtocolFailure::None;
    AnalysisControlOutcome outcome =
        AnalysisControlOutcome::Failure;
    std::uint32_t failure = 0;
    std::int32_t platform_result_code = 0;
    AnalysisHostWireStatus status{};
    AnalysisHostWireSnapshot snapshot{};
    std::uint32_t clear_result = 0;
    std::uint64_t preview_pair_count = 0;
    std::uint64_t preview_observation_count = 0;
    std::uint32_t preview_bytes = 0;
};
#pragma pack(pop)

static_assert(
    sizeof(wchar_t) == 2,
    "Analysis host protocol requires UTF-16");
static_assert(
    std::is_trivially_copyable_v<
        AnalysisHostWireRequest>);
static_assert(
    std::is_standard_layout_v<
        AnalysisHostWireRequest>);
static_assert(
    sizeof(AnalysisHostWireRequest) < 4096,
    "Analysis host request must stay bounded");
static_assert(
    sizeof(AnalysisHostWireReply) < 256,
    "Analysis host reply header must stay bounded");

class AnalysisHostPipeSecurity {
public:
    AnalysisHostPipeSecurity() = default;
    AnalysisHostPipeSecurity(
        const AnalysisHostPipeSecurity&) = delete;
    AnalysisHostPipeSecurity& operator=(
        const AnalysisHostPipeSecurity&) = delete;

    ~AnalysisHostPipeSecurity() {
        if (descriptor) LocalFree(descriptor);
    }

    bool create(const std::wstring& user_sid) {
        if (descriptor || user_sid.empty()) return false;
        const std::wstring sddl =
            L"O:" + user_sid +
            L"D:P(A;;0x12019f;;;" + user_sid +
            L")S:(ML;;NW;;;ME)";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(),
                SDDL_REVISION_1,
                &descriptor,
                nullptr)) {
            return false;
        }
        attributes.nLength = sizeof(attributes);
        attributes.lpSecurityDescriptor = descriptor;
        attributes.bInheritHandle = FALSE;
        return true;
    }

    SECURITY_ATTRIBUTES attributes{};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
};

namespace analysis_host_detail {

inline bool command_valid(AnalysisHostCommand command) {
    return command >= AnalysisHostCommand::Status &&
        command <= AnalysisHostCommand::Cancel;
}

inline bool store_failure_valid(std::uint32_t value) {
    return value <= static_cast<std::uint32_t>(
        AnalysisStoreFailure::IoError);
}

inline bool clear_result_valid(std::uint32_t value) {
    return value <= static_cast<std::uint32_t>(
        ClearResult::CLEARED_AT_GENERATION_LIMIT);
}

inline bool bytes_zero(
    const void* value,
    std::size_t bytes) {
    if (!value || bytes == 0) return true;
    const auto* cursor =
        static_cast<const unsigned char*>(value);
    for (std::size_t index = 0;
            index < bytes;
            ++index) {
        if (cursor[index] != 0) return false;
    }
    return true;
}

inline bool command_uses_pair(
    AnalysisHostCommand command) {
    return command ==
            AnalysisHostCommand::ConfirmPair ||
        command ==
            AnalysisHostCommand::EditCategory ||
        command == AnalysisHostCommand::DeletePair;
}

inline bool command_uses_observation(
    AnalysisHostCommand command) {
    return command ==
        AnalysisHostCommand::DeleteObservation;
}

inline bool command_uses_generation(
    AnalysisHostCommand command) {
    return command_uses_pair(command) ||
        command_uses_observation(command);
}

inline bool command_uses_snapshot(
    AnalysisHostCommand command) {
    return command == AnalysisHostCommand::Preview ||
        command == AnalysisHostCommand::Save ||
        command == AnalysisHostCommand::Cancel;
}

inline bool snapshot_wire_empty(
    const AnalysisHostWireSnapshot& snapshot) {
    return snapshot.generation == 0 &&
        snapshot.handle == 0;
}

inline bool pair_empty(const PairKey& pair) {
    return pair.wrong.empty() &&
        pair.correct.empty();
}

inline bool observation_empty(
    const ObservationKey& observation) {
    return !observation.code_snapshot &&
        !observation.unavailable_reason;
}

inline bool valid_pair(const PairKey& pair) {
    try {
        detail::validate_pair_key(pair);
        return true;
    } catch (...) {
        return false;
    }
}

inline bool valid_observation(
    const ObservationKey& observation) {
    try {
        detail::validate_observation_key(
            observation);
        return true;
    } catch (...) {
        return false;
    }
}

inline bool encode_request_wire(
    const AnalysisHostRequest& request,
    AnalysisHostWireRequest* wire) {
    if (!wire ||
        !command_valid(request.command) ||
        request.destination.size() >
            kAnalysisHostMaximumDestinationCodeUnits ||
        request.destination.find(L'\0') !=
            std::wstring::npos ||
        (request.command ==
                AnalysisHostCommand::Save &&
            request.destination.empty()) ||
        (request.command !=
                AnalysisHostCommand::Save &&
            !request.destination.empty()) ||
        (command_uses_generation(request.command) &&
            request.generation <= 0) ||
        (!command_uses_generation(request.command) &&
            request.generation != 0) ||
        (command_uses_snapshot(request.command) &&
            (request.snapshot.generation <= 0 ||
                request.snapshot.handle == 0)) ||
        (!command_uses_snapshot(request.command) &&
            (request.snapshot.generation != 0 ||
                request.snapshot.handle != 0))) {
        return false;
    }

    const bool uses_pair =
        command_uses_pair(request.command);
    if ((uses_pair &&
            (!valid_pair(request.pair) ||
                request.pair.wrong.size() >
                    kAnalysisHostMaximumTextBytes ||
                request.pair.correct.size() >
                    kAnalysisHostMaximumTextBytes)) ||
        (!uses_pair && !pair_empty(request.pair))) {
        return false;
    }
    if ((command_uses_observation(
                request.command) &&
            !valid_observation(
                request.observation)) ||
        (!command_uses_observation(
                request.command) &&
            !observation_empty(
                request.observation))) {
        return false;
    }
    if (request.observation.code_snapshot &&
        request.observation.code_snapshot->size() >
            kAnalysisHostMaximumTextBytes) {
        return false;
    }
    if ((request.command !=
            AnalysisHostCommand::EditCategory &&
            request.category != PairCategory::UNKNOWN) ||
        (request.command ==
                AnalysisHostCommand::EditCategory &&
            !detail::valid_pair_category(
                request.category))) {
        return false;
    }

    *wire = AnalysisHostWireRequest{};
    wire->header.magic =
        kAnalysisHostProtocolMagic;
    wire->header.version =
        kAnalysisHostProtocolVersion;
    wire->header.total_bytes =
        static_cast<std::uint32_t>(
            sizeof(AnalysisHostWireRequest));
    wire->command =
        static_cast<std::uint32_t>(
            request.command);
    wire->generation = request.generation;
    wire->category =
        static_cast<std::uint32_t>(
            request.category);
    wire->snapshot = AnalysisHostWireSnapshot{
        request.snapshot.generation,
        request.snapshot.handle,
    };
    if (uses_pair) {
        wire->wrong_bytes =
            static_cast<std::uint32_t>(
                request.pair.wrong.size());
        wire->correct_bytes =
            static_cast<std::uint32_t>(
                request.pair.correct.size());
        std::memcpy(
            wire->wrong,
            request.pair.wrong.data(),
            request.pair.wrong.size());
        std::memcpy(
            wire->correct,
            request.pair.correct.data(),
            request.pair.correct.size());
    }
    if (command_uses_observation(
            request.command)) {
        wire->observation_kind =
            static_cast<std::uint32_t>(
                request.observation.kind);
        wire->observation_reason =
            static_cast<std::uint32_t>(
                request.observation.reason);
        wire->code_kind =
            static_cast<std::uint32_t>(
                request.observation.code_kind);
        wire->language =
            static_cast<std::uint32_t>(
                request.observation.language);
        if (request.observation.code_snapshot) {
            wire->code_available = 1;
            wire->code_bytes =
                static_cast<std::uint32_t>(
                    request.observation.code_snapshot
                        ->size());
            std::memcpy(
                wire->code,
                request.observation.code_snapshot
                    ->data(),
                request.observation.code_snapshot
                    ->size());
        } else {
            wire->unavailable =
                static_cast<std::uint32_t>(
                    *request.observation
                        .unavailable_reason);
        }
    }
    wire->destination_code_units =
        static_cast<std::uint32_t>(
            request.destination.size());
    if (!request.destination.empty()) {
        std::memcpy(
            wire->destination,
            request.destination.data(),
            request.destination.size() *
                sizeof(wchar_t));
    }
    return true;
}

inline AnalysisHostProtocolFailure decode_request_wire(
    const unsigned char* bytes,
    std::size_t size,
    AnalysisHostRequest* request) {
    if (!bytes || !request) {
        return AnalysisHostProtocolFailure::Size;
    }
    if (size != sizeof(AnalysisHostWireRequest)) {
        return AnalysisHostProtocolFailure::Size;
    }
    AnalysisHostWireRequest wire{};
    std::memcpy(&wire, bytes, sizeof(wire));
    if (wire.header.magic !=
        kAnalysisHostProtocolMagic) {
        return AnalysisHostProtocolFailure::Magic;
    }
    if (wire.header.version !=
        kAnalysisHostProtocolVersion) {
        return AnalysisHostProtocolFailure::Version;
    }
    if (wire.header.total_bytes !=
        sizeof(AnalysisHostWireRequest)) {
        return AnalysisHostProtocolFailure::Size;
    }
    if (wire.command <
            static_cast<std::uint32_t>(
                AnalysisHostCommand::Status) ||
        wire.command >
            static_cast<std::uint32_t>(
                AnalysisHostCommand::Cancel)) {
        return AnalysisHostProtocolFailure::Command;
    }
    const auto command =
        static_cast<AnalysisHostCommand>(
            wire.command);
    if (wire.wrong_bytes >
            kAnalysisHostMaximumTextBytes ||
        wire.correct_bytes >
            kAnalysisHostMaximumTextBytes ||
        wire.code_bytes >
            kAnalysisHostMaximumTextBytes ||
        wire.destination_code_units >
            kAnalysisHostMaximumDestinationCodeUnits ||
        !bytes_zero(
            wire.wrong + wire.wrong_bytes,
            kAnalysisHostMaximumTextBytes -
                wire.wrong_bytes) ||
        !bytes_zero(
            wire.correct + wire.correct_bytes,
            kAnalysisHostMaximumTextBytes -
                wire.correct_bytes) ||
        !bytes_zero(
            wire.code + wire.code_bytes,
            kAnalysisHostMaximumTextBytes -
                wire.code_bytes) ||
        !bytes_zero(
            wire.destination +
                wire.destination_code_units,
            (kAnalysisHostMaximumDestinationCodeUnits -
                wire.destination_code_units) *
                sizeof(wchar_t))) {
        return AnalysisHostProtocolFailure::Content;
    }
    for (std::uint32_t index = 0;
            index < wire.destination_code_units;
            ++index) {
        if (wire.destination[index] == L'\0') {
            return AnalysisHostProtocolFailure::Content;
        }
    }

    AnalysisHostRequest decoded;
    decoded.command = command;
    decoded.generation = wire.generation;
    decoded.category =
        static_cast<PairCategory>(wire.category);
    decoded.snapshot = AnalysisControllerSnapshot{
        wire.snapshot.generation,
        wire.snapshot.handle,
    };
    if (command_uses_pair(command)) {
        decoded.pair.wrong.assign(
            wire.wrong, wire.wrong_bytes);
        decoded.pair.correct.assign(
            wire.correct, wire.correct_bytes);
    }
    if (command_uses_observation(command)) {
        decoded.observation.kind =
            static_cast<ObservationKind>(
                wire.observation_kind);
        decoded.observation.reason =
            static_cast<ObservationReason>(
                wire.observation_reason);
        decoded.observation.code_kind =
            static_cast<CodeKind>(wire.code_kind);
        decoded.observation.language =
            static_cast<Language>(wire.language);
        if (wire.code_available > 1 ||
            (wire.code_available != 0 &&
                wire.unavailable != 0) ||
            (wire.code_available == 0 &&
                wire.code_bytes != 0)) {
            return AnalysisHostProtocolFailure::Content;
        }
        if (wire.code_available != 0) {
            decoded.observation.code_snapshot =
                std::string(
                    wire.code, wire.code_bytes);
        } else if (
            !detail::valid_unavailable_reason(
                static_cast<CodeUnavailableReason>(
                    wire.unavailable))) {
            return AnalysisHostProtocolFailure::Content;
        } else {
            decoded.observation.unavailable_reason =
                static_cast<CodeUnavailableReason>(
                    wire.unavailable);
        }
    }
    if (wire.destination_code_units) {
        decoded.destination.assign(
            wire.destination,
            wire.destination_code_units);
    }

    AnalysisHostWireRequest canonical{};
    if (!encode_request_wire(decoded, &canonical) ||
        std::memcmp(
            &wire, &canonical, sizeof(wire)) != 0) {
        return command_uses_snapshot(command)
            ? AnalysisHostProtocolFailure::Snapshot
            : AnalysisHostProtocolFailure::Content;
    }
    *request = std::move(decoded);
    return AnalysisHostProtocolFailure::None;
}

inline AnalysisHostWireStatus wire_status(
    const AnalysisControllerStatus& status) {
    return AnalysisHostWireStatus{
        static_cast<std::uint8_t>(
            status.enabled ? 1 : 0),
        static_cast<std::uint8_t>(
            status.collecting ? 1 : 0),
        status.generation,
        static_cast<std::uint32_t>(
            status.failure),
        status.platform_result_code,
        static_cast<std::uint64_t>(
            status.attachment_count),
        status.queued,
        status.dropped,
    };
}

inline bool host_status(
    const AnalysisHostWireStatus& wire,
    AnalysisControllerStatus* status) {
    if (!status ||
        wire.enabled > 1 ||
        wire.collecting > 1 ||
        (wire.collecting != 0 &&
            wire.enabled == 0) ||
        wire.generation <= 0 ||
        wire.attachment_count >
            AnalysisController::kMaximumAttachments ||
        !store_failure_valid(wire.failure)) {
        return false;
    }
    *status = AnalysisControllerStatus{};
    status->enabled = wire.enabled != 0;
    status->collecting = wire.collecting != 0;
    status->generation = wire.generation;
    status->failure =
        static_cast<AnalysisStoreFailure>(
            wire.failure);
    status->platform_result_code =
        wire.platform_result_code;
    status->attachment_count =
        static_cast<std::size_t>(
            wire.attachment_count);
    status->queued = wire.queued;
    status->dropped = wire.dropped;
    return true;
}

inline bool encode_reply_wire(
    const AnalysisHostReply& reply,
    std::vector<unsigned char>* bytes) {
    if (!bytes ||
        reply.preview_tsv.size() >
            kAnalysisMaxBytes ||
        !clear_result_valid(
            static_cast<std::uint32_t>(
                reply.clear_result)) ||
        !store_failure_valid(
            static_cast<std::uint32_t>(
                reply.failure)) ||
        (reply.outcome !=
                AnalysisControlOutcome::Ack &&
            reply.outcome !=
                AnalysisControlOutcome::Busy &&
            reply.outcome !=
                AnalysisControlOutcome::Failure) ||
        static_cast<std::uint32_t>(
            reply.protocol_failure) >
            static_cast<std::uint32_t>(
                AnalysisHostProtocolFailure::Reply) ||
        reply.status.generation <= 0) {
        return false;
    }
    if (!reply.preview_tsv.empty()) {
        try {
            AnalysisCodec::decode(
                reply.preview_tsv);
        } catch (...) {
            return false;
        }
    }
    const auto total =
        sizeof(AnalysisHostWireReply) +
        reply.preview_tsv.size();
    if (total > static_cast<std::size_t>(
            sizeof(AnalysisHostWireReply) +
            kAnalysisMaxBytes)) {
        return false;
    }
    AnalysisHostWireReply wire{};
    wire.header.magic =
        kAnalysisHostProtocolMagic;
    wire.header.version =
        kAnalysisHostProtocolVersion;
    wire.header.total_bytes =
        static_cast<std::uint32_t>(total);
    wire.protocol_failure =
        reply.protocol_failure;
    wire.outcome = reply.outcome;
    wire.failure =
        static_cast<std::uint32_t>(
            reply.failure);
    wire.platform_result_code =
        reply.platform_result_code;
    wire.status = wire_status(reply.status);
    wire.snapshot = AnalysisHostWireSnapshot{
        reply.snapshot.generation,
        reply.snapshot.handle,
    };
    wire.clear_result =
        static_cast<std::uint32_t>(
            reply.clear_result);
    wire.preview_pair_count =
        reply.preview_pair_count;
    wire.preview_observation_count =
        reply.preview_observation_count;
    wire.preview_bytes =
        static_cast<std::uint32_t>(
            reply.preview_tsv.size());
    bytes->resize(total);
    std::memcpy(
        bytes->data(),
        &wire,
        sizeof(wire));
    if (!reply.preview_tsv.empty()) {
        std::memcpy(
            bytes->data() + sizeof(wire),
            reply.preview_tsv.data(),
            reply.preview_tsv.size());
    }
    return true;
}

inline bool decode_reply_wire(
    const unsigned char* bytes,
    std::size_t size,
    AnalysisHostReply* reply) {
    if (!bytes || !reply ||
        size < sizeof(AnalysisHostWireReply)) {
        return false;
    }
    AnalysisHostWireReply wire{};
    std::memcpy(&wire, bytes, sizeof(wire));
    if (wire.header.magic !=
            kAnalysisHostProtocolMagic ||
        wire.header.version !=
            kAnalysisHostProtocolVersion ||
        wire.header.total_bytes != size ||
        wire.preview_bytes >
            kAnalysisMaxBytes ||
        sizeof(AnalysisHostWireReply) +
                wire.preview_bytes !=
            size ||
        !store_failure_valid(wire.failure) ||
        !clear_result_valid(
            wire.clear_result) ||
        static_cast<std::uint32_t>(
            wire.protocol_failure) >
            static_cast<std::uint32_t>(
                AnalysisHostProtocolFailure::Reply) ||
        (wire.outcome !=
                AnalysisControlOutcome::Ack &&
            wire.outcome !=
                AnalysisControlOutcome::Busy &&
            wire.outcome !=
                AnalysisControlOutcome::Failure)) {
        return false;
    }
    AnalysisControllerStatus status{};
    if (!host_status(wire.status, &status)) {
        return false;
    }
    std::string preview;
    if (wire.preview_bytes) {
        preview.assign(
            reinterpret_cast<const char*>(
                bytes + sizeof(wire)),
            wire.preview_bytes);
        try {
            AnalysisCodec::decode(preview);
        } catch (...) {
            return false;
        }
    }
    if (!snapshot_wire_empty(wire.snapshot) &&
        (wire.snapshot.generation <= 0 ||
            wire.snapshot.handle == 0)) {
        return false;
    }
    reply->protocol_failure =
        wire.protocol_failure;
    reply->outcome = wire.outcome;
    reply->failure =
        static_cast<AnalysisStoreFailure>(
            wire.failure);
    reply->platform_result_code =
        wire.platform_result_code;
    reply->status = status;
    reply->snapshot = AnalysisControllerSnapshot{
        wire.snapshot.generation,
        wire.snapshot.handle,
    };
    reply->clear_result =
        static_cast<ClearResult>(
            wire.clear_result);
    reply->preview_tsv = std::move(preview);
    reply->preview_pair_count =
        wire.preview_pair_count;
    reply->preview_observation_count =
        wire.preview_observation_count;
    return true;
}

inline AnalysisControllerRequest controller_request(
    const AnalysisHostRequest& request) {
    return AnalysisControllerRequest{
        static_cast<AnalysisControllerCommand>(
            request.command),
        request.generation,
        request.pair,
        request.category,
        request.observation,
        request.snapshot,
        std::filesystem::path(
            request.destination),
    };
}

inline AnalysisHostReply host_reply(
    const AnalysisControllerReply& reply) {
    return AnalysisHostReply{
        AnalysisHostProtocolFailure::None,
        reply.outcome,
        reply.failure,
        reply.platform_result_code,
        reply.status,
        reply.snapshot,
        reply.clear_result,
        reply.preview_tsv,
        reply.preview_pair_count,
        reply.preview_observation_count,
    };
}

inline bool dacl_owner_only(
    PSECURITY_DESCRIPTOR descriptor,
    const std::wstring& expected_sid) {
    PACL dacl = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    if (!descriptor ||
        !GetSecurityDescriptorControl(
            descriptor, &control, &revision) ||
        (control & SE_DACL_PROTECTED) == 0 ||
        !GetSecurityDescriptorDacl(
            descriptor,
            &present,
            &dacl,
            &defaulted) ||
        !present ||
        !dacl ||
        dacl->AceCount != 1) {
        return false;
    }
    void* raw = nullptr;
    if (!GetAce(dacl, 0, &raw) || !raw) {
        return false;
    }
    const auto* ace =
        static_cast<ACCESS_ALLOWED_ACE*>(
            raw);
    if (ace->Header.AceType !=
            ACCESS_ALLOWED_ACE_TYPE ||
        (ace->Header.AceFlags &
            INHERITED_ACE) != 0 ||
        ace->Mask != 0x12019fUL) {
        return false;
    }
    wchar_t* text = nullptr;
    if (!ConvertSidToStringSidW(
            const_cast<DWORD*>(&ace->SidStart),
            &text) ||
        !text) {
        return false;
    }
    const bool owner =
        AnalysisIdentityPolicy::same_sid(
            std::wstring(text), expected_sid);
    LocalFree(text);
    return owner;
}

}  // namespace analysis_host_detail

inline bool analysis_host_security_valid(
    PSECURITY_DESCRIPTOR descriptor,
    const std::wstring& expected_owner_sid) {
    return analysis_transport_detail::
            descriptor_owner_sid(
                descriptor,
                expected_owner_sid) &&
        analysis_host_detail::dacl_owner_only(
            descriptor, expected_owner_sid) &&
        analysis_transport_detail::
            descriptor_medium_label(descriptor);
}

inline bool analysis_host_object_security_valid(
    HANDLE pipe,
    const std::wstring& expected_owner_sid) {
    if (!pipe ||
        pipe == INVALID_HANDLE_VALUE ||
        expected_owner_sid.empty()) {
        return false;
    }
    DWORD needed = 0;
    const SECURITY_INFORMATION requested =
        OWNER_SECURITY_INFORMATION |
        DACL_SECURITY_INFORMATION |
        LABEL_SECURITY_INFORMATION;
    if (!GetKernelObjectSecurity(
            pipe, requested, nullptr, 0, &needed) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return false;
    }
    if (needed == 0) return false;
    std::vector<unsigned char> bytes(needed);
    if (!GetKernelObjectSecurity(
            pipe,
            requested,
            bytes.data(),
            static_cast<DWORD>(bytes.size()),
            &needed)) {
        return false;
    }
    return analysis_host_security_valid(
        reinterpret_cast<PSECURITY_DESCRIPTOR>(
            bytes.data()),
        expected_owner_sid);
}

}  // namespace boshiamy::analysis

#endif
