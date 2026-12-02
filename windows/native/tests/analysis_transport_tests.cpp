#define WIN32_LEAN_AND_MEAN
#define BOSHIAMY_ANALYSIS_TRANSPORT_TESTING 1
#include <windows.h>

#include "../analysis_transport.hpp"
#include "../tsf/doctor_transport.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <utility>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return 1; \
    } \
} while (0)

using namespace boshiamy::analysis;
using boshiamy::doctor::ScopeClass;
using boshiamy::doctor::ScopeObservation;
using boshiamy::doctor::ScopeToken;

namespace {

static AnalysisIdentityFacts qualified_identity() {
    AnalysisIdentityFacts result;
    result.process_id = 1234;
    result.process_creation = 0x12345678ULL;
    result.session_id = 7;
    result.integrity_rid = SECURITY_MANDATORY_MEDIUM_RID;
    result.token_result_hr = S_OK;
    result.user_sid = L"S-1-5-21-100-200-300-1001";
    return result;
}

static ObservationKey observation(std::string code = "liu-code") {
    return ObservationKey{
        ObservationKind::NO_MATCH,
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        CodeKind::LIU,
        Language::TRADITIONAL,
        std::move(code),
        std::nullopt,
    };
}

static int test_exact_producer_qualification() {
    const auto host = qualified_identity();
    CHECK(AnalysisIdentityPolicy::qualified(host, host));

    auto value = host;
    value.integrity_rid = SECURITY_MANDATORY_HIGH_RID;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.integrity_rid = SECURITY_MANDATORY_LOW_RID;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.elevated = true;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.app_container = true;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.session_id = host.session_id + 1;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.user_sid.back() = L'2';
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.user_sid = L"S-1-5-18";
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.token_result_hr = E_ACCESSDENIED;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.process_id = 0;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    value = host;
    value.process_creation = 0;
    CHECK(!AnalysisIdentityPolicy::qualified(value, host));
    return 0;
}

static int test_host_permit_scope_focus_and_late_generation() {
    AnalysisQueue::Storage storage{};
    AnalysisQueue queue(&storage);
    CHECK(queue.initialize_if_empty());
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Default;
    AnalysisPublisherToken publisher;
    CHECK(queue.claim_publisher(
        ordinary, true, &publisher));
    CHECK(queue.publish_permit(4, false, 1000));
    CHECK(!queue.capture(publisher, 1000).valid());

    CHECK(queue.publish_permit(4, true, 1000));
    const auto captured = queue.capture(
        publisher, 1000);
    CHECK(captured.valid());
    CHECK(captured.generation == 4);
    CHECK(queue.offer(captured, observation("fresh"), 1000) ==
        AnalysisWriteResult::Written);
    AnalysisQueuedObservation accepted{};
    CHECK(queue.read(&accepted, 1000) == AnalysisReadResult::Read);
    CHECK(std::string(
            accepted.code_bytes,
            accepted.code_bytes + accepted.code_length) == "fresh");
    CHECK(queue.update_publisher(
        &publisher, ordinary, false));
    CHECK(queue.offer(
            captured, observation("late-focus"), 1000) ==
        AnalysisWriteResult::Disabled);
    CHECK(queue.update_publisher(
        &publisher, ordinary, true));
    const auto stale_focus = queue.capture(
        publisher, 1000);
    CHECK(stale_focus.valid());
    CHECK(queue.update_publisher(
        &publisher, ordinary, true));
    CHECK(queue.offer(
            stale_focus, observation("late-focus-generation"), 1000) ==
        AnalysisWriteResult::Disabled);
    CHECK(queue.update_publisher(
        &publisher, ScopeObservation{}, true));
    const auto unknown = queue.capture(
        publisher, 1000);
    CHECK(!unknown.valid());
    CHECK(queue.offer(unknown, observation("unknown"), 1000) ==
        AnalysisWriteResult::Invalid);
    CHECK(queue.update_publisher(
        &publisher, ordinary, true));
    const auto resumed = queue.capture(
        publisher, 1000);
    CHECK(resumed.valid());
    CHECK(queue.update_publisher(
        &publisher, ordinary, true));
    CHECK(queue.offer(
            resumed, observation("late-scope-generation"), 1000) ==
        AnalysisWriteResult::Disabled);
    ScopeObservation private_scope = ordinary;
    private_scope.tokens[0] = ScopeToken::Private;
    CHECK(queue.update_publisher(
        &publisher, private_scope, true));
    CHECK(!queue.capture(publisher, 1000).valid());
    CHECK(queue.update_publisher(
        &publisher, ordinary, true));
    const auto resumed_again = queue.capture(
        publisher, 1000);
    CHECK(resumed_again.valid());
    CHECK(queue.publish_permit(5, false, 1000));
    CHECK(queue.offer(
            resumed_again, observation("late-generation"), 1000) ==
        AnalysisWriteResult::Disabled);
    CHECK(queue.read(&accepted, 1000) == AnalysisReadResult::Empty);
    return 0;
}

static int test_queue_is_bounded_nonblocking_and_drops_counted() {
    AnalysisQueue::Storage storage{};
    AnalysisQueue queue(&storage);
    CHECK(queue.initialize_if_empty());
    CHECK(queue.publish_permit(9, true, 50));
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Text;
    AnalysisPublisherToken publisher;
    CHECK(queue.claim_publisher(
        ordinary, true, &publisher));
    const auto captured = queue.capture(
        publisher, 50);
    CHECK(captured.valid());
    for (std::size_t index = 0;
            index < kAnalysisQueueCapacity;
            ++index) {
        CHECK(queue.offer(
                captured,
                observation("bounded-" + std::to_string(index)),
                50) ==
            AnalysisWriteResult::Written);
    }
    CHECK(queue.offer(captured, observation("overflow"), 50) ==
        AnalysisWriteResult::Full);
    CHECK(queue.dropped() == 1);
    for (std::size_t index = 0;
            index < kAnalysisQueueCapacity;
            ++index) {
        AnalysisQueuedObservation value{};
        CHECK(queue.read(&value, 50) == AnalysisReadResult::Read);
    }
    AnalysisQueuedObservation extra{};
    CHECK(queue.read(&extra, 50) == AnalysisReadResult::Empty);
    return 0;
}

static int test_heartbeat_and_invalid_content_fail_closed() {
    AnalysisQueue::Storage storage{};
    AnalysisQueue queue(&storage);
    CHECK(queue.initialize_if_empty());
    CHECK(queue.publish_permit(1, true, 10));
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Number;
    AnalysisPublisherToken publisher;
    CHECK(queue.claim_publisher(
        ordinary, true, &publisher));
    CHECK(!queue.capture(
        publisher,
        10 + kAnalysisHeartbeatTimeoutMs + 1).valid());

    CHECK(queue.publish_permit(1, true, 20));
    const auto captured = queue.capture(
        publisher, 20);
    CHECK(captured.valid());
    CHECK(queue.offer(
            captured,
            observation(std::string(kAnalysisCodeByteCapacity + 1, 'x')),
            20) ==
        AnalysisWriteResult::Invalid);

    auto unavailable = observation("");
    unavailable.code_snapshot.reset();
    unavailable.unavailable_reason = CodeUnavailableReason::EMPTY;
    CHECK(queue.offer(captured, unavailable, 20) ==
        AnalysisWriteResult::Written);
    AnalysisQueuedObservation queued{};
    CHECK(queue.read(&queued, 20) == AnalysisReadResult::Read);
    CHECK(queued.code_available == 0);
    CHECK(queued.unavailable ==
        static_cast<std::uint32_t>(CodeUnavailableReason::EMPTY));
    return 0;
}

static int test_queue_rejects_wrong_identity_metadata() {
    CHECK(analysis_mapping_name(12, 0x3456).rfind(
        L"Local\\LiuKaiAnalysis-", 0) == 0);
    AnalysisQueue::Storage storage{};
    AnalysisQueue queue(&storage);
    CHECK(queue.initialize_if_empty());
    CHECK(queue.publish_identity(
        12, 0x3456, L"S-1-5-21-100-200-300-1001"));
    CHECK(!queue.identity_valid(
        13, 0x3456, L"S-1-5-21-100-200-300-1001"));
    CHECK(!queue.identity_valid(
        12, 0x3457, L"S-1-5-21-100-200-300-1001"));
    CHECK(!queue.identity_valid(
        12, 0x3456, L"S-1-5-21-100-200-300-1002"));
    CHECK(queue.identity_valid(
        12, 0x3456, L"S-1-5-21-100-200-300-1001"));
    return 0;
}

static int test_claim_cas_loss_scans_and_full_fails() {
    AnalysisQueue::Storage storage{};
    AnalysisQueue queue(&storage);
    CHECK(queue.initialize_if_empty());
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Default;

    const auto expected =
        analysis_transport_detail::read_i64(
            &storage.publishers[0].word);
    const auto desired =
        analysis_transport_detail::next_publisher_word(
            expected,
            analysis_transport_detail::publisher_state(
                ordinary, true));
    std::uint64_t winner_word = 0;
    CHECK(analysis_transport_detail::
        compare_exchange_publisher(
            &storage.publishers[0].word,
            expected,
            desired,
            &winner_word));
    std::uint64_t loser_word = 0;
    CHECK(!analysis_transport_detail::
        compare_exchange_publisher(
            &storage.publishers[0].word,
            expected,
            desired,
            &loser_word));

    AnalysisPublisherToken next;
    CHECK(queue.claim_publisher(
        ordinary, true, &next));
    CHECK(next.slot_index == 1);
    CHECK(next.word ==
        analysis_transport_detail::read_i64(
            &storage.publishers[1].word));

    std::array<AnalysisPublisherToken,
        kAnalysisPublisherCapacity - 2> owners{};
    for (std::size_t index = 0;
            index < owners.size();
            ++index) {
        CHECK(queue.claim_publisher(
            ordinary, true, &owners[index]));
    }
    AnalysisPublisherToken seventeenth;
    CHECK(!queue.claim_publisher(
        ordinary, true, &seventeenth));
    CHECK(!seventeenth.valid());

    auto reclaimed = next;
    CHECK(queue.release_publisher(&reclaimed));
    InterlockedExchange64(
        &storage.publishers[next.slot_index].word,
        static_cast<LONG64>(
            analysis_transport_detail::publisher_word(
                analysis_transport_detail::
                    kPublisherGenerationMaximum,
                AnalysisPublisherState::Free)));
    AnalysisPublisherToken exhausted;
    CHECK(!queue.claim_publisher(
        ordinary, true, &exhausted));
    CHECK(analysis_transport_detail::publisher_state(
            analysis_transport_detail::read_i64(
                &storage.publishers[
                    next.slot_index].word)) ==
        AnalysisPublisherState::Terminal);
    return 0;
}

struct ClaimLostCasRace {
    AnalysisQueue* rival = nullptr;
    const ScopeObservation* scope = nullptr;
    AnalysisPublisherToken rival_token;
    std::array<std::size_t, 2> indices{
        kAnalysisPublisherCapacity,
        kAnalysisPublisherCapacity};
    std::array<std::uint64_t, 2> expected{};
    std::array<std::uint64_t, 2> desired{};
    std::size_t calls = 0;
    bool competition_attempted = false;
    bool rival_claimed = false;
    std::uint64_t rival_word_after_claim = 0;
};

static void lose_claim_cas_once(
    void* context,
    std::size_t index,
    std::uint64_t expected,
    std::uint64_t desired) noexcept {
    auto* race =
        static_cast<ClaimLostCasRace*>(context);
    if (!race) return;
    if (race->calls < race->indices.size()) {
        race->indices[race->calls] = index;
        race->expected[race->calls] = expected;
        race->desired[race->calls] = desired;
    }
    ++race->calls;
    if (!race->competition_attempted &&
        race->rival &&
        race->scope) {
        race->competition_attempted = true;
        race->rival_claimed =
            race->rival->claim_publisher(
                *race->scope,
                true,
                &race->rival_token);
        if (race->rival_claimed) {
            race->rival_word_after_claim =
                race->rival_token.word;
        }
    }
}

static int test_claim_lost_cas_continues() {
    AnalysisQueue::Storage storage{};
    AnalysisQueue claim(&storage);
    AnalysisQueue rival(&storage);
    CHECK(claim.initialize_if_empty());
    CHECK(claim.publish_permit(31, true, 1000));
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Default;
    ClaimLostCasRace race;
    race.rival = &rival;
    race.scope = &ordinary;
    claim.set_pre_claim_cas_test_hook(
        lose_claim_cas_once, &race);

    AnalysisPublisherToken claimed;
    CHECK(claim.claim_publisher(
        ordinary, true, &claimed));
    CHECK(race.calls == 2);
    CHECK(race.indices[0] == 0);
    CHECK(race.indices[1] == 1);
    CHECK(analysis_transport_detail::publisher_state(
            race.expected[0]) ==
        AnalysisPublisherState::Free);
    CHECK(analysis_transport_detail::publisher_state(
            race.expected[1]) ==
        AnalysisPublisherState::Free);
    CHECK(race.desired[0] != race.expected[0]);
    CHECK(race.desired[1] != race.expected[1]);
    CHECK(race.competition_attempted);
    CHECK(race.rival_claimed);
    CHECK(race.rival_token.slot_index == 0);
    CHECK(claimed.slot_index == 1);
    CHECK(analysis_transport_detail::read_i64(
            &storage.publishers[0].word) ==
        race.rival_word_after_claim);
    CHECK(analysis_transport_detail::read_i64(
            &storage.publishers[0].word) ==
        race.rival_token.word);
    CHECK(analysis_transport_detail::read_i64(
            &storage.publishers[1].word) ==
        claimed.word);
    CHECK(rival.capture(
        race.rival_token, 1000).valid());
    CHECK(claim.capture(
        claimed, 1000).valid());
    return 0;
}

static int test_publisher_recycle_rejects_stale_owner() {
    AnalysisQueue::Storage storage{};
    AnalysisQueue queue(&storage);
    CHECK(queue.initialize_if_empty());
    CHECK(queue.publish_permit(12, true, 100));
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Default;
    AnalysisPublisherToken first;
    AnalysisPublisherToken second;
    CHECK(queue.claim_publisher(
        ordinary, true, &first));
    CHECK(queue.claim_publisher(
        ordinary, true, &second));
    CHECK(first.slot_index != second.slot_index);

    const auto first_capture =
        queue.capture(first, 100);
    CHECK(first_capture.valid());
    CHECK(queue.offer(
            first_capture,
            observation("first-live"),
            100) ==
        AnalysisWriteResult::Written);
    CHECK(queue.release_publisher(&second));
    AnalysisQueuedObservation queued{};
    CHECK(queue.read(&queued, 100) ==
        AnalysisReadResult::Read);
    CHECK(std::string(
            queued.code_bytes,
            queued.code_bytes + queued.code_length) ==
        "first-live");

    const auto stale_entry =
        queue.capture(first, 100);
    CHECK(stale_entry.valid());
    CHECK(queue.offer(
            stale_entry,
            observation("stale-owner"),
            100) ==
        AnalysisWriteResult::Written);
    const auto stale_owner = first;
    CHECK(queue.release_publisher(&first));
    AnalysisPublisherToken replacement;
    CHECK(queue.claim_publisher(
        ordinary, true, &replacement));
    CHECK(replacement.slot_index ==
        stale_owner.slot_index);
    CHECK(analysis_transport_detail::publisher_generation(
            replacement.word) >
        analysis_transport_detail::publisher_generation(
            stale_owner.word));

    auto stale_update = stale_owner;
    CHECK(!queue.update_publisher(
        &stale_update, ordinary, true));
    CHECK(!stale_update.valid());
    auto stale_release = stale_owner;
    CHECK(!queue.release_publisher(
        &stale_release));
    CHECK(!stale_release.valid());
    CHECK(queue.read(&queued, 100) ==
        AnalysisReadResult::Empty);

    CHECK(queue.capture(replacement, 100).valid());

    AnalysisQueue::Storage contested_storage{};
    AnalysisQueue contested_queue(&contested_storage);
    CHECK(contested_queue.initialize_if_empty());
    AnalysisProducer contested;
    CHECK(contested.ensure(&contested_storage));
    AnalysisPublisherToken contested_token;
    std::size_t live_slots = 0;
    for (std::size_t index = 0;
            index < kAnalysisPublisherCapacity;
            ++index) {
        const auto word =
            analysis_transport_detail::read_i64(
                &contested_storage.publishers[index].word);
        if (!analysis_publisher_owner_state(
                analysis_transport_detail::
                    publisher_state(word))) {
            continue;
        }
        ++live_slots;
        contested_token.slot_index =
            static_cast<std::uint32_t>(index);
        contested_token.word = word;
    }
    CHECK(live_slots == 1);
    CHECK(contested_token.valid());
    const auto stolen_word =
        analysis_transport_detail::next_publisher_word(
            contested_token.word,
            AnalysisPublisherState::SensitiveFocused);
    std::uint64_t published_word = 0;
    CHECK(analysis_transport_detail::
        compare_exchange_publisher(
            &contested_storage.publishers[
                contested_token.slot_index].word,
            contested_token.word,
            stolen_word,
            &published_word));
    CHECK(published_word == stolen_word);
    CHECK(!contested.publish_scope(ordinary));
    CHECK(!contested.qualified());
    CHECK(!contested.capture().valid());
    CHECK(analysis_transport_detail::read_i64(
            &contested_storage.publishers[
                contested_token.slot_index].word) ==
        stolen_word);
    return 0;
}

static int test_generation_exhaustion_and_bad_index_fail_closed() {
    AnalysisQueue::Storage storage{};
    AnalysisQueue queue(&storage);
    CHECK(queue.initialize_if_empty());
    CHECK(queue.publish_permit(22, true, 200));
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Default;
    AnalysisPublisherToken publisher;
    CHECK(queue.claim_publisher(
        ordinary, true, &publisher));
    publisher.word =
        analysis_transport_detail::publisher_word(
            analysis_transport_detail::
                kPublisherGenerationMaximum,
            AnalysisPublisherState::OrdinaryFocused);
    InterlockedExchange64(
        &storage.publishers[publisher.slot_index].word,
        static_cast<LONG64>(publisher.word));
    const auto captured =
        queue.capture(publisher, 200);
    CHECK(captured.valid());
    CHECK(queue.offer(
            captured,
            observation("terminal-revokes"),
            200) ==
        AnalysisWriteResult::Written);
    CHECK(!queue.update_publisher(
        &publisher, ordinary, false));
    CHECK(analysis_transport_detail::publisher_state(
            analysis_transport_detail::read_i64(
                &storage.publishers[
                    captured.publisher.slot_index].word)) ==
        AnalysisPublisherState::Terminal);
    CHECK(!queue.capture(publisher, 200).valid());
    AnalysisQueuedObservation queued{};
    CHECK(queue.read(&queued, 200) ==
        AnalysisReadResult::Empty);

    AnalysisPublisherToken exhausted_release;
    CHECK(queue.claim_publisher(
        ordinary, true, &exhausted_release));
    exhausted_release.word =
        analysis_transport_detail::publisher_word(
            analysis_transport_detail::
                kPublisherGenerationMaximum,
            AnalysisPublisherState::OrdinaryFocused);
    InterlockedExchange64(
        &storage.publishers[
            exhausted_release.slot_index].word,
        static_cast<LONG64>(
            exhausted_release.word));
    CHECK(queue.release_publisher(
        &exhausted_release));
    CHECK(!exhausted_release.valid());
    CHECK(analysis_transport_detail::publisher_state(
            analysis_transport_detail::read_i64(
                &storage.publishers[1].word)) ==
        AnalysisPublisherState::Terminal);

    AnalysisQueue::Storage bad_storage{};
    AnalysisQueue bad_queue(&bad_storage);
    CHECK(bad_queue.initialize_if_empty());
    CHECK(bad_queue.publish_permit(23, true, 300));
    AnalysisPublisherToken bad_publisher;
    CHECK(bad_queue.claim_publisher(
        ordinary, true, &bad_publisher));
    const auto bad_capture =
        bad_queue.capture(bad_publisher, 300);
    CHECK(bad_capture.valid());
    CHECK(bad_queue.offer(
            bad_capture,
            observation("bad-index"),
            300) ==
        AnalysisWriteResult::Written);
    bad_storage.slots[0].observation.publisher_index =
        static_cast<std::uint32_t>(
            kAnalysisPublisherCapacity);
    CHECK(bad_queue.read(&queued, 300) ==
        AnalysisReadResult::Invalid);

    AnalysisQueue::Storage maximum_storage{};
    AnalysisQueue maximum_queue(&maximum_storage);
    CHECK(maximum_queue.initialize_if_empty());
    CHECK(maximum_queue.publish_permit(24, true, 400));
    AnalysisPublisherToken maximum_publisher;
    CHECK(maximum_queue.claim_publisher(
        ordinary, true, &maximum_publisher));
    const auto maximum_capture =
        maximum_queue.capture(maximum_publisher, 400);
    CHECK(maximum_capture.valid());
    CHECK(maximum_queue.offer(
            maximum_capture,
            observation("maximum-index"),
            400) ==
        AnalysisWriteResult::Written);
    maximum_storage.slots[0].observation.publisher_index =
        (std::numeric_limits<std::uint32_t>::max)();
    CHECK(maximum_queue.read(&queued, 400) ==
        AnalysisReadResult::Invalid);
    return 0;
}

struct TestCase {
    const char* name;
    int (*run)();
};

}  // namespace

int main(int argc, char** argv) {
    constexpr std::array<TestCase, 9> tests{{
        {"exact-producer-qualification", test_exact_producer_qualification},
        {"permit-scope-focus-late", test_host_permit_scope_focus_and_late_generation},
        {"bounded-queue-drop", test_queue_is_bounded_nonblocking_and_drops_counted},
        {"heartbeat-invalid", test_heartbeat_and_invalid_content_fail_closed},
        {"identity-metadata", test_queue_rejects_wrong_identity_metadata},
        {"claim-cas-full", test_claim_cas_loss_scans_and_full_fails},
        {"claim-lost-cas-continues", test_claim_lost_cas_continues},
        {"publisher-recycle-stale", test_publisher_recycle_rejects_stale_owner},
        {"generation-terminal-bad-index",
            test_generation_exhaustion_and_bad_index_fail_closed},
    }};
    const std::string selected = argc == 2 ? argv[1] : std::string();
    std::size_t passed = 0;
    for (const auto& test : tests) {
        if (!selected.empty() && selected != test.name) continue;
        const int result = test.run();
        if (result != 0) return result;
        std::cout << "analysis_transport_tests[" << test.name << "]=passed\n";
        ++passed;
    }
    if (passed == 0) {
        std::cerr << "Unknown analysis transport case: " << selected << '\n';
        return 2;
    }
    std::cout << "analysis_transport_tests=" << passed << " passed\n";
    return 0;
}
