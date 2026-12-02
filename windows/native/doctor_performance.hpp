#ifndef BOSHIAMY_WINDOWS_DOCTOR_PERFORMANCE_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_PERFORMANCE_HPP

#include "doctor_event.hpp"

#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace boshiamy::doctor {

inline constexpr std::uint32_t kDoctorPerformanceSchemaVersion = 1;

enum class DoctorPerformanceMissing : std::uint32_t {
    None = 0,
    Cpu = 1U << 0,
    Private = 1U << 1,
    WorkingSet = 1U << 2,
};

enum class DoctorPerformanceFailure : std::uint32_t {
    None = 0,
    UnknownField = 1,
    InvalidType = 2,
    InvalidJson = 3,
    UnsupportedSchema = 4,
    TornLine = 5,
    InvalidIdentifier = 6,
    InvalidMissingMask = 7,
    InvalidInterval = 8,
    IntegerOverflow = 9,
};

struct DoctorPerformanceSample {
    std::int64_t producer_id = 0;
    std::int64_t session_id = 0;
    std::int64_t epoch = 0;
    std::int64_t sequence = 0;
    std::int64_t monotonic_start_ns = 0;
    std::int64_t monotonic_end_ns = 0;
    std::int64_t wall_utc_ms = 0;
    std::int64_t cpu_delta_100ns = 0;
    std::int64_t private_bytes = 0;
    std::int64_t working_set_bytes = 0;
    std::uint32_t missing_mask = 0;

    bool is_missing(DoctorPerformanceMissing metric) const noexcept {
        return (missing_mask & static_cast<std::uint32_t>(metric)) != 0;
    }

    bool cpu_delta_100ns_present() const noexcept {
        return !is_missing(DoctorPerformanceMissing::Cpu);
    }

    bool private_bytes_present() const noexcept {
        return !is_missing(DoctorPerformanceMissing::Private);
    }

    bool working_set_bytes_present() const noexcept {
        return !is_missing(DoctorPerformanceMissing::WorkingSet);
    }
};

struct DoctorPerformanceEncodeResult {
    std::string line;
    DoctorPerformanceFailure failure = DoctorPerformanceFailure::None;
};

struct DoctorPerformanceDecodeResult {
    std::vector<DoctorPerformanceSample> samples;
    DoctorPerformanceFailure failure = DoctorPerformanceFailure::None;
    std::size_t failure_line = 0;
};

namespace doctor_performance_detail {

inline constexpr std::uint32_t kAllMissingBits =
    static_cast<std::uint32_t>(DoctorPerformanceMissing::Cpu) |
    static_cast<std::uint32_t>(DoctorPerformanceMissing::Private) |
    static_cast<std::uint32_t>(DoctorPerformanceMissing::WorkingSet);

struct StreamIdentity {
    std::int64_t producer_id;
    std::int64_t session_id;
    std::int64_t epoch;

    bool operator<(const StreamIdentity &right) const noexcept {
        if (producer_id != right.producer_id)
            return producer_id < right.producer_id;
        if (session_id != right.session_id)
            return session_id < right.session_id;
        return epoch < right.epoch;
    }
};

inline bool allowed_field(std::string_view field) {
    static const char *const fields[] = {
        "schemaVersion",
        "producerId",
        "sessionId",
        "epoch",
        "sequence",
        "monotonicStartNs",
        "monotonicEndNs",
        "wallUtcMs",
        "cpuDelta100ns",
        "privateBytes",
        "workingSetBytes",
        "missingMask",
    };
    for (const auto allowed : fields)
        if (field == allowed) return true;
    return false;
}

inline DoctorPerformanceFailure validate(
    const DoctorPerformanceSample &sample) noexcept {
    if (sample.producer_id <= 0 || sample.session_id <= 0 ||
        sample.epoch < 0 || sample.sequence <= 0 ||
        sample.monotonic_start_ns < 0 ||
        sample.monotonic_end_ns < 0 || sample.wall_utc_ms < 0 ||
        sample.cpu_delta_100ns < 0 || sample.private_bytes < 0 ||
        sample.working_set_bytes < 0)
        return DoctorPerformanceFailure::InvalidIdentifier;
    if (sample.monotonic_end_ns <= sample.monotonic_start_ns)
        return DoctorPerformanceFailure::InvalidInterval;
    if ((sample.missing_mask & ~kAllMissingBits) != 0 ||
        (sample.is_missing(DoctorPerformanceMissing::Cpu) &&
            sample.cpu_delta_100ns != 0) ||
        (sample.is_missing(DoctorPerformanceMissing::Private) &&
            sample.private_bytes != 0) ||
        (sample.is_missing(DoctorPerformanceMissing::WorkingSet) &&
            sample.working_set_bytes != 0))
        return DoctorPerformanceFailure::InvalidMissingMask;
    return DoctorPerformanceFailure::None;
}

inline DoctorPerformanceFailure parse_integer(
    const doctor_event_detail::JsonValue &value,
    std::int64_t *output) {
    if (value.type != doctor_event_detail::JsonType::Integer)
        return DoctorPerformanceFailure::InvalidType;
    if (!doctor_event_detail::parse_signed(value.text, output))
        return DoctorPerformanceFailure::IntegerOverflow;
    return DoctorPerformanceFailure::None;
}

inline DoctorPerformanceDecodeResult decode_line(
    std::string_view text,
    std::size_t line_number) {
    DoctorPerformanceDecodeResult output;
    output.failure_line = line_number;
    if (text.empty() || text.back() != '}') {
        output.failure = DoctorPerformanceFailure::TornLine;
        return output;
    }

    std::vector<std::pair<std::string, doctor_event_detail::JsonValue>> fields;
    DoctorEventFailure parse_failure = DoctorEventFailure::InvalidJson;
    if (!doctor_event_detail::parse_object(text, &fields, &parse_failure)) {
        output.failure = parse_failure == DoctorEventFailure::InvalidType
            ? DoctorPerformanceFailure::InvalidType
            : DoctorPerformanceFailure::InvalidJson;
        return output;
    }

    for (const auto &field : fields) {
        if (!allowed_field(field.first)) {
            output.failure = DoctorPerformanceFailure::UnknownField;
            return output;
        }
    }
    if (fields.size() != 12) {
        output.failure = DoctorPerformanceFailure::InvalidJson;
        return output;
    }

    DoctorPerformanceSample sample;
    std::uint32_t schema_version = 0;
    for (const auto &field : fields) {
        std::int64_t value = 0;
        output.failure = parse_integer(field.second, &value);
        if (output.failure != DoctorPerformanceFailure::None) return output;
        const auto &name = field.first;
        if (name == "schemaVersion") {
            if (value < 0 ||
                value > static_cast<std::int64_t>(
                    std::numeric_limits<std::uint32_t>::max())) {
                output.failure = DoctorPerformanceFailure::UnsupportedSchema;
                return output;
            }
            schema_version = static_cast<std::uint32_t>(value);
        } else if (name == "producerId") sample.producer_id = value;
        else if (name == "sessionId") sample.session_id = value;
        else if (name == "epoch") sample.epoch = value;
        else if (name == "sequence") sample.sequence = value;
        else if (name == "monotonicStartNs") sample.monotonic_start_ns = value;
        else if (name == "monotonicEndNs") sample.monotonic_end_ns = value;
        else if (name == "wallUtcMs") sample.wall_utc_ms = value;
        else if (name == "cpuDelta100ns") sample.cpu_delta_100ns = value;
        else if (name == "privateBytes") sample.private_bytes = value;
        else if (name == "workingSetBytes") sample.working_set_bytes = value;
        else if (name == "missingMask") {
            if (value < 0 || value > static_cast<std::int64_t>(kAllMissingBits)) {
                output.failure = DoctorPerformanceFailure::InvalidMissingMask;
                return output;
            }
            sample.missing_mask = static_cast<std::uint32_t>(value);
        }
    }

    if (schema_version != kDoctorPerformanceSchemaVersion) {
        output.failure = DoctorPerformanceFailure::UnsupportedSchema;
        return output;
    }
    output.failure = validate(sample);
    if (output.failure == DoctorPerformanceFailure::None) {
        output.samples.push_back(sample);
        output.failure_line = 0;
    }
    return output;
}

} // namespace doctor_performance_detail

struct DoctorPerformanceCodec {
    static DoctorPerformanceEncodeResult encode_line(
        const DoctorPerformanceSample &sample) {
        DoctorPerformanceEncodeResult output;
        output.failure = doctor_performance_detail::validate(sample);
        if (output.failure != DoctorPerformanceFailure::None) return output;

        output.line.reserve(256);
        output.line += "{\"schemaVersion\":1,\"producerId\":";
        output.line += std::to_string(sample.producer_id);
        output.line += ",\"sessionId\":";
        output.line += std::to_string(sample.session_id);
        output.line += ",\"epoch\":";
        output.line += std::to_string(sample.epoch);
        output.line += ",\"sequence\":";
        output.line += std::to_string(sample.sequence);
        output.line += ",\"monotonicStartNs\":";
        output.line += std::to_string(sample.monotonic_start_ns);
        output.line += ",\"monotonicEndNs\":";
        output.line += std::to_string(sample.monotonic_end_ns);
        output.line += ",\"wallUtcMs\":";
        output.line += std::to_string(sample.wall_utc_ms);
        output.line += ",\"cpuDelta100ns\":";
        output.line += std::to_string(sample.cpu_delta_100ns);
        output.line += ",\"privateBytes\":";
        output.line += std::to_string(sample.private_bytes);
        output.line += ",\"workingSetBytes\":";
        output.line += std::to_string(sample.working_set_bytes);
        output.line += ",\"missingMask\":";
        output.line += std::to_string(sample.missing_mask);
        output.line += '}';
        return output;
    }

    static DoctorPerformanceDecodeResult decode_jsonl(std::string_view text) {
        DoctorPerformanceDecodeResult output;
        std::map<doctor_performance_detail::StreamIdentity,
            std::pair<std::int64_t, std::int64_t>> streams;
        std::size_t cursor = 0;
        std::size_t line_number = 1;
        while (cursor < text.size()) {
            const auto newline = text.find('\n', cursor);
            const auto end = newline == std::string_view::npos
                ? text.size() : newline;
            auto line = text.substr(cursor, end - cursor);
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            if (line.empty()) {
                output.failure = DoctorPerformanceFailure::InvalidJson;
                output.failure_line = line_number;
                return output;
            }
            const auto decoded =
                doctor_performance_detail::decode_line(line, line_number);
            if (decoded.failure != DoctorPerformanceFailure::None) {
                output.failure = decoded.failure;
                output.failure_line = line_number;
                return output;
            }
            const auto &sample = decoded.samples.front();
            const doctor_performance_detail::StreamIdentity identity{
                sample.producer_id,
                sample.session_id,
                sample.epoch,
            };
            const auto previous = streams.find(identity);
            if (previous != streams.end()) {
                if (sample.sequence <= previous->second.first) {
                    output.failure = DoctorPerformanceFailure::InvalidIdentifier;
                    output.failure_line = line_number;
                    return output;
                }
                if (sample.monotonic_start_ns < previous->second.second) {
                    output.failure = DoctorPerformanceFailure::InvalidInterval;
                    output.failure_line = line_number;
                    return output;
                }
            }
            streams[identity] = {
                sample.sequence,
                sample.monotonic_end_ns,
            };
            output.samples.insert(
                output.samples.end(),
                decoded.samples.begin(),
                decoded.samples.end());
            if (newline == std::string_view::npos) break;
            cursor = newline + 1;
            ++line_number;
        }
        return output;
    }
};

} // namespace boshiamy::doctor

#endif
