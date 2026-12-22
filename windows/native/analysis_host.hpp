#ifndef LIUKAI_WINDOWS_ANALYSIS_HOST_HPP
#define LIUKAI_WINDOWS_ANALYSIS_HOST_HPP

#include "analysis_controller.hpp"

namespace boshiamy::analysis {

inline constexpr std::uint32_t kAnalysisHostProtocolMagic = 0x4b48414cUL;
inline constexpr std::uint16_t kAnalysisHostProtocolVersion = 1;
inline constexpr std::size_t kAnalysisHostMaximumTextBytes = kAnalysisCodeByteCapacity;
inline constexpr std::size_t kAnalysisHostMaximumDestinationCodeUnits = 1024;

using AnalysisHostCommand = AnalysisControllerCommand;
using AnalysisHostRequest = AnalysisControllerRequest;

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

struct AnalysisHostReply : AnalysisControllerReply {
    AnalysisHostProtocolFailure protocol_failure = AnalysisHostProtocolFailure::None;
};

struct AnalysisHostClientResult {
    AnalysisHostClientFailure failure = AnalysisHostClientFailure::None;
    std::int32_t platform_result_code = 0;
    AnalysisHostReply reply{};
    DWORD server_pid = 0;
};

struct AnalysisHostEndpoint {
    static std::wstring pipe_name(const std::wstring& user_sid, const std::wstring& scope = {}) {
        if (user_sid.empty()) return {};
        return L"\\\\.\\pipe\\LiuKaiAnalysisHost-" + user_sid + (scope.empty() ? L"" : L"-" + scope);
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
    wchar_t destination[kAnalysisHostMaximumDestinationCodeUnits]{};
};
#pragma pack(pop)

/** 回覆的固定長度開頭，欄位依 reply_fields 的順序緊密排列；後面接著預覽內容。 */
using AnalysisHostWireReply = std::array<unsigned char, 108>;

static_assert(sizeof(AnalysisHostWireRequest) == 2898, "Analysis host wire layout changed");

struct AnalysisHostPipeSecurity : AnalysisSecurity {
    bool create(const std::wstring& user_sid) {
        return !descriptor && !user_sid.empty() &&
            build(L"O:" + user_sid + L"D:P(A;;0x12019f;;;" + user_sid + L")S:(ML;;NW;;;ME)");
    }
};

namespace analysis_host_detail {

inline AnalysisHostWireHeader wire_header(std::size_t total_bytes) {
    return {kAnalysisHostProtocolMagic, kAnalysisHostProtocolVersion, static_cast<std::uint32_t>(total_bytes)};
}

inline bool command_uses_snapshot(AnalysisHostCommand command) {
    return command >= AnalysisHostCommand::Preview && command <= AnalysisHostCommand::Cancel;
}

inline bool snapshot_valid(std::int64_t generation, std::uint64_t handle) { return generation > 0 && handle != 0; }
inline bool snapshot_empty(std::int64_t generation, std::uint64_t handle) { return generation == 0 && handle == 0; }

/** used 之後到 capacity 為止必須全是零。 */
inline bool zero_padded(const void* field, std::uint64_t used, std::size_t capacity) {
    const auto* bytes = static_cast<const char*>(field);
    return used <= capacity && std::count(bytes + used, bytes + capacity, 0) == std::ptrdiff_t(capacity - used);
}

/** 命令用不到的欄位必須保持預設值，否則不編碼。 */
inline bool encode_request_wire(const AnalysisHostRequest& request, AnalysisHostWireRequest* wire) {
    const auto command = request.command;
    const bool pair = command >= AnalysisHostCommand::ConfirmPair && command <= AnalysisHostCommand::DeletePair;
    const bool observation = command == AnalysisHostCommand::DeleteObservation;
    const auto& destination = request.destination.native();
    const auto& [snapshot_generation, handle] = request.snapshot;
    if (command < AnalysisHostCommand::Status || command > AnalysisHostCommand::Cancel ||
        destination.size() > kAnalysisHostMaximumDestinationCodeUnits || destination.find(L'\0') != destination.npos ||
        destination.empty() == (command == AnalysisHostCommand::Save) ||
        (pair || observation ? request.generation <= 0 : request.generation != 0) ||
        !(command_uses_snapshot(command) ? snapshot_valid : snapshot_empty)(snapshot_generation, handle) ||
        (command == AnalysisHostCommand::EditCategory ? !detail::valid_enum(request.category)
                                                      : request.category != PairCategory::UNKNOWN))
        return false;
    AnalysisQueuedObservation encoded;
    if (observation ? !encode_key(request.observation, &encoded)
                    : request.observation.code_snapshot || request.observation.unavailable_reason)
        return false;
    try {
        if (pair) detail::validate_pair_key(request.pair);
        else if (request.pair != PairKey{}) return false;
    } catch (const std::invalid_argument&) {
        return false;
    }

    *wire = AnalysisHostWireRequest{};
    wire->header = wire_header(sizeof(*wire));
    wire->command = static_cast<std::uint32_t>(command);
    wire->generation = request.generation;
    wire->category = static_cast<std::uint32_t>(request.category);
    wire->observation_kind = encoded.kind;
    wire->observation_reason = encoded.reason;
    wire->code_kind = encoded.code_kind;
    wire->language = encoded.language;
    wire->code_available = encoded.code_available;
    wire->unavailable = encoded.unavailable;
    wire->snapshot = {snapshot_generation, handle};
    wire->wrong_bytes = request.pair.wrong.copy(wire->wrong, sizeof(wire->wrong));
    wire->correct_bytes = request.pair.correct.copy(wire->correct, sizeof(wire->correct));
    wire->code_bytes = encoded.code_length;
    std::memcpy(wire->code, encoded.code_bytes, sizeof(wire->code));
    wire->destination_code_units = destination.size();
    std::memcpy(wire->destination, destination.data(), destination.size() * sizeof(wchar_t));
    return true;
}

inline AnalysisHostProtocolFailure decode_request_wire(
    const unsigned char* bytes, std::size_t size, AnalysisHostRequest* request) {
    AnalysisHostWireRequest wire;
    if (size != sizeof(wire)) return AnalysisHostProtocolFailure::Size;
    std::memcpy(&wire, bytes, sizeof(wire));
    if (wire.header.magic != kAnalysisHostProtocolMagic) return AnalysisHostProtocolFailure::Magic;
    if (wire.header.version != kAnalysisHostProtocolVersion) return AnalysisHostProtocolFailure::Version;
    if (wire.header.total_bytes != sizeof(wire)) return AnalysisHostProtocolFailure::Size;
    const auto command = static_cast<AnalysisHostCommand>(wire.command);
    if (command < AnalysisHostCommand::Status || command > AnalysisHostCommand::Cancel)
        return AnalysisHostProtocolFailure::Command;
    if (!zero_padded(wire.wrong, wire.wrong_bytes, sizeof(wire.wrong)) ||
        !zero_padded(wire.correct, wire.correct_bytes, sizeof(wire.correct)) ||
        !zero_padded(wire.code, wire.code_bytes, sizeof(wire.code)) ||
        !zero_padded(wire.destination, wire.destination_code_units * std::uint64_t{sizeof(wchar_t)},
            sizeof(wire.destination)))
        return AnalysisHostProtocolFailure::Content;
    const std::wstring destination(wire.destination, wire.destination_code_units);
    if (destination.find(L'\0') != destination.npos) return AnalysisHostProtocolFailure::Content;

    AnalysisHostRequest decoded{command, wire.generation, {}, static_cast<PairCategory>(wire.category), {},
        {wire.snapshot.generation, wire.snapshot.handle}, destination};
    decoded.pair.wrong.assign(wire.wrong, wire.wrong_bytes);
    decoded.pair.correct.assign(wire.correct, wire.correct_bytes);
    if (command == AnalysisHostCommand::DeleteObservation) {
        AnalysisQueuedObservation encoded;
        encoded.kind = wire.observation_kind;
        encoded.reason = wire.observation_reason;
        encoded.code_kind = wire.code_kind;
        encoded.language = wire.language;
        encoded.code_available = wire.code_available;
        encoded.code_length = wire.code_bytes;
        encoded.unavailable = wire.unavailable;
        std::memcpy(encoded.code_bytes, wire.code, sizeof(wire.code));
        if (!decode_analysis_observation(encoded, &decoded.observation)) return AnalysisHostProtocolFailure::Content;
    }

    // 重新編碼後必須逐位元組相同，藉此拒絕命令用不到卻有內容的欄位。
    AnalysisHostWireRequest canonical;
    if (!encode_request_wire(decoded, &canonical) || std::memcmp(&wire, &canonical, sizeof(wire)) != 0)
        return command_uses_snapshot(command) ? AnalysisHostProtocolFailure::Snapshot
                                              : AnalysisHostProtocolFailure::Content;
    *request = std::move(decoded);
    return AnalysisHostProtocolFailure::None;
}

/** 回覆開頭的欄位順序；每個欄位在管線上的寬度就是它的型別寬度。 */
template <typename Header, typename Reply, typename Size>
auto reply_fields(Header& header, Reply& reply, Size& preview_bytes) {
    auto& status = reply.status;
    return std::tie(header, reply.protocol_failure, reply.outcome, reply.failure, reply.platform_result_code,
        status.enabled, status.collecting, status.generation, status.failure, status.platform_result_code,
        status.attachment_count, status.queued, status.dropped, reply.snapshot.generation, reply.snapshot.handle,
        reply.clear_result, reply.preview_pair_count, reply.preview_observation_count, preview_bytes);
}

/** 兩端共用的回覆檢查；預覽內容必須是完整的分析檔。 */
inline bool reply_valid(const AnalysisHostReply& reply) {
    const auto& [generation, handle] = reply.snapshot;
    if (reply.protocol_failure > AnalysisHostProtocolFailure::Reply || reply.outcome < AnalysisControlOutcome::Ack ||
        reply.outcome > AnalysisControlOutcome::Failure || reply.failure > AnalysisStoreFailure::IoError ||
        reply.status.failure > AnalysisStoreFailure::IoError ||
        (reply.clear_result != ClearResult::CLEARED &&
            reply.clear_result != ClearResult::CLEARED_AT_GENERATION_LIMIT) ||
        (reply.status.collecting && !reply.status.enabled) || reply.status.generation <= 0 ||
        reply.status.attachment_count > AnalysisController::kMaximumAttachments ||
        !(snapshot_empty(generation, handle) || snapshot_valid(generation, handle)))
        return false;
    try {
        if (!reply.preview_tsv.empty()) AnalysisCodec::decode(reply.preview_tsv);
        return true;
    } catch (...) {
        return false;
    }
}

inline bool encode_reply_wire(const AnalysisHostReply& reply, std::vector<unsigned char>* bytes) {
    if (!reply_valid(reply)) return false;
    const auto& preview = reply.preview_tsv;
    const auto preview_bytes = static_cast<std::uint32_t>(preview.size());
    const auto header = wire_header(sizeof(AnalysisHostWireReply) + preview.size());
    bytes->clear();
    const auto put = [&](const auto& field) {
        const auto* raw = reinterpret_cast<const unsigned char*>(&field);
        bytes->insert(bytes->end(), raw, raw + sizeof(field));
    };
    std::apply([&](const auto&... fields) { (put(fields), ...); }, reply_fields(header, reply, preview_bytes));
    bytes->insert(bytes->end(), preview.begin(), preview.end());
    return true;
}

inline bool decode_reply_wire(const unsigned char* bytes, std::size_t size, AnalysisHostReply* reply) {
    if (size < sizeof(AnalysisHostWireReply)) return false;
    const auto expected_header = wire_header(size);
    AnalysisHostWireHeader header;
    AnalysisHostReply decoded;
    std::uint32_t preview_bytes = 0;
    const auto* next = bytes;
    const auto take = [&](auto& field) {
        // 布林值只能是 0 或 1，必須在寫進 bool 之前檢查。
        if (std::is_same_v<decltype(field), bool&> && *next > 1) return false;
        std::memcpy(&field, next, sizeof(field));
        next += sizeof(field);
        return true;
    };
    if (!std::apply([&](auto&... fields) { return (take(fields) && ...); }, reply_fields(header, decoded, preview_bytes)))
        return false;
    decoded.preview_tsv.assign(next, bytes + size);
    if (std::memcmp(&header, &expected_header, sizeof(header)) != 0 || preview_bytes != decoded.preview_tsv.size() ||
        !reply_valid(decoded))
        return false;
    *reply = std::move(decoded);
    return true;
}

inline AnalysisControllerRequest controller_request(const AnalysisHostRequest& request) { return request; }
inline AnalysisHostReply host_reply(const AnalysisControllerReply& reply) { return {reply}; }

}  // namespace analysis_host_detail

inline bool analysis_host_security_valid(PSECURITY_DESCRIPTOR descriptor, const std::wstring& expected_owner_sid) {
    return analysis_exclusive_security(descriptor, expected_owner_sid, 0x12019f);
}

inline bool analysis_host_object_security_valid(HANDLE pipe, const std::wstring& expected_owner_sid) {
    return analysis_exclusive_object(pipe, expected_owner_sid, 0x12019f);
}

}  // namespace boshiamy::analysis

#endif
