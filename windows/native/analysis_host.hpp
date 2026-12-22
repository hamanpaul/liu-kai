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

/** 用戶端連線的結果；分析與 Doctor 兩個端點共用。 */
enum class HostClientFailure : std::uint32_t {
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
using AnalysisHostClientFailure = HostClientFailure;

template <typename Reply> struct HostClientResult {
    HostClientFailure failure = HostClientFailure::None;
    std::int32_t platform_result_code = 0;
    Reply reply{};
    DWORD server_pid = 0;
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

using AnalysisHostClientResult = HostClientResult<AnalysisHostReply>;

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
    AnalysisControllerSnapshot snapshot{};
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

struct AnalysisHostPipeSecurity : win32::Security {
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

inline bool snapshot_valid(const AnalysisControllerSnapshot& snapshot) {
    return snapshot.generation > 0 && snapshot.handle != 0;
}
inline bool snapshot_empty(const AnalysisControllerSnapshot& snapshot) {
    return snapshot.generation == 0 && snapshot.handle == 0;
}

/** used 之後到 capacity 為止必須全是零。 */
inline bool zero_padded(const void* field, std::uint64_t used, std::size_t capacity) {
    const auto* bytes = static_cast<const char*>(field);
    return used <= capacity && std::count(bytes + used, bytes + capacity, 0) == std::ptrdiff_t(capacity - used);
}

/** 固定長度的欄位剛好放著 units 個字元：中間沒有 NUL，後面全部是零。 */
template <std::size_t Capacity> bool text_field_valid(const wchar_t (&field)[Capacity], std::uint32_t units) {
    const auto* end = std::end(field);
    const auto* stop = std::find(field, end, L'\0');
    return static_cast<std::uint32_t>(stop - field) == units && std::count(stop, end, L'\0') == end - stop;
}

/** 命令用不到的欄位必須保持預設值，否則不編碼。 */
inline bool encode_request_wire(const AnalysisHostRequest& request, AnalysisHostWireRequest* wire) {
    const auto command = request.command;
    const bool pair = command >= AnalysisHostCommand::ConfirmPair && command <= AnalysisHostCommand::DeletePair;
    const bool observation = command == AnalysisHostCommand::DeleteObservation;
    const auto& destination = request.destination.native();
    if (command < AnalysisHostCommand::Status || command > AnalysisHostCommand::Cancel ||
        destination.size() > kAnalysisHostMaximumDestinationCodeUnits || destination.find(L'\0') != destination.npos ||
        destination.empty() == (command == AnalysisHostCommand::Save) ||
        (pair || observation ? request.generation <= 0 : request.generation != 0) ||
        !(command_uses_snapshot(command) ? snapshot_valid : snapshot_empty)(request.snapshot) ||
        (command == AnalysisHostCommand::EditCategory ? !detail::valid_enum(request.category)
                                                      : request.category != PairCategory::UNKNOWN))
        return false;
    AnalysisQueuedObservation encoded;
    if (observation ? !encode_key(request.observation, &encoded)
                    : request.observation.code_snapshot || request.observation.unavailable_reason)
        return false;
    try {
        if (pair) detail::validate_key(request.pair);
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
    wire->snapshot = request.snapshot;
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
        !text_field_valid(wire.destination, wire.destination_code_units))
        return AnalysisHostProtocolFailure::Content;

    AnalysisHostRequest decoded{command, wire.generation, {}, static_cast<PairCategory>(wire.category), {},
        wire.snapshot, std::wstring(wire.destination, wire.destination_code_units)};
    decoded.pair.wrong.assign(wire.wrong, wire.wrong_bytes);
    decoded.pair.correct.assign(wire.correct, wire.correct_bytes);
    if (command == AnalysisHostCommand::DeleteObservation) {
        AnalysisQueuedObservation encoded{0, 0, wire.observation_kind, wire.observation_reason, wire.code_kind,
            wire.language, wire.code_available, wire.code_bytes, wire.unavailable};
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

// 固定長度的回覆由 std::tie 列出欄位：依序緊密排列，每個欄位在管線上的寬度就是它的型別寬度。
template <typename Fields> inline constexpr std::size_t kFieldsSize = 0;
template <typename... Fields>
inline constexpr std::size_t kFieldsSize<std::tuple<Fields&...>> = (sizeof(Fields) + ...);

template <typename... Fields>
void put_fields(const std::tuple<Fields&...>& fields, std::vector<unsigned char>* bytes) {
    const auto put = [&](const auto& field) {
        const auto* raw = reinterpret_cast<const unsigned char*>(&field);
        bytes->insert(bytes->end(), raw, raw + sizeof(field));
    };
    std::apply([&](const auto&... each) { (put(each), ...); }, fields);
}

/** 呼叫端已確認 bytes 夠長；布林值不是 0 或 1 時回傳 false。 */
template <typename... Fields> bool take_fields(const unsigned char* bytes, const std::tuple<Fields&...>& fields) {
    const auto take = [&](auto& field) {
        // 必須在寫進 bool 之前檢查。
        if (std::is_same_v<decltype(field), bool&> && *bytes > 1) return false;
        std::memcpy(&field, bytes, sizeof(field));
        bytes += sizeof(field);
        return true;
    };
    return std::apply([&](auto&... each) { return (take(each) && ...); }, fields);
}

/** 分析回覆開頭的欄位順序。 */
template <typename Header, typename Reply, typename Size>
auto reply_fields(Header& header, Reply& reply, Size& preview_bytes) {
    auto& status = reply.status;
    return std::tie(header, reply.protocol_failure, reply.outcome, reply.failure, reply.platform_result_code,
        status.enabled, status.collecting, status.generation, status.failure, status.platform_result_code,
        status.attachment_count, status.queued, status.dropped, reply.snapshot.generation, reply.snapshot.handle,
        reply.clear_result, reply.preview_pair_count, reply.preview_observation_count, preview_bytes);
}

static_assert(kFieldsSize<decltype(reply_fields(std::declval<AnalysisHostWireHeader&>(),
                  std::declval<AnalysisHostReply&>(), std::declval<std::uint32_t&>()))> ==
        sizeof(AnalysisHostWireReply), "Analysis host wire layout changed");

/** 兩端共用的回覆檢查；預覽內容必須是完整的分析檔。 */
inline bool reply_valid(const AnalysisHostReply& reply) {
    if (reply.protocol_failure > AnalysisHostProtocolFailure::Reply || reply.outcome < AnalysisControlOutcome::Ack ||
        reply.outcome > AnalysisControlOutcome::Failure || reply.failure > AnalysisStoreFailure::IoError ||
        reply.status.failure > AnalysisStoreFailure::IoError ||
        (reply.clear_result != ClearResult::CLEARED &&
            reply.clear_result != ClearResult::CLEARED_AT_GENERATION_LIMIT) ||
        (reply.status.collecting && !reply.status.enabled) || reply.status.generation <= 0 ||
        reply.status.attachment_count > AnalysisController::kMaximumAttachments ||
        !(snapshot_empty(reply.snapshot) || snapshot_valid(reply.snapshot)))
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
    put_fields(reply_fields(header, reply, preview_bytes), bytes);
    bytes->insert(bytes->end(), preview.begin(), preview.end());
    return true;
}

inline bool decode_reply_wire(const unsigned char* bytes, std::size_t size, AnalysisHostReply* reply) {
    if (size < sizeof(AnalysisHostWireReply)) return false;
    const auto expected_header = wire_header(size);
    AnalysisHostWireHeader header;
    AnalysisHostReply decoded;
    std::uint32_t preview_bytes = 0;
    if (!take_fields(bytes, reply_fields(header, decoded, preview_bytes))) return false;
    decoded.preview_tsv.assign(bytes + sizeof(AnalysisHostWireReply), bytes + size);
    if (std::memcmp(&header, &expected_header, sizeof(header)) != 0 || preview_bytes != decoded.preview_tsv.size() ||
        !reply_valid(decoded))
        return false;
    *reply = std::move(decoded);
    return true;
}

}  // namespace analysis_host_detail

inline bool analysis_host_security_valid(PSECURITY_DESCRIPTOR descriptor, const std::wstring& expected_owner_sid) {
    return analysis_exclusive_security(descriptor, expected_owner_sid, 0x12019f);
}

inline bool analysis_host_object_security_valid(HANDLE pipe, const std::wstring& expected_owner_sid) {
    return analysis_exclusive_object(pipe, expected_owner_sid, 0x12019f);
}

}  // namespace boshiamy::analysis

#endif
