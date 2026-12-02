#ifndef LIUKAI_WINDOWS_ANALYSIS_RECORDS_HPP
#define LIUKAI_WINDOWS_ANALYSIS_RECORDS_HPP

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace boshiamy {
namespace analysis {

inline constexpr std::size_t kAnalysisMaxKeys = 2048;
inline constexpr std::size_t kAnalysisMaxWorkingKeys = kAnalysisMaxKeys + 16;
inline constexpr std::size_t kAnalysisMaxBytes = 1024 * 1024;
inline constexpr std::int64_t kAnalysisTtlMs =
    30LL * 24LL * 60LL * 60LL * 1000LL;

enum class PairCategory {
    UNKNOWN,
    TYPO,
    CANDIDATE_SELECTION,
    MISSED_INPUT,
};

struct PairKey {
    std::string wrong;
    std::string correct;
};

struct ConfirmedPair {
    PairKey key;
    PairCategory category = PairCategory::UNKNOWN;
    std::int64_t count = 1;
    std::int64_t first_seen_utc_ms = 0;
    std::int64_t last_seen_utc_ms = 0;
};

enum class ObservationKind {
    REJECTED,
    NO_MATCH,
};

enum class ObservationReason {
    UNKNOWN,
    SHIFT_UPPERCASE,
    UNEXPECTED_CANDIDATE_KEY,
    INVALID_CODE_KEY,
    MAX_CODE_LENGTH,
    INVALID_CANDIDATE_DIGIT,
    INVALID_ZHUYIN_KEY,
    NO_MATCH_AT_CONFIRMATION,
    ZHUYIN_NO_MATCH,
};

enum class CodeKind {
    LIU,
    WILDCARD,
    HOMOPHONE,
    ZHUYIN,
};

enum class Language {
    TRADITIONAL,
    SIMPLIFIED,
    TW_SIMPLIFIED,
    JAPANESE,
};

enum class CodeUnavailableReason {
    EMPTY,
    TOO_LONG,
    INVALID_TEXT,
};

struct ObservationKey {
    ObservationKind kind = ObservationKind::REJECTED;
    ObservationReason reason = ObservationReason::UNKNOWN;
    CodeKind code_kind = CodeKind::LIU;
    Language language = Language::TRADITIONAL;
    std::optional<std::string> code_snapshot;
    std::optional<CodeUnavailableReason> unavailable_reason;
};

struct EngineObservation {
    ObservationKey key;
    std::int64_t count = 1;
    std::int64_t first_seen_utc_ms = 0;
    std::int64_t last_seen_utc_ms = 0;
};

struct AnalysisControl {
    bool enabled = false;
    int consent_version = 0;
    std::int64_t generation = 1;
    std::int64_t dropped = 0;
    std::int64_t pruned = 0;
    std::int64_t clock_rollback = 0;
};

struct AnalysisSnapshot {
    std::vector<ConfirmedPair> pairs;
    std::vector<EngineObservation> observations;
    AnalysisControl control;
};

enum class ClearResult {
    CLEARED,
    CLEARED_AT_GENERATION_LIMIT,
};

inline bool operator==(const PairKey& left, const PairKey& right) {
    return left.wrong == right.wrong && left.correct == right.correct;
}

inline bool operator!=(const PairKey& left, const PairKey& right) {
    return !(left == right);
}

inline bool operator==(const ConfirmedPair& left, const ConfirmedPair& right) {
    return left.key == right.key &&
        left.category == right.category &&
        left.count == right.count &&
        left.first_seen_utc_ms == right.first_seen_utc_ms &&
        left.last_seen_utc_ms == right.last_seen_utc_ms;
}

inline bool operator!=(const ConfirmedPair& left, const ConfirmedPair& right) {
    return !(left == right);
}

inline bool operator==(const ObservationKey& left, const ObservationKey& right) {
    return left.kind == right.kind &&
        left.reason == right.reason &&
        left.code_kind == right.code_kind &&
        left.language == right.language &&
        left.code_snapshot == right.code_snapshot &&
        left.unavailable_reason == right.unavailable_reason;
}

inline bool operator!=(const ObservationKey& left, const ObservationKey& right) {
    return !(left == right);
}

inline bool operator==(const EngineObservation& left, const EngineObservation& right) {
    return left.key == right.key &&
        left.count == right.count &&
        left.first_seen_utc_ms == right.first_seen_utc_ms &&
        left.last_seen_utc_ms == right.last_seen_utc_ms;
}

inline bool operator!=(const EngineObservation& left, const EngineObservation& right) {
    return !(left == right);
}

inline bool operator==(const AnalysisControl& left, const AnalysisControl& right) {
    return left.enabled == right.enabled &&
        left.consent_version == right.consent_version &&
        left.generation == right.generation &&
        left.dropped == right.dropped &&
        left.pruned == right.pruned &&
        left.clock_rollback == right.clock_rollback;
}

inline bool operator!=(const AnalysisControl& left, const AnalysisControl& right) {
    return !(left == right);
}

inline bool operator==(const AnalysisSnapshot& left, const AnalysisSnapshot& right) {
    return left.pairs == right.pairs &&
        left.observations == right.observations &&
        left.control == right.control;
}

inline bool operator!=(const AnalysisSnapshot& left, const AnalysisSnapshot& right) {
    return !(left == right);
}

namespace detail {

inline bool decode_utf8_scalar(
    std::string_view text,
    std::size_t& at,
    char32_t& scalar
) {
    if (at >= text.size()) return false;
    const unsigned char lead = static_cast<unsigned char>(text[at++]);
    if (lead <= 0x7f) {
        scalar = lead;
        return true;
    }

    std::size_t continuation = 0;
    if (lead >= 0xc2 && lead <= 0xdf) {
        scalar = lead & 0x1f;
        continuation = 1;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        scalar = lead & 0x0f;
        continuation = 2;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        scalar = lead & 0x07;
        continuation = 3;
    } else {
        return false;
    }
    if (continuation > text.size() - at) return false;

    for (std::size_t index = 0; index < continuation; ++index) {
        const unsigned char next = static_cast<unsigned char>(text[at++]);
        if ((next & 0xc0) != 0x80) return false;
        if (index == 0) {
            if ((lead == 0xe0 && next < 0xa0) ||
                (lead == 0xed && next > 0x9f) ||
                (lead == 0xf0 && next < 0x90) ||
                (lead == 0xf4 && next > 0x8f)) {
                return false;
            }
        }
        scalar = (scalar << 6) | (next & 0x3f);
    }
    return true;
}

inline bool valid_utf8(std::string_view text) {
    std::size_t at = 0;
    char32_t scalar = 0;
    while (at < text.size()) {
        if (!decode_utf8_scalar(text, at, scalar)) return false;
    }
    return true;
}

class Utf16Cursor {
public:
    explicit Utf16Cursor(std::string_view text) : text_(text) {}

    bool next(std::uint16_t& unit) {
        if (has_low_) {
            unit = low_;
            has_low_ = false;
            return true;
        }
        if (at_ >= text_.size()) return false;
        char32_t scalar = 0;
        if (!decode_utf8_scalar(text_, at_, scalar)) {
            throw std::invalid_argument("invalid analysis UTF-8");
        }
        if (scalar <= 0xffff) {
            unit = static_cast<std::uint16_t>(scalar);
            return true;
        }
        const std::uint32_t value = static_cast<std::uint32_t>(scalar) - 0x10000;
        unit = static_cast<std::uint16_t>(0xd800 + (value >> 10));
        low_ = static_cast<std::uint16_t>(0xdc00 + (value & 0x3ff));
        has_low_ = true;
        return true;
    }

private:
    std::string_view text_;
    std::size_t at_ = 0;
    std::uint16_t low_ = 0;
    bool has_low_ = false;
};

inline bool utf16_less(std::string_view left, std::string_view right) {
    Utf16Cursor left_cursor(left);
    Utf16Cursor right_cursor(right);
    for (;;) {
        std::uint16_t left_unit = 0;
        std::uint16_t right_unit = 0;
        const bool left_more = left_cursor.next(left_unit);
        const bool right_more = right_cursor.next(right_unit);
        if (!left_more || !right_more) return left_more != right_more && !left_more;
        if (left_unit != right_unit) return left_unit < right_unit;
    }
}

inline bool unicode_space(char32_t scalar) {
    if (scalar >= 0x09 && scalar <= 0x0d) return true;
    if (scalar >= 0x1c && scalar <= 0x1f) return true;
    switch (scalar) {
        case 0x20:
        case 0x1680:
        case 0x2000:
        case 0x2001:
        case 0x2002:
        case 0x2003:
        case 0x2004:
        case 0x2005:
        case 0x2006:
        case 0x2007:
        case 0x2008:
        case 0x2009:
        case 0x200a:
        case 0x2028:
        case 0x2029:
        case 0x202f:
        case 0x205f:
        case 0x3000:
        case 0x00a0:
            return true;
        default:
            return false;
    }
}

inline bool valid_pair_category(PairCategory value) {
    return value >= PairCategory::UNKNOWN &&
        value <= PairCategory::MISSED_INPUT;
}

inline bool valid_observation_kind(ObservationKind value) {
    return value >= ObservationKind::REJECTED &&
        value <= ObservationKind::NO_MATCH;
}

inline bool valid_observation_reason(ObservationReason value) {
    return value >= ObservationReason::UNKNOWN &&
        value <= ObservationReason::ZHUYIN_NO_MATCH;
}

inline bool valid_code_kind(CodeKind value) {
    return value >= CodeKind::LIU &&
        value <= CodeKind::ZHUYIN;
}

inline bool valid_language(Language value) {
    return value >= Language::TRADITIONAL &&
        value <= Language::JAPANESE;
}

inline bool valid_unavailable_reason(CodeUnavailableReason value) {
    return value >= CodeUnavailableReason::EMPTY &&
        value <= CodeUnavailableReason::INVALID_TEXT;
}

inline const char* pair_category_name(PairCategory value) {
    switch (value) {
        case PairCategory::UNKNOWN: return "UNKNOWN";
        case PairCategory::TYPO: return "TYPO";
        case PairCategory::CANDIDATE_SELECTION: return "CANDIDATE_SELECTION";
        case PairCategory::MISSED_INPUT: return "MISSED_INPUT";
    }
    throw std::invalid_argument("invalid analysis enum");
}

inline const char* observation_kind_name(ObservationKind value) {
    switch (value) {
        case ObservationKind::REJECTED: return "REJECTED";
        case ObservationKind::NO_MATCH: return "NO_MATCH";
    }
    throw std::invalid_argument("invalid analysis enum");
}

inline const char* observation_reason_name(ObservationReason value) {
    switch (value) {
        case ObservationReason::UNKNOWN: return "UNKNOWN";
        case ObservationReason::SHIFT_UPPERCASE: return "SHIFT_UPPERCASE";
        case ObservationReason::UNEXPECTED_CANDIDATE_KEY: return "UNEXPECTED_CANDIDATE_KEY";
        case ObservationReason::INVALID_CODE_KEY: return "INVALID_CODE_KEY";
        case ObservationReason::MAX_CODE_LENGTH: return "MAX_CODE_LENGTH";
        case ObservationReason::INVALID_CANDIDATE_DIGIT: return "INVALID_CANDIDATE_DIGIT";
        case ObservationReason::INVALID_ZHUYIN_KEY: return "INVALID_ZHUYIN_KEY";
        case ObservationReason::NO_MATCH_AT_CONFIRMATION: return "NO_MATCH_AT_CONFIRMATION";
        case ObservationReason::ZHUYIN_NO_MATCH: return "ZHUYIN_NO_MATCH";
    }
    throw std::invalid_argument("invalid analysis enum");
}

inline const char* code_kind_name(CodeKind value) {
    switch (value) {
        case CodeKind::LIU: return "LIU";
        case CodeKind::WILDCARD: return "WILDCARD";
        case CodeKind::HOMOPHONE: return "HOMOPHONE";
        case CodeKind::ZHUYIN: return "ZHUYIN";
    }
    throw std::invalid_argument("invalid analysis enum");
}

inline const char* language_name(Language value) {
    switch (value) {
        case Language::TRADITIONAL: return "TRADITIONAL";
        case Language::SIMPLIFIED: return "SIMPLIFIED";
        case Language::TW_SIMPLIFIED: return "TW_SIMPLIFIED";
        case Language::JAPANESE: return "JAPANESE";
    }
    throw std::invalid_argument("invalid analysis enum");
}

inline const char* unavailable_reason_name(CodeUnavailableReason value) {
    switch (value) {
        case CodeUnavailableReason::EMPTY: return "EMPTY";
        case CodeUnavailableReason::TOO_LONG: return "TOO_LONG";
        case CodeUnavailableReason::INVALID_TEXT: return "INVALID_TEXT";
    }
    throw std::invalid_argument("invalid analysis enum");
}

inline std::string analysis_header(const AnalysisControl& control) {
    std::string result = "LIUKAI_ANALYSIS\t1\nCONTROL\t";
    result += control.enabled ? "1" : "0";
    result += "\t" + std::to_string(control.consent_version);
    result += "\t" + std::to_string(control.generation);
    result += "\t" + std::to_string(control.dropped);
    result += "\t" + std::to_string(control.pruned);
    result += "\t" + std::to_string(control.clock_rollback);
    result.push_back('\n');
    return result;
}

inline std::string pair_row(const ConfirmedPair& value) {
    std::string result = "PAIR\t";
    result += value.key.wrong;
    result.push_back('\t');
    result += value.key.correct;
    result.push_back('\t');
    result += pair_category_name(value.category);
    result += "\t" + std::to_string(value.count);
    result += "\t" + std::to_string(value.first_seen_utc_ms);
    result += "\t" + std::to_string(value.last_seen_utc_ms);
    result.push_back('\n');
    return result;
}

inline std::string observation_row(const EngineObservation& value) {
    std::string result = "OBS\t";
    result += observation_kind_name(value.key.kind);
    result.push_back('\t');
    result += observation_reason_name(value.key.reason);
    result.push_back('\t');
    result += code_kind_name(value.key.code_kind);
    result.push_back('\t');
    result += language_name(value.key.language);
    result.push_back('\t');
    if (value.key.code_snapshot) result += *value.key.code_snapshot;
    result.push_back('\t');
    if (value.key.unavailable_reason) {
        result += unavailable_reason_name(*value.key.unavailable_reason);
    }
    result += "\t" + std::to_string(value.count);
    result += "\t" + std::to_string(value.first_seen_utc_ms);
    result += "\t" + std::to_string(value.last_seen_utc_ms);
    result.push_back('\n');
    return result;
}

}  // namespace detail

inline std::optional<CodeUnavailableReason> analysis_text_problem(
    const std::string& text
) {
    if (text.empty()) return CodeUnavailableReason::EMPTY;
    std::size_t at = 0;
    std::size_t code_points = 0;
    bool nonblank = false;
    while (at < text.size()) {
        char32_t scalar = 0;
        if (!detail::decode_utf8_scalar(text, at, scalar)) {
            return CodeUnavailableReason::INVALID_TEXT;
        }
        if (scalar <= 0x1f || (scalar >= 0x7f && scalar <= 0x9f)) {
            return CodeUnavailableReason::INVALID_TEXT;
        }
        ++code_points;
        if (code_points > 64) return CodeUnavailableReason::TOO_LONG;
        if (!detail::unicode_space(scalar)) nonblank = true;
    }
    return nonblank
        ? std::optional<CodeUnavailableReason>{}
        : std::optional<CodeUnavailableReason>{CodeUnavailableReason::INVALID_TEXT};
}

namespace detail {

inline void validate_control(const AnalysisControl& control) {
    if ((control.consent_version < 0 || control.consent_version > 1) ||
        (control.enabled && control.consent_version != 1)) {
        throw std::invalid_argument("invalid analysis consent metadata");
    }
    if (control.generation <= 0) {
        throw std::invalid_argument("analysis generation must be positive");
    }
    if (control.dropped < 0 || control.pruned < 0 || control.clock_rollback < 0) {
        throw std::invalid_argument("analysis counters must be nonnegative");
    }
}

inline void validate_text(const std::string& text) {
    if (analysis_text_problem(text)) {
        throw std::invalid_argument(
            "analysis text must be safe nonblank Unicode within 64 code points"
        );
    }
}

inline void validate_pair_key(const PairKey& key) {
    validate_text(key.wrong);
    validate_text(key.correct);
    if (key.wrong == key.correct) {
        throw std::invalid_argument("pair texts must differ");
    }
}

inline void validate_observation_key(const ObservationKey& key) {
    if (!valid_observation_kind(key.kind) ||
        !valid_observation_reason(key.reason) ||
        !valid_code_kind(key.code_kind) ||
        !valid_language(key.language)) {
        throw std::invalid_argument("invalid analysis enum");
    }
    if (key.unavailable_reason &&
        !valid_unavailable_reason(*key.unavailable_reason)) {
        throw std::invalid_argument("invalid analysis enum");
    }
    if (key.code_snapshot.has_value() == key.unavailable_reason.has_value()) {
        throw std::invalid_argument(
            "observation requires exactly one code or unavailable reason"
        );
    }
    if (key.code_snapshot) validate_text(*key.code_snapshot);

    bool compatible = false;
    switch (key.reason) {
        case ObservationReason::UNKNOWN:
            compatible = true;
            break;
        case ObservationReason::NO_MATCH_AT_CONFIRMATION:
        case ObservationReason::ZHUYIN_NO_MATCH:
            compatible = key.kind == ObservationKind::NO_MATCH;
            break;
        case ObservationReason::SHIFT_UPPERCASE:
        case ObservationReason::UNEXPECTED_CANDIDATE_KEY:
        case ObservationReason::INVALID_CODE_KEY:
        case ObservationReason::MAX_CODE_LENGTH:
        case ObservationReason::INVALID_CANDIDATE_DIGIT:
        case ObservationReason::INVALID_ZHUYIN_KEY:
            compatible = key.kind == ObservationKind::REJECTED;
            break;
    }
    if (!compatible) {
        throw std::invalid_argument(
            "observation kind and reason are incompatible"
        );
    }
}

inline void validate_record(
    std::int64_t count,
    std::int64_t first_seen_utc_ms,
    std::int64_t last_seen_utc_ms
) {
    if (count <= 0) {
        throw std::invalid_argument("record count must be positive");
    }
    if (first_seen_utc_ms < 0 ||
        last_seen_utc_ms < first_seen_utc_ms) {
        throw std::invalid_argument(
            "record times must be nonnegative and ordered"
        );
    }
}

inline std::int64_t add_saturated(std::int64_t value, std::int64_t delta) {
    if (delta < 0) {
        throw std::invalid_argument("saturating delta must be nonnegative");
    }
    const auto max = (std::numeric_limits<std::int64_t>::max)();
    return delta > max - value ? max : value + delta;
}

}  // namespace detail

class AnalysisRecords {
public:
    explicit AnalysisRecords(
        const AnalysisSnapshot& initial = AnalysisSnapshot{}
    ) : control_(initial.control) {
        if (initial.pairs.size() + initial.observations.size() >
            kAnalysisMaxWorkingKeys) {
            throw std::invalid_argument("analysis working key limit exceeded");
        }
        detail::validate_control(control_);

        pairs_.reserve(initial.pairs.size());
        for (const auto& value : initial.pairs) {
            detail::validate_pair_key(value.key);
            if (!detail::valid_pair_category(value.category)) {
                throw std::invalid_argument("invalid analysis enum");
            }
            detail::validate_record(
                value.count,
                value.first_seen_utc_ms,
                value.last_seen_utc_ms
            );
            if (std::any_of(pairs_.begin(), pairs_.end(), [&](const auto& prior) {
                return prior.key == value.key;
            })) {
                throw std::invalid_argument("duplicate pair key");
            }
            pairs_.push_back(value);
        }

        observations_.reserve(initial.observations.size());
        for (const auto& value : initial.observations) {
            detail::validate_observation_key(value.key);
            detail::validate_record(
                value.count,
                value.first_seen_utc_ms,
                value.last_seen_utc_ms
            );
            if (std::any_of(
                observations_.begin(),
                observations_.end(),
                [&](const auto& prior) { return prior.key == value.key; }
            )) {
                throw std::invalid_argument("duplicate observation key");
            }
            observations_.push_back(value);
        }
    }

    void confirm_pair(const PairKey& key, std::int64_t event_utc_ms) {
        detail::validate_pair_key(key);
        if (event_utc_ms < 0) {
            throw std::invalid_argument("event time must be nonnegative");
        }
        const auto found = std::find_if(pairs_.begin(), pairs_.end(), [&](const auto& row) {
            return row.key == key;
        });
        if (found == pairs_.end()) {
            require_new_key_capacity();
            pairs_.push_back(ConfirmedPair{key, PairCategory::UNKNOWN, 1, event_utc_ms, event_utc_ms});
            return;
        }
        if (event_utc_ms < found->last_seen_utc_ms) {
            control_.clock_rollback = increment(control_.clock_rollback);
        }
        found->count = increment(found->count);
        found->last_seen_utc_ms = (std::max)(found->last_seen_utc_ms, event_utc_ms);
    }

    bool edit_category(const PairKey& key, PairCategory category) {
        detail::validate_pair_key(key);
        if (!detail::valid_pair_category(category)) {
            throw std::invalid_argument("invalid analysis enum");
        }
        const auto found = std::find_if(pairs_.begin(), pairs_.end(), [&](const auto& row) {
            return row.key == key;
        });
        if (found == pairs_.end()) return false;
        found->category = category;
        return true;
    }

    void observe(const ObservationKey& key, std::int64_t event_utc_ms) {
        detail::validate_observation_key(key);
        if (event_utc_ms < 0) {
            throw std::invalid_argument("event time must be nonnegative");
        }
        const auto found = std::find_if(
            observations_.begin(),
            observations_.end(),
            [&](const auto& row) { return row.key == key; }
        );
        if (found == observations_.end()) {
            require_new_key_capacity();
            observations_.push_back(
                EngineObservation{key, 1, event_utc_ms, event_utc_ms}
            );
            return;
        }
        if (event_utc_ms < found->last_seen_utc_ms) {
            control_.clock_rollback = increment(control_.clock_rollback);
        }
        found->count = increment(found->count);
        found->last_seen_utc_ms = (std::max)(found->last_seen_utc_ms, event_utc_ms);
    }

    AnalysisSnapshot bounded_snapshot(std::int64_t now_utc_ms) {
        if (now_utc_ms < 0) {
            throw std::invalid_argument("maintenance time must be nonnegative");
        }

        struct SizedRow {
            bool is_pair;
            std::string text;
            std::int64_t count;
            std::int64_t last_seen_utc_ms;
            std::optional<PairKey> pair_key;
            std::optional<ObservationKey> observation_key;
        };
        std::vector<SizedRow> victims;
        victims.reserve(pairs_.size() + observations_.size());
        for (const auto& value : pairs_) {
            victims.push_back(SizedRow{
                true,
                detail::pair_row(value),
                value.count,
                value.last_seen_utc_ms,
                value.key,
                std::nullopt,
            });
        }
        for (const auto& value : observations_) {
            victims.push_back(SizedRow{
                false,
                detail::observation_row(value),
                value.count,
                value.last_seen_utc_ms,
                std::nullopt,
                value.key,
            });
        }

        std::uint64_t remaining_keys = victims.size();
        std::uint64_t body_bytes = 0;
        for (const auto& value : victims) body_bytes += value.text.size();
        std::uint64_t header_bytes = detail::analysis_header(control_).size();

        std::sort(victims.begin(), victims.end(), [](const SizedRow& left, const SizedRow& right) {
            if (left.last_seen_utc_ms != right.last_seen_utc_ms) {
                return left.last_seen_utc_ms < right.last_seen_utc_ms;
            }
            return detail::utf16_less(left.text, right.text);
        });

        for (const auto& victim : victims) {
            const std::int64_t age = now_utc_ms >= victim.last_seen_utc_ms
                ? now_utc_ms - victim.last_seen_utc_ms
                : 0;
            if (age < kAnalysisTtlMs &&
                remaining_keys <= kAnalysisMaxKeys &&
                body_bytes + header_bytes <= kAnalysisMaxBytes) {
                break;
            }
            if (victim.is_pair) {
                pairs_.erase(std::find_if(
                    pairs_.begin(),
                    pairs_.end(),
                    [&](const auto& row) { return row.key == *victim.pair_key; }
                ));
            } else {
                observations_.erase(std::find_if(
                    observations_.begin(),
                    observations_.end(),
                    [&](const auto& row) {
                        return row.key == *victim.observation_key;
                    }
                ));
            }
            --remaining_keys;
            body_bytes -= victim.text.size();
            control_.pruned = increment(control_.pruned);
            header_bytes = detail::analysis_header(control_).size();
        }

        struct RankedPair {
            ConfirmedPair row;
            std::string text;
        };
        struct RankedObservation {
            EngineObservation row;
            std::string text;
        };
        std::vector<RankedPair> ranked_pairs;
        std::vector<RankedObservation> ranked_observations;
        ranked_pairs.reserve(pairs_.size());
        ranked_observations.reserve(observations_.size());
        for (const auto& value : pairs_) {
            ranked_pairs.push_back(RankedPair{value, detail::pair_row(value)});
        }
        for (const auto& value : observations_) {
            ranked_observations.push_back(
                RankedObservation{value, detail::observation_row(value)}
            );
        }
        const auto rank_before = [](std::int64_t left_count,
                                    std::int64_t left_last,
                                    const std::string& left_text,
                                    std::int64_t right_count,
                                    std::int64_t right_last,
                                    const std::string& right_text) {
            if (left_count != right_count) return left_count > right_count;
            if (left_last != right_last) return left_last > right_last;
            return detail::utf16_less(left_text, right_text);
        };
        std::sort(
            ranked_pairs.begin(),
            ranked_pairs.end(),
            [&](const RankedPair& left, const RankedPair& right) {
                return rank_before(
                    left.row.count,
                    left.row.last_seen_utc_ms,
                    left.text,
                    right.row.count,
                    right.row.last_seen_utc_ms,
                    right.text
                );
            }
        );
        std::sort(
            ranked_observations.begin(),
            ranked_observations.end(),
            [&](const RankedObservation& left, const RankedObservation& right) {
                return rank_before(
                    left.row.count,
                    left.row.last_seen_utc_ms,
                    left.text,
                    right.row.count,
                    right.row.last_seen_utc_ms,
                    right.text
                );
            }
        );

        AnalysisSnapshot result;
        result.pairs.reserve(ranked_pairs.size());
        result.observations.reserve(ranked_observations.size());
        for (const auto& value : ranked_pairs) result.pairs.push_back(value.row);
        for (const auto& value : ranked_observations) {
            result.observations.push_back(value.row);
        }
        result.control = control_;
        return result;
    }

    void note_dropped(std::int64_t count = 1) {
        if (count < 0) {
            throw std::invalid_argument("dropped count must be nonnegative");
        }
        if (count == 0) return;
        control_.dropped = detail::add_saturated(control_.dropped, count);
    }

    bool delete_pair(const PairKey& key) {
        detail::validate_pair_key(key);
        const auto found = std::find_if(pairs_.begin(), pairs_.end(), [&](const auto& row) {
            return row.key == key;
        });
        if (found == pairs_.end()) return false;
        pairs_.erase(found);
        return true;
    }

    bool delete_observation(const ObservationKey& key) {
        detail::validate_observation_key(key);
        const auto found = std::find_if(
            observations_.begin(),
            observations_.end(),
            [&](const auto& row) { return row.key == key; }
        );
        if (found == observations_.end()) return false;
        observations_.erase(found);
        return true;
    }

    ClearResult clear_and_disable() {
        const bool at_generation_limit =
            control_.generation == (std::numeric_limits<std::int64_t>::max)();
        const std::int64_t generation = at_generation_limit
            ? control_.generation
            : control_.generation + 1;
        pairs_.clear();
        observations_.clear();
        control_ = AnalysisControl{false, 0, generation, 0, 0, 0};
        return at_generation_limit
            ? ClearResult::CLEARED_AT_GENERATION_LIMIT
            : ClearResult::CLEARED;
    }

    AnalysisSnapshot snapshot() const {
        return AnalysisSnapshot{pairs_, observations_, control_};
    }

private:
    static std::int64_t increment(std::int64_t value) {
        return detail::add_saturated(value, 1);
    }

    void require_new_key_capacity() const {
        if (pairs_.size() + observations_.size() >= kAnalysisMaxWorkingKeys) {
            throw std::logic_error("analysis working key limit exceeded");
        }
    }

    std::vector<ConfirmedPair> pairs_;
    std::vector<EngineObservation> observations_;
    AnalysisControl control_;
};

}  // namespace analysis
}  // namespace boshiamy

#endif
