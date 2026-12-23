#ifndef BOSHIAMY_WINDOWS_DOCTOR_EVENT_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_EVENT_HPP

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// 發行版以 -Os 編譯，逐欄走訪在 -Os 下不會展開，解碼要多花約八成的時間。
#pragma GCC push_options
#pragma GCC optimize("O2")
namespace boshiamy::doctor {

inline constexpr std::uint32_t kDoctorSchemaVersion = 1;

struct DoctorBuildMetadata {
    std::string version;
    std::string source_commit;
};

enum class DoctorEventCode : std::uint32_t {
    Created = 1,
    ActivateBegin = 2,
    ActivateEnd = 3,
    KeySinkAdvice = 4,
    Focus = 5,
    TestDown = 6,
    KeyDown = 7,
    EditRequest = 8,
    EditApplied = 9,
    Deactivate = 10,
    ExtendedInterfaceQuery = 11,
    ShiftTestUp = 12,
    ShiftUp = 13,
    EngineAction = 14,
    CandidateUpdate = 15,
    CandidatePublish = 16,
    SettingsReload = 17,
    DictionaryLoad = 18,
    Touch = 64,
    Health = 65,
};

enum class DoctorCallbackSource : std::uint32_t {
    None = 0,
    Dispatch = 1,
    SlotForward = 2,
    KeyAction = 3,
};

enum class DoctorInputScope : std::uint32_t {
    Unknown = 0,
    Ordinary = 1,
    Sensitive = 2,
};

enum class DoctorEventMode : std::uint32_t {
    None = 0,
    Liu = 1,
    English = 2,
};

enum class DoctorEventPhase : std::uint32_t {
    None = 0,
    Touch = 1,
    Composition = 2,
    Candidate = 3,
    Commit = 4,
    Health = 5,
    Lifecycle = 6,
};

enum class DoctorResultCode : std::uint32_t {
    None = 0,
    Ok = 1,
    Rejected = 2,
    Unavailable = 3,
    Failed = 4,
};

struct DoctorEventRecord {
    std::int64_t producer_id = 0;
    std::int64_t session_id = 0;
    std::int64_t epoch = 0;
    std::int64_t operation_id = 0;
    std::int64_t sequence = 0;
    std::int64_t monotonic_ns = 0;
    std::int64_t wall_utc_ms = 0;
    std::int32_t timezone_offset_minutes = 0;
    DoctorEventCode event_code = DoctorEventCode::Created;
    DoctorCallbackSource callback_source = DoctorCallbackSource::None;
    DoctorInputScope scope = DoctorInputScope::Unknown;
    DoctorEventMode mode = DoctorEventMode::None;
    DoctorEventPhase phase = DoctorEventPhase::Lifecycle;
    bool focus = false;
    bool handled = false;
    DoctorResultCode result_code = DoctorResultCode::None;
    std::int64_t duration_us = 0;
    std::optional<std::int64_t> gesture_token = std::nullopt;
    std::optional<std::int32_t> pointer_count = std::nullopt;
    std::optional<bool> pressed = std::nullopt;
    std::optional<std::int64_t> drop_count = std::nullopt;
    std::optional<std::int64_t> gap_from_sequence = std::nullopt;
    std::optional<std::int32_t> platform_result_code = std::nullopt;
};

enum class DoctorEventFailure : std::uint32_t {
    None = 0,
    UnknownField = 1,
    InvalidType = 2,
    InvalidJson = 3,
    UnsupportedSchema = 4,
    InvalidBuildMetadata = 5,
    InvalidEnum = 6,
    TornLine = 7,
    RestrictedInputEvent = 8,
    RestrictedCorrelation = 9,
    RestrictedCountField = 10,
    RestrictedSequenceGap = 11,
    InvalidIdentifier = 12,
};

struct DoctorEventEncodeResult {
    std::string line;
    DoctorEventFailure failure = DoctorEventFailure::None;
};

struct DoctorEventEnvelope {
    DoctorBuildMetadata build;
    DoctorEventRecord event;
};

struct DoctorEventDecodeResult {
    std::vector<DoctorEventEnvelope> events;
    DoctorEventFailure failure = DoctorEventFailure::None;
    std::size_t failure_line = 0;
};

namespace doctor_event_detail {

inline bool valid_build(const DoctorBuildMetadata& build) {
    // 前四個字元不能當版本的開頭。
    constexpr std::string_view version_characters =
        ".+_-0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    const auto& version = build.version;
    const auto& commit = build.source_commit;
    return !version.empty() && version.size() <= 128 &&
        version.find_first_not_of(version_characters) == std::string::npos &&
        version_characters.find(version.front()) >= 4 &&
        commit.size() >= 7 && commit.size() <= 40 &&
        commit.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

/** 版本資訊以外的欄位。 */
inline DoctorEventFailure validate(const DoctorEventRecord& record) {
    if (record.producer_id <= 0 || record.session_id <= 0 ||
        std::min({record.epoch, record.operation_id, record.sequence, record.monotonic_ns, record.wall_utc_ms,
                  record.duration_us, record.gesture_token.value_or(0), record.drop_count.value_or(0),
                  record.gap_from_sequence.value_or(0)}) < 0 ||
        record.pointer_count.value_or(0) < 0 ||
        record.timezone_offset_minutes < -12 * 60 || record.timezone_offset_minutes > 14 * 60)
        return DoctorEventFailure::InvalidIdentifier;

    const auto code = record.event_code;
    const bool health = code == DoctorEventCode::Health;
    if (!(code >= DoctorEventCode::Created && code <= DoctorEventCode::DictionaryLoad) &&
        code != DoctorEventCode::Touch && !health)
        return DoctorEventFailure::InvalidEnum;
    if (record.callback_source > DoctorCallbackSource::KeyAction || record.scope > DoctorInputScope::Sensitive ||
        record.mode > DoctorEventMode::English || record.phase > DoctorEventPhase::Lifecycle ||
        record.result_code > DoctorResultCode::Failed)
        return DoctorEventFailure::InvalidEnum;

    const bool dictionary = code == DoctorEventCode::DictionaryLoad;
    if (record.scope == DoctorInputScope::Ordinary && !dictionary) {
        const int touch_fields = record.gesture_token.has_value() + record.pointer_count.has_value() +
            record.pressed.has_value();
        return touch_fields == (code == DoctorEventCode::Touch ? 3 : 0)
            ? DoctorEventFailure::None : DoctorEventFailure::InvalidType;
    }
    // 不是一般輸入欄位時，只收生命週期、健康狀態與字表載入，且不得帶可關聯按鍵的內容。
    const bool lifecycle = code == DoctorEventCode::Created || code == DoctorEventCode::ActivateBegin ||
        code == DoctorEventCode::ActivateEnd || code == DoctorEventCode::Focus || code == DoctorEventCode::Deactivate;
    if (dictionary ? record.scope != DoctorInputScope::Unknown : !lifecycle && !health)
        return DoctorEventFailure::RestrictedInputEvent;
    if (record.operation_id != 0) return DoctorEventFailure::RestrictedCorrelation;
    if (record.callback_source != DoctorCallbackSource::None ||
        record.phase != (lifecycle ? DoctorEventPhase::Lifecycle : DoctorEventPhase::Health) ||
        (dictionary && (record.mode != DoctorEventMode::None || record.focus || record.handled)))
        return DoctorEventFailure::RestrictedInputEvent;
    if (record.gesture_token || record.pointer_count || record.pressed || record.drop_count ||
        record.gap_from_sequence)
        return DoctorEventFailure::RestrictedCountField;
    if (!dictionary) return DoctorEventFailure::None;
    // 字表載入只有兩種結果：成功且沒有平台代碼，或失敗且代碼固定為 E_FAIL。
    constexpr auto e_fail = static_cast<std::int32_t>(0x80004005u);
    const bool consistent = record.platform_result_code
        ? record.result_code == DoctorResultCode::Failed && *record.platform_result_code == e_fail
        : record.result_code == DoctorResultCode::Ok;
    return consistent ? DoctorEventFailure::None : DoctorEventFailure::RestrictedInputEvent;
}

inline DoctorEventFailure validate(const DoctorBuildMetadata& build, const DoctorEventRecord& record) {
    return valid_build(build) ? validate(record) : DoctorEventFailure::InvalidBuildMetadata;
}

template <class T> inline constexpr bool kOptional = false;
template <class T> inline constexpr bool kOptional<std::optional<T>> = true;

/** 事件的磁碟格式：欄位名稱與順序只在這裡定義，編碼與解碼共用。 */
template <class Build, class Event>
auto event_fields(Build& build, Event& event) {
    return [&](const auto& visit) {
        auto schema = kDoctorSchemaVersion;
        visit("schemaVersion", schema);
        visit("version", build.version);
        visit("sourceCommit", build.source_commit);
        visit("producerId", event.producer_id);
        visit("sessionId", event.session_id);
        visit("epoch", event.epoch);
        visit("operationId", event.operation_id);
        visit("sequence", event.sequence);
        visit("monotonicNs", event.monotonic_ns);
        visit("wallUtcMs", event.wall_utc_ms);
        visit("timezoneOffsetMinutes", event.timezone_offset_minutes);
        visit("eventCode", event.event_code);
        visit("callbackSource", event.callback_source);
        visit("scope", event.scope);
        visit("mode", event.mode);
        visit("phase", event.phase);
        visit("focus", event.focus);
        visit("handled", event.handled);
        visit("resultCode", event.result_code);
        visit("durationUs", event.duration_us);
        visit("gestureToken", event.gesture_token);
        visit("pointerCount", event.pointer_count);
        visit("pressed", event.pressed);
        visit("dropCount", event.drop_count);
        visit("gapFromSequence", event.gap_from_sequence);
        visit("platformResultCode", event.platform_result_code);
    };
}

/** 依序寫出單層 JSON 物件的欄位；沒有值的選填欄位略過，結尾的 } 由呼叫端補上。 */
struct ObjectWriter {
    std::string& text;

    void key(std::string_view name) const {
        text += text.empty() ? "{\"" : ",\"";
        text += name;
        text += "\":";
    }

    template <class T>
    void operator()(std::string_view name, const T& value) const {
        if constexpr (kOptional<T>) {
            if (value) (*this)(name, *value);
        } else {
            key(name);
            if constexpr (std::is_same_v<T, std::string>) ((text += '"') += value) += '"';
            else if constexpr (std::is_same_v<T, bool>) text += value ? "true" : "false";
            else if constexpr (std::is_enum_v<T>) integer(static_cast<std::uint32_t>(value));
            else integer(value);
        }
    }

    template <class T>
    void integer(T value) const {
        char digits[std::numeric_limits<T>::digits10 + 2];
        text.append(digits, std::to_chars(digits, std::end(digits), value).ptr);
    }
};

template <class Fields>
std::string write_object(const Fields& fields) {
    std::string text;
    text.reserve(640);
    fields(ObjectWriter{text});
    text += '}';
    return text;
}

enum class JsonType : std::uint8_t { String, Integer, Boolean, Other };

struct JsonValue {
    JsonType type = JsonType::Other;
    std::string_view text;
};

/** 只處理單層物件：字串不得有跳脫或控制字元，值只有字串、數字與布林。 */
struct JsonCursor {
    std::string_view text;

    void skip(std::string_view characters) {
        text.remove_prefix(std::min(text.find_first_not_of(characters), text.size()));
    }

    bool accept(std::string_view characters) {
        if (text.empty() || characters.find(text.front()) == std::string_view::npos) return false;
        text.remove_prefix(1);
        return true;
    }

    bool punctuation(std::string_view characters) {
        skip(" \t\r");
        return accept(characters);
    }

    bool digits() {
        const auto before = text.size();
        skip("0123456789");
        return text.size() != before;
    }

    bool string(std::string_view* value) {
        if (!punctuation("\"")) return false;
        *value = text.substr(0, text.find('"'));
        text.remove_prefix(value->size());
        return accept("\"") && std::none_of(value->begin(), value->end(), [](unsigned char character) {
            return character < 0x20 || character == '\\';
        });
    }

    bool value(JsonValue* value) {
        if (text.substr(0, 1) == "\"") {
            value->type = JsonType::String;
            return string(&value->text);
        }
        for (const std::string_view word : {"true", "false"}) {
            if (text.substr(0, word.size()) != word) continue;
            *value = {JsonType::Boolean, word};
            text.remove_prefix(word.size());
            return true;
        }
        const auto start = text;
        accept("-");
        // 多位數不得以 0 開頭。
        const bool zero = accept("0");
        if (zero == digits() || (accept(".") && !digits())) return false;
        if (accept("eE")) {
            accept("+-");
            if (!digits()) return false;
        }
        value->text = start.substr(0, start.size() - text.size());
        const bool integer = value->text.find_first_of(".eE") == std::string_view::npos;
        value->type = integer ? JsonType::Integer : JsonType::Other;
        return true;
    }
};

using JsonFields = std::vector<std::pair<std::string_view, JsonValue>>;

template <class Failure>
Failure parse_object(std::string_view text, JsonFields* fields) {
    JsonCursor cursor{text};
    std::set<std::string_view> names;
    if (!cursor.punctuation("{")) return Failure::InvalidJson;
    do {
        std::string_view name;
        JsonValue value;
        if (!cursor.string(&name) || !names.insert(name).second || !cursor.punctuation(":"))
            return Failure::InvalidJson;
        if (cursor.punctuation("{[")) return Failure::InvalidType;
        if (!cursor.value(&value)) return Failure::InvalidJson;
        fields->emplace_back(name, value);
    } while (cursor.punctuation(","));
    const bool closed = cursor.punctuation("}");
    cursor.skip(" \t\r");
    return closed && cursor.text.empty() ? Failure::None : Failure::InvalidJson;
}

inline bool parse_integer(std::string_view text, std::int64_t* number) {
    return std::from_chars(text.data(), text.data() + text.size(), *number).ec == std::errc();
}

struct FieldReader {
    template <class T>
    DoctorEventFailure operator()(std::string_view name, const JsonValue& value, T& member) const {
        if constexpr (kOptional<T>) return (*this)(name, value, member.emplace());
        constexpr bool string = std::is_same_v<T, std::string>;
        constexpr bool boolean = std::is_same_v<T, bool>;
        if (value.type != (string ? JsonType::String : boolean ? JsonType::Boolean : JsonType::Integer))
            return DoctorEventFailure::InvalidType;
        if constexpr (string) {
            member = value.text;
        } else if constexpr (boolean) {
            member = value.text == "true";
        } else if constexpr (!kOptional<T>) {
            std::int64_t number = 0;
            if (!parse_integer(value.text, &number)) return DoctorEventFailure::InvalidType;
            member = static_cast<T>(number);
            if (static_cast<std::int64_t>(member) != number || (std::is_unsigned_v<T> && number < 0))
                return std::is_enum_v<T> ? DoctorEventFailure::InvalidEnum : DoctorEventFailure::InvalidType;
            if (name == "schemaVersion" && number != kDoctorSchemaVersion)
                return DoctorEventFailure::UnsupportedSchema;
        }
        return DoctorEventFailure::None;
    }
};

/**
 * 解析 text，把每個值交給 read 存進 fields 列出的成員。
 * 失敗的優先順序：語法、未知欄位、缺少必填欄位，最後才是輸入中第一個不合法的值。
 */
template <class Failure = DoctorEventFailure, class Fields, class Read = FieldReader>
Failure read_object(std::string_view text, const Fields& fields, const Read& read = {}) {
    JsonFields parsed;
    auto failure = parse_object<Failure>(text, &parsed);
    if (failure != Failure::None) return failure;
    int missing = 0;
    fields([&](std::string_view, auto& member) { missing += !kOptional<std::decay_t<decltype(member)>>; });
    for (const auto& field : parsed) {
        bool known = false;
        fields([&](std::string_view name, auto& member) {
            if (name != field.first) return;
            known = true;
            missing -= !kOptional<std::decay_t<decltype(member)>>;
            if (failure == Failure::None) failure = read(name, field.second, member);
        });
        if (!known) return Failure::UnknownField;
    }
    return missing ? Failure::InvalidJson : failure;
}

/** 走訪 write_object 寫出的原樣；欄位順序、空白或數字寫法稍有不同就失敗。 */
struct CanonicalCursor {
    const char* at;
    const char* end;
    char separator = '{';
    bool ok = true;
    bool text_changed = false;

    bool accept(char character) {
        if (at == end || *at != character) return false;
        ++at;
        return true;
    }

    template <std::size_t N>
    bool key(const char (&name)[N]) {
        constexpr std::size_t length = N - 1;
        if (static_cast<std::size_t>(end - at) < length + 4 || at[0] != separator || at[1] != '"' ||
            std::memcmp(at + 2, name, length) != 0 || at[length + 2] != '"' || at[length + 3] != ':')
            return false;
        at += length + 4;
        separator = ',';
        return true;
    }

    /** 不接受 -0 與多餘的開頭 0；19 位數以內不會超出無號 64 位元。 */
    bool integer(std::int64_t* value) {
        const bool negative = accept('-');
        const char* const first = at;
        std::uint64_t number = 0;
        for (; at != end && static_cast<unsigned char>(*at - '0') < 10; ++at) number = number * 10 + (*at - '0');
        const auto digits = at - first;
        constexpr std::uint64_t maximum = std::numeric_limits<std::int64_t>::max();
        if (digits == 0 || digits > 19 || number > maximum || (*first == '0' && (digits > 1 || negative)))
            return false;
        *value = negative ? -static_cast<std::int64_t>(number) : static_cast<std::int64_t>(number);
        return true;
    }

    /** 內容和 value 相同時不重新配置。允許哪些字元由呼叫端驗證。 */
    bool text(std::string* value) {
        if (!accept('"')) return false;
        const auto* close = static_cast<const char*>(std::memchr(at, '"', end - at));
        if (!close) return false;
        const std::string_view found(at, close - at);
        if (*value != found) {
            *value = found;
            text_changed = true;
        }
        at = close + 1;
        return true;
    }
};

struct CanonicalReader {
    CanonicalCursor& cursor;

    template <std::size_t N, class T>
    void operator()(const char (&name)[N], T& member) const {
        if (!cursor.ok) return;
        if constexpr (kOptional<T>) {
            // 沒有值的選填欄位不會寫出來。
            if (cursor.key(name)) cursor.ok = value(name, member.emplace());
            else member.reset();
        } else {
            cursor.ok = cursor.key(name) && value(name, member);
        }
    }

    template <class T>
    bool value(std::string_view name, T& member) const {
        if constexpr (std::is_same_v<T, std::string>) {
            return cursor.text(&member);
        } else if constexpr (std::is_same_v<T, bool>) {
            const std::string_view rest(cursor.at, cursor.end - cursor.at);
            member = rest.substr(0, 4) == "true";
            const std::size_t length = member ? 4 : 5;
            if (!member && rest.substr(0, length) != "false") return false;
            cursor.at += length;
            return true;
        } else {
            std::int64_t number = 0;
            // schemaVersion 進來時已是支援的版本。
            if (!cursor.integer(&number) || (name == "schemaVersion" && number != static_cast<std::int64_t>(member)))
                return false;
            member = static_cast<T>(number);
            return static_cast<std::int64_t>(member) == number;
        }
    }
};

/** 快速讀回 write_object 的輸出。回傳 false 不代表內容有錯，要再由 read_object 判斷。 */
template <class Fields>
bool read_canonical(std::string_view text, const Fields& fields, bool* text_changed = nullptr) {
    CanonicalCursor cursor{text.data(), text.data() + text.size()};
    fields(CanonicalReader{cursor});
    if (text_changed) *text_changed = cursor.text_changed;
    return cursor.ok && cursor.accept('}') && cursor.at == cursor.end;
}

/** 逐行快速讀取事件。同一個版本連續出現時只驗證一次，因此 envelope 只能由 read 改寫。 */
class CanonicalEvents {
public:
    const DoctorEventEnvelope& envelope() const noexcept { return envelope_; }

    bool read(std::string_view line) {
        bool build_changed = false;
        const bool canonical = read_canonical(line, event_fields(envelope_.build, envelope_.event), &build_changed);
        if (build_changed) build_valid_ = valid_build(envelope_.build);
        return canonical && build_valid_ && validate(envelope_.event) == DoctorEventFailure::None;
    }

private:
    DoctorEventEnvelope envelope_;
    bool build_valid_ = false;
};

/** 取出下一行（不含換行字元）；沒有剩餘內容時回傳 false。 */
inline bool next_line(std::string_view* text, std::string_view* line) {
    if (text->empty()) return false;
    *line = text->substr(0, text->find('\n'));
    text->remove_prefix(std::min(line->size() + 1, text->size()));
    return true;
}

/** 逐行交給 decode，遇到第一個失敗就停止；先前成功的內容留在結果裡。 */
template <class Result, class Decode>
Result decode_lines(std::string_view text, const Decode& decode) {
    using Failure = decltype(Result::failure);
    Result output;
    std::size_t line_number = 0;
    for (std::string_view line; next_line(&text, &line);) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) output.failure = Failure::InvalidJson;
        else if (line.back() != '}') output.failure = Failure::TornLine;
        else output.failure = decode(line, output);
        if (output.failure == Failure::None) continue;
        output.failure_line = line_number;
        break;
    }
    return output;
}

} // namespace doctor_event_detail

struct DoctorEventCodec {
    static DoctorEventEncodeResult encode_line(const DoctorBuildMetadata& build, const DoctorEventRecord& record) {
        DoctorEventEncodeResult output;
        output.failure = doctor_event_detail::validate(build, record);
        if (output.failure == DoctorEventFailure::None)
            output.line = doctor_event_detail::write_object(doctor_event_detail::event_fields(build, record));
        return output;
    }

    static DoctorEventDecodeResult decode_jsonl(std::string_view text) {
        doctor_event_detail::CanonicalEvents canonical;
        return doctor_event_detail::decode_lines<DoctorEventDecodeResult>(
            text, [&](std::string_view line, DoctorEventDecodeResult& output) {
                if (canonical.read(line)) {
                    output.events.push_back(canonical.envelope());
                    return DoctorEventFailure::None;
                }
                DoctorEventEnvelope envelope;
                auto failure = doctor_event_detail::read_object(
                    line, doctor_event_detail::event_fields(envelope.build, envelope.event));
                if (failure == DoctorEventFailure::None)
                    failure = doctor_event_detail::validate(envelope.build, envelope.event);
                if (failure == DoctorEventFailure::None) output.events.push_back(std::move(envelope));
                return failure;
            });
    }
};

} // namespace boshiamy::doctor
#pragma GCC pop_options

#endif
