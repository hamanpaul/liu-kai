#ifndef BOSHIAMY_WINDOWS_DOCTOR_PERFORMANCE_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_PERFORMANCE_HPP

#include "doctor_event.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 理由同 doctor_event.hpp。
#pragma GCC push_options
#pragma GCC optimize("O2")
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

inline constexpr std::uint32_t kAllMissingBits = 7;

/** 取樣的磁碟格式：欄位名稱與順序只在這裡定義，編碼與解碼共用。 */
template <class Sample>
auto sample_fields(Sample& sample) {
    return [&](const auto& visit) {
        auto schema = kDoctorPerformanceSchemaVersion;
        visit("schemaVersion", schema);
        visit("producerId", sample.producer_id);
        visit("sessionId", sample.session_id);
        visit("epoch", sample.epoch);
        visit("sequence", sample.sequence);
        visit("monotonicStartNs", sample.monotonic_start_ns);
        visit("monotonicEndNs", sample.monotonic_end_ns);
        visit("wallUtcMs", sample.wall_utc_ms);
        visit("cpuDelta100ns", sample.cpu_delta_100ns);
        visit("privateBytes", sample.private_bytes);
        visit("workingSetBytes", sample.working_set_bytes);
        visit("missingMask", sample.missing_mask);
    };
}

inline DoctorPerformanceFailure validate(const DoctorPerformanceSample& sample) noexcept {
    if (sample.producer_id <= 0 || sample.session_id <= 0 || sample.sequence <= 0 ||
        std::min({sample.epoch, sample.monotonic_start_ns, sample.monotonic_end_ns, sample.wall_utc_ms,
                  sample.cpu_delta_100ns, sample.private_bytes, sample.working_set_bytes}) < 0)
        return DoctorPerformanceFailure::InvalidIdentifier;
    if (sample.monotonic_end_ns <= sample.monotonic_start_ns) return DoctorPerformanceFailure::InvalidInterval;
    // 標成缺少的指標不得同時帶值。
    if (sample.missing_mask > kAllMissingBits ||
        (!sample.cpu_delta_100ns_present() && sample.cpu_delta_100ns != 0) ||
        (!sample.private_bytes_present() && sample.private_bytes != 0) ||
        (sample.is_missing(DoctorPerformanceMissing::WorkingSet) && sample.working_set_bytes != 0))
        return DoctorPerformanceFailure::InvalidMissingMask;
    return DoctorPerformanceFailure::None;
}

/** canonical 回報這一行是不是 write_object 寫出的原樣。 */
inline DoctorPerformanceFailure decode_line(
    std::string_view text, DoctorPerformanceSample* sample, bool* canonical) {
    *canonical = doctor_event_detail::read_canonical(text, sample_fields(*sample)) &&
        validate(*sample) == DoctorPerformanceFailure::None;
    if (*canonical) return DoctorPerformanceFailure::None;
    *sample = {};
    bool supported = false;
    const auto failure = doctor_event_detail::read_object<DoctorPerformanceFailure>(
        text, sample_fields(*sample),
        [&](std::string_view name, const doctor_event_detail::JsonValue& value, auto& member) {
            std::int64_t number = 0;
            if (value.type != doctor_event_detail::JsonType::Integer) return DoctorPerformanceFailure::InvalidType;
            if (!doctor_event_detail::parse_integer(value.text, &number))
                return DoctorPerformanceFailure::IntegerOverflow;
            // 版本不符要等其他欄位都讀完才回報，只有超出 32 位元時立即拒絕。
            if (name == "schemaVersion") supported = number == kDoctorPerformanceSchemaVersion;
            if (name == "schemaVersion" && number >> 32 != 0) return DoctorPerformanceFailure::UnsupportedSchema;
            if (name == "missingMask" && (number & ~std::int64_t{kAllMissingBits}) != 0)
                return DoctorPerformanceFailure::InvalidMissingMask;
            member = static_cast<std::decay_t<decltype(member)>>(number);
            return DoctorPerformanceFailure::None;
        });
    if (failure != DoctorPerformanceFailure::None) return failure;
    return supported ? validate(*sample) : DoctorPerformanceFailure::UnsupportedSchema;
}

} // namespace doctor_performance_detail

/** 紀錄的來源：epoch、producer 與 session。 */
using DoctorStreamId = std::array<std::int64_t, 3>;

template <class Record>
DoctorStreamId stream_of(const Record& record) {
    return {record.epoch, record.producer_id, record.session_id};
}

/** 每個來源最後一筆的序號與結束時間；事件沒有結束時間，固定為 0。 */
using DoctorStreamTails = std::map<DoctorStreamId, std::pair<std::int64_t, std::int64_t>>;

/** 同一來源的取樣序號必須遞增，時段不得重疊。 */
inline DoctorPerformanceFailure check_stream(const DoctorStreamTails& tails, const DoctorPerformanceSample& sample) {
    const auto tail = tails.find(stream_of(sample));
    if (tail == tails.end()) return DoctorPerformanceFailure::None;
    if (sample.sequence <= tail->second.first) return DoctorPerformanceFailure::InvalidIdentifier;
    return sample.monotonic_start_ns < tail->second.second
        ? DoctorPerformanceFailure::InvalidInterval : DoctorPerformanceFailure::None;
}

/** 通過檢查才把來源推進到這筆取樣。 */
inline DoctorPerformanceFailure accept_sample(DoctorStreamTails* tails, const DoctorPerformanceSample& sample) {
    const auto failure = check_stream(*tails, sample);
    if (failure == DoctorPerformanceFailure::None)
        (*tails)[stream_of(sample)] = {sample.sequence, sample.monotonic_end_ns};
    return failure;
}

struct DoctorPerformanceCodec {
    static DoctorPerformanceEncodeResult encode_line(const DoctorPerformanceSample& sample) {
        DoctorPerformanceEncodeResult output;
        output.failure = doctor_performance_detail::validate(sample);
        if (output.failure == DoctorPerformanceFailure::None)
            output.line = doctor_event_detail::write_object(doctor_performance_detail::sample_fields(sample));
        return output;
    }

    static DoctorPerformanceDecodeResult decode_jsonl(std::string_view text) {
        DoctorStreamTails tails;
        return doctor_event_detail::decode_lines<DoctorPerformanceDecodeResult>(
            text, [&](std::string_view line, DoctorPerformanceDecodeResult& output) {
                DoctorPerformanceSample sample;
                bool canonical = false;
                auto failure = doctor_performance_detail::decode_line(line, &sample, &canonical);
                if (failure == DoctorPerformanceFailure::None) failure = accept_sample(&tails, sample);
                if (failure == DoctorPerformanceFailure::None) output.samples.push_back(sample);
                return failure;
            });
    }
};

} // namespace boshiamy::doctor
#pragma GCC pop_options

#endif
