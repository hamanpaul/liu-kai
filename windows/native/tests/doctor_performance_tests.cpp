#include "../doctor_performance.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>

namespace {

using boshiamy::doctor::DoctorPerformanceCodec;
using boshiamy::doctor::DoctorPerformanceFailure;
using boshiamy::doctor::DoctorPerformanceMissing;
using boshiamy::doctor::DoctorPerformanceSample;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << __func__ << ":" << __LINE__ << ": CHECK failed: "      \
                      << #condition << "\n";                                    \
            return 1;                                                           \
        }                                                                       \
    } while (false)

DoctorPerformanceSample sample() {
    DoctorPerformanceSample value;
    value.producer_id = 7;
    value.session_id = 11;
    value.epoch = 2;
    value.sequence = 3;
    value.monotonic_start_ns = 1000;
    value.monotonic_end_ns = 2000;
    value.wall_utc_ms = 3000;
    value.cpu_delta_100ns = 25;
    value.private_bytes = 4096;
    value.working_set_bytes = 8192;
    value.missing_mask = 0;
    return value;
}

std::string valid_line() {
    const auto encoded = DoctorPerformanceCodec::encode_line(sample());
    return encoded.failure == DoctorPerformanceFailure::None
        ? encoded.line
        : std::string{};
}

int zero_one_and_many_samples() {
    const auto empty = DoctorPerformanceCodec::decode_jsonl("");
    CHECK(empty.failure == DoctorPerformanceFailure::None);
    CHECK(empty.samples.empty());

    const auto one_line = valid_line();
    CHECK(!one_line.empty());
    const auto one = DoctorPerformanceCodec::decode_jsonl(one_line);
    CHECK(one.failure == DoctorPerformanceFailure::None);
    CHECK(one.samples.size() == 1);
    CHECK(one.samples[0].producer_id == 7);

    auto next = sample();
    ++next.sequence;
    next.monotonic_start_ns = next.monotonic_end_ns;
    next.monotonic_end_ns = 3000;
    const auto next_line = DoctorPerformanceCodec::encode_line(next);
    CHECK(next_line.failure == DoctorPerformanceFailure::None);
    const std::string many = one_line + "\n" + next_line.line + "\n";
    const auto decoded = DoctorPerformanceCodec::decode_jsonl(many);
    CHECK(decoded.failure == DoctorPerformanceFailure::None);
    CHECK(decoded.samples.size() == 2);
    CHECK(decoded.samples[0].sequence + 1 == decoded.samples[1].sequence);
    return 0;
}

int encode_decode_round_trip_is_fixed_and_numeric() {
    const DoctorPerformanceSample value = sample();
    const auto encoded = DoctorPerformanceCodec::encode_line(value);
    CHECK(encoded.failure == DoctorPerformanceFailure::None);
    CHECK(encoded.line ==
        "{\"schemaVersion\":1,\"producerId\":7,\"sessionId\":11,"
        "\"epoch\":2,\"sequence\":3,\"monotonicStartNs\":1000,"
        "\"monotonicEndNs\":2000,\"wallUtcMs\":3000,"
        "\"cpuDelta100ns\":25,\"privateBytes\":4096,"
        "\"workingSetBytes\":8192,\"missingMask\":0}");
    CHECK(encoded.line.find('"') != std::string::npos);
    CHECK(encoded.line.find("path") == std::string::npos);

    const auto decoded = DoctorPerformanceCodec::decode_jsonl(encoded.line);
    CHECK(decoded.failure == DoctorPerformanceFailure::None);
    CHECK(decoded.samples.size() == 1);
    const auto &round_trip = decoded.samples.front();
    CHECK(round_trip.cpu_delta_100ns == value.cpu_delta_100ns);
    CHECK(round_trip.private_bytes == value.private_bytes);
    CHECK(round_trip.working_set_bytes == value.working_set_bytes);
    CHECK(!round_trip.is_missing(DoctorPerformanceMissing::Cpu));
    return 0;
}

int missing_mask_preserves_absence_instead_of_zero() {
    auto value = sample();
    value.cpu_delta_100ns = 0;
    value.private_bytes = 0;
    value.working_set_bytes = 0;
    value.missing_mask =
        static_cast<std::uint32_t>(DoctorPerformanceMissing::Cpu) |
        static_cast<std::uint32_t>(DoctorPerformanceMissing::WorkingSet);
    const auto encoded = DoctorPerformanceCodec::encode_line(value);
    CHECK(encoded.failure == DoctorPerformanceFailure::None);

    const auto decoded = DoctorPerformanceCodec::decode_jsonl(encoded.line);
    CHECK(decoded.failure == DoctorPerformanceFailure::None);
    CHECK(decoded.samples.size() == 1);
    CHECK(decoded.samples.front().is_missing(DoctorPerformanceMissing::Cpu));
    CHECK(!decoded.samples.front().is_missing(DoctorPerformanceMissing::Private));
    CHECK(decoded.samples.front().is_missing(
        DoctorPerformanceMissing::WorkingSet));
    CHECK(!decoded.samples.front().cpu_delta_100ns_present());
    CHECK(decoded.samples.front().private_bytes_present());

    value.cpu_delta_100ns = 1;
    CHECK(DoctorPerformanceCodec::encode_line(value).failure ==
        DoctorPerformanceFailure::InvalidMissingMask);
    return 0;
}

int unknown_and_duplicate_fields_are_rejected() {
    std::string line = valid_line();
    CHECK(!line.empty());
    line.insert(line.size() - 1, ",\"text\":\"forbidden\"");
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::UnknownField);

    line = valid_line();
    const std::string missing_mask = ",\"missingMask\":0";
    const auto missing_mask_at = line.find(missing_mask);
    CHECK(missing_mask_at != std::string::npos);
    line.erase(missing_mask_at, missing_mask.size());
    line.insert(line.size() - 1, ",\"sequence\":3");
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::InvalidJson);

    line = valid_line();
    line.erase(line.find(missing_mask), missing_mask.size());
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::InvalidJson);
    return 0;
}

int strict_schema_number_and_enum_ranges_are_rejected() {
    std::string line = valid_line();
    CHECK(!line.empty());
    const std::string version_one = "\"schemaVersion\":1";
    CHECK(line.find(version_one) != std::string::npos);
    line.replace(
        line.find(version_one), version_one.size(), "\"schemaVersion\":2");
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::UnsupportedSchema);

    line = valid_line();
    CHECK(line.find("\"missingMask\":0") != std::string::npos);
    line.replace(
        line.find("\"missingMask\":0"),
        std::string("\"missingMask\":0").size(),
        "\"missingMask\":8");
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::InvalidMissingMask);

    line = valid_line();
    line.replace(
        line.find("\"cpuDelta100ns\":25"),
        std::string("\"cpuDelta100ns\":25").size(),
        "\"cpuDelta100ns\":1.5");
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::InvalidType);

    line = valid_line();
    line.replace(
        line.find("\"producerId\":7"),
        std::string("\"producerId\":7").size(),
        "\"producerId\":\"7\"");
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::InvalidType);
    return 0;
}

int interval_and_overflow_are_rejected() {
    auto value = sample();
    value.monotonic_end_ns = value.monotonic_start_ns;
    CHECK(DoctorPerformanceCodec::encode_line(value).failure ==
        DoctorPerformanceFailure::InvalidInterval);

    value = sample();
    value.monotonic_end_ns = -1;
    CHECK(DoctorPerformanceCodec::encode_line(value).failure ==
        DoctorPerformanceFailure::InvalidIdentifier);

    std::string line = valid_line();
    line.replace(
        line.find("\"privateBytes\":4096"),
        std::string("\"privateBytes\":4096").size(),
        "\"privateBytes\":9223372036854775808");
    CHECK(DoctorPerformanceCodec::decode_jsonl(line).failure ==
        DoctorPerformanceFailure::IntegerOverflow);
    return 0;
}

int torn_and_multiple_line_failures_name_the_line() {
    std::string line = valid_line();
    CHECK(!line.empty());
    line.pop_back();
    const auto torn = DoctorPerformanceCodec::decode_jsonl(line);
    CHECK(torn.failure == DoctorPerformanceFailure::TornLine);
    CHECK(torn.failure_line == 1);

    const auto second = DoctorPerformanceCodec::decode_jsonl(
        valid_line() + "\n" + line + "\n");
    CHECK(second.failure == DoctorPerformanceFailure::TornLine);
    CHECK(second.failure_line == 2);
    return 0;
}

int empty_jsonl_lines_are_rejected() {
    const auto result = DoctorPerformanceCodec::decode_jsonl(
        valid_line() + "\n\n");
    CHECK(result.failure == DoctorPerformanceFailure::InvalidJson);
    CHECK(result.failure_line == 2);
    return 0;
}

int stream_order_and_intervals_are_strict_per_identity() {
    const auto first_line = valid_line();
    CHECK(!first_line.empty());

    auto duplicate = sample();
    auto duplicate_line = DoctorPerformanceCodec::encode_line(duplicate);
    CHECK(duplicate_line.failure == DoctorPerformanceFailure::None);
    auto decoded = DoctorPerformanceCodec::decode_jsonl(
        first_line + "\n" + duplicate_line.line + "\n");
    CHECK(decoded.failure == DoctorPerformanceFailure::InvalidIdentifier);
    CHECK(decoded.failure_line == 2);

    auto overlap = sample();
    ++overlap.sequence;
    overlap.monotonic_start_ns = 1999;
    overlap.monotonic_end_ns = 2999;
    const auto overlap_line = DoctorPerformanceCodec::encode_line(overlap);
    CHECK(overlap_line.failure == DoctorPerformanceFailure::None);
    decoded = DoctorPerformanceCodec::decode_jsonl(
        first_line + "\n" + overlap_line.line + "\n");
    CHECK(decoded.failure == DoctorPerformanceFailure::InvalidInterval);
    CHECK(decoded.failure_line == 2);

    auto other_producer = sample();
    other_producer.producer_id = 8;
    auto other_session = sample();
    other_session.session_id = 12;
    auto other_epoch = sample();
    ++other_epoch.epoch;
    std::string identities = first_line + "\n";
    for (const auto &value : {
             other_producer, other_session, other_epoch}) {
        const auto encoded = DoctorPerformanceCodec::encode_line(value);
        CHECK(encoded.failure == DoctorPerformanceFailure::None);
        identities += encoded.line + "\n";
    }
    decoded = DoctorPerformanceCodec::decode_jsonl(identities);
    CHECK(decoded.failure == DoctorPerformanceFailure::None);
    CHECK(decoded.samples.size() == 4);
    return 0;
}

using Test = int (*)();

struct TestCase {
    const char *name;
    Test run;
};

} // namespace

int main() {
    const TestCase tests[] = {
        {"zero-one-many-samples", zero_one_and_many_samples},
        {"fixed-numeric-schema-round-trip", encode_decode_round_trip_is_fixed_and_numeric},
        {"missing-mask-is-not-zero", missing_mask_preserves_absence_instead_of_zero},
        {"unknown-and-duplicate-fields", unknown_and_duplicate_fields_are_rejected},
        {"strict-number-and-enum-ranges", strict_schema_number_and_enum_ranges_are_rejected},
        {"interval-and-overflow", interval_and_overflow_are_rejected},
        {"torn-line-and-line-number", torn_and_multiple_line_failures_name_the_line},
        {"empty-jsonl-line", empty_jsonl_lines_are_rejected},
        {"stream-order-per-identity", stream_order_and_intervals_are_strict_per_identity},
    };

    int failures = 0;
    for (const auto &test : tests) {
        const int result = test.run();
        if (result == 0) {
            std::cout << "PASS " << test.name << "\n";
        } else {
            std::cerr << "FAIL " << test.name << "\n";
            ++failures;
        }
    }
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return EXIT_FAILURE;
    }
    std::cout << "PASS " << (sizeof(tests) / sizeof(tests[0])) << " tests\n";
    return EXIT_SUCCESS;
}
