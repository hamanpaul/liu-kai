#include "../analysis_store.hpp"

#include <aclapi.h>
#include <sddl.h>
#include <winioctl.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace boshiamy::analysis;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return 1; \
    } \
} while (0)

namespace {

constexpr std::int64_t kTtlMs = 30LL * 24LL * 60LL * 60LL * 1000LL;
constexpr std::size_t kMaxBytes = 1024 * 1024;

class ManualAnalysisClock final : public AnalysisClock {
public:
    explicit ManualAnalysisClock(std::int64_t now = 1000) : now_(now) {}

    std::int64_t wall_utc_ms() const override { return now_; }
    void set(std::int64_t value) { now_ = value; }
    void advance(std::int64_t delta) { now_ += delta; }

private:
    std::int64_t now_;
};

class ScriptedAnalysisIoFaults final : public AnalysisIoFaults {
public:
    void fail_next(
        AnalysisIoOperation operation,
        AnalysisStoreFailure failure,
        std::int32_t platform_result_code = 0) {
        pending_[operation].push_back(AnalysisIoFault{
            failure,
            platform_result_code,
        });
    }

    std::optional<AnalysisIoFault> before(
        AnalysisIoOperation operation) override {
        auto found = pending_.find(operation);
        if (found == pending_.end() || found->second.empty()) return std::nullopt;
        const auto result = found->second.front();
        found->second.pop_front();
        return result;
    }

private:
    std::map<AnalysisIoOperation, std::deque<AnalysisIoFault>> pending_;
};

fs::path test_root(const fs::path& base, std::string_view name) {
    fs::path result = base / std::string(name);
    std::error_code ignored;
    fs::remove_all(result, ignored);
    return result;
}

bool write_bytes(const fs::path& path, const std::string& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return output.good();
}

std::optional<std::string> read_bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()
    );
}

std::vector<std::string> names(const fs::path& directory) {
    std::vector<std::string> result;
    if (!fs::exists(directory)) return result;
    for (const auto& entry : fs::directory_iterator(directory)) {
        result.push_back(entry.path().filename().string());
    }
    std::sort(result.begin(), result.end());
    return result;
}

PairKey sample_pair() {
    return PairKey{
        std::string(u8"\u5E73\u9EBC"),
        std::string(u8"\u4EC0\u9EBC"),
    };
}

ObservationKey sample_observation() {
    return ObservationKey{
        ObservationKind::NO_MATCH,
        ObservationReason::NO_MATCH_AT_CONFIRMATION,
        CodeKind::LIU,
        Language::TRADITIONAL,
        std::string("synthetic-code"),
        std::nullopt,
    };
}

bool security_is_owner_only(const fs::path& path) {
    std::wstring sid_text;
    if (!boshiamy::doctor::detail::own_user_sid(&sid_text)) return false;
    PSID expected_sid = nullptr;
    if (!ConvertStringSidToSidW(sid_text.c_str(), &expected_sid) || !expected_sid)
        return false;

    PSECURITY_DESCRIPTOR security = nullptr;
    const DWORD result = GetNamedSecurityInfoW(
        path.c_str(),
        SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        &security
    );
    if (result != ERROR_SUCCESS || !security) {
        LocalFree(expected_sid);
        return false;
    }

    bool valid = true;
    PSID owner = nullptr;
    BOOL defaulted = FALSE;
    if (!GetSecurityDescriptorOwner(security, &owner, &defaulted) ||
        !owner || !EqualSid(owner, expected_sid)) {
        valid = false;
    }

    BOOL dacl_present = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorDacl(
            security, &dacl_present, &dacl, &defaulted) ||
        !dacl_present || !dacl || dacl->AceCount != 1) {
        valid = false;
    } else {
        void* raw = nullptr;
        if (!GetAce(dacl, 0, &raw) || !raw) {
            valid = false;
        } else {
            const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
            if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
                !EqualSid(
                    const_cast<DWORD*>(&ace->SidStart),
                    expected_sid) ||
                (ace->Mask & FILE_ALL_ACCESS) != FILE_ALL_ACCESS) {
                valid = false;
            }
        }
    }
    LocalFree(security);
    LocalFree(expected_sid);
    return valid;
}

bool widen_directory_acl(const fs::path& path) {
    std::wstring sid;
    if (!boshiamy::doctor::detail::own_user_sid(&sid)) return false;
    const std::wstring sddl =
        L"D:P(A;OICI;FA;;;" + sid + L")(A;OICI;FA;;;AU)";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(),
            SDDL_REVISION_1,
            &descriptor,
            nullptr)) {
        return false;
    }
    PACL dacl = nullptr;
    BOOL present = FALSE;
    BOOL defaulted = FALSE;
    const bool extracted = GetSecurityDescriptorDacl(
        descriptor, &present, &dacl, &defaulted) &&
        present && dacl;
    const DWORD result = extracted
        ? SetNamedSecurityInfoW(
            const_cast<wchar_t*>(path.c_str()),
            SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
            nullptr,
            nullptr,
            dacl,
            nullptr)
        : ERROR_INVALID_SECURITY_DESCR;
    LocalFree(descriptor);
    return result == ERROR_SUCCESS;
}

bool create_directory_junction(
    const fs::path& link,
    const fs::path& target
) {
    const DWORD needed = GetFullPathNameW(
        target.c_str(),
        0,
        nullptr,
        nullptr);
    if (needed == 0) return false;
    std::wstring absolute(needed, L'\0');
    const DWORD copied = GetFullPathNameW(
        target.c_str(),
        needed,
        absolute.data(),
        nullptr);
    if (copied == 0 || copied >= absolute.size()) return false;
    if (!absolute.empty() && absolute.back() == L'\0') absolute.pop_back();
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;

    const std::wstring substitute = L"\\??\\" + absolute;
    const std::wstring print = absolute;
    const std::size_t substitute_bytes = substitute.size() * sizeof(wchar_t);
    const std::size_t print_bytes = print.size() * sizeof(wchar_t);
    if (substitute_bytes + print_bytes + 24 >
        static_cast<std::size_t>((std::numeric_limits<std::uint16_t>::max)())) {
        RemoveDirectoryW(link.c_str());
        return false;
    }
    std::vector<unsigned char> bytes(
        8 + 8 + substitute_bytes + sizeof(wchar_t) + print_bytes + sizeof(wchar_t));
    auto* tag = reinterpret_cast<std::uint32_t*>(bytes.data());
    auto* data_length =
        reinterpret_cast<std::uint16_t*>(bytes.data() + 4);
    auto* reserved =
        reinterpret_cast<std::uint16_t*>(bytes.data() + 6);
    auto* substitute_offset =
        reinterpret_cast<std::uint16_t*>(bytes.data() + 8);
    auto* substitute_length =
        reinterpret_cast<std::uint16_t*>(bytes.data() + 10);
    auto* print_offset =
        reinterpret_cast<std::uint16_t*>(bytes.data() + 12);
    auto* print_length =
        reinterpret_cast<std::uint16_t*>(bytes.data() + 14);
    *tag = IO_REPARSE_TAG_MOUNT_POINT;
    *data_length = static_cast<std::uint16_t>(bytes.size() - 8);
    *reserved = 0;
    *substitute_offset = 0;
    *substitute_length = static_cast<std::uint16_t>(substitute_bytes);
    *print_offset =
        static_cast<std::uint16_t>(substitute_bytes + sizeof(wchar_t));
    *print_length = static_cast<std::uint16_t>(print_bytes);
    auto* path_buffer =
        reinterpret_cast<wchar_t*>(bytes.data() + 16);
    std::copy(substitute.begin(), substitute.end(), path_buffer);
    path_buffer[substitute.size()] = L'\0';
    std::copy(
        print.begin(),
        print.end(),
        path_buffer + substitute.size() + 1);
    path_buffer[substitute.size() + 1 + print.size()] = L'\0';

    HANDLE junction = CreateFileW(
        link.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (junction == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(link.c_str());
        return false;
    }
    DWORD returned = 0;
    const BOOL set = DeviceIoControl(
        junction,
        FSCTL_SET_REPARSE_POINT,
        bytes.data(),
        static_cast<DWORD>(bytes.size()),
        nullptr,
        0,
        &returned,
        nullptr);
    CloseHandle(junction);
    if (!set) RemoveDirectoryW(link.c_str());
    return set != FALSE;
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

std::string expand_for_bytes(
    const std::string& source,
    std::size_t protected_prefix,
    std::size_t& remaining
) {
    std::string result;
    for (std::size_t index = 0; index < source.size(); ++index) {
        if (index < protected_prefix || remaining == 0) {
            result.push_back(source[index]);
        } else if (remaining >= 3) {
            append_scalar(result, U'\U00020000');
            remaining -= 3;
        } else if (remaining == 2) {
            append_scalar(result, U'\u4E2D');
            remaining -= 2;
        } else {
            append_scalar(result, U'\u00A2');
            --remaining;
        }
    }
    return result;
}

AnalysisSnapshot exact_megabyte_snapshot() {
    std::vector<ConfirmedPair> pairs;
    pairs.reserve(2048);
    for (int index = 0; index < 2048; ++index) {
        const std::string prefix =
            std::to_string(10000 + index).substr(1);
        pairs.push_back(ConfirmedPair{
            PairKey{prefix + std::string(60, 'a'), std::string(64, 'b')},
            PairCategory::UNKNOWN,
            (std::numeric_limits<std::int64_t>::max)(),
            0,
            1000,
        });
    }
    AnalysisSnapshot snapshot{
        std::move(pairs),
        {},
        AnalysisControl{true, 1, 9, 0, 0, 0},
    };
    const std::size_t base = AnalysisCodec::encode(snapshot).size();
    if (base > kMaxBytes) throw std::logic_error("oversized base fixture");
    std::size_t remaining = kMaxBytes - base;
    for (auto& row : snapshot.pairs) {
        row.key.wrong = expand_for_bytes(row.key.wrong, 4, remaining);
        row.key.correct = expand_for_bytes(row.key.correct, 0, remaining);
    }
    if (remaining != 0) throw std::logic_error("could not size fixture");
    return snapshot;
}

int test_fresh_root_and_default_consent(const fs::path& base) {
    const fs::path root = test_root(base, "fresh-root") / "analysis";
    ManualAnalysisClock clock;
    auto store = AnalysisStore::open(root, clock);
    const auto status = store->status();
    CHECK(status.failure == AnalysisStoreFailure::None);
    CHECK(!status.enabled);
    CHECK(!status.collecting);
    CHECK(status.generation == 1);
    CHECK(!fs::exists(root));
    CHECK(store->confirm_pair(status.generation, sample_pair(), 10).failure ==
        AnalysisStoreFailure::Disabled);
    CHECK(store->observe(status.generation, sample_observation(), 10).failure ==
        AnalysisStoreFailure::Disabled);
    CHECK(!fs::exists(root));
    return 0;
}

int test_enable_pair_round_trip_and_exact_bytes(const fs::path& base) {
    const fs::path root = test_root(base, "enable-reopen") / "analysis";
    ManualAnalysisClock clock(100);
    auto store = AnalysisStore::open(root, clock);
    CHECK(store->enable().ok());
    const auto generation = store->status().generation;
    CHECK(store->confirm_pair(generation, sample_pair(), 100).ok());
    CHECK(store->confirm_pair(generation, sample_pair(), 120).ok());
    const auto snapshot = store->snapshot();
    CHECK(snapshot.control.enabled);
    CHECK(snapshot.control.generation == generation);
    CHECK(snapshot.pairs.size() == 1);
    CHECK(snapshot.pairs.front().count == 2);
    CHECK(snapshot.pairs.front().first_seen_utc_ms == 100);
    CHECK(snapshot.pairs.front().last_seen_utc_ms == 120);
    CHECK(snapshot.observations.empty());
    const auto bytes = AnalysisCodec::encode(snapshot);
    CHECK(read_bytes(root / "snapshot.tsv") == bytes);
    CHECK(names(root) == std::vector<std::string>{"snapshot.tsv"});
    CHECK(security_is_owner_only(root));
    CHECK(security_is_owner_only(root / "snapshot.tsv"));
    store.reset();

    ManualAnalysisClock reopened_clock(120);
    auto reopened = AnalysisStore::open(root, reopened_clock);
    CHECK(reopened->status().failure == AnalysisStoreFailure::None);
    CHECK(reopened->status().collecting);
    CHECK(reopened->snapshot() == snapshot);
    CHECK(read_bytes(root / "snapshot.tsv") == bytes);
    return 0;
}

int test_pair_and_observation_updates_are_separate(const fs::path& base) {
    const fs::path root = test_root(base, "typed-updates") / "analysis";
    ManualAnalysisClock clock;
    auto store = AnalysisStore::open(root, clock);
    CHECK(store->enable().ok());
    const auto generation = store->status().generation;
    const auto key = sample_pair();
    CHECK(store->confirm_pair(generation, key, 200).ok());
    CHECK(store->confirm_pair(generation, key, 100).ok());
    CHECK(store->edit_category(
        generation, key, PairCategory::CANDIDATE_SELECTION).ok());
    CHECK(store->snapshot().pairs.front().count == 2);
    CHECK(store->snapshot().pairs.front().last_seen_utc_ms == 200);
    CHECK(store->snapshot().pairs.front().category ==
        PairCategory::CANDIDATE_SELECTION);
    CHECK(store->snapshot().control.clock_rollback == 1);

    CHECK(store->observe(generation, sample_observation(), 300).ok());
    CHECK(store->observe(generation, sample_observation(), 250).ok());
    CHECK(store->snapshot().pairs.size() == 1);
    CHECK(store->snapshot().observations.size() == 1);
    CHECK(store->snapshot().observations.front().count == 2);
    CHECK(store->snapshot().observations.front().last_seen_utc_ms == 300);
    CHECK(store->snapshot().control.clock_rollback == 2);

    CHECK(store->delete_pair(generation, PairKey{"absent", "right"}).failure ==
        AnalysisStoreFailure::NotFound);
    CHECK(store->delete_pair(generation, key).ok());
    CHECK(store->snapshot().pairs.empty());
    CHECK(store->snapshot().observations.size() == 1);
    CHECK(store->delete_observation(
        generation, sample_observation()).ok());
    CHECK(store->snapshot().observations.empty());
    CHECK(store->snapshot().control.generation == generation);
    return 0;
}

int test_ttl_drop_and_quota_maintenance(const fs::path& base) {
    const fs::path ttl_root = test_root(base, "ttl") / "analysis";
    ManualAnalysisClock ttl_clock(0);
    auto ttl_store = AnalysisStore::open(ttl_root, ttl_clock);
    CHECK(ttl_store->enable().ok());
    const auto ttl_generation = ttl_store->status().generation;
    CHECK(ttl_store->confirm_pair(ttl_generation, sample_pair(), 0).ok());
    CHECK(ttl_store->note_dropped(ttl_generation, 7).ok());
    ttl_store.reset();

    ManualAnalysisClock boundary_clock(kTtlMs);
    auto reopened = AnalysisStore::open(ttl_root, boundary_clock);
    CHECK(reopened->status().failure == AnalysisStoreFailure::None);
    CHECK(reopened->snapshot().pairs.empty());
    CHECK(reopened->snapshot().control.pruned == 1);
    CHECK(reopened->snapshot().control.dropped == 7);
    const auto reopened_bytes = read_bytes(ttl_root / "snapshot.tsv");
    reopened.reset();
    auto reopened_again = AnalysisStore::open(ttl_root, boundary_clock);
    CHECK(reopened_again->status().failure == AnalysisStoreFailure::None);
    CHECK(read_bytes(ttl_root / "snapshot.tsv") == reopened_bytes);

    const fs::path quota_root = test_root(base, "quota") / "analysis";
    ManualAnalysisClock quota_clock(1000);
    auto initialized = AnalysisStore::open(quota_root, quota_clock);
    CHECK(initialized->enable().ok());
    initialized.reset();
    const auto exact = exact_megabyte_snapshot();
    CHECK(exact.pairs.size() == kAnalysisMaxKeys);
    const auto encoded = AnalysisCodec::encode(exact);
    CHECK(encoded.size() == kMaxBytes);
    CHECK(write_bytes(quota_root / "snapshot.tsv", encoded));

    auto quota_store = AnalysisStore::open(quota_root, quota_clock);
    CHECK(quota_store->status().failure == AnalysisStoreFailure::None);
    CHECK(quota_store->snapshot().pairs.size() == kAnalysisMaxKeys);
    CHECK(quota_store->confirm_pair(
        quota_store->status().generation,
        PairKey{"quota-new-wrong", "quota-new-right"},
        1000).ok());
    CHECK(quota_store->snapshot().pairs.size() +
        quota_store->snapshot().observations.size() == kAnalysisMaxKeys);
    CHECK(quota_store->snapshot().control.pruned == 1);
    CHECK(read_bytes(quota_root / "snapshot.tsv")->size() <= kMaxBytes);
    return 0;
}

int test_invalid_mutations_are_typed_and_nonmutating(const fs::path& base) {
    const fs::path root = test_root(base, "invalid-mutation") / "analysis";
    ManualAnalysisClock clock(-1);
    auto store = AnalysisStore::open(root, clock);
    CHECK(store->enable().ok());
    const auto generation = store->status().generation;
    const auto before = read_bytes(root / "snapshot.tsv");
    CHECK(store->confirm_pair(
        generation, PairKey{"same", "same"}, 0).failure ==
        AnalysisStoreFailure::InvalidSnapshot);
    CHECK(store->observe(
        generation,
        ObservationKey{
            ObservationKind::REJECTED,
            ObservationReason::UNKNOWN,
            CodeKind::LIU,
            Language::TRADITIONAL,
            std::nullopt,
            std::nullopt,
        },
        0).failure == AnalysisStoreFailure::InvalidSnapshot);
    CHECK(store->note_dropped(generation, -1).failure ==
        AnalysisStoreFailure::InvalidSnapshot);
    CHECK(store->confirm_pair(
        generation, sample_pair(), 0).failure ==
        AnalysisStoreFailure::InvalidSnapshot);
    CHECK(store->snapshot().pairs.empty());
    CHECK(store->snapshot().observations.empty());
    CHECK(read_bytes(root / "snapshot.tsv") == before);
    return 0;
}

int test_open_failure_recovery_generations(const fs::path& base) {
    const fs::path incomplete_root =
        test_root(base, "incomplete-generation-recovery") / "analysis";
    ManualAnalysisClock clock(100);
    auto original = AnalysisStore::open(incomplete_root, clock);
    CHECK(original->enable().ok());
    CHECK(original->disable().ok());
    const auto incomplete_old_generation =
        original->status().generation;
    const auto incomplete_bytes =
        read_bytes(incomplete_root / "snapshot.tsv");
    original.reset();
    CHECK(write_bytes(
        incomplete_root / "snapshot.tsv.tmp",
        "interrupted synthetic stage"));

    auto incomplete = AnalysisStore::open(incomplete_root, clock);
    CHECK(incomplete->status().failure == AnalysisStoreFailure::Incomplete);
    CHECK(incomplete->status().generation == incomplete_old_generation);
    const auto incomplete_clear = incomplete->clear_and_disable();
    CHECK(incomplete_clear.ok());
    CHECK(incomplete_clear.clear_result == ClearResult::CLEARED);
    CHECK(incomplete->status().generation == incomplete_old_generation + 1);
    CHECK(incomplete->enable().ok());
    const auto incomplete_active_generation =
        incomplete->status().generation;
    CHECK(incomplete->confirm_pair(
        incomplete_old_generation,
        sample_pair(),
        200).failure == AnalysisStoreFailure::GenerationMismatch);
    CHECK(incomplete->disable().ok());
    CHECK(incomplete->enable().ok());
    CHECK(incomplete->confirm_pair(
        incomplete_active_generation,
        sample_pair(),
        200).failure == AnalysisStoreFailure::GenerationMismatch);
    incomplete.reset();

    auto incomplete_reopened = AnalysisStore::open(incomplete_root, clock);
    CHECK(incomplete_reopened->status().failure ==
        AnalysisStoreFailure::None);
    CHECK(incomplete_reopened->status().enabled);
    CHECK(incomplete_reopened->confirm_pair(
        incomplete_active_generation,
        sample_pair(),
        200).failure == AnalysisStoreFailure::GenerationMismatch);
    CHECK(read_bytes(incomplete_root / "snapshot.tsv") !=
        incomplete_bytes);

    const fs::path corrupt_root =
        test_root(base, "corrupt-generation-recovery") / "analysis";
    auto corrupt_original = AnalysisStore::open(corrupt_root, clock);
    CHECK(corrupt_original->enable().ok());
    const auto corrupt_old_generation =
        corrupt_original->status().generation;
    corrupt_original.reset();
    CHECK(write_bytes(
        corrupt_root / "snapshot.tsv",
        "LIUKAI_ANALYSIS\t1\nCONTROL\t2\t1\t1\t0\t0\t0\n"));

    auto corrupt = AnalysisStore::open(corrupt_root, clock);
    CHECK(corrupt->status().failure == AnalysisStoreFailure::InvalidContent);
    CHECK(corrupt->status().generation !=
        (std::numeric_limits<std::int64_t>::max)());
    const auto corrupt_clear = corrupt->clear_and_disable();
    CHECK(corrupt_clear.ok());
    CHECK(corrupt_clear.clear_result == ClearResult::CLEARED);
    const auto corrupt_recovered_generation = corrupt->status().generation;
    CHECK(corrupt_recovered_generation > corrupt_old_generation);
    CHECK(corrupt_recovered_generation <
        (std::numeric_limits<std::int64_t>::max)());
    CHECK(corrupt->enable().ok());
    CHECK(corrupt->confirm_pair(
        corrupt_old_generation,
        sample_pair(),
        200).failure == AnalysisStoreFailure::GenerationMismatch);
    CHECK(corrupt->disable().ok());
    CHECK(corrupt->enable().ok());
    CHECK(corrupt->confirm_pair(
        corrupt_recovered_generation,
        sample_pair(),
        200).failure == AnalysisStoreFailure::GenerationMismatch);
    corrupt.reset();

    auto corrupt_reopened = AnalysisStore::open(corrupt_root, clock);
    CHECK(corrupt_reopened->status().failure ==
        AnalysisStoreFailure::None);
    CHECK(corrupt_reopened->status().enabled);
    CHECK(corrupt_reopened->confirm_pair(
        corrupt_old_generation,
        sample_pair(),
        200).failure == AnalysisStoreFailure::GenerationMismatch);
    return 0;
}

int test_generation_barriers_and_extremes(const fs::path& base) {
    const fs::path root = test_root(base, "generation") / "analysis";
    ManualAnalysisClock clock;
    auto store = AnalysisStore::open(root, clock);
    CHECK(store->enable().ok());
    const auto enabled_generation = store->status().generation;
    CHECK(store->disable().ok());
    CHECK(!store->status().enabled);
    CHECK(store->status().generation == enabled_generation + 1);
    CHECK(store->confirm_pair(
        enabled_generation, sample_pair(), 10).failure ==
        AnalysisStoreFailure::GenerationMismatch);
    CHECK(store->confirm_pair(
        store->status().generation, sample_pair(), 10).failure ==
        AnalysisStoreFailure::Disabled);

    CHECK(store->enable().ok());
    CHECK(store->confirm_pair(
        store->status().generation, sample_pair(), 10).ok());
    const auto before_clear = store->status().generation;
    const auto cleared = store->clear_and_disable();
    CHECK(cleared.ok());
    CHECK(cleared.clear_result == ClearResult::CLEARED);
    CHECK(!store->status().enabled);
    CHECK(store->status().generation == before_clear + 1);
    CHECK(store->snapshot().pairs.empty());
    CHECK(store->confirm_pair(
        before_clear, sample_pair(), 10).failure ==
        AnalysisStoreFailure::GenerationMismatch);
    store.reset();

    const fs::path max_root = test_root(base, "generation-max") / "analysis";
    auto max_store = AnalysisStore::open(max_root, clock);
    CHECK(max_store->enable().ok());
    max_store.reset();
    const auto max = (std::numeric_limits<std::int64_t>::max)();
    const AnalysisSnapshot at_limit{
        {ConfirmedPair{sample_pair(), PairCategory::UNKNOWN, 1, 0, 0}},
        {},
        AnalysisControl{true, 1, max, 0, 0, 0},
    };
    CHECK(write_bytes(max_root / "snapshot.tsv", AnalysisCodec::encode(at_limit)));
    auto max_reopened = AnalysisStore::open(max_root, clock);
    CHECK(max_reopened->status().generation == max);
    const auto max_clear = max_reopened->clear_and_disable();
    CHECK(max_clear.ok());
    CHECK(max_clear.clear_result == ClearResult::CLEARED_AT_GENERATION_LIMIT);
    CHECK(max_reopened->status().generation == max);
    CHECK(!max_reopened->status().enabled);
    CHECK(max_reopened->snapshot().pairs.empty());

    const fs::path penultimate_root =
        test_root(base, "generation-penultimate") / "analysis";
    auto penultimate_store = AnalysisStore::open(penultimate_root, clock);
    CHECK(penultimate_store->enable().ok());
    penultimate_store.reset();
    const AnalysisSnapshot penultimate{
        {ConfirmedPair{sample_pair(), PairCategory::UNKNOWN, 1, 0, 0}},
        {},
        AnalysisControl{true, 1, max - 1, 0, 0, 0},
    };
    CHECK(write_bytes(
        penultimate_root / "snapshot.tsv",
        AnalysisCodec::encode(penultimate)));
    auto penultimate_reopened =
        AnalysisStore::open(penultimate_root, clock);
    const auto penultimate_clear =
        penultimate_reopened->clear_and_disable();
    CHECK(penultimate_clear.ok());
    CHECK(penultimate_clear.clear_result == ClearResult::CLEARED);
    CHECK(penultimate_reopened->status().generation == max);
    return 0;
}

int test_disable_and_clear_fail_closed_on_io(const fs::path& base) {
    const fs::path root = test_root(base, "io-failure") / "analysis";
    ManualAnalysisClock clock;
    ScriptedAnalysisIoFaults faults;
    auto store = AnalysisStore::open(root, clock, &faults);
    CHECK(store->enable().ok());
    CHECK(store->confirm_pair(
        store->status().generation, sample_pair(), 100).ok());
    const auto before_bytes = read_bytes(root / "snapshot.tsv");
    faults.fail_next(
        AnalysisIoOperation::ReplaceSnapshot,
        AnalysisStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    const auto revoked_generation = store->status().generation;
    const auto disabled = store->disable();
    CHECK(disabled.failure == AnalysisStoreFailure::PermissionDenied);
    CHECK(!store->status().enabled);
    CHECK(!store->status().collecting);
    CHECK(store->status().generation == revoked_generation + 1);
    CHECK(store->status().platform_result_code ==
        static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    CHECK(read_bytes(root / "snapshot.tsv") == before_bytes);
    CHECK(fs::is_regular_file(root / "snapshot.pending"));
    CHECK(store->confirm_pair(
        store->status().generation, sample_pair(), 200).failure ==
        AnalysisStoreFailure::PermissionDenied);
    store.reset();

    ManualAnalysisClock restarted_clock;
    auto restarted = AnalysisStore::open(root, restarted_clock, &faults);
    CHECK(restarted->status().failure == AnalysisStoreFailure::Incomplete);
    CHECK(!restarted->status().collecting);
    CHECK(restarted->clear_and_disable().ok());
    CHECK(restarted->snapshot().pairs.empty());
    CHECK(restarted->snapshot().observations.empty());
    CHECK(!restarted->status().enabled);
    CHECK(names(root) == std::vector<std::string>{"snapshot.tsv"});

    CHECK(restarted->enable().ok());
    faults.fail_next(
        AnalysisIoOperation::DeletePending,
        AnalysisStoreFailure::DiskFull,
        static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    const auto clear_before_bytes = read_bytes(root / "snapshot.tsv");
    CHECK(!restarted->clear_and_disable().ok());
    CHECK(restarted->status().failure == AnalysisStoreFailure::DiskFull);
    CHECK(!restarted->status().collecting);
    CHECK(clear_before_bytes.has_value());

    const fs::path batch_root = test_root(base, "batch-failure") / "analysis";
    ScriptedAnalysisIoFaults batch_faults;
    auto batch = AnalysisStore::open(batch_root, clock, &batch_faults);
    CHECK(batch->enable().ok());
    batch_faults.fail_next(
        AnalysisIoOperation::ReplaceSnapshot,
        AnalysisStoreFailure::IoError,
        static_cast<std::int32_t>(E_FAIL));
    const auto batch_generation = batch->status().generation;
    CHECK(batch->observe(
        batch_generation, sample_observation(), 300).failure ==
        AnalysisStoreFailure::IoError);
    CHECK(!batch->status().collecting);
    CHECK(batch->status().generation == batch_generation + 1);
    return 0;
}

int test_partial_temp_corruption_and_size_fail_closed(const fs::path& base) {
    const fs::path partial_root = test_root(base, "partial") / "analysis";
    ManualAnalysisClock clock;
    auto partial = AnalysisStore::open(partial_root, clock);
    CHECK(partial->enable().ok());
    CHECK(partial->confirm_pair(
        partial->status().generation, sample_pair(), 10).ok());
    const auto valid_bytes = read_bytes(partial_root / "snapshot.tsv");
    partial.reset();
    CHECK(write_bytes(partial_root / "snapshot.tsv.tmp", "partial synthetic"));
    auto partial_reopen = AnalysisStore::open(partial_root, clock);
    CHECK(partial_reopen->status().failure == AnalysisStoreFailure::Incomplete);
    CHECK(!partial_reopen->status().collecting);
    CHECK(read_bytes(partial_root / "snapshot.tsv") == valid_bytes);
    CHECK(read_bytes(partial_root / "snapshot.tsv.tmp") ==
        std::string("partial synthetic"));

    const fs::path corrupt_root = test_root(base, "corrupt") / "analysis";
    auto corrupt = AnalysisStore::open(corrupt_root, clock);
    CHECK(corrupt->enable().ok());
    corrupt.reset();
    const std::string bad =
        "LIUKAI_ANALYSIS\t1\nCONTROL\t2\t1\t1\t0\t0\t0\n";
    CHECK(write_bytes(corrupt_root / "snapshot.tsv", bad));
    auto corrupt_reopen = AnalysisStore::open(corrupt_root, clock);
    CHECK(corrupt_reopen->status().failure ==
        AnalysisStoreFailure::InvalidContent);
    CHECK(!corrupt_reopen->status().collecting);
    CHECK(read_bytes(corrupt_root / "snapshot.tsv") == bad);
    CHECK(corrupt_reopen->disable().failure ==
        AnalysisStoreFailure::InvalidContent);
    CHECK(read_bytes(corrupt_root / "snapshot.tsv") == bad);

    std::string over(kMaxBytes + 1, 'x');
    CHECK(write_bytes(corrupt_root / "snapshot.tsv", over));
    auto over_reopen = AnalysisStore::open(corrupt_root, clock);
    CHECK(over_reopen->status().failure ==
        AnalysisStoreFailure::InvalidContent);
    CHECK(read_bytes(corrupt_root / "snapshot.tsv") == over);
    return 0;
}

int test_acl_foreign_and_reparse_fail_closed(const fs::path& base) {
    const fs::path broad_root = test_root(base, "broad-acl") / "analysis";
    CHECK(fs::create_directories(broad_root));
    ManualAnalysisClock broad_clock;
    auto store = AnalysisStore::open(broad_root, broad_clock);
    CHECK(store->status().failure == AnalysisStoreFailure::UnsafeAcl);
    CHECK(!store->status().collecting);
    CHECK(names(broad_root).empty());
    CHECK(store->clear_and_disable().failure == AnalysisStoreFailure::UnsafeAcl);
    CHECK(names(broad_root).empty());

    const fs::path widened_root = test_root(base, "widened") / "analysis";
    ManualAnalysisClock clock;
    auto widened = AnalysisStore::open(widened_root, clock);
    CHECK(widened->enable().ok());
    widened.reset();
    CHECK(widen_directory_acl(widened_root));
    auto widened_reopen = AnalysisStore::open(widened_root, clock);
    CHECK(widened_reopen->status().failure == AnalysisStoreFailure::UnsafeAcl);
    CHECK(fs::is_regular_file(widened_root / "snapshot.tsv"));

    const fs::path foreign_root = test_root(base, "foreign") / "analysis";
    auto foreign_store = AnalysisStore::open(foreign_root, clock);
    CHECK(foreign_store->enable().ok());
    foreign_store.reset();
    CHECK(write_bytes(foreign_root / "foreign.txt", "unrelated synthetic"));
    const auto foreign_snapshot = read_bytes(foreign_root / "snapshot.tsv");
    auto foreign_reopen = AnalysisStore::open(foreign_root, clock);
    CHECK(foreign_reopen->status().failure == AnalysisStoreFailure::UnsafePath);
    CHECK(foreign_reopen->clear_and_disable().failure ==
        AnalysisStoreFailure::UnsafePath);
    CHECK(read_bytes(foreign_root / "foreign.txt") ==
        std::string("unrelated synthetic"));
    CHECK(read_bytes(foreign_root / "snapshot.tsv") == foreign_snapshot);

    const fs::path link_root = test_root(base, "reparse") / "analysis";
    auto link_store = AnalysisStore::open(link_root, clock);
    CHECK(link_store->enable().ok());
    link_store.reset();
    const fs::path outside = test_root(base, "outside-link-target");
    CHECK(fs::create_directories(outside));
    CHECK(write_bytes(outside / "sentinel.txt", "outside synthetic"));
    const fs::path final = link_root / "snapshot.tsv";
    std::error_code ignored;
    CHECK(fs::remove(final, ignored));
    CHECK(create_directory_junction(final, outside));
    auto linked_reopen = AnalysisStore::open(link_root, clock);
    CHECK(linked_reopen->status().failure == AnalysisStoreFailure::UnsafePath);
    CHECK(read_bytes(outside / "sentinel.txt") ==
        std::string("outside synthetic"));
    return 0;
}

int stale_controls_rejected(
    AnalysisStore& stale,
    const fs::path& root
) {
    const auto current = read_bytes(root / "snapshot.tsv");
    CHECK(stale.enable().failure == AnalysisStoreFailure::Conflict);
    CHECK(read_bytes(root / "snapshot.tsv") == current);
    CHECK(stale.disable().failure == AnalysisStoreFailure::Conflict);
    CHECK(read_bytes(root / "snapshot.tsv") == current);
    CHECK(stale.clear_and_disable().failure ==
        AnalysisStoreFailure::Conflict);
    CHECK(read_bytes(root / "snapshot.tsv") == current);
    return 0;
}

int test_atomic_rename_refusal_preserves_old_snapshot(const fs::path& base) {
    const fs::path root = test_root(base, "rename-refusal") / "analysis";
    ManualAnalysisClock clock;
    auto store = AnalysisStore::open(root, clock);
    CHECK(store->enable().ok());
    CHECK(store->confirm_pair(
        store->status().generation, sample_pair(), 10).ok());
    const auto before = read_bytes(root / "snapshot.tsv");
    const fs::path final = root / "snapshot.tsv";
    HANDLE locked = CreateFileW(
        final.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    CHECK(locked != INVALID_HANDLE_VALUE);
    const auto result = store->observe(
        store->status().generation, sample_observation(), 20);
    CHECK(!result.ok());
    CHECK(result.failure == AnalysisStoreFailure::PermissionDenied ||
        result.failure == AnalysisStoreFailure::IoError);
    CHECK(!store->status().collecting);
    CHECK(read_bytes(root / "snapshot.tsv") == before);
    CloseHandle(locked);
    CHECK(fs::is_regular_file(root / "snapshot.pending"));
    store.reset();
    auto reopened = AnalysisStore::open(root, clock);
    CHECK(reopened->status().failure == AnalysisStoreFailure::Incomplete);
    return 0;
}

int test_failed_transaction_cannot_cover_new_control(const fs::path& base) {
    const fs::path pending_root =
        test_root(base, "write-pending-stale") / "analysis";
    ManualAnalysisClock clock;
    ScriptedAnalysisIoFaults pending_faults;
    auto first = AnalysisStore::open(pending_root, clock, &pending_faults);
    CHECK(first->enable().ok());
    pending_faults.fail_next(
        AnalysisIoOperation::WritePending,
        AnalysisStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    CHECK(first->confirm_pair(
        first->status().generation,
        PairKey{"stale-wrong", "stale-right"},
        10).failure == AnalysisStoreFailure::PermissionDenied);
    CHECK(names(pending_root) ==
        std::vector<std::string>{"snapshot.tsv"});

    auto second = AnalysisStore::open(pending_root, clock);
    CHECK(second->disable().ok());
    CHECK(second->enable().ok());
    CHECK(second->confirm_pair(
        second->status().generation,
        sample_pair(),
        20).ok());
    CHECK(stale_controls_rejected(*first, pending_root) == 0);

    const fs::path replace_root =
        test_root(base, "replace-snapshot-stale") / "analysis";
    ScriptedAnalysisIoFaults replace_faults;
    auto replace_first =
        AnalysisStore::open(replace_root, clock, &replace_faults);
    CHECK(replace_first->enable().ok());
    replace_faults.fail_next(
        AnalysisIoOperation::ReplaceSnapshot,
        AnalysisStoreFailure::IoError,
        static_cast<std::int32_t>(E_FAIL));
    CHECK(replace_first->confirm_pair(
        replace_first->status().generation,
        PairKey{"stale-wrong", "stale-right"},
        10).failure == AnalysisStoreFailure::IoError);
    CHECK(fs::is_regular_file(replace_root / "snapshot.pending"));

    auto replace_second = AnalysisStore::open(replace_root, clock);
    CHECK(replace_second->status().failure ==
        AnalysisStoreFailure::Incomplete);
    CHECK(replace_second->clear_and_disable().ok());
    CHECK(replace_second->enable().ok());
    CHECK(replace_second->confirm_pair(
        replace_second->status().generation,
        sample_pair(),
        20).ok());
    CHECK(stale_controls_rejected(*replace_first, replace_root) == 0);
    return 0;
}

int test_own_delete_pending_recovery(const fs::path& base) {
    const fs::path root =
        test_root(base, "own-delete-pending-recovery") / "analysis";
    ManualAnalysisClock clock;
    ScriptedAnalysisIoFaults faults;
    auto store = AnalysisStore::open(root, clock, &faults);
    CHECK(store->enable().ok());
    CHECK(store->confirm_pair(
        store->status().generation,
        sample_pair(),
        10).ok());
    faults.fail_next(
        AnalysisIoOperation::DeletePending,
        AnalysisStoreFailure::DiskFull,
        static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    const auto disable_generation = store->status().generation;
    CHECK(store->disable().failure == AnalysisStoreFailure::DiskFull);
    CHECK(fs::is_regular_file(root / "snapshot.pending"));
    CHECK(store->enable().ok());
    CHECK(!fs::exists(root / "snapshot.pending"));
    CHECK(store->status().enabled);
    CHECK(store->status().generation == disable_generation + 1);
    CHECK(store->confirm_pair(
        disable_generation,
        PairKey{"old-wrong", "old-right"},
        20).failure == AnalysisStoreFailure::GenerationMismatch);
    return 0;
}

int test_stale_writer_cannot_cover_control(const fs::path& base) {
    const fs::path root = test_root(base, "stale-writer") / "analysis";
    ManualAnalysisClock clock;
    auto first = AnalysisStore::open(root, clock);
    CHECK(first->enable().ok());
    auto second = AnalysisStore::open(root, clock);
    CHECK(second->status().failure == AnalysisStoreFailure::None);
    CHECK(second->disable().ok());
    const auto durable_bytes = read_bytes(root / "snapshot.tsv");
    const auto durable = second->snapshot();
    CHECK(!durable.control.enabled);

    const auto stale = first->confirm_pair(
        first->status().generation, sample_pair(), 20);
    CHECK(stale.failure == AnalysisStoreFailure::Conflict);
    CHECK(!first->status().collecting);
    CHECK(read_bytes(root / "snapshot.tsv") == durable_bytes);
    first.reset();
    second.reset();

    auto reopened = AnalysisStore::open(root, clock);
    CHECK(reopened->status().failure == AnalysisStoreFailure::None);
    CHECK(!reopened->status().enabled);
    CHECK(reopened->snapshot() == durable);

    const fs::path control_root =
        test_root(base, "stale-control-writer") / "analysis";
    auto stale_control = AnalysisStore::open(control_root, clock);
    CHECK(stale_control->enable().ok());
    auto current_control = AnalysisStore::open(control_root, clock);
    CHECK(current_control->confirm_pair(
        current_control->status().generation,
        sample_pair(),
        20).ok());
    const auto current_control_bytes =
        read_bytes(control_root / "snapshot.tsv");
    const auto rejected_clear = stale_control->clear_and_disable();
    CHECK(rejected_clear.failure == AnalysisStoreFailure::Conflict);
    CHECK(read_bytes(control_root / "snapshot.tsv") ==
        current_control_bytes);
    CHECK(current_control->snapshot().pairs.size() == 1);

    const fs::path enable_root =
        test_root(base, "stale-enable-control") / "analysis";
    auto stale_enable = AnalysisStore::open(enable_root, clock);
    CHECK(stale_enable->enable().ok());
    auto newer_disable = AnalysisStore::open(enable_root, clock);
    CHECK(newer_disable->disable().ok());
    const auto newer_disable_bytes =
        read_bytes(enable_root / "snapshot.tsv");
    CHECK(stale_enable->enable().failure ==
        AnalysisStoreFailure::Conflict);
    CHECK(read_bytes(enable_root / "snapshot.tsv") ==
        newer_disable_bytes);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: analysis-store-tests <sandbox-directory>\n";
        return 2;
    }
    const fs::path base = argv[1];
    std::error_code error;
    fs::create_directories(base, error);
    if (error) {
        std::cerr << "cannot create test sandbox: " << error.message() << '\n';
        return 2;
    }
    const std::vector<std::pair<const char*, int (*)(const fs::path&)>> tests{
        {"fresh root", test_fresh_root_and_default_consent},
        {"enable and round trip", test_enable_pair_round_trip_and_exact_bytes},
        {"typed updates", test_pair_and_observation_updates_are_separate},
        {"TTL drop quota", test_ttl_drop_and_quota_maintenance},
        {"typed invalid mutations", test_invalid_mutations_are_typed_and_nonmutating},
        {"open failure generation recovery", test_open_failure_recovery_generations},
        {"generation barriers", test_generation_barriers_and_extremes},
        {"fail closed IO", test_disable_and_clear_fail_closed_on_io},
        {"partial corruption size", test_partial_temp_corruption_and_size_fail_closed},
        {"ACL foreign reparse", test_acl_foreign_and_reparse_fail_closed},
        {"atomic rename refusal", test_atomic_rename_refusal_preserves_old_snapshot},
        {"failed transaction stale conflict", test_failed_transaction_cannot_cover_new_control},
        {"own delete pending recovery", test_own_delete_pending_recovery},
        {"stale writer conflict", test_stale_writer_cannot_cover_control},
    };
    for (const auto& test : tests) {
        const int result = test.second(base);
        if (result != 0) {
            std::cerr << "failed: " << test.first << '\n';
            return result;
        }
    }
    std::cout << "analysis_store_tests=" << tests.size() << " passed\n";
    return 0;
}
