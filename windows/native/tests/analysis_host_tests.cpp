#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sddl.h>

#include "../analysis_host.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return 1; \
    } \
} while (0)

using namespace boshiamy::analysis;

namespace {

AnalysisHostRequest command(AnalysisHostCommand value) {
    AnalysisHostRequest result;
    result.command = value;
    return result;
}

PairKey pair() {
    return PairKey{
        std::string(u8"\u5e73\u9ebc"),
        std::string(u8"\u4ec0\u9ebc"),
    };
}

static int test_typed_request_round_trip() {
    const auto controls = {
        AnalysisHostCommand::Status,
        AnalysisHostCommand::Enable,
        AnalysisHostCommand::Disable,
        AnalysisHostCommand::ClearAndDisable,
        AnalysisHostCommand::Prepare,
    };
    for (const auto value : controls) {
        AnalysisHostWireRequest wire{};
        CHECK(analysis_host_detail::encode_request_wire(
            command(value), &wire));
        AnalysisHostRequest decoded;
        CHECK(analysis_host_detail::decode_request_wire(
            reinterpret_cast<const unsigned char*>(&wire),
            sizeof(wire),
            &decoded) ==
                AnalysisHostProtocolFailure::None);
        CHECK(decoded.command == value);
    }

    auto confirm = command(
        AnalysisHostCommand::ConfirmPair);
    confirm.generation = 9;
    confirm.pair = pair();
    AnalysisHostWireRequest wire{};
    CHECK(analysis_host_detail::encode_request_wire(
        confirm, &wire));
    AnalysisHostRequest decoded;
    CHECK(analysis_host_detail::decode_request_wire(
        reinterpret_cast<const unsigned char*>(&wire),
        sizeof(wire),
        &decoded) ==
            AnalysisHostProtocolFailure::None);
    CHECK(decoded.generation == 9);
    CHECK(decoded.pair == pair());

    auto category = confirm;
    category.command =
        AnalysisHostCommand::EditCategory;
    category.category =
        PairCategory::CANDIDATE_SELECTION;
    CHECK(analysis_host_detail::encode_request_wire(
        category, &wire));

    auto delete_observation =
        command(AnalysisHostCommand::DeleteObservation);
    delete_observation.generation = 10;
    delete_observation.observation = ObservationKey{
        ObservationKind::NO_MATCH,
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        CodeKind::LIU,
        Language::TRADITIONAL,
        std::string("synthetic-code"),
        std::nullopt,
    };
    CHECK(analysis_host_detail::encode_request_wire(
        delete_observation, &wire));
    CHECK(analysis_host_detail::decode_request_wire(
        reinterpret_cast<const unsigned char*>(&wire),
        sizeof(wire),
        &decoded) ==
            AnalysisHostProtocolFailure::None);
    CHECK(decoded.observation ==
        delete_observation.observation);

    auto save = command(AnalysisHostCommand::Save);
    save.snapshot =
        AnalysisControllerSnapshot{12, 0x12345678};
    save.destination =
        std::wstring(L"E:\\synthetic\\fixed-preview.tsv");
    CHECK(analysis_host_detail::encode_request_wire(
        save, &wire));
    CHECK(analysis_host_detail::decode_request_wire(
        reinterpret_cast<const unsigned char*>(&wire),
        sizeof(wire),
        &decoded) ==
            AnalysisHostProtocolFailure::None);
    CHECK(decoded.snapshot.handle == 0x12345678);
    CHECK(decoded.destination == save.destination);
    return 0;
}

static int test_typed_request_rejects_malformed_or_misplaced_payloads() {
    auto request = command(AnalysisHostCommand::ConfirmPair);
    request.generation = 1;
    request.pair = pair();
    AnalysisHostWireRequest wire{};
    CHECK(analysis_host_detail::encode_request_wire(
        request, &wire));
    wire.header.magic ^= 1;
    AnalysisHostRequest decoded;
    CHECK(analysis_host_detail::decode_request_wire(
        reinterpret_cast<const unsigned char*>(&wire),
        sizeof(wire),
        &decoded) ==
            AnalysisHostProtocolFailure::Magic);

    CHECK(analysis_host_detail::encode_request_wire(
        request, &wire));
    wire.header.total_bytes -= 1;
    CHECK(analysis_host_detail::decode_request_wire(
        reinterpret_cast<const unsigned char*>(&wire),
        sizeof(wire),
        &decoded) ==
            AnalysisHostProtocolFailure::Size);

    CHECK(analysis_host_detail::encode_request_wire(
        request, &wire));
    wire.correct_bytes = 0;
    CHECK(analysis_host_detail::decode_request_wire(
        reinterpret_cast<const unsigned char*>(&wire),
        sizeof(wire),
        &decoded) ==
            AnalysisHostProtocolFailure::Content);

    auto wrong_command =
        command(AnalysisHostCommand::Status);
    wrong_command.pair = pair();
    CHECK(!analysis_host_detail::encode_request_wire(
        wrong_command, &wire));

    auto no_destination =
        command(AnalysisHostCommand::Preview);
    no_destination.snapshot =
        AnalysisControllerSnapshot{1, 2};
    no_destination.destination =
        std::wstring(L"E:\\must-not-be-a-preview-path.tsv");
    CHECK(!analysis_host_detail::encode_request_wire(
        no_destination, &wire));

    auto bad_save = command(AnalysisHostCommand::Save);
    bad_save.snapshot =
        AnalysisControllerSnapshot{1, 2};
    CHECK(!analysis_host_detail::encode_request_wire(
        bad_save, &wire));
    return 0;
}

static int test_reply_is_strict_bounded_and_preview_detached() {
    AnalysisHostReply reply;
    reply.outcome = AnalysisControlOutcome::Ack;
    reply.status.enabled = true;
    reply.status.collecting = true;
    reply.status.generation = 4;
    reply.snapshot = AnalysisControllerSnapshot{4, 55};
    reply.preview_pair_count = 1;
    reply.preview_tsv = "LIUKAI_ANALYSIS\t1\n"
        "CONTROL\t1\t1\t4\t0\t0\t0\n";
    std::vector<unsigned char> bytes;
    CHECK(analysis_host_detail::encode_reply_wire(
        reply, &bytes));
    AnalysisHostReply decoded;
    CHECK(analysis_host_detail::decode_reply_wire(
        bytes.data(), bytes.size(), &decoded));
    CHECK(decoded.outcome ==
        AnalysisControlOutcome::Ack);
    CHECK(decoded.status.generation == 4);
    CHECK(decoded.preview_tsv == reply.preview_tsv);

    reply.preview_tsv.assign(
        kAnalysisMaxBytes + 1, 'x');
    CHECK(!analysis_host_detail::encode_reply_wire(
        reply, &bytes));

    reply.preview_tsv = "bad\tframe\n";
    CHECK(!analysis_host_detail::encode_reply_wire(
        reply, &bytes));

    const auto original_size = bytes.size();
    bytes.resize(original_size + 1);
    CHECK(!analysis_host_detail::decode_reply_wire(
        bytes.data(), bytes.size(), &decoded));
    return 0;
}

static int test_owner_only_pipe_security() {
    std::wstring user_sid;
    CHECK(boshiamy::doctor::detail::own_user_sid(
        &user_sid));
    AnalysisHostPipeSecurity security;
    CHECK(security.create(user_sid));
    CHECK(analysis_host_security_valid(
        security.descriptor, user_sid));

    PSECURITY_DESCRIPTOR broad = nullptr;
    const auto broad_sddl =
        L"O:" + user_sid +
        L"D:P(A;;0x12019f;;;" + user_sid +
        L")(A;;0x12019f;;;AU)S:(ML;;NW;;;ME)";
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(
        broad_sddl.c_str(),
        SDDL_REVISION_1,
        &broad,
        nullptr));
    CHECK(!analysis_host_security_valid(
        broad, user_sid));
    LocalFree(broad);

    PSECURITY_DESCRIPTOR low = nullptr;
    const auto low_sddl =
        L"O:" + user_sid +
        L"D:P(A;;0x12019f;;;" + user_sid +
        L")S:(ML;;NW;;;LW)";
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(
        low_sddl.c_str(),
        SDDL_REVISION_1,
        &low,
        nullptr));
    CHECK(!analysis_host_security_valid(
        low, user_sid));
    LocalFree(low);
    return 0;
}

static int test_actual_owner_only_pipe_can_be_created() {
    std::wstring user_sid;
    CHECK(boshiamy::doctor::detail::own_user_sid(
        &user_sid));
    AnalysisHostPipeSecurity security;
    CHECK(security.create(user_sid));
    const auto name =
        AnalysisHostEndpoint::pipe_name(user_sid);
    const HANDLE pipe = CreateNamedPipeW(
        name.c_str(),
        PIPE_ACCESS_DUPLEX |
            FILE_FLAG_FIRST_PIPE_INSTANCE |
            FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE |
            PIPE_READMODE_MESSAGE |
            PIPE_REJECT_REMOTE_CLIENTS,
        1,
        static_cast<DWORD>(
            sizeof(AnalysisHostWireReply) +
            kAnalysisMaxBytes),
        static_cast<DWORD>(
            sizeof(AnalysisHostWireRequest) + 1),
        100,
        &security.attributes);
    if (pipe == INVALID_HANDLE_VALUE) {
        std::cerr
            << "CreateAnalysisPipe error="
            << GetLastError() << '\n';
        return 1;
    }
    CHECK(analysis_host_object_security_valid(
        pipe, user_sid));
    CloseHandle(pipe);
    return 0;
}

struct TestCase {
    const char* name;
    int (*run)();
};

}  // namespace

int main(int argc, char** argv) {
    constexpr std::array<TestCase, 5> tests{{
        {"typed-request-roundtrip", test_typed_request_round_trip},
        {"typed-request-rejects", test_typed_request_rejects_malformed_or_misplaced_payloads},
        {"strict-reply", test_reply_is_strict_bounded_and_preview_detached},
        {"owner-only-security", test_owner_only_pipe_security},
        {"actual-pipe-security", test_actual_owner_only_pipe_can_be_created},
    }};
    const std::string selected =
        argc == 2 ? argv[1] : std::string();
    std::size_t passed = 0;
    for (const auto& test : tests) {
        if (!selected.empty() && selected != test.name) {
            continue;
        }
        const int result = test.run();
        if (result != 0) return result;
        std::cout << "analysis_host_tests["
            << test.name << "]=passed\n";
        ++passed;
    }
    if (passed == 0) {
        std::cerr << "Unknown analysis host case: "
            << selected << '\n';
        return 2;
    }
    std::cout << "analysis_host_tests="
        << passed << " passed\n";
    return 0;
}
