#ifndef LIUKAI_WINDOWS_ANALYSIS_RECORDS_HPP
#define LIUKAI_WINDOWS_ANALYSIS_RECORDS_HPP

#include "utf8.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace boshiamy::analysis {

inline constexpr std::size_t kAnalysisMaxKeys = 2048;
inline constexpr std::size_t kAnalysisMaxWorkingKeys = kAnalysisMaxKeys + 16;
inline constexpr std::size_t kAnalysisMaxBytes = 1024 * 1024;
inline constexpr std::size_t kAnalysisMaxTextCodePoints = 64;
inline constexpr std::int64_t kAnalysisTtlMs = 30LL * 24 * 60 * 60 * 1000;

// 列舉值會直接進入共享記憶體與管線；順序必須與 detail::kNames 一致。
enum class PairCategory { UNKNOWN, TYPO, CANDIDATE_SELECTION, MISSED_INPUT };
enum class ObservationKind { REJECTED, NO_MATCH };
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
enum class CodeKind { LIU, WILDCARD, HOMOPHONE, ZHUYIN };
enum class Language { TRADITIONAL, SIMPLIFIED, TW_SIMPLIFIED, JAPANESE };
enum class CodeUnavailableReason { EMPTY, TOO_LONG, INVALID_TEXT };

// fields 的順序就是磁碟欄位的順序；比較、編碼與解碼都由它推導。
struct PairKey {
    std::string wrong;
    std::string correct;

    template <typename Self> static auto fields(Self& self) {
        return std::tie(self.wrong, self.correct);
    }
};

struct ConfirmedPair {
    PairKey key;
    PairCategory category = PairCategory::UNKNOWN;
    std::int64_t count = 1;
    std::int64_t first_seen_utc_ms = 0;
    std::int64_t last_seen_utc_ms = 0;

    template <typename Self> static auto fields(Self& self) {
        return std::tie(self.key, self.category, self.count, self.first_seen_utc_ms, self.last_seen_utc_ms);
    }
};

struct ObservationKey {
    ObservationKind kind = ObservationKind::REJECTED;
    ObservationReason reason = ObservationReason::UNKNOWN;
    CodeKind code_kind = CodeKind::LIU;
    Language language = Language::TRADITIONAL;
    std::optional<std::string> code_snapshot;
    std::optional<CodeUnavailableReason> unavailable_reason;

    template <typename Self> static auto fields(Self& self) {
        return std::tie(
            self.kind, self.reason, self.code_kind, self.language, self.code_snapshot, self.unavailable_reason);
    }
};

struct EngineObservation {
    ObservationKey key;
    std::int64_t count = 1;
    std::int64_t first_seen_utc_ms = 0;
    std::int64_t last_seen_utc_ms = 0;

    template <typename Self> static auto fields(Self& self) {
        return std::tie(self.key, self.count, self.first_seen_utc_ms, self.last_seen_utc_ms);
    }
};

struct AnalysisControl {
    bool enabled = false;
    int consent_version = 0;
    std::int64_t generation = 1;
    std::int64_t dropped = 0;
    std::int64_t pruned = 0;
    std::int64_t clock_rollback = 0;

    template <typename Self> static auto fields(Self& self) {
        return std::tie(
            self.enabled, self.consent_version, self.generation, self.dropped, self.pruned, self.clock_rollback);
    }
};

struct AnalysisSnapshot {
    std::vector<ConfirmedPair> pairs;
    std::vector<EngineObservation> observations;
    AnalysisControl control;

    template <typename Self> static auto fields(Self& self) {
        return std::tie(self.pairs, self.observations, self.control);
    }
};

enum class ClearResult { CLEARED, CLEARED_AT_GENERATION_LIMIT };

template <typename Record>
auto operator==(const Record& left, const Record& right) -> decltype(Record::fields(left) == Record::fields(right)) {
    return Record::fields(left) == Record::fields(right);
}
template <typename Record>
auto operator!=(const Record& left, const Record& right) -> decltype(Record::fields(left) != Record::fields(right)) {
    return !(left == right);
}

namespace detail {

inline void require(bool condition, const char* message) {
    if (!condition) throw std::invalid_argument(message);
}

/** 磁碟格式用的列舉名稱，依列舉值排列。 */
template <typename Enum> inline constexpr std::string_view kNames[1]{};
template <> inline constexpr std::string_view kNames<PairCategory>[] = {
    "UNKNOWN", "TYPO", "CANDIDATE_SELECTION", "MISSED_INPUT"};
template <> inline constexpr std::string_view kNames<ObservationKind>[] = {"REJECTED", "NO_MATCH"};
template <> inline constexpr std::string_view kNames<ObservationReason>[] = {
    "UNKNOWN", "SHIFT_UPPERCASE", "UNEXPECTED_CANDIDATE_KEY", "INVALID_CODE_KEY", "MAX_CODE_LENGTH",
    "INVALID_CANDIDATE_DIGIT", "INVALID_ZHUYIN_KEY", "NO_MATCH_AT_CONFIRMATION", "ZHUYIN_NO_MATCH"};
template <> inline constexpr std::string_view kNames<CodeKind>[] = {"LIU", "WILDCARD", "HOMOPHONE", "ZHUYIN"};
template <> inline constexpr std::string_view kNames<Language>[] = {
    "TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE"};
template <> inline constexpr std::string_view kNames<CodeUnavailableReason>[] = {"EMPTY", "TOO_LONG", "INVALID_TEXT"};

template <typename Enum> bool valid_enum(Enum value) {
    return static_cast<std::size_t>(value) < std::size(kNames<Enum>);
}

template <typename... Enums> void require_enums(Enums... values) {
    require((valid_enum(values) && ...), "invalid analysis enum");
}

template <typename Enum> std::string_view enum_name(Enum value) {
    require_enums(value);
    return kNames<Enum>[static_cast<std::size_t>(value)];
}

template <typename Enum> Enum parse_enum(std::string_view name) {
    const auto found = std::find(std::begin(kNames<Enum>), std::end(kNames<Enum>), name);
    require(found != std::end(kNames<Enum>), "invalid analysis enum");
    return static_cast<Enum>(found - std::begin(kNames<Enum>));
}

/** 兩邊都是合法 UTF-8 時的 UTF-16 順序，與 Android 端的字串比較一致。 */
inline bool utf16_less(std::string_view left, std::string_view right) {
    const auto [left_at, right_at] = std::mismatch(left.begin(), left.end(), right.begin(), right.end());
    if (left_at == left.end() || right_at == right.end()) return right_at != right.end();
    // UTF-8 位元組順序就是碼位順序；唯一不同的是 UTF-16 把代理對（F0 起）排在 U+E000–U+FFFF（EE、EF）之前。
    const auto rank = [](char value) {
        const auto byte = static_cast<unsigned char>(value);
        return (byte & 0xfe) == 0xee ? byte + 8 : byte;
    };
    return rank(*left_at) < rank(*right_at);
}

/** 依 fields 的順序附加每個欄位，欄位前面加 Tab。 */
template <typename Field> void append_field(std::string& row, const Field& field) {
    if constexpr (std::is_enum_v<Field>) {
        (row += '\t') += enum_name(field);
    } else if constexpr (std::is_arithmetic_v<Field>) {
        (row += '\t') += std::to_string(field);
    } else if constexpr (std::is_same_v<Field, std::string>) {
        (row += '\t') += field;
    } else if constexpr (std::is_constructible_v<Field, std::nullopt_t>) {
        if (field) append_field(row, *field);
        else row += '\t';
    } else {
        std::apply([&](const auto&... nested) { (append_field(row, nested), ...); }, Field::fields(field));
    }
}

template <typename Record> std::string tsv_row(std::string row, const Record& record) {
    append_field(row, record);
    return row += '\n';
}

inline std::string analysis_header(const AnalysisControl& control) {
    return tsv_row("LIUKAI_ANALYSIS\t1\nCONTROL", control);
}
inline std::string pair_row(const ConfirmedPair& value) { return tsv_row("PAIR", value); }
inline std::string observation_row(const EngineObservation& value) { return tsv_row("OBS", value); }

}  // namespace detail

/** 文字不能收錄時的原因；TSF 端每次無結果都會呼叫，不配置記憶體。 */
inline std::optional<CodeUnavailableReason> analysis_text_problem(std::string_view text) {
    // 控制字元會先被拒絕，因此只列出其餘的 Unicode 空白；字碼多半是 ASCII，先判斷就不必逐一比對。
    constexpr std::u32string_view spaces =
        U"\u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a"
        U"\u2028\u2029\u202f\u205f\u3000";
    if (text.empty()) return CodeUnavailableReason::EMPTY;
    std::size_t code_points = 0;
    bool blank = true;
    char32_t scalar = 0;
    for (std::size_t at = 0; at < text.size();) {
        if (!decode_utf8_scalar(text, at, scalar) || scalar <= 0x1f || (scalar >= 0x7f && scalar <= 0x9f))
            return CodeUnavailableReason::INVALID_TEXT;
        if (++code_points > kAnalysisMaxTextCodePoints) return CodeUnavailableReason::TOO_LONG;
        blank = blank && (scalar == ' ' || (scalar > '~' && spaces.find(scalar) != spaces.npos));
    }
    if (blank) return CodeUnavailableReason::INVALID_TEXT;
    return std::nullopt;
}

namespace detail {

inline void validate_control(const AnalysisControl& control) {
    require(control.consent_version == 1 || (control.consent_version == 0 && !control.enabled),
        "invalid analysis consent metadata");
    require(control.generation > 0, "analysis generation must be positive");
    require(control.dropped >= 0 && control.pruned >= 0 && control.clock_rollback >= 0,
        "analysis counters must be nonnegative");
}

inline void validate_text(const std::string& text) {
    require(!analysis_text_problem(text), "analysis text must be safe nonblank Unicode within 64 code points");
}

inline void validate_key(const PairKey& key) {
    validate_text(key.wrong);
    validate_text(key.correct);
    require(key.wrong != key.correct, "pair texts must differ");
}

inline void validate_key(const ObservationKey& key) {
    require_enums(key.kind, key.reason, key.code_kind, key.language,
        key.unavailable_reason.value_or(CodeUnavailableReason::EMPTY));
    require(key.code_snapshot.has_value() != key.unavailable_reason.has_value(),
        "observation requires exactly one code or unavailable reason");
    if (key.code_snapshot) validate_text(*key.code_snapshot);
    const bool no_match_reason = key.reason >= ObservationReason::NO_MATCH_AT_CONFIRMATION;
    require(key.reason == ObservationReason::UNKNOWN || no_match_reason == (key.kind == ObservationKind::NO_MATCH),
        "observation kind and reason are incompatible");
}

/** 只雜湊文字：其餘欄位相同的居多，差別由 key 的比較判斷。 */
struct KeyTextHash {
    std::size_t operator()(const PairKey& key) const {
        const std::hash<std::string> hash;
        return hash(key.wrong) * 31 + hash(key.correct);
    }
    std::size_t operator()(const ObservationKey& key) const {
        return std::hash<std::optional<std::string>>()(key.code_snapshot);
    }
};

template <typename Row> void validate_rows(const std::vector<Row>& rows) {
    using Key = decltype(Row::key);
    std::unordered_set<std::reference_wrapper<const Key>, KeyTextHash, std::equal_to<Key>> keys(rows.size());
    for (const Row& row : rows) {
        validate_key(row.key);
        require(row.count > 0, "record count must be positive");
        require(row.first_seen_utc_ms >= 0 && row.last_seen_utc_ms >= row.first_seen_utc_ms,
            "record times must be nonnegative and ordered");
        require(keys.insert(row.key).second, "duplicate analysis key");
    }
}

template <typename Row, typename Key> auto find_key(std::vector<Row>& rows, const Key& key) {
    validate_key(key);
    return std::find_if(rows.begin(), rows.end(), [&](const Row& row) { return row.key == key; });
}

inline void add_saturated(std::int64_t& value, std::int64_t delta) {
    value += std::min(delta, std::numeric_limits<std::int64_t>::max() - value);
}

}  // namespace detail

/** 一份通過驗證的快照，以及對它的計數、編輯與清理。 */
class AnalysisRecords {
public:
    explicit AnalysisRecords(
        const AnalysisSnapshot& initial = AnalysisSnapshot{}, std::size_t maximum_keys = kAnalysisMaxWorkingKeys)
        : data_(initial) {
        detail::require(key_count() <= maximum_keys, "analysis key limit exceeded");
        detail::validate_control(data_.control);
        for (const auto& pair : data_.pairs) detail::require_enums(pair.category);
        detail::validate_rows(data_.pairs);
        detail::validate_rows(data_.observations);
    }

    void confirm_pair(const PairKey& key, std::int64_t event_utc_ms) { record(data_.pairs, key, event_utc_ms); }
    void observe(const ObservationKey& key, std::int64_t event_utc_ms) {
        record(data_.observations, key, event_utc_ms);
    }
    bool delete_pair(const PairKey& key) { return erase(data_.pairs, key); }
    bool delete_observation(const ObservationKey& key) { return erase(data_.observations, key); }

    bool edit_category(const PairKey& key, PairCategory category) {
        detail::require_enums(category);
        const auto found = detail::find_key(data_.pairs, key);
        if (found == data_.pairs.end()) return false;
        found->category = category;
        return true;
    }

    void note_dropped(std::int64_t count = 1) {
        detail::require(count >= 0, "dropped count must be nonnegative");
        detail::add_saturated(data_.control.dropped, count);
    }

    /** 依最後出現時間淘汰過期或超出上限的紀錄，其餘依次數、時間與文字排名。 */
    AnalysisSnapshot bounded_snapshot(std::int64_t now_utc_ms) {
        detail::require(now_utc_ms >= 0, "maintenance time must be nonnegative");
        struct Entry {
            std::int64_t count;
            std::int64_t last_seen;
            std::string text;
            const ConfirmedPair* pair;
            const EngineObservation* observation;
        };
        std::vector<Entry> entries;
        entries.reserve(key_count());
        for (const auto& row : data_.pairs)
            entries.push_back({row.count, row.last_seen_utc_ms, detail::pair_row(row), &row, nullptr});
        for (const auto& row : data_.observations)
            entries.push_back({row.count, row.last_seen_utc_ms, detail::observation_row(row), nullptr, &row});
        std::sort(entries.begin(), entries.end(), [](const Entry& left, const Entry& right) {
            if (left.last_seen != right.last_seen) return left.last_seen < right.last_seen;
            return detail::utf16_less(left.text, right.text);
        });

        AnalysisSnapshot result;
        result.control = data_.control;
        std::size_t bytes = 0;
        for (const auto& entry : entries) bytes += entry.text.size();
        auto kept = entries.begin();
        for (; kept != entries.end(); ++kept) {
            if (now_utc_ms - kept->last_seen < kAnalysisTtlMs &&
                static_cast<std::size_t>(entries.end() - kept) <= kAnalysisMaxKeys &&
                bytes + detail::analysis_header(result.control).size() <= kAnalysisMaxBytes)
                break;
            bytes -= kept->text.size();
            detail::add_saturated(result.control.pruned, 1);
        }

        // 前一次排序已讓同時間的紀錄依文字排列，穩定排序會保留這個次序。
        std::stable_sort(kept, entries.end(), [](const Entry& left, const Entry& right) {
            return std::tie(left.count, left.last_seen) > std::tie(right.count, right.last_seen);
        });
        for (; kept != entries.end(); ++kept) {
            if (kept->pair) result.pairs.push_back(*kept->pair);
            else result.observations.push_back(*kept->observation);
        }
        data_ = result;
        return result;
    }

    ClearResult clear_and_disable() {
        const bool at_limit = data_.control.generation == std::numeric_limits<std::int64_t>::max();
        AnalysisControl control;
        control.generation = data_.control.generation + !at_limit;
        data_ = AnalysisSnapshot{{}, {}, control};
        return at_limit ? ClearResult::CLEARED_AT_GENERATION_LIMIT : ClearResult::CLEARED;
    }

    AnalysisSnapshot snapshot() const { return data_; }

private:
    std::size_t key_count() const { return data_.pairs.size() + data_.observations.size(); }

    template <typename Row, typename Key> static bool erase(std::vector<Row>& rows, const Key& key) {
        const auto found = detail::find_key(rows, key);
        if (found == rows.end()) return false;
        rows.erase(found);
        return true;
    }

    template <typename Row, typename Key>
    void record(std::vector<Row>& rows, const Key& key, std::int64_t event_utc_ms) {
        detail::require(event_utc_ms >= 0, "event time must be nonnegative");
        const auto found = detail::find_key(rows, key);
        if (found == rows.end()) {
            if (key_count() >= kAnalysisMaxWorkingKeys) throw std::logic_error("analysis working key limit exceeded");
            Row row;
            row.key = key;
            row.first_seen_utc_ms = row.last_seen_utc_ms = event_utc_ms;
            rows.push_back(std::move(row));
            return;
        }
        if (event_utc_ms < found->last_seen_utc_ms) detail::add_saturated(data_.control.clock_rollback, 1);
        detail::add_saturated(found->count, 1);
        found->last_seen_utc_ms = std::max(found->last_seen_utc_ms, event_utc_ms);
    }

    AnalysisSnapshot data_;
};

}  // namespace boshiamy::analysis

#endif
