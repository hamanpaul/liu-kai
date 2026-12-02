#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

static bool allocation_fault_watching = false;
static std::size_t allocation_count = 0;
static std::size_t allocation_fail_at = 0;

void* operator new(std::size_t bytes) {
    if (allocation_fault_watching && ++allocation_count == allocation_fail_at) {
        throw std::bad_alloc();
    }
    if (void* memory = std::malloc(bytes ? bytes : 1)) return memory;
    throw std::bad_alloc();
}

void* operator new[](std::size_t bytes) {
    return ::operator new(bytes);
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}

void operator delete[](void* memory) noexcept {
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

void operator delete[](void* memory, std::size_t) noexcept {
    std::free(memory);
}

#include "../engine.hpp"

#define CHECK(value) do { \
    if (!(value)) { \
        std::cerr << #value << " line " << __LINE__ << '\n'; \
        return false; \
    } \
} while (0)

namespace {

using boshiamy::Candidate;
using boshiamy::Engine;
using boshiamy::Key;
using boshiamy::Mode;
using boshiamy::Outcome;
using boshiamy::QueryStage;
using boshiamy::Readings;
using boshiamy::analysis::CodeKind;
using boshiamy::analysis::CodeUnavailableReason;
using boshiamy::analysis::Language;
using boshiamy::analysis::ObservationKind;
using boshiamy::analysis::ObservationKey;
using boshiamy::analysis::ObservationReason;

bool same_candidates(
    const std::vector<Candidate>& left,
    const std::vector<Candidate>& right
) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].text != right[index].text ||
            left[index].reverse_code != right[index].reverse_code) {
            return false;
        }
    }
    return true;
}

bool same_layout_candidates(
    const std::shared_ptr<const std::vector<Candidate>>& left,
    const std::shared_ptr<const std::vector<Candidate>>& right
) {
    if (!left || !right) return left == right;
    return same_candidates(*left, *right);
}

bool same_input_behavior(const Outcome& left, const Outcome& right) {
    return left.commit == right.commit &&
        left.composition == right.composition &&
        same_candidates(left.candidates, right.candidates) &&
        same_layout_candidates(left.layout_candidates, right.layout_candidates) &&
        left.candidate_page_indices == right.candidate_page_indices &&
        left.candidate_selection == right.candidate_selection &&
        left.mode == right.mode &&
        left.page == right.page &&
        left.query == right.query &&
        left.query_preview == right.query_preview &&
        left.related_stage == right.related_stage &&
        left.hint == right.hint &&
        left.hint_kind == right.hint_kind;
}

ObservationKey expected_key(
    ObservationReason reason,
    CodeKind code_kind,
    Language language,
    std::string code_snapshot
) {
    return ObservationKey{
        ObservationKind::NO_MATCH,
        reason,
        code_kind,
        language,
        std::move(code_snapshot),
        std::nullopt,
    };
}

bool has_only_fact(const Outcome& outcome, const ObservationKey& expected) {
    return outcome.no_match &&
        *outcome.no_match == expected;
}

Engine wildcard_engine() {
    Engine engine;
    engine.add("ab", {"A"});
    return engine;
}

Engine homophone_engine() {
    Engine engine;
    engine.add("a", {"A"});
    std::istringstream source("A\treading\n");
    engine.set_readings(Readings::parse(source));
    return engine;
}

Engine phonetic_engine() {
    Engine engine;
    std::istringstream source(u8"X\t\u3107\u311a\n");
    engine.set_readings(Readings::parse(source));
    return engine;
}

void type_code(Engine& engine, const std::string& code, bool capture) {
    for (char key : code) {
        engine.key(key, false, false, capture);
    }
}

void enter_phonetic(Engine& engine) {
    engine.key('\'');
    engine.key(';');
}

bool test_capture_preserves_input_behavior() {
    Engine uncaptured;
    Engine captured;
    uncaptured.add("ab", {"AB"});
    captured.add("ab", {"AB"});
    for (char key : std::string("Ab")) {
        const auto left = uncaptured.key(key);
        const auto right = captured.key(key, false, false, true);
        CHECK(same_input_behavior(left, right));
        CHECK(!left.no_match && !right.no_match);
    }
    const auto committed = uncaptured.key(Key::Space);
    const auto captured_commit = captured.key(Key::Space, false, true);
    CHECK(same_input_behavior(committed, captured_commit));
    CHECK(committed.commit == "AB");
    CHECK(!committed.no_match && !captured_commit.no_match);

    Engine paged_left;
    Engine paged_right;
    for (std::size_t index = 0; index < 12; ++index) {
        paged_left.add("p", {std::to_string(index)});
        paged_right.add("p", {std::to_string(index)});
    }
    CHECK(same_input_behavior(paged_left.key('p'), paged_right.key('p', false, false, true)));
    const auto left_page = paged_left.key(Key::PageDown);
    const auto right_page = paged_right.key(Key::PageDown, false, true);
    CHECK(same_input_behavior(left_page, right_page));
    CHECK(left_page.page == 1 && left_page.candidates.size() == 2);
    CHECK(!left_page.no_match && !right_page.no_match);

    Engine fast_left;
    Engine fast_right;
    fast_left.add("a", {"A"});
    fast_left.add("ab", {"A"});
    fast_right.add("a", {"A"});
    fast_right.add("ab", {"A"});
    fast_left.set_mode(Mode::Fast);
    fast_right.set_mode(Mode::Fast);
    fast_left.set_speed_hint_only(true);
    fast_right.set_speed_hint_only(true);
    fast_left.key('a');
    fast_left.key('b');
    type_code(fast_right, "ab", true);
    const auto left_hint = fast_left.key(Key::Space);
    const auto right_hint = fast_right.key(Key::Space, false, true);
    CHECK(same_input_behavior(left_hint, right_hint));
    CHECK(left_hint.hint == "a" && left_hint.mode == Mode::Fast);
    CHECK(!left_hint.no_match && !right_hint.no_match);
    return true;
}

bool test_ordinary_no_match_exact_raw_code() {
    Engine uncaptured;
    Engine captured;
    type_code(uncaptured, "ABZ", false);
    type_code(captured, "ABZ", true);
    const auto uncaptured_outcome = uncaptured.key(Key::Space);
    const auto outcome = captured.key(Key::Space, false, true);
    CHECK(same_input_behavior(uncaptured_outcome, outcome));
    CHECK(!uncaptured_outcome.no_match);
    CHECK(has_only_fact(
        outcome,
        expected_key(
            ObservationReason::NO_MATCH_AT_CONFIRMATION,
            CodeKind::LIU,
            Language::TRADITIONAL,
            "ABZ"
        )
    ));
    CHECK(outcome.commit.empty() && outcome.composition.empty());
    CHECK(outcome.candidates.empty() && captured.snapshot().composition.empty());
    CHECK(!captured.snapshot().no_match);
    return true;
}

bool test_selector_suffix_no_match_is_liu() {
    Engine uncaptured = wildcard_engine();
    Engine captured = wildcard_engine();
    type_code(uncaptured, "aBv", false);
    type_code(captured, "aBv", true);
    const auto left = uncaptured.key(Key::Space);
    const auto right = captured.key(Key::Space, false, true);
    CHECK(same_input_behavior(left, right));
    CHECK(!left.no_match);
    CHECK(has_only_fact(
        right,
        expected_key(
            ObservationReason::NO_MATCH_AT_CONFIRMATION,
            CodeKind::LIU,
            Language::TRADITIONAL,
            "aBv"
        )
    ));
    CHECK(right.composition.empty());
    return true;
}

bool test_homophone_seed_no_match_exact_raw_code() {
    Engine engine = homophone_engine();
    engine.key('\'');
    engine.key('X', false, false, true);
    CHECK(engine.snapshot().query == QueryStage::HomophoneSeed);
    const auto outcome = engine.key(Key::Space, false, true);
    CHECK(has_only_fact(
        outcome,
        expected_key(
            ObservationReason::NO_MATCH_AT_CONFIRMATION,
            CodeKind::HOMOPHONE,
            Language::TRADITIONAL,
            "'X"
        )
    ));
    CHECK(outcome.query == QueryStage::None && outcome.composition.empty());
    return true;
}

bool test_complete_zhuyin_space_no_match() {
    Engine engine = phonetic_engine();
    enter_phonetic(engine);
    engine.key('a');
    engine.key('8');
    CHECK(!engine.key(Key::Space).no_match);

    Engine captured = phonetic_engine();
    enter_phonetic(captured);
    captured.key('a');
    captured.key('8');
    const auto outcome = captured.key(Key::Space, false, true);
    CHECK(has_only_fact(
        outcome,
        expected_key(
            ObservationReason::ZHUYIN_NO_MATCH,
            CodeKind::ZHUYIN,
            Language::TRADITIONAL,
            "a8"
        )
    ));
    CHECK(outcome.query == QueryStage::PhoneticInput);
    CHECK(outcome.candidates.empty());
    return true;
}

bool test_complete_zhuyin_tone_no_match() {
    Engine automatic = phonetic_engine();
    enter_phonetic(automatic);
    automatic.key('a');
    automatic.key('8');
    const auto second_tone = automatic.key('6', false, false, true);
    CHECK(has_only_fact(
        second_tone,
        expected_key(
            ObservationReason::ZHUYIN_NO_MATCH,
            CodeKind::ZHUYIN,
            Language::TRADITIONAL,
            "a86"
        )
    ));

    Engine neutral = phonetic_engine();
    enter_phonetic(neutral);
    neutral.key('a');
    neutral.key('8');
    CHECK(!neutral.key('7', false, false, true).no_match);
    const auto neutral_confirmation = neutral.key(Key::Space, false, true);
    CHECK(has_only_fact(
        neutral_confirmation,
        expected_key(
            ObservationReason::ZHUYIN_NO_MATCH,
            CodeKind::ZHUYIN,
            Language::TRADITIONAL,
            "a87"
        )
    ));
    return true;
}

bool test_typed_unavailable_code() {
    Engine at_limit;
    const std::string exact_limit(64, 'A');
    type_code(at_limit, exact_limit, true);
    const auto exact = at_limit.key(Key::Space, false, true);
    CHECK(has_only_fact(
        exact,
        expected_key(
            ObservationReason::NO_MATCH_AT_CONFIRMATION,
            CodeKind::LIU,
            Language::TRADITIONAL,
            exact_limit
        )
    ));

    Engine engine;
    const std::string too_long(65, 'A');
    type_code(engine, too_long, true);
    const auto outcome = engine.key(Key::Space, false, true);
    CHECK(outcome.no_match);
    const auto& key = *outcome.no_match;
    CHECK(key.kind == ObservationKind::NO_MATCH);
    CHECK(key.reason == ObservationReason::NO_MATCH_AT_CONFIRMATION);
    CHECK(key.code_kind == CodeKind::LIU);
    CHECK(key.language == Language::TRADITIONAL);
    CHECK(!key.code_snapshot);
    CHECK(key.unavailable_reason == CodeUnavailableReason::TOO_LONG);
    CHECK(outcome.composition.empty());
    return true;
}

bool test_analysis_language_mapping() {
    const std::vector<std::pair<Mode, Language>> cases{
        {Mode::Traditional, Language::TRADITIONAL},
        {Mode::Simplified, Language::SIMPLIFIED},
        {Mode::TradToSimplified, Language::TW_SIMPLIFIED},
        {Mode::Japanese, Language::JAPANESE},
        {Mode::Fast, Language::TRADITIONAL},
    };
    for (const auto& [mode, language] : cases) {
        Engine engine;
        engine.set_mode(mode);
        engine.key('Z');
        const auto outcome = engine.key(Key::Space, false, true);
        CHECK(has_only_fact(
            outcome,
            expected_key(
                ObservationReason::NO_MATCH_AT_CONFIRMATION,
                CodeKind::LIU,
                language,
                "Z"
            )
        ));
    }
    return true;
}

Engine prepared_allocation_failure_engine() {
    Engine engine;
    for (char key : std::string("abcdefghijklmnop")) {
        engine.key(key);
    }
    return engine;
}

bool test_analysis_failure_preserves_input_behavior() {
    Engine baseline_engine = prepared_allocation_failure_engine();
    allocation_count = 0;
    allocation_fail_at = (std::numeric_limits<std::size_t>::max)();
    allocation_fault_watching = true;
    const Outcome baseline = baseline_engine.key(Key::Space, false, false);
    allocation_fault_watching = false;
    const std::size_t baseline_allocations = allocation_count;
    CHECK(baseline_allocations == 0);

    Engine off_engine = prepared_allocation_failure_engine();
    Outcome off_outcome;
    bool off_threw = false;
    allocation_count = 0;
    allocation_fail_at = baseline_allocations + 1;
    allocation_fault_watching = true;
    try {
        off_outcome = off_engine.key(Key::Space, false, false);
    } catch (const std::bad_alloc&) {
        off_threw = true;
    }
    allocation_fault_watching = false;
    const std::size_t off_allocations = allocation_count;
    CHECK(!off_threw);
    CHECK(off_allocations == baseline_allocations);

    Engine captured_engine = prepared_allocation_failure_engine();
    Outcome captured_outcome;
    bool captured_threw = false;
    allocation_count = 0;
    allocation_fail_at = baseline_allocations + 1;
    allocation_fault_watching = true;
    try {
        captured_outcome = captured_engine.key(Key::Space, false, true);
    } catch (const std::bad_alloc&) {
        captured_threw = true;
    }
    allocation_fault_watching = false;
    const std::size_t captured_allocations = allocation_count;
    CHECK(!captured_threw);
    CHECK(captured_allocations >= baseline_allocations + 1);
    CHECK(same_input_behavior(baseline, off_outcome));
    CHECK(same_input_behavior(off_outcome, captured_outcome));
    CHECK(same_input_behavior(off_engine.snapshot(), captured_engine.snapshot()));
    CHECK(captured_outcome.composition.empty());
    CHECK(captured_engine.snapshot().composition.empty());
    CHECK(!captured_outcome.no_match);
    CHECK(!captured_engine.snapshot().no_match);

    const auto next = captured_engine.key('x', false, false, true);
    CHECK(!next.no_match);
    CHECK(!captured_outcome.no_match);
    CHECK(!captured_engine.snapshot().no_match);
    return true;
}

bool test_zero_fact_negative_cases() {
    Engine prefix;
    CHECK(!prefix.key('a', false, false, true).no_match);
    CHECK(!prefix.key(Key::Backspace, false, true).no_match);
    prefix.key('b');
    CHECK(!prefix.key(Key::Escape, false, true).no_match);

    Engine quote_only;
    quote_only.key('\'');
    CHECK(!quote_only.key(Key::Space, false, true).no_match);

    Engine invalid_index;
    invalid_index.add("c", {"C"});
    invalid_index.key('c');
    CHECK(!invalid_index.key('9', false, false, true).no_match);

    Engine normal_commit;
    normal_commit.add("a", {"A"});
    normal_commit.key('a');
    CHECK(!normal_commit.key(Key::Space, false, true).no_match);

    Engine paged;
    for (std::size_t index = 0; index < 11; ++index) {
        paged.add("p", {std::to_string(index)});
    }
    paged.key('p');
    CHECK(!paged.key(Key::PageDown, false, true).no_match);

    Engine incomplete = phonetic_engine();
    enter_phonetic(incomplete);
    CHECK(!incomplete.key(Key::Space, false, true).no_match);
    incomplete.key('a');
    CHECK(!incomplete.key(Key::Enter, false, true).no_match);

    Engine long_english;
    const std::string raw(70, 'A');
    type_code(long_english, raw, true);
    const auto committed = long_english.key(Key::Enter, false, true);
    CHECK(committed.commit == raw);
    CHECK(!committed.no_match);

    Engine shift_direct;
    CHECK(!shift_direct.key('S', true, false, true).no_match);
    CHECK(!shift_direct.key(Key::Enter, true, true).no_match);
    return true;
}

bool test_facts_are_operation_local() {
    Engine engine;
    type_code(engine, "missing", true);
    const auto first = engine.key(Key::Space, false, true);
    CHECK(first.no_match);
    CHECK(!engine.snapshot().no_match);
    CHECK(!engine.commit_query_preview().no_match);

    const auto next = engine.key('x', false, false, true);
    CHECK(!next.no_match);
    CHECK(first.no_match);

    engine.key(Key::Escape);
    Engine copied = engine;
    CHECK(!copied.snapshot().no_match);
    CHECK(!copied.key(Key::Space, false, true).no_match);

    Engine accepted;
    Engine trial = accepted;
    type_code(trial, "discard", true);
    const auto discarded = trial.key(Key::Space, false, true);
    CHECK(discarded.no_match);
    Engine copied_trial = trial;
    CHECK(!copied_trial.snapshot().no_match);
    CHECK(!copied_trial.key(Key::Space, false, true).no_match);
    CHECK(!accepted.snapshot().no_match);
    CHECK(!accepted.key(Key::Space, false, true).no_match);

    Engine selection;
    selection.add("a", {"A"});
    selection.key('a');
    Outcome selected;
    CHECK(selection.finalize_candidate_selection_global(0, selected));
    CHECK(!selected.no_match);
    CHECK(!selection.snapshot().no_match);
    return true;
}

}  // namespace

int main() {
    if (!test_capture_preserves_input_behavior() ||
        !test_ordinary_no_match_exact_raw_code() ||
        !test_selector_suffix_no_match_is_liu() ||
        !test_homophone_seed_no_match_exact_raw_code() ||
        !test_complete_zhuyin_space_no_match() ||
        !test_complete_zhuyin_tone_no_match() ||
        !test_typed_unavailable_code() ||
        !test_analysis_language_mapping() ||
        !test_analysis_failure_preserves_input_behavior() ||
        !test_zero_fact_negative_cases() ||
        !test_facts_are_operation_local()) {
        return 1;
    }
    std::cout << "engine_analysis_tests=passed\n";
    return 0;
}
