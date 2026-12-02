#include "../analysis_records.hpp"
#include "../analysis_codec.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace boshiamy::analysis;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return false; \
    } \
} while (0)

namespace {

constexpr const char* kHeader = "LIUKAI_ANALYSIS\t1\n";
constexpr const char* kDefaultControl = "CONTROL\t0\t0\t1\t0\t0\t0";
constexpr std::int64_t kTtlMs = 30LL * 24LL * 60LL * 60LL * 1000LL;
constexpr std::size_t kMaxBytes = 1024 * 1024;

template<typename Function>
bool rejects_invalid(Function&& function) {
    try {
        std::forward<Function>(function)();
    } catch (const std::invalid_argument&) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

template<typename Function>
bool rejects_capacity(Function&& function) {
    try {
        std::forward<Function>(function)();
    } catch (const std::logic_error&) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

std::string read_bytes(const char* path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    for (;;) {
        const std::size_t at = text.find(separator, start);
        if (at == std::string::npos) {
            fields.push_back(text.substr(start));
            return fields;
        }
        fields.push_back(text.substr(start, at - start));
        start = at + 1;
    }
}

std::string replace_field(const std::string& row, std::size_t index, const std::string& value) {
    auto fields = split(row, '\t');
    if (index >= fields.size()) return row;
    fields[index] = value;
    std::string result;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (i) result.push_back('\t');
        result += fields[i];
    }
    return result;
}

std::string document(
    const std::vector<std::string>& rows = {},
    const std::string& control = kDefaultControl
) {
    std::string result = std::string(kHeader) + control + "\n";
    for (const auto& row : rows) result += row + "\n";
    return result;
}

bool decode_rejected(const std::string& bytes) {
    return rejects_invalid([&] { (void)AnalysisCodec::decode(bytes); });
}

PairKey pair_key(std::string wrong, std::string correct = "right") {
    return PairKey{std::move(wrong), std::move(correct)};
}

ConfirmedPair pair(
    std::string wrong,
    std::string correct = "right",
    std::int64_t count = 1,
    std::int64_t first = 0,
    std::int64_t last = 1000
) {
    return ConfirmedPair{
        pair_key(std::move(wrong), std::move(correct)),
        PairCategory::UNKNOWN,
        count,
        first,
        last,
    };
}

ObservationKey observation_key(std::string code) {
    return ObservationKey{
        ObservationKind::REJECTED,
        ObservationReason::UNKNOWN,
        CodeKind::LIU,
        Language::TRADITIONAL,
        std::move(code),
        std::nullopt,
    };
}

EngineObservation observation(
    std::string code,
    std::int64_t count = 1,
    std::int64_t first = 0,
    std::int64_t last = 1000
) {
    return EngineObservation{observation_key(std::move(code)), count, first, last};
}

ConfirmedPair golden_pair() {
    return pair(u8"\u8aa4", u8"\u6b63");
}

EngineObservation golden_observation() {
    return observation("ab", 1, 10, 20);
}

std::string literal_pair_row(const ConfirmedPair& value) {
    return "PAIR\t" + value.key.wrong + "\t" + value.key.correct +
        "\tUNKNOWN\t" + std::to_string(value.count) + "\t" +
        std::to_string(value.first_seen_utc_ms) + "\t" +
        std::to_string(value.last_seen_utc_ms) + "\n";
}

std::string literal_bytes(const AnalysisSnapshot& snapshot) {
    std::string result = kHeader;
    result += "CONTROL\t";
    result += snapshot.control.enabled ? "1" : "0";
    result += "\t" + std::to_string(snapshot.control.consent_version);
    result += "\t" + std::to_string(snapshot.control.generation);
    result += "\t" + std::to_string(snapshot.control.dropped);
    result += "\t" + std::to_string(snapshot.control.pruned);
    result += "\t" + std::to_string(snapshot.control.clock_rollback) + "\n";
    for (const auto& value : snapshot.pairs) result += literal_pair_row(value);
    return result;
}

void append_scalar(std::string& text, char32_t scalar) {
    if (scalar <= 0x7f) {
        text.push_back(static_cast<char>(scalar));
    } else if (scalar <= 0x7ff) {
        text.push_back(static_cast<char>(0xc0 | (scalar >> 6)));
        text.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    } else if (scalar <= 0xffff) {
        text.push_back(static_cast<char>(0xe0 | (scalar >> 12)));
        text.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
        text.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    } else {
        text.push_back(static_cast<char>(0xf0 | (scalar >> 18)));
        text.push_back(static_cast<char>(0x80 | ((scalar >> 12) & 0x3f)));
        text.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
        text.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    }
}

std::string repeated_scalar(char32_t scalar, std::size_t count) {
    std::string result;
    for (std::size_t i = 0; i < count; ++i) append_scalar(result, scalar);
    return result;
}

std::string expand_ascii(
    const std::string& ascii,
    std::size_t protected_prefix,
    std::size_t& remaining
) {
    std::string result;
    for (std::size_t index = 0; index < ascii.size(); ++index) {
        if (index < protected_prefix || remaining == 0) {
            result.push_back(ascii[index]);
        } else if (remaining >= 3) {
            append_scalar(result, U'\U00020000');
            remaining -= 3;
        } else if (remaining == 2) {
            append_scalar(result, U'\u4e2d');
            remaining -= 2;
        } else {
            append_scalar(result, U'\u00a2');
            --remaining;
        }
    }
    return result;
}

AnalysisSnapshot byte_sized_snapshot(std::size_t target_bytes) {
    std::vector<ConfirmedPair> pairs;
    pairs.reserve(2048);
    for (int index = 0; index < 2048; ++index) {
        const std::string number = std::to_string(10000 + index).substr(1);
        const auto value = pair(
            number + std::string(60, 'a'),
            std::string(64, 'b'),
            (std::numeric_limits<std::int64_t>::max)(),
            0,
            1000
        );
        pairs.push_back(value);
    }
    AnalysisSnapshot result{std::move(pairs), {}, AnalysisControl{}};
    const std::size_t base_size = literal_bytes(result).size();
    if (base_size > target_bytes) throw std::logic_error("bad test fixture size");
    std::size_t remaining = target_bytes - base_size;
    for (auto& value : result.pairs) {
        value.key.wrong = expand_ascii(value.key.wrong, 4, remaining);
        if (remaining) value.key.correct = expand_ascii(value.key.correct, 0, remaining);
    }
    if (remaining != 0) throw std::logic_error("bad byte fixture expansion");
    return result;
}

AnalysisSnapshot synthetic_golden_snapshot() {
    return AnalysisSnapshot{
        {
            ConfirmedPair{
                PairKey{u8" e\u0301 ", u8" \u00e9 "},
                PairCategory::TYPO,
                2,
                10,
                20,
            },
            ConfirmedPair{
                PairKey{u8"\U00020000", u8"\U00020001"},
                PairCategory::MISSED_INPUT,
                (std::numeric_limits<std::int64_t>::max)(),
                0,
                (std::numeric_limits<std::int64_t>::max)(),
            },
        },
        {
            EngineObservation{
                ObservationKey{
                    ObservationKind::NO_MATCH,
                    ObservationReason::NO_MATCH_AT_CONFIRMATION,
                    CodeKind::HOMOPHONE,
                    Language::JAPANESE,
                    std::string("=ab"),
                    std::nullopt,
                },
                3, 30, 40,
            },
            EngineObservation{
                ObservationKey{
                    ObservationKind::NO_MATCH,
                    ObservationReason::ZHUYIN_NO_MATCH,
                    CodeKind::ZHUYIN,
                    Language::TRADITIONAL,
                    std::string(u8"\u3113\u3128"),
                    std::nullopt,
                },
                1, 50, 50,
            },
            EngineObservation{
                ObservationKey{
                    ObservationKind::REJECTED,
                    ObservationReason::INVALID_CODE_KEY,
                    CodeKind::LIU,
                    Language::SIMPLIFIED,
                    std::nullopt,
                    CodeUnavailableReason::INVALID_TEXT,
                },
                4, 60, 70,
            },
            EngineObservation{
                ObservationKey{
                    ObservationKind::REJECTED,
                    ObservationReason::UNKNOWN,
                    CodeKind::WILDCARD,
                    Language::TW_SIMPLIFIED,
                    std::string(" A* "),
                    std::nullopt,
                },
                5, 80, 90,
            },
        },
        AnalysisControl{true, 1, 7, 2, 3, 4},
    };
}

AnalysisSnapshot ordinal_golden_snapshot() {
    std::vector<ConfirmedPair> pairs;
    for (const auto& wrong : {
        std::string("A"),
        std::string("A"),
        std::string("a"),
        std::string(u8"\U00020000"),
        std::string(u8"\uE000"),
    }) {
        std::string correct = wrong == std::string("A") && pairs.empty() ? "a" : "z";
        pairs.push_back(pair(wrong, correct, 1, 10, 20));
    }
    std::reverse(pairs.begin(), pairs.end());
    return AnalysisSnapshot{std::move(pairs), {}, AnalysisControl{}};
}

template<typename T, typename Key>
bool contains_key(const std::vector<T>& rows, const Key& key) {
    return std::any_of(rows.begin(), rows.end(), [&](const T& row) {
        return row.key == key;
    });
}

bool same_records(const AnalysisSnapshot& expected, const AnalysisSnapshot& actual) {
    if (expected.control != actual.control ||
        expected.pairs.size() != actual.pairs.size() ||
        expected.observations.size() != actual.observations.size()) {
        return false;
    }
    for (const auto& value : expected.pairs) {
        const auto it = std::find_if(actual.pairs.begin(), actual.pairs.end(), [&](const auto& row) {
            return row.key == value.key;
        });
        if (it == actual.pairs.end() || *it != value) return false;
    }
    for (const auto& value : expected.observations) {
        const auto it = std::find_if(actual.observations.begin(), actual.observations.end(), [&](const auto& row) {
            return row.key == value.key;
        });
        if (it == actual.observations.end() || *it != value) return false;
    }
    return true;
}

bool same_literal_bytes(
    const std::string& expected,
    const std::string& actual,
    const char* label
) {
    if (expected == actual) return true;
    const std::size_t common = (std::min)(expected.size(), actual.size());
    std::size_t at = 0;
    while (at < common && expected[at] == actual[at]) ++at;
    std::cerr << label << " byte mismatch at " << at
              << " expected_size=" << expected.size()
              << " actual_size=" << actual.size() << '\n';
    if (at < expected.size()) {
        std::cerr << "expected_byte="
                  << static_cast<unsigned>(static_cast<unsigned char>(expected[at]))
                  << '\n';
    }
    if (at < actual.size()) {
        std::cerr << "actual_byte="
                  << static_cast<unsigned>(static_cast<unsigned char>(actual[at]))
                  << '\n';
    }
    return false;
}

bool test_literal_goldens(const char* synthetic_path, const char* ordinal_path) {
    const auto synthetic = read_bytes(synthetic_path);
    const auto ordinal = read_bytes(ordinal_path);
    CHECK(!synthetic.empty());
    CHECK(!ordinal.empty());
    CHECK(synthetic.back() == '\n');
    CHECK(ordinal.back() == '\n');

    const auto expected = synthetic_golden_snapshot();
    CHECK(same_literal_bytes(synthetic, AnalysisCodec::encode(expected), "synthetic golden"));
    CHECK(AnalysisCodec::decode(synthetic) == expected);

    const auto reversed = ordinal_golden_snapshot();
    CHECK(same_literal_bytes(ordinal, AnalysisCodec::encode(reversed), "ordinal golden"));
    const AnalysisSnapshot decoded_ordinal{
        std::vector<ConfirmedPair>(reversed.pairs.rbegin(), reversed.pairs.rend()),
        {},
        AnalysisControl{},
    };
    CHECK(AnalysisCodec::decode(ordinal) == decoded_ordinal);
    CHECK(AnalysisCodec::encode(AnalysisSnapshot{}) == document());
    return true;
}

bool test_pair_and_observation_aggregation() {
    AnalysisRecords records;
    CHECK(records.snapshot().control == AnalysisControl{});
    const PairKey key{u8"\u5e73\u9ebc", u8"\u4ec0\u9ebc"};
    records.confirm_pair(key, 2000);
    records.confirm_pair(key, 1000);

    auto current = records.snapshot();
    CHECK(current.pairs.size() == 1);
    CHECK(current.pairs.front().key == key);
    CHECK(current.pairs.front().count == 2);
    CHECK(current.pairs.front().first_seen_utc_ms == 2000);
    CHECK(current.pairs.front().last_seen_utc_ms == 2000);
    CHECK(current.pairs.front().category == PairCategory::UNKNOWN);
    CHECK(current.control.clock_rollback == 1);

    CHECK(records.edit_category(key, PairCategory::CANDIDATE_SELECTION));
    current = records.snapshot();
    CHECK(current.pairs.front().count == 2);
    CHECK(current.pairs.front().last_seen_utc_ms == 2000);
    CHECK(current.pairs.front().category == PairCategory::CANDIDATE_SELECTION);
    CHECK(!records.edit_category(pair_key("absent"), PairCategory::TYPO));

    const ObservationKey no_match{
        ObservationKind::NO_MATCH,
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        CodeKind::LIU,
        Language::TRADITIONAL,
        std::string("zzzz"),
        std::nullopt,
    };
    records.observe(no_match, 3000);
    records.observe(no_match, 2500);
    current = records.snapshot();
    CHECK(current.pairs.size() == 1);
    CHECK(current.observations.size() == 1);
    CHECK(current.observations.front().count == 2);
    CHECK(current.observations.front().last_seen_utc_ms == 3000);
    CHECK(current.control.clock_rollback == 2);

    AnalysisControl disabled{false, 1, 9, 8, 7, 6};
    AnalysisRecords disabled_records(AnalysisSnapshot{{}, {}, disabled});
    disabled_records.confirm_pair(key, 10);
    disabled_records.observe(no_match, 20);
    CHECK(disabled_records.snapshot().control == disabled);
    CHECK(disabled_records.snapshot().pairs.size() == 1);
    CHECK(disabled_records.snapshot().observations.size() == 1);
    return true;
}

bool test_exact_text_and_utf8_boundaries() {
    AnalysisRecords exact;
    const std::vector<std::string> texts{
        " a ",
        "a",
        "A",
        u8"\uFF21",
        u8"\u00e9",
        u8"e\u0301",
        u8"\u570B",
        u8"\u56FD",
        u8"\U00020000",
        u8"\U00020001",
        u8"\U0001F600",
        repeated_scalar(U'\U00020000', 64),
        std::string("line\\tbreak"),
    };
    for (std::size_t index = 0; index < texts.size(); ++index) {
        exact.confirm_pair(PairKey{texts[index], "target"}, 100 + static_cast<std::int64_t>(index));
    }
    CHECK(exact.snapshot().pairs.size() == texts.size());
    CHECK(contains_key(exact.snapshot().pairs, PairKey{u8"\u00e9", "target"}));
    CHECK(contains_key(exact.snapshot().pairs, PairKey{u8"e\u0301", "target"}));
    CHECK(contains_key(exact.snapshot().pairs, PairKey{u8"\U00020000", "target"}));
    CHECK(contains_key(exact.snapshot().pairs, PairKey{u8"\U0001F600", "target"}));

    const auto invalid = std::vector<std::string>{
        "",
        " ",
        u8"\u00a0",
        u8"\u3000",
        std::string("\xC0\xAF", 2),
        std::string("\x80", 1),
        std::string("\xED\xA0\x80", 3),
        std::string("\xF4\x90\x80\x80", 4),
        std::string("\xE2\x82", 2),
        "A\tB",
        "A\nB",
        "A\rB",
        std::string("A\0B", 3),
        u8"A\u007fB",
        u8"A\u0085B",
        u8"A\u009fB",
        repeated_scalar(U'x', 65),
        repeated_scalar(U'\U00020000', 65),
        repeated_scalar(U'e', 1) + repeated_scalar(U'\u0301', 64),
    };
    for (const auto& text : invalid) {
        AnalysisRecords records(AnalysisSnapshot{{golden_pair()}, {golden_observation()}, {}});
        const auto before = records.snapshot();
        CHECK(rejects_invalid([&] { records.confirm_pair(PairKey{text, "right"}, 300); }));
        CHECK(records.snapshot() == before);
        CHECK(rejects_invalid([&] { records.confirm_pair(PairKey{"wrong", text}, 300); }));
        CHECK(records.snapshot() == before);
    }
    for (const auto& same : {"same", " same ", u8"\U00020000"}) {
        CHECK(rejects_invalid([&] {
            AnalysisRecords().confirm_pair(PairKey{same, same}, 0);
        }));
    }

    CHECK(analysis_text_problem("").has_value());
    CHECK(analysis_text_problem("") == CodeUnavailableReason::EMPTY);
    CHECK(analysis_text_problem("   ") == CodeUnavailableReason::INVALID_TEXT);
    CHECK(analysis_text_problem(repeated_scalar(U'\U00020000', 64)) == std::nullopt);
    CHECK(analysis_text_problem(repeated_scalar(U'\U00020000', 65)) == CodeUnavailableReason::TOO_LONG);
    CHECK(analysis_text_problem(std::string("\xED\xA0\x80", 3)) == CodeUnavailableReason::INVALID_TEXT);

    const auto raw_code = observation_key(repeated_scalar(U'\U0001F600', 64));
    AnalysisRecords valid_raw;
    valid_raw.observe(raw_code, 0);
    CHECK(valid_raw.snapshot().observations.size() == 1);
    for (const auto& text : invalid) {
        auto key = observation_key("valid");
        key.code_snapshot = text;
        CHECK(rejects_invalid([&] { AnalysisRecords().observe(key, 0); }));
    }
    return true;
}

bool test_observation_typing_and_validation() {
    const auto base = observation_key("ab");
    CHECK(rejects_invalid([&] {
        auto bad = base;
        bad.code_snapshot.reset();
        bad.unavailable_reason.reset();
        AnalysisRecords().observe(bad, 0);
    }));
    CHECK(rejects_invalid([&] {
        auto bad = base;
        bad.unavailable_reason = CodeUnavailableReason::EMPTY;
        AnalysisRecords().observe(bad, 0);
    }));

    const std::vector<ObservationReason> no_match_reasons{
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        ObservationReason::ZHUYIN_NO_MATCH,
    };
    for (int value = 0; value <= static_cast<int>(ObservationReason::ZHUYIN_NO_MATCH); ++value) {
        const auto reason = static_cast<ObservationReason>(value);
        if (reason == ObservationReason::UNKNOWN) continue;
        const bool no_match = std::find(no_match_reasons.begin(), no_match_reasons.end(), reason) != no_match_reasons.end();
        auto bad = base;
        bad.reason = reason;
        bad.kind = no_match ? ObservationKind::REJECTED : ObservationKind::NO_MATCH;
        CHECK(rejects_invalid([&] { AnalysisRecords().observe(bad, 0); }));
    }

    std::vector<ObservationKey> keys{base};
    for (const auto language : {
        Language::SIMPLIFIED,
        Language::TW_SIMPLIFIED,
        Language::JAPANESE,
    }) {
        auto key = base;
        key.language = language;
        keys.push_back(key);
    }
    for (const auto kind : {CodeKind::WILDCARD, CodeKind::HOMOPHONE, CodeKind::ZHUYIN}) {
        auto key = base;
        key.code_kind = kind;
        keys.push_back(key);
    }
    for (const auto unavailable : {
        CodeUnavailableReason::EMPTY,
        CodeUnavailableReason::TOO_LONG,
        CodeUnavailableReason::INVALID_TEXT,
    }) {
        auto key = base;
        key.code_snapshot.reset();
        key.unavailable_reason = unavailable;
        keys.push_back(key);
    }
    keys.push_back(ObservationKey{
        ObservationKind::NO_MATCH,
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        CodeKind::LIU,
        Language::TRADITIONAL,
        std::string("ab"),
        std::nullopt,
    });
    keys.push_back(ObservationKey{
        ObservationKind::NO_MATCH,
        ObservationReason::ZHUYIN_NO_MATCH,
        CodeKind::ZHUYIN,
        Language::TRADITIONAL,
        std::string(u8"\u3113"),
        std::nullopt,
    });

    AnalysisRecords records;
    for (std::size_t index = 0; index < keys.size(); ++index) {
        records.observe(keys[index], static_cast<std::int64_t>(index));
    }
    CHECK(records.snapshot().observations.size() == keys.size());
    CHECK(records.snapshot().pairs.empty());
    records.observe(base, 100);
    CHECK(records.snapshot().observations.size() == keys.size());
    CHECK(std::find_if(
        records.snapshot().observations.begin(),
        records.snapshot().observations.end(),
        [&](const auto& row) { return row.key == base && row.count == 2; }
    ) != records.snapshot().observations.end());

    const auto encoded = AnalysisCodec::encode(records.snapshot());
    CHECK(same_records(records.snapshot(), AnalysisCodec::decode(encoded)));
    return true;
}

bool test_all_fixed_enums_round_trip() {
    const std::vector<PairCategory> categories{
        PairCategory::UNKNOWN,
        PairCategory::TYPO,
        PairCategory::CANDIDATE_SELECTION,
        PairCategory::MISSED_INPUT,
    };
    const std::vector<std::string> category_names{
        "UNKNOWN",
        "TYPO",
        "CANDIDATE_SELECTION",
        "MISSED_INPUT",
    };
    const std::vector<ObservationReason> reasons{
        ObservationReason::UNKNOWN,
        ObservationReason::SHIFT_UPPERCASE,
        ObservationReason::UNEXPECTED_CANDIDATE_KEY,
        ObservationReason::INVALID_CODE_KEY,
        ObservationReason::MAX_CODE_LENGTH,
        ObservationReason::INVALID_CANDIDATE_DIGIT,
        ObservationReason::INVALID_ZHUYIN_KEY,
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        ObservationReason::ZHUYIN_NO_MATCH,
    };
    const std::vector<std::string> reason_names{
        "UNKNOWN",
        "SHIFT_UPPERCASE",
        "UNEXPECTED_CANDIDATE_KEY",
        "INVALID_CODE_KEY",
        "MAX_CODE_LENGTH",
        "INVALID_CANDIDATE_DIGIT",
        "INVALID_ZHUYIN_KEY",
        "NO_MATCH_AT_CONFIRMATION",
        "ZHUYIN_NO_MATCH",
    };
    const std::vector<CodeKind> code_kinds{
        CodeKind::LIU,
        CodeKind::WILDCARD,
        CodeKind::HOMOPHONE,
        CodeKind::ZHUYIN,
    };
    const std::vector<Language> languages{
        Language::TRADITIONAL,
        Language::SIMPLIFIED,
        Language::TW_SIMPLIFIED,
        Language::JAPANESE,
    };

    AnalysisSnapshot expected;
    for (std::size_t index = 0; index < categories.size(); ++index) {
        auto row = pair("pair_" + category_names[index], "right", 1, 0, 1);
        row.category = categories[index];
        expected.pairs.push_back(row);
    }
    for (const auto reason : reasons) {
        std::vector<ObservationKind> kinds;
        if (reason == ObservationReason::UNKNOWN) {
            kinds = {ObservationKind::REJECTED, ObservationKind::NO_MATCH};
        } else if (reason == ObservationReason::NO_MATCH_AT_CONFIRMATION ||
                   reason == ObservationReason::ZHUYIN_NO_MATCH) {
            kinds = {ObservationKind::NO_MATCH};
        } else {
            kinds = {ObservationKind::REJECTED};
        }
        for (const auto kind : kinds) {
            for (const auto code_kind : code_kinds) {
                for (const auto language : languages) {
                    expected.observations.push_back(EngineObservation{
                        ObservationKey{
                            kind,
                            reason,
                            code_kind,
                            language,
                            std::string(u8" A\u00e9\U00020000 "),
                            std::nullopt,
                        },
                        1,
                        0,
                        1,
                    });
                }
            }
        }
    }
    for (const auto reason : {
        CodeUnavailableReason::EMPTY,
        CodeUnavailableReason::TOO_LONG,
        CodeUnavailableReason::INVALID_TEXT,
    }) {
        expected.observations.push_back(EngineObservation{
            ObservationKey{
                ObservationKind::REJECTED,
                ObservationReason::UNKNOWN,
                CodeKind::LIU,
                Language::TRADITIONAL,
                std::nullopt,
                reason,
            },
            1,
            0,
            1,
        });
    }
    expected.control = AnalysisControl{true, 1, 10, 0, 0, 0};

    const auto encoded = AnalysisCodec::encode(expected);
    CHECK(same_records(expected, AnalysisCodec::decode(encoded)));
    CHECK(AnalysisCodec::encode(AnalysisCodec::decode(encoded)) == encoded);
    for (const auto& name : category_names) CHECK(encoded.find("\t" + name + "\t") != std::string::npos);
    for (const auto& name : reason_names) CHECK(encoded.find(name) != std::string::npos);
    for (const auto& name : {"REJECTED", "NO_MATCH"}) {
        CHECK(encoded.find(std::string("\t") + name + "\t") != std::string::npos);
    }
    for (const auto& name : {"LIU", "WILDCARD", "HOMOPHONE", "ZHUYIN"}) {
        CHECK(encoded.find(std::string("\t") + name + "\t") != std::string::npos);
    }
    for (const auto& name : {"TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE"}) {
        CHECK(encoded.find(std::string("\t") + name + "\t") != std::string::npos);
    }
    for (const auto& name : {"EMPTY", "TOO_LONG", "INVALID_TEXT"}) {
        CHECK(encoded.find(std::string("\t") + name + "\t") != std::string::npos);
    }
    return true;
}

bool test_control_snapshot_and_clear_extremes() {
    const std::vector<AnalysisControl> invalid{
        AnalysisControl{true, 0, 1, 0, 0, 0},
        AnalysisControl{false, -1, 1, 0, 0, 0},
        AnalysisControl{false, 2, 1, 0, 0, 0},
        AnalysisControl{false, 0, 0, 0, 0, 0},
        AnalysisControl{false, 0, -1, 0, 0, 0},
        AnalysisControl{false, 0, 1, -1, 0, 0},
        AnalysisControl{false, 0, 1, 0, -1, 0},
        AnalysisControl{false, 0, 1, 0, 0, -1},
    };
    for (const auto& control : invalid) {
        CHECK(rejects_invalid([&] {
            (void)AnalysisRecords(AnalysisSnapshot{{}, {}, control});
        }));
        CHECK(rejects_invalid([&] {
            (void)AnalysisCodec::encode(AnalysisSnapshot{{}, {}, control});
        }));
    }

    const auto max = (std::numeric_limits<std::int64_t>::max)();
    AnalysisRecords penultimate(AnalysisSnapshot{
        {golden_pair()},
        {golden_observation()},
        AnalysisControl{true, 1, max - 1, max, max, max},
    });
    CHECK(penultimate.clear_and_disable() == ClearResult::CLEARED);
    const AnalysisSnapshot expected_penultimate{
        {},
        {},
        AnalysisControl{false, 0, max, 0, 0, 0},
    };
    CHECK(penultimate.snapshot() == expected_penultimate);

    AnalysisRecords at_limit(AnalysisSnapshot{
        {golden_pair()},
        {golden_observation()},
        AnalysisControl{true, 1, max, max, max, max},
    });
    CHECK(at_limit.clear_and_disable() == ClearResult::CLEARED_AT_GENERATION_LIMIT);
    const AnalysisSnapshot expected_at_limit{
        {},
        {},
        AnalysisControl{false, 0, max, 0, 0, 0},
    };
    CHECK(at_limit.snapshot() == expected_at_limit);
    CHECK(at_limit.clear_and_disable() == ClearResult::CLEARED_AT_GENERATION_LIMIT);
    CHECK(AnalysisCodec::decode(AnalysisCodec::encode(at_limit.snapshot())) == at_limit.snapshot());

    const std::vector<AnalysisControl> boundaries{
        AnalysisControl{false, 1, 2, 3, 4, 5},
        AnalysisControl{true, 1, max, max, max, max},
    };
    for (const auto& control : boundaries) {
        const AnalysisSnapshot snapshot{{}, {}, control};
        CHECK(AnalysisCodec::decode(AnalysisCodec::encode(snapshot)) == snapshot);
    }
    return true;
}

bool test_saturation_rollback_and_drop() {
    const auto max = (std::numeric_limits<std::int64_t>::max)();
    auto pair_value = golden_pair();
    pair_value.count = max - 1;
    pair_value.category = PairCategory::TYPO;
    pair_value.first_seen_utc_ms = 10;
    pair_value.last_seen_utc_ms = 200;
    auto observation_value = golden_observation();
    observation_value.count = max - 1;
    observation_value.first_seen_utc_ms = 20;
    observation_value.last_seen_utc_ms = 300;
    AnalysisRecords records(AnalysisSnapshot{
        {pair_value},
        {observation_value},
        AnalysisControl{true, 1, 7, max - 1, max - 1, max - 1},
    });
    records.confirm_pair(pair_value.key, 400);
    records.observe(observation_value.key, 500);
    auto current = records.snapshot();
    CHECK(current.pairs.front().count == max);
    CHECK(current.observations.front().count == max);
    CHECK(current.pairs.front().last_seen_utc_ms == 400);
    CHECK(current.observations.front().last_seen_utc_ms == 500);

    records.confirm_pair(pair_value.key, 399);
    records.observe(observation_value.key, 499);
    current = records.snapshot();
    CHECK(current.pairs.front().count == max);
    CHECK(current.observations.front().count == max);
    CHECK(current.pairs.front().last_seen_utc_ms == 400);
    CHECK(current.observations.front().last_seen_utc_ms == 500);
    CHECK(current.control.clock_rollback == max);
    records.note_dropped(2);
    records.note_dropped(max);
    CHECK(records.snapshot().control.dropped == max);
    CHECK(records.snapshot().control.pruned == max - 1);

    records.note_dropped(0);
    const auto before = records.snapshot();
    CHECK(rejects_invalid([&] { records.note_dropped(-1); }));
    CHECK(records.snapshot() == before);
    return true;
}

bool test_maintenance_ttl_capacity_and_rank() {
    auto edge = pair("edge", "right", 5, 0, 100);
    auto fresh = pair("fresh", "right", 2, 0, 101);
    auto old_observation = observation("old", 7, 0, 99);
    auto future_observation = observation("future", 1, 0, kTtlMs + 101);
    AnalysisRecords ttl(AnalysisSnapshot{
        {edge, fresh},
        {old_observation, future_observation},
        AnalysisControl{true, 1, 9, 11, 7, 13},
    });
    const auto bounded = ttl.bounded_snapshot(kTtlMs + 100);
    CHECK(bounded.pairs == std::vector<ConfirmedPair>{fresh});
    CHECK(bounded.observations == std::vector<EngineObservation>{future_observation});
    CHECK(bounded.control.pruned == 9);
    CHECK(ttl.bounded_snapshot(kTtlMs + 100) == bounded);

    const auto future = pair("future", "right", 1, 0, (std::numeric_limits<std::int64_t>::max)());
    AnalysisRecords rollback(AnalysisSnapshot{{future}, {}, {}});
    CHECK(rollback.bounded_snapshot(0).pairs == std::vector<ConfirmedPair>{future});
    CHECK(rollback.snapshot().control.pruned == 0);
    CHECK(rejects_invalid([&] { (void)rollback.bounded_snapshot(-1); }));

    std::vector<ConfirmedPair> pairs;
    std::vector<EngineObservation> observations;
    for (int index = 0; index < 1032; ++index) {
        std::string digits = std::to_string(10000 + index).substr(1);
        pairs.push_back(pair("w" + digits));
        observations.push_back(observation("c" + digits));
    }
    AnalysisRecords full(AnalysisSnapshot{pairs, observations, AnalysisControl{true, 1, 9, 4, 7, 5}});
    CHECK(full.snapshot().pairs.size() + full.snapshot().observations.size() == 2064);
    const auto before_full = full.snapshot();
    CHECK(rejects_capacity([&] { full.confirm_pair(PairKey{"new", "right"}, 5000); }));
    CHECK(full.snapshot() == before_full);
    CHECK(rejects_capacity([&] { full.observe(observation_key("new"), 5000); }));
    CHECK(full.snapshot() == before_full);
    full.confirm_pair(pairs.front().key, 2000);
    full.observe(observations.front().key, 2000);
    CHECK(full.snapshot().pairs.front().count == 2);
    CHECK(full.snapshot().observations.front().count == 2);
    CHECK(rejects_invalid([&] { (void)AnalysisCodec::encode(full.snapshot()); }));
    CHECK(full.delete_pair(pairs.front().key));
    full.confirm_pair(PairKey{"new", "right"}, 5000);
    CHECK(full.snapshot().pairs.size() + full.snapshot().observations.size() == 2064);

    std::vector<ConfirmedPair> ranked{
        pair("low", "right", 1, 0, 5000),
        pair(u8"\uE000", "r", 5, 0, 100),
        pair(u8"\U00020000", "r", 5, 0, 100),
        pair("B", "Q ", 5, 0, 100),
        pair("B", "Q", 5, 0, 100),
        pair("A ", "a", 5, 0, 100),
        pair("A", "z", 5, 0, 100),
        pair("newer", "right", 5, 0, 200),
        pair("priority", "right", (std::numeric_limits<std::int64_t>::max)(), 0, 0),
    };
    AnalysisRecords ranked_records(AnalysisSnapshot{ranked, {}, {}});
    const auto actual_rank = ranked_records.bounded_snapshot(6000);
    const std::vector<ConfirmedPair> expected_rank{
        ranked[8], ranked[7], ranked[6], ranked[5], ranked[4], ranked[3], ranked[2], ranked[1], ranked[0],
    };
    CHECK(actual_rank.pairs == expected_rank);
    CHECK(actual_rank.control.pruned == 0);

    const auto detached = AnalysisRecords(AnalysisSnapshot{{golden_pair()}, {golden_observation()}, {}})
        .bounded_snapshot(1000);
    CHECK(detached.pairs == std::vector<ConfirmedPair>{golden_pair()});
    CHECK(detached.observations == std::vector<EngineObservation>{golden_observation()});
    return true;
}

bool test_duplicate_and_working_validation() {
    const auto value = golden_pair();
    auto category_changed = value;
    category_changed.category = PairCategory::TYPO;
    category_changed.count = 2;
    CHECK(rejects_invalid([&] {
        (void)AnalysisRecords(AnalysisSnapshot{{value, category_changed}, {}, {}});
    }));
    const auto record = golden_observation();
    auto different_count = record;
    different_count.count = 4;
    CHECK(rejects_invalid([&] {
        (void)AnalysisRecords(AnalysisSnapshot{{}, {record, different_count}, {}});
    }));

    const std::vector<std::pair<std::int64_t, std::int64_t>> invalid_times{
        {-1, 0},
        {20, 10},
    };
    for (const auto& times : invalid_times) {
        auto invalid_pair = value;
        invalid_pair.first_seen_utc_ms = times.first;
        invalid_pair.last_seen_utc_ms = times.second;
        auto invalid_observation = record;
        invalid_observation.first_seen_utc_ms = times.first;
        invalid_observation.last_seen_utc_ms = times.second;
        CHECK(rejects_invalid([&] {
            (void)AnalysisRecords(AnalysisSnapshot{{invalid_pair}, {}, {}});
        }));
        CHECK(rejects_invalid([&] {
            (void)AnalysisRecords(AnalysisSnapshot{{}, {invalid_observation}, {}});
        }));
    }
    for (const auto count : {std::int64_t{0}, std::int64_t{-1}}) {
        auto invalid_pair = value;
        invalid_pair.count = count;
        auto invalid_observation = record;
        invalid_observation.count = count;
        CHECK(rejects_invalid([&] { (void)AnalysisRecords(AnalysisSnapshot{{invalid_pair}, {}, {}}); }));
        CHECK(rejects_invalid([&] { (void)AnalysisRecords(AnalysisSnapshot{{}, {invalid_observation}, {}}); }));
    }

    std::vector<ConfirmedPair> too_many_pairs(1032, value);
    for (std::size_t index = 0; index < too_many_pairs.size(); ++index) {
        too_many_pairs[index].key.wrong = "p" + std::to_string(index);
    }
    std::vector<EngineObservation> too_many_observations(1033, record);
    for (std::size_t index = 0; index < too_many_observations.size(); ++index) {
        too_many_observations[index].key.code_snapshot = "o" + std::to_string(index);
    }
    CHECK(rejects_invalid([&] {
        (void)AnalysisRecords(AnalysisSnapshot{
            std::move(too_many_pairs),
            std::move(too_many_observations),
            {},
        });
    }));
    return true;
}

bool test_strict_codec_rejections() {
    const auto pair_row = "PAIR\t" + std::string(u8"\u8aa4") + "\t" +
        std::string(u8"\u6b63") + "\tUNKNOWN\t1\t10\t20";
    const auto observation_row = std::string(
        "OBS\tREJECTED\tUNKNOWN\tLIU\tTRADITIONAL\tab\t\t1\t10\t20"
    );

    for (const auto& bad_header : {
        std::string("LIUKAI_ANALYSIS\t0\n"),
        std::string("LIUKAI_ANALYSIS\t2\n"),
        std::string("LIUKAI_ANALYSIS\t01\n"),
        std::string("liukai_analysis\t1\n"),
        std::string("LIUKAI_ANALYSIS 1\n"),
        std::string("LIUKAI_ANALYSIS\t1\textra\n"),
        std::string(u8"\uFEFFLIUKAI_ANALYSIS\t1\n"),
    }) {
        CHECK(decode_rejected(bad_header + kDefaultControl + "\n"));
    }
    CHECK(decode_rejected(""));
    CHECK(decode_rejected("LIUKAI_ANALYSIS\t1\n"));
    CHECK(decode_rejected(std::string(kDefaultControl) + "\n"));
    CHECK(decode_rejected(document() + kDefaultControl + "\n"));
    CHECK(decode_rejected(document() + "LIUKAI_ANALYSIS\t1\n"));

    const auto full = document({pair_row, observation_row});
    CHECK(decode_rejected(full.substr(0, full.size() - 1)));
    CHECK(decode_rejected([&] {
        std::string crlf = full;
        for (std::size_t at = 0; (at = crlf.find('\n', at)) != std::string::npos; at += 2) {
            crlf.insert(at, "\r");
        }
        return crlf;
    }()));
    CHECK(decode_rejected(document({""})));
    CHECK(decode_rejected(document({" " })));
    CHECK(decode_rejected(document({"# comment"})));
    CHECK(decode_rejected(document({"UNKNOWN\tdata"})));
    CHECK(decode_rejected(document({"pair\twrong\tright\tUNKNOWN\t1\t0\t0"})));

    for (const auto& row : {std::string(kDefaultControl), pair_row, observation_row}) {
        auto fields = split(row, '\t');
        CHECK(!fields.empty());
        const auto short_row = row.substr(0, row.size() - fields.back().size() - 1);
        const auto extra_row = row + "\textra";
        if (row == kDefaultControl) {
            CHECK(decode_rejected(std::string(kHeader) + short_row + "\n"));
            CHECK(decode_rejected(std::string(kHeader) + extra_row + "\n"));
        } else {
            CHECK(decode_rejected(document({short_row})));
            CHECK(decode_rejected(document({extra_row})));
        }
    }

    const std::vector<std::string> bad_boolean{"", "true", "false", "2", "01", "+1", " 1"};
    for (const auto& value : bad_boolean) {
        CHECK(decode_rejected(document({}, replace_field(kDefaultControl, 1, value))));
    }
    CHECK(decode_rejected(document({}, "CONTROL\t1\t0\t1\t0\t0\t0")));
    for (const auto& consent : {"2", "2147483648"}) {
        CHECK(decode_rejected(document({}, replace_field(kDefaultControl, 2, consent))));
    }

    const std::vector<std::string> bad_numbers{
        "", "00", "01", "+1", "-1", " 1", "1 ", "1.0", "1e1", u8"\u0661",
    };
    for (std::size_t index = 2; index <= 6; ++index) {
        for (const auto& value : bad_numbers) {
            CHECK(decode_rejected(document({}, replace_field(kDefaultControl, index, value))));
        }
    }
    for (const auto& row : {pair_row, observation_row}) {
        const std::size_t first = row.rfind("PAIR", 0) == 0 ? 4 : 7;
        for (std::size_t index = first; index <= first + 2; ++index) {
            for (const auto& value : bad_numbers) {
                CHECK(decode_rejected(document({replace_field(row, index, value)})));
            }
            CHECK(decode_rejected(document({
                replace_field(row, index, "9223372036854775808"),
            })));
        }
    }

    CHECK(decode_rejected(document({replace_field(pair_row, 3, "unknown")})));
    for (std::size_t index = 1; index <= 4; ++index) {
        CHECK(decode_rejected(document({replace_field(observation_row, index, "UNRECOGNIZED")})));
    }
    CHECK((decode_rejected(document({replace_field(
        replace_field(observation_row, 5, ""),
        6,
        "empty"
    )}))));
    CHECK(decode_rejected(document({replace_field(observation_row, 5, "")})));
    CHECK(decode_rejected(document({replace_field(observation_row, 6, "EMPTY")})));

    CHECK(decode_rejected(document({replace_field(pair_row, 4, "0")})));
    CHECK(decode_rejected(document({replace_field(pair_row, 5, "-1")})));
    CHECK(decode_rejected(document({
        replace_field(replace_field(pair_row, 5, "20"), 6, "10"),
    })));
    CHECK(decode_rejected(document({replace_field(observation_row, 7, "0")})));
    CHECK(decode_rejected(document({replace_field(observation_row, 8, "-1")})));
    CHECK(decode_rejected(document({
        replace_field(replace_field(observation_row, 8, "20"), 9, "10"),
    })));

    const std::string duplicate_pair = pair_row;
    CHECK((decode_rejected(document({duplicate_pair, replace_field(
        duplicate_pair,
        4,
        "4"
    )}))));
    CHECK((decode_rejected(document({observation_row, replace_field(
        observation_row,
        7,
        "4"
    )}))));
    CHECK(decode_rejected(document({pair_row, observation_row,
        "PAIR\tSYNTHETIC_SECRET\t\u6b63\tUNKNOWN\t0\t0\t0"})));

    const auto no_match = replace_field(observation_row, 2, "NO_MATCH_AT_CONFIRMATION");
    CHECK(decode_rejected(document({no_match})));
    const auto rejected_no_match = replace_field(no_match, 1, "NO_MATCH");
    CHECK(AnalysisCodec::decode(document({rejected_no_match})).observations.size() == 1);
    CHECK(decode_rejected(document({replace_field(rejected_no_match, 2, "INVALID_CODE_KEY")})));

    const std::vector<std::string> invalid_text{
        "", " ", u8"\u00a0", std::string("A\0B", 3), u8"A\u007fB", u8"A\u0085B",
        repeated_scalar(U'x', 65),
    };
    for (const auto& text : invalid_text) {
        CHECK(decode_rejected(document({replace_field(pair_row, 1, text)})));
        CHECK(decode_rejected(document({replace_field(pair_row, 2, text)})));
        if (!text.empty()) {
            CHECK(decode_rejected(document({replace_field(observation_row, 5, text)})));
        }
    }
    CHECK(decode_rejected(document({replace_field(pair_row, 2, u8"\u8aa4")})));

    const auto prefix = std::string(kHeader) + kDefaultControl + "\nPAIR\t";
    const auto suffix = std::string("\t") + u8"\u6b63" + "\tUNKNOWN\t1\t0\t0\n";
    for (const auto& bad : {
        std::string("\x80", 1),
        std::string("\xC0\xAF", 2),
        std::string("\xED\xA0\x80", 3),
        std::string("\xF4\x90\x80\x80", 4),
        std::string("\xE2\x82", 2),
    }) {
        CHECK(decode_rejected(prefix + bad + suffix));
    }

    const std::string secret = "SYNTHETIC_SECRET";
    for (const auto& bytes : {
        document({"PAIR\t" + secret + "\t" + u8"\u6b63" + "\tUNKNOWN\t0\t0\t0"}),
        document({"OBS\tREJECTED\tUNKNOWN\tLIU\t" + secret + "\tab\t\t1\t0\t0"}),
        document({}, replace_field(kDefaultControl, 3, secret)),
    }) {
        try {
            (void)AnalysisCodec::decode(bytes);
            CHECK(false);
        } catch (const std::invalid_argument& error) {
            CHECK(std::string(error.what()).find(secret) == std::string::npos);
        }
    }
    return true;
}

bool test_codec_limits_and_byte_pressure() {
    AnalysisSnapshot short_snapshot;
    for (int index = 0; index < 1024; ++index) {
        short_snapshot.pairs.push_back(pair("w" + std::to_string(index)));
        short_snapshot.observations.push_back(observation("c" + std::to_string(index)));
    }
    const auto short_bytes = AnalysisCodec::encode(short_snapshot);
    CHECK(same_records(short_snapshot, AnalysisCodec::decode(short_bytes)));

    short_snapshot.observations.push_back(observation("extra"));
    CHECK(short_snapshot.pairs.size() + short_snapshot.observations.size() == 2049);
    CHECK(rejects_invalid([&] { (void)AnalysisCodec::encode(short_snapshot); }));
    auto too_many_bytes = short_bytes;
    too_many_bytes += "PAIR\textra\tright\tUNKNOWN\t1\t0\t0\n";
    CHECK(decode_rejected(too_many_bytes));

    const auto exact = byte_sized_snapshot(kMaxBytes);
    CHECK(literal_bytes(exact).size() == kMaxBytes);
    CHECK(AnalysisCodec::encode(exact) == literal_bytes(exact));
    CHECK(AnalysisCodec::decode(literal_bytes(exact)) == exact);

    const auto over = byte_sized_snapshot(kMaxBytes + 1);
    CHECK(literal_bytes(over).size() == kMaxBytes + 1);
    CHECK(rejects_invalid([&] { (void)AnalysisCodec::encode(over); }));
    CHECK(decode_rejected(literal_bytes(over)));

    AnalysisRecords pressure(over);
    const auto bounded = pressure.bounded_snapshot(1000);
    CHECK(bounded.pairs.size() == 2047);
    CHECK(bounded.pairs == std::vector<ConfirmedPair>(over.pairs.begin() + 1, over.pairs.end()));
    CHECK(bounded.control.pruned == 1);
    CHECK(AnalysisCodec::encode(bounded).size() <= kMaxBytes);
    return true;
}

using TestCase = bool (*)(void);

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: analysis-records-tests <synthetic.tsv> <ordinal.tsv>\n";
        return 2;
    }

    const std::vector<std::pair<const char*, std::function<bool()>>> cases{
        {"literal goldens", [&] { return test_literal_goldens(argv[1], argv[2]); }},
        {"pair and observation aggregation", test_pair_and_observation_aggregation},
        {"exact text and UTF-8 boundaries", test_exact_text_and_utf8_boundaries},
        {"observation typing and validation", test_observation_typing_and_validation},
        {"all fixed enums round trip", test_all_fixed_enums_round_trip},
        {"control snapshot and clear extremes", test_control_snapshot_and_clear_extremes},
        {"saturation rollback and drop", test_saturation_rollback_and_drop},
        {"maintenance TTL capacity and rank", test_maintenance_ttl_capacity_and_rank},
        {"duplicate and working validation", test_duplicate_and_working_validation},
        {"strict codec rejections", test_strict_codec_rejections},
        {"codec limits and byte pressure", test_codec_limits_and_byte_pressure},
    };

    try {
        for (const auto& test : cases) {
            if (!test.second()) {
                std::cerr << "failed: " << test.first << '\n';
                return 1;
            }
        }
    } catch (const std::exception& error) {
        std::cerr << "unexpected exception: " << error.what() << '\n';
        return 1;
    }

    std::cout << "analysis_records_tests=" << cases.size() << " passed\n";
    return 0;
}
