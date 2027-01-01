#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>

#include "../doctor_runtime.hpp"
#include "../doctor_store.hpp"
#include "../tsf/doctor_transport.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#define CHECK(value) \
    do { \
        if (!(value)) { \
            std::cerr << #value << " line " << __LINE__ << '\n'; \
            return 1; \
        } \
    } while (false)

using namespace boshiamy::doctor;
namespace fs = std::filesystem;

namespace {

constexpr std::int64_t kStartWallMs = 1'764'057'600'000;
constexpr std::int64_t kStartMonotonicNs = 5'000'000'000;

const DoctorBuildMetadata kBuild{
    "0.1.0-runtime-test",
    "e045f978eb52001abc8b632482a6f4536cbdf2ab",
};

class TempDirectory {
public:
    TempDirectory()
        : base_(fs::weakly_canonical(fs::temp_directory_path())), path_(base_ /
            (L"liu-kai-doctor-runtime-" +
             std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId())) +
             L"-" + std::to_wstring(GetTickCount64()) + L"-" +
             std::to_wstring(counter()))) {
        if (!fs::create_directory(path_)) throw std::runtime_error("Test directory already exists");
    }

    TempDirectory(const TempDirectory &) = delete;
    TempDirectory &operator=(const TempDirectory &) = delete;

    ~TempDirectory() {
        std::error_code ignored;
        const auto resolved = fs::weakly_canonical(path_, ignored);
        if (ignored || resolved.parent_path() != base_ ||
            resolved.filename().wstring().rfind(L"liu-kai-doctor-runtime-", 0) != 0) return;
        fs::remove_all(path_, ignored);
    }

    const fs::path &path() const noexcept { return path_; }

private:
    static volatile LONG64 next() {
        static volatile LONG64 value = 0;
        return InterlockedIncrement64(&value);
    }

    static std::uint64_t counter() {
        return static_cast<std::uint64_t>(next());
    }

    fs::path base_;
    fs::path path_;
};

class ManualDoctorClock final : public DoctorClock {
public:
    explicit ManualDoctorClock(
        std::int64_t wall_ms = kStartWallMs,
        std::int64_t monotonic_ns = kStartMonotonicNs)
        : wall_ms_(wall_ms), monotonic_ns_(monotonic_ns) {}

    std::int64_t wall_utc_ms() const override { return wall_ms_; }
    std::int64_t monotonic_ns() const override { return monotonic_ns_; }

    void advance(std::int64_t milliseconds) {
        wall_ms_ += milliseconds;
        monotonic_ns_ += milliseconds * 1'000'000;
    }

private:
    std::int64_t wall_ms_ = 0;
    std::int64_t monotonic_ns_ = 0;
};

class ScriptedDoctorIoFaults final : public DoctorIoFaults {
public:
    void fail_next(
        DoctorIoOperation operation,
        DoctorStoreFailure failure,
        std::int32_t platform_result_code = 0) {
        pending_[operation].push_back(
            DoctorIoFault{failure, platform_result_code});
    }

    std::optional<DoctorIoFault> before(
        DoctorIoOperation operation) override {
        auto found = pending_.find(operation);
        if (found == pending_.end() || found->second.empty())
            return std::nullopt;
        const auto fault = found->second.front();
        found->second.pop_front();
        return fault;
    }

private:
    std::map<DoctorIoOperation, std::deque<DoctorIoFault>> pending_;
};

static ProcessFacts resource_facts(
    std::uint64_t cpu_100ns,
    std::uint64_t priv,
    std::uint64_t ws,
    bool cpu_ok = true,
    bool priv_ok = true,
    bool ws_ok = true,
    bool exited = false) {
    ProcessFacts facts{};
    facts.exited = exited;
    facts.cpu_ok = cpu_ok;
    facts.priv_ok = priv_ok;
    facts.ws_ok = ws_ok;
    facts.cpu_100ns = cpu_100ns;
    facts.priv = priv;
    facts.ws = ws;
    return facts;
}

class ScriptedProcessFacts {
public:
    ScriptedProcessFacts() { active_ = this; }
    ScriptedProcessFacts(const ScriptedProcessFacts &) = delete;
    ScriptedProcessFacts &operator=(
        const ScriptedProcessFacts &) = delete;
    ~ScriptedProcessFacts() {
        if (active_ == this) active_ = nullptr;
    }

    void set(DWORD process_id, const ProcessFacts &facts) {
        auto &entry = current_[process_id];
        entry.facts = facts;
        entry.present = true;
    }

    void expect_creation(
        DWORD process_id,
        std::uint64_t creation) {
        current_[process_id].creation = creation;
    }

    static ProcessFacts read(HANDLE process) {
        return active_
            ? active_->read_one(process)
            : resource_facts(0, 0, 0, false, false, false);
    }

    bool ok() const { return !unexpected_; }

    std::size_t calls(DWORD process_id) const {
        const auto found = current_.find(process_id);
        return found == current_.end() ? 0 : found->second.calls;
    }

private:
    struct Entry {
        ProcessFacts facts{};
        std::size_t calls = 0;
        std::uint64_t creation = 0;
        bool present = false;
    };

    ProcessFacts read_one(HANDLE process) {
        const DWORD process_id = process
            ? GetProcessId(process)
            : 0;
        auto found = process_id
            ? current_.find(process_id)
            : current_.end();
        if (found == current_.end() || !found->second.present) {
            unexpected_ = true;
            return resource_facts(
                0, 0, 0, false, false, false);
        }
        auto &entry = found->second;
        FILETIME created{}, exited{}, kernel{}, user{};
        ULARGE_INTEGER stamp{};
        if (entry.creation == 0 ||
            !GetProcessTimes(
                process, &created, &exited, &kernel, &user)) {
            unexpected_ = true;
        } else {
            stamp.LowPart = created.dwLowDateTime;
            stamp.HighPart = created.dwHighDateTime;
            if (stamp.QuadPart != entry.creation)
                unexpected_ = true;
        }
        ++entry.calls;
        return entry.facts;
    }

    static inline ScriptedProcessFacts *active_ = nullptr;
    std::map<DWORD, Entry> current_;
    bool unexpected_ = false;
};

class BlockingExportFaults final : public DoctorIoFaults {
public:
    std::optional<DoctorIoFault> before(
        DoctorIoOperation operation) override {
        if (operation == DoctorIoOperation::CreateExport &&
            armed_.exchange(false)) {
            entered_.store(true);
            while (!release_.load()) Sleep(1);
        }
        return std::nullopt;
    }

    void wait_until_entered() const {
        for (int attempt = 0; attempt != 10'000 && !entered_.load(); ++attempt)
            Sleep(1);
    }

    bool entered() const { return entered_.load(); }
    void release() { release_.store(true); }

private:
    std::atomic<bool> armed_{true};
    std::atomic<bool> entered_{false};
    std::atomic<bool> release_{false};
};

static std::string read_bytes(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

static bool write_bytes(const fs::path &path, const std::string &bytes) {
    std::error_code ignored;
    fs::create_directories(path.parent_path(), ignored);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(output);
}

using FileSnapshot = std::map<std::string, std::string>;

static FileSnapshot snapshot_files(const fs::path &root) {
    FileSnapshot result;
    std::error_code error;
    if (!fs::exists(root, error)) return result;
    fs::recursive_directory_iterator current(root, error);
    const fs::recursive_directory_iterator end;
    while (!error && current != end) {
        if (current->is_regular_file(error) && !error) {
            result[current->path().lexically_relative(root).string()] =
                read_bytes(current->path());
        }
        current.increment(error);
    }
    return result;
}

static DoctorEventRecord ordinary_store_event(
    const DoctorStore &store,
    const ManualDoctorClock &clock,
    std::int64_t operation_id,
    std::int64_t sequence) {
    DoctorEventRecord event{};
    event.producer_id = 41;
    event.session_id = 7;
    event.epoch = store.status().epoch;
    event.operation_id = operation_id;
    event.sequence = sequence;
    event.monotonic_ns = clock.monotonic_ns();
    event.wall_utc_ms = clock.wall_utc_ms();
    event.event_code = DoctorEventCode::KeyDown;
    event.callback_source = DoctorCallbackSource::KeyAction;
    event.scope = DoctorInputScope::Ordinary;
    event.phase = DoctorEventPhase::Composition;
    event.result_code = DoctorResultCode::Ok;
    return event;
}

static int seed_pending_clear(
    const fs::path &root,
    ManualDoctorClock &clock) {
    ScriptedDoctorIoFaults faults;
    auto store = DoctorStore::open(root, kBuild, clock,
        DoctorStoreLimits::defaults(), &faults);
    CHECK(store);
    CHECK(store->enable().ok());
    CHECK(store->append(
        ordinary_store_event(*store, clock, 1, 1)).ok());
    faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    CHECK(store->clear().failure == DoctorStoreFailure::ClearIncomplete);
    CHECK(store->status().pending_clear);
    return 0;
}

static EventRecord queue_event(
    const ManualDoctorClock &clock,
    Event event,
    ScopeClass scope,
    std::uint64_t operation_id,
    DoctorCallbackSource source) {
    EventRecord record{};
    record.operation_id = operation_id;
    record.monotonic_ns =
        static_cast<std::uint64_t>(clock.monotonic_ns());
    record.event_code = static_cast<std::uint32_t>(event);
    record.callback_source = static_cast<std::uint32_t>(source);
    record.scope = static_cast<std::uint32_t>(scope);
    record.result_code = static_cast<std::int32_t>(S_OK);
    record.duration_us = 25;
    return record;
}

static std::optional<EventRecord> cold_load_queue_event(
    std::uint64_t start_ns,
    std::uint64_t end_ns,
    std::int32_t result) {
    ColdLoad load{};
    load.start_ns = start_ns;
    load.end_ns = end_ns;
    load.result = result;
    load.state = decltype(load.state)::Pending;
    return make_cold_load_record(load);
}

static std::size_t dictionary_load_count(
    const std::vector<DoctorEventEnvelope> &events) {
    return static_cast<std::size_t>(std::count_if(
        events.begin(), events.end(),
        [](const DoctorEventEnvelope &envelope) {
            return envelope.event.event_code ==
                DoctorEventCode::DictionaryLoad;
        }));
}

static bool decode_store_files(
    const fs::path &root,
    std::vector<DoctorEventEnvelope> *events) {
    events->clear();
    std::vector<fs::path> files;
    std::error_code error;
    const auto records = root / "records";
    if (!fs::exists(records, error) || !fs::is_directory(records, error))
        return !error;

    fs::directory_iterator current(records, error);
    const fs::directory_iterator end;
    while (!error && current != end) {
        const auto name = current->path().filename().string();
        if (current->is_regular_file(error) && !error &&
            name.rfind("doctor-record-", 0) == 0 &&
            name.size() >= 6 &&
            name.substr(name.size() - 6) == ".jsonl") {
            files.push_back(current->path());
        }
        current.increment(error);
    }
    if (error) return false;
    std::sort(files.begin(), files.end());
    for (const auto &file : files) {
        const auto decoded = DoctorEventCodec::decode_jsonl(read_bytes(file));
        if (decoded.failure != DoctorEventFailure::None) return false;
        events->insert(
            events->end(), decoded.events.begin(), decoded.events.end());
    }
    return true;
}

static bool decode_performance_files(
    const fs::path &root,
    std::vector<DoctorPerformanceSample> *samples) {
    samples->clear();
    const auto records = root / "records";
    std::error_code error;
    if (!fs::is_directory(records, error))
        return !error;
    std::vector<fs::path> files;
    for (fs::directory_iterator current(records, error), end;
            !error && current != end;
            current.increment(error)) {
        const auto name = current->path().filename().string();
        if (current->is_regular_file(error) && !error &&
            name.rfind("doctor-performance-", 0) == 0 &&
            name.size() > std::string_view(
                "doctor-performance-.jsonl").size() &&
            name.substr(name.size() - 6) == ".jsonl") {
            files.push_back(current->path());
        }
    }
    if (error) return false;
    std::sort(files.begin(), files.end());
    for (const auto &file : files) {
        const auto decoded =
            DoctorPerformanceCodec::decode_jsonl(read_bytes(file));
        if (decoded.failure != DoctorPerformanceFailure::None)
            return false;
        samples->insert(
            samples->end(),
            decoded.samples.begin(), decoded.samples.end());
    }
    return true;
}

static bool same_performance_sample(
    const DoctorPerformanceSample &left,
    const DoctorPerformanceSample &right) {
    return left.producer_id == right.producer_id &&
        left.session_id == right.session_id &&
        left.epoch == right.epoch &&
        left.sequence == right.sequence &&
        left.monotonic_start_ns == right.monotonic_start_ns &&
        left.monotonic_end_ns == right.monotonic_end_ns &&
        left.wall_utc_ms == right.wall_utc_ms &&
        left.cpu_delta_100ns == right.cpu_delta_100ns &&
        left.private_bytes == right.private_bytes &&
        left.working_set_bytes == right.working_set_bytes &&
        left.missing_mask == right.missing_mask;
}

static bool performance_roundtrips(
    const DoctorPerformanceSample &sample) {
    const auto encoded = DoctorPerformanceCodec::encode_line(sample);
    if (encoded.failure != DoctorPerformanceFailure::None)
        return false;
    const auto decoded =
        DoctorPerformanceCodec::decode_jsonl(encoded.line);
    return decoded.failure == DoctorPerformanceFailure::None &&
        decoded.samples.size() == 1 &&
        same_performance_sample(decoded.samples.front(), sample);
}

static std::vector<DoctorPerformanceSample> samples_for(
    const std::vector<DoctorPerformanceSample> &samples,
    std::int64_t producer_id) {
    std::vector<DoctorPerformanceSample> selected;
    for (const auto &sample : samples)
        if (sample.producer_id == producer_id)
            selected.push_back(sample);
    return selected;
}

static std::string quote(const std::string &value) {
    return "\"" + value + "\"";
}

static bool current_executable(std::string *path) {
    char buffer[MAX_PATH * 4]{};
    const DWORD length =
        GetModuleFileNameA(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (!length || length >= std::size(buffer)) return false;
    path->assign(buffer, length);
    return true;
}

static bool start_helper(
    const std::string &arguments,
    PROCESS_INFORMATION *child) {
    std::string executable;
    if (!current_executable(&executable)) return false;
    const std::string command = quote(executable) + " " + arguments;
    std::vector<char> mutable_command(command.begin(), command.end());
    mutable_command.push_back('\0');
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    return CreateProcessA(
        nullptr,
        mutable_command.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        nullptr,
        &startup,
        child) != FALSE;
}

// The helper creates the file before it writes to it: wait for the contents.
static bool wait_for_file(const fs::path &path, HANDLE process) {
    for (int attempt = 0; attempt != 1'000; ++attempt) {
        std::error_code missing;
        const auto size = fs::file_size(path, missing);
        if (!missing && size != 0) return true;
        if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) return false;
        Sleep(10);
    }
    return false;
}

static void close_child(PROCESS_INFORMATION *child) {
    if (child->hThread) CloseHandle(child->hThread);
    if (child->hProcess) CloseHandle(child->hProcess);
    child->hThread = nullptr;
    child->hProcess = nullptr;
}

static int child_ownership_conflict(int argc, char **argv) {
    if (argc != 3) return 2;
    const fs::path root = argv[2];
    ManualDoctorClock clock;
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(!opened.ok());
    CHECK(!opened.holder);
    CHECK(opened.failure == DoctorStoreFailure::PermissionDenied);
    CHECK(opened.platform_result_code ==
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)));
    CHECK(!opened.recovered_abandoned);
    return 0;
}

static int child_ownership_abandon(int argc, char **argv) {
    if (argc != 4) return 2;
    const fs::path root = argv[2];
    const fs::path ready = argv[3];
    ManualDoctorClock clock;
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    CHECK(opened.holder);
    CHECK(write_bytes(ready, "acquired\n"));
    Sleep(INFINITE);
    return 3;
}

static int child_lifetime_producer(int argc, char **argv) {
    if (argc != 3) return 2;
    ProcessProducer producer;
    CHECK(producer.ensure());
    CHECK(write_bytes(argv[2], std::to_string(producer.process_creation())));
    Sleep(INFINITE);
    return 3;
}

class ProducerProcess {
public:
    explicit ProducerProcess(const fs::path &ready) {
        if (!start_helper("--lifetime-producer " + quote(ready.string()), &process_)) return;
        if (!wait_for_file(ready, process_.hProcess)) return;
        creation_ = std::strtoull(read_bytes(ready).c_str(), nullptr, 10);
    }
    ~ProducerProcess() { stop(); close_child(&process_); }
    ProducerProcess(const ProducerProcess &) = delete;
    ProducerProcess &operator=(const ProducerProcess &) = delete;
    DWORD id() const { return process_.dwProcessId; }
    std::uint64_t creation() const { return creation_; }
    bool valid() const { return process_.hProcess && creation_ != 0; }
    bool stop() {
        if (!process_.hProcess) return false;
        if (WaitForSingleObject(process_.hProcess, 0) == WAIT_OBJECT_0) return true;
        return TerminateProcess(process_.hProcess, 0) &&
            WaitForSingleObject(process_.hProcess, 5'000) == WAIT_OBJECT_0;
    }
private:
    PROCESS_INFORMATION process_{};
    std::uint64_t creation_ = 0;
};

static bool producer_snapshot(
    DWORD process_id,
    std::uint64_t creation,
    QueueSnapshot *snapshot) {
    if (!snapshot) return false;
    ProcessCollectorView view(process_id, creation);
    if (!view.open()) return false;
    *snapshot = view.snapshot();
    return snapshot->valid &&
        snapshot->process_id == process_id &&
        snapshot->process_creation == creation &&
        snapshot->producer_id != 0 &&
        snapshot->producer_id <=
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max());
}

static DoctorRuntimeOpenResult open_resource_runtime(
    const fs::path &root,
    const ManualDoctorClock &clock,
    ProcessFacts (*read_facts)(HANDLE),
    DoctorIoFaults *faults = nullptr,
    std::size_t maximum_attachments =
        DoctorRuntimeHolder::kMaximumAttachments) {
    return DoctorRuntimeHolder::open(
        root,
        kBuild,
        clock,
        DoctorStoreLimits::defaults(),
        faults,
        maximum_attachments,
        read_facts);
}

static DoctorStoreActionResult resource_maintenance(
    DoctorRuntimeHolder &runtime) {
    const auto heartbeat = runtime.heartbeat();
    return heartbeat.ok()
        ? runtime.sample_resources()
        : heartbeat;
}

static bool reserve_unpublished_slot(const ProducerProcess &producer) {
    detail::TargetMappingIdentity identity;
    if (FAILED(detail::process_target_mapping(producer.id(), producer.creation(), true, &identity)))
        return false;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, identity.name.c_str());
    if (!mapping) return false;
    using Queue = ProcessCollectorView::Queue;
    auto *storage = static_cast<Queue::Storage *>(MapViewOfFile(mapping,
        FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, Queue::storage_bytes()));
    if (!storage) { CloseHandle(mapping); return false; }
    // Model a producer terminated after reserving its write index but before
    // publishing the slot sequence. No input payload is fabricated.
    InterlockedIncrement64(&storage->control.write_index);
    const bool pending = Queue(storage).snapshot().queued == 1;
    UnmapViewOfFile(storage);
    CloseHandle(mapping);
    return pending;
}

static int test_health_has_fixed_cadence_without_any_input_source() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    auto opened = DoctorRuntimeHolder::open(root, kBuild, clock);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.heartbeat().ok());
    CHECK(runtime.enable().ok());
    clock.advance(9'999);
    CHECK(runtime.heartbeat().ok());
    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events) && events.empty());
    clock.advance(1);
    CHECK(runtime.heartbeat().ok());
    for (int index = 0; index != 100; ++index) CHECK(runtime.heartbeat().ok());
    CHECK(decode_store_files(root, &events) && events.size() == 1);
    clock.advance(10'000);
    CHECK(runtime.heartbeat().ok());
    CHECK(runtime.disable().ok());
    clock.advance(10'000);
    CHECK(runtime.heartbeat().ok());
    events.clear();
    CHECK(decode_store_files(root, &events) && events.size() == 2);
    for (const auto &envelope : events) {
        const auto &event = envelope.event;
        CHECK(event.event_code == DoctorEventCode::Health);
        CHECK(event.scope == DoctorInputScope::Unknown && event.operation_id == 0);
        CHECK(event.callback_source == DoctorCallbackSource::None);
        CHECK(event.phase == DoctorEventPhase::Health && event.duration_us == 0);
        CHECK(!event.gesture_token && !event.pointer_count && !event.pressed);
        CHECK(!event.drop_count && !event.gap_from_sequence);
    }
    CHECK(events[1].event.sequence == events[0].event.sequence + 1);
    return 0;
}

static int test_resource_sampling_cadence_identity_and_persistence() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    ProcessProducer producer;
    ProducerProcess child(temporary.path() / "resource-child-ready");
    CHECK(producer.ensure() && child.valid());

    QueueSnapshot producer_view{};
    QueueSnapshot child_view{};
    CHECK(producer_snapshot(
        GetCurrentProcessId(), producer.process_creation(), &producer_view));
    CHECK(producer_snapshot(child.id(), child.creation(), &child_view));
    const auto producer_id = static_cast<std::int64_t>(
        producer_view.producer_id);
    const auto child_producer_id = static_cast<std::int64_t>(
        child_view.producer_id);
    CHECK(producer_id !=
        static_cast<std::int64_t>(GetCurrentProcessId()));
    CHECK(child_producer_id !=
        static_cast<std::int64_t>(child.id()));

    ScriptedProcessFacts facts;
    facts.expect_creation(
        GetCurrentProcessId(), producer.process_creation());
    facts.expect_creation(child.id(), child.creation());
    facts.set(GetCurrentProcessId(),
        resource_facts(100, 1'001, 2'001));
    facts.set(child.id(),
        resource_facts(700, 3'001, 4'001));
    auto opened = open_resource_runtime(
        root, clock, &ScriptedProcessFacts::read);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.attach(child.id(), child.creation()).ok());
    CHECK(runtime.enable().ok());
    const auto interval_start = clock.monotonic_ns();
    CHECK(producer.try_write(queue_event(
        clock, Event::Focus, ScopeClass::Unknown, 0,
        DoctorCallbackSource::Dispatch)) == WriteResult::Written);
    CHECK(runtime.drain().ok());

    clock.advance(249);
    CHECK(resource_maintenance(runtime).ok());
    std::vector<DoctorPerformanceSample> samples;
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.empty());

    clock.advance(1);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 2);

    facts.set(GetCurrentProcessId(),
        resource_facts(3'000'100, 1'002, 2'002));
    facts.set(child.id(),
        resource_facts(700, 3'002, 4'002));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 4);

    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events));
    CHECK(events.size() == 1);
    const auto &event = events.front().event;
    CHECK(event.producer_id == producer_id);
    const auto cpu_missing = static_cast<std::uint32_t>(
        DoctorPerformanceMissing::Cpu);

    const auto producer_samples =
        samples_for(samples, producer_id);
    CHECK(producer_samples.size() == 2);
    CHECK(producer_samples[0].sequence == 1);
    CHECK(producer_samples[1].sequence == 2);
    CHECK(producer_samples[0].monotonic_start_ns >= interval_start);
    CHECK(producer_samples[0].monotonic_start_ns <
        producer_samples[0].monotonic_end_ns);
    CHECK(producer_samples[1].monotonic_start_ns >=
        producer_samples[0].monotonic_end_ns);
    CHECK(producer_samples[1].monotonic_start_ns <
        producer_samples[1].monotonic_end_ns);
    CHECK(producer_samples[0].missing_mask == cpu_missing);
    CHECK(producer_samples[0].cpu_delta_100ns == 0);
    CHECK(producer_samples[0].private_bytes == 1'001);
    CHECK(producer_samples[0].working_set_bytes == 2'001);
    CHECK(producer_samples[1].missing_mask == 0);
    CHECK(producer_samples[1].cpu_delta_100ns == 3'000'000);
    CHECK(producer_samples[1].cpu_delta_100ns >
        250LL * 10'000);
    CHECK(producer_samples[1].private_bytes == 1'002);
    CHECK(producer_samples[1].working_set_bytes == 2'002);

    const auto child_samples =
        samples_for(samples, child_producer_id);
    CHECK(child_samples.size() == 2);
    CHECK(child_samples[0].sequence == 1);
    CHECK(child_samples[1].sequence == 2);
    CHECK(child_samples[0].missing_mask == cpu_missing);
    CHECK(child_samples[0].cpu_delta_100ns == 0);
    CHECK(child_samples[0].private_bytes == 3'001);
    CHECK(child_samples[0].working_set_bytes == 4'001);
    CHECK(child_samples[1].missing_mask == 0);
    CHECK(child_samples[1].cpu_delta_100ns == 0);
    CHECK(child_samples[1].private_bytes == 3'002);
    CHECK(child_samples[1].working_set_bytes == 4'002);

    for (const auto &sample : samples) {
        CHECK(sample.session_id == event.session_id);
        CHECK(sample.epoch == event.epoch);
        CHECK(sample.monotonic_start_ns <
            sample.monotonic_end_ns);
        CHECK(performance_roundtrips(sample));
    }
    CHECK(facts.ok());
    CHECK(runtime.attachment_count() == 2);

    opened.holder.reset();
    auto reopened = DoctorStore::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(reopened);
    const auto persisted = reopened->read_performance_samples();
    CHECK(persisted.ok());
    CHECK(persisted.value.size() == samples.size());
    for (std::size_t index = 0;
            index < samples.size(); ++index)
        CHECK(same_performance_sample(
            persisted.value[index], samples[index]));
    return 0;
}

static int test_resource_metric_failures_rebaseline_without_fail_closed() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    ProcessProducer producer;
    CHECK(producer.ensure());
    QueueSnapshot view{};
    CHECK(producer_snapshot(
        GetCurrentProcessId(), producer.process_creation(), &view));
    const auto producer_id =
        static_cast<std::int64_t>(view.producer_id);

    ScriptedProcessFacts facts;
    facts.expect_creation(
        GetCurrentProcessId(), producer.process_creation());
    facts.set(GetCurrentProcessId(),
        resource_facts(100, 11, 21));
    auto opened = open_resource_runtime(
        root, clock, &ScriptedProcessFacts::read);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());

    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    facts.set(GetCurrentProcessId(),
        resource_facts(120, 12, 22, true, false, true));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.status().collecting);

    facts.set(GetCurrentProcessId(),
        resource_facts(150, 13, 23, true, true, false));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.status().collecting);

    facts.set(GetCurrentProcessId(),
        resource_facts(160, 14, 24));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    facts.set(GetCurrentProcessId(),
        resource_facts(999, 15, 25, false, true, true));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.status().collecting);

    facts.set(GetCurrentProcessId(),
        resource_facts(500, 16, 26));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.status().collecting);

    facts.set(GetCurrentProcessId(),
        resource_facts(510, 17, 27));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    facts.set(GetCurrentProcessId(),
        resource_facts(400, 18, 28));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.status().collecting);

    facts.set(GetCurrentProcessId(),
        resource_facts(700, 19, 29));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.status().collecting);

    facts.set(GetCurrentProcessId(),
        resource_facts(700, 20, 30));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    facts.set(GetCurrentProcessId(),
        resource_facts(
            900, 9'999, 9'999, false, false, false));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.status().collecting);

    std::vector<DoctorPerformanceSample> persisted;
    CHECK(decode_performance_files(root, &persisted));
    const auto samples = samples_for(persisted, producer_id);
    CHECK(samples.size() == 11);
    const auto cpu = static_cast<std::uint32_t>(
        DoctorPerformanceMissing::Cpu);
    const auto priv = static_cast<std::uint32_t>(
        DoctorPerformanceMissing::Private);
    const auto ws = static_cast<std::uint32_t>(
        DoctorPerformanceMissing::WorkingSet);
    CHECK(samples[0].missing_mask == cpu);
    CHECK(samples[1].missing_mask == priv);
    CHECK(samples[1].cpu_delta_100ns == 20);
    CHECK(samples[1].private_bytes == 0);
    CHECK(samples[1].working_set_bytes == 22);
    CHECK(samples[2].missing_mask == ws);
    CHECK(samples[2].cpu_delta_100ns == 30);
    CHECK(samples[2].private_bytes == 13);
    CHECK(samples[2].working_set_bytes == 0);
    CHECK(samples[3].missing_mask == 0);
    CHECK(samples[3].cpu_delta_100ns == 10);
    CHECK(samples[4].missing_mask == cpu);
    CHECK(samples[4].cpu_delta_100ns == 0);
    CHECK(samples[4].private_bytes == 15);
    CHECK(samples[4].working_set_bytes == 25);
    CHECK(samples[5].missing_mask == cpu);
    CHECK(samples[5].cpu_delta_100ns == 0);
    CHECK(samples[6].missing_mask == 0);
    CHECK(samples[6].cpu_delta_100ns == 10);
    CHECK(samples[7].missing_mask == cpu);
    CHECK(samples[7].cpu_delta_100ns == 0);
    CHECK(samples[8].missing_mask == 0);
    CHECK(samples[8].cpu_delta_100ns == 300);
    CHECK(samples[9].missing_mask == 0);
    CHECK(samples[9].cpu_delta_100ns == 0);
    CHECK(samples[10].missing_mask == (cpu | priv | ws));
    CHECK(samples[10].cpu_delta_100ns == 0);
    CHECK(samples[10].private_bytes == 0);
    CHECK(samples[10].working_set_bytes == 0);
    for (std::size_t index = 0;
            index < samples.size(); ++index) {
        CHECK(samples[index].sequence ==
            static_cast<std::int64_t>(index + 1));
        CHECK(samples[index].monotonic_start_ns <
            samples[index].monotonic_end_ns);
        CHECK(performance_roundtrips(samples[index]));
        if (index != 0)
            CHECK(samples[index].monotonic_start_ns >=
                samples[index - 1].monotonic_end_ns);
    }
    CHECK(facts.ok());
    return 0;
}

static int test_resource_wrong_creation_rejected_without_query() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    ProducerProcess child(
        temporary.path() / "wrong-creation-ready");
    CHECK(child.valid());
    ScriptedProcessFacts facts;
    facts.expect_creation(child.id(), child.creation());
    facts.set(child.id(),
        resource_facts(100, 1'000, 2'000));
    auto opened = open_resource_runtime(
        root, clock, &ScriptedProcessFacts::read);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    const auto wrong_creation =
        child.creation() ==
            std::numeric_limits<std::uint64_t>::max()
        ? child.creation() - 1
        : child.creation() + 1;
    CHECK(!runtime.attach(child.id(), wrong_creation).ok());
    CHECK(runtime.attachment_count() == 0);
    CHECK(facts.calls(child.id()) == 0);
    CHECK(runtime.enable().ok());
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    std::vector<DoctorPerformanceSample> samples;
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.empty());
    CHECK(facts.calls(child.id()) == 0);
    CHECK(facts.ok());
    CHECK(runtime.status().collecting);
    return 0;
}

static int test_attachment_capacity_reclaims_exited_producers() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    auto opened = DoctorRuntimeHolder::open(temporary.path() / "store", kBuild,
        clock, DoctorStoreLimits::defaults(), nullptr, 2);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.enable().ok());
    ProducerProcess first(temporary.path() / "ready-first");
    ProducerProcess second(temporary.path() / "ready-second");
    ProducerProcess third(temporary.path() / "ready-third");
    CHECK(first.valid() && second.valid() && third.valid());
    CHECK(runtime.attach(first.id(), first.creation()).ok());
    CHECK(runtime.attach(second.id(), second.creation()).ok());
    CHECK(runtime.attach(first.id(), first.creation()).ok());
    CHECK(runtime.attachment_count() == 2);
    const auto full = runtime.attach(third.id(), third.creation());
    CHECK(!full.ok());
    CHECK(full.platform_result_code == static_cast<std::int32_t>(
        HRESULT_FROM_WIN32(ERROR_TOO_MANY_OPEN_FILES)));
    CHECK(runtime.status().collecting && runtime.status().producer_limit_reached);
    CHECK(reserve_unpublished_slot(first));
    CHECK(first.stop());
    CHECK(runtime.drain().ok());
    CHECK(runtime.attachment_count() == 1);
    CHECK(!runtime.status().producer_limit_reached);
    CHECK(runtime.attach(third.id(), third.creation()).ok());
    CHECK(third.stop());
    CHECK(runtime.drain().ok());
    for (int index = 0; index != 8; ++index) {
        ProducerProcess transient(temporary.path() / ("ready-churn-" + std::to_string(index)));
        CHECK(transient.valid());
        CHECK(runtime.attach(transient.id(), transient.creation()).ok());
        CHECK(runtime.attachment_count() == 2);
        CHECK(transient.stop());
        CHECK(runtime.drain().ok());
        CHECK(runtime.attachment_count() == 1);
    }
    CHECK(runtime.disable().ok());
    return 0;
}

static int test_resource_drain_persists_exited_tail_before_reap() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    ProducerProcess child(
        temporary.path() / "resource-drain-ready");
    CHECK(child.valid());
    QueueSnapshot view{};
    CHECK(producer_snapshot(child.id(), child.creation(), &view));
    const auto producer_id =
        static_cast<std::int64_t>(view.producer_id);
    ScriptedProcessFacts facts;
    facts.expect_creation(child.id(), child.creation());
    facts.set(child.id(),
        resource_facts(100, 1'000, 2'000));
    auto opened = open_resource_runtime(
        root, clock, &ScriptedProcessFacts::read);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(child.id(), child.creation()).ok());
    CHECK(runtime.enable().ok());
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    std::vector<DoctorPerformanceSample> samples;
    CHECK(decode_performance_files(root, &samples));
    auto child_samples = samples_for(samples, producer_id);
    CHECK(child_samples.size() == 1);
    const auto first = child_samples.front();
    CHECK(child.stop());
    facts.set(child.id(),
        resource_facts(
            1'000, 9'000, 8'000,
            true, true, true, true));
    clock.advance(1);
    CHECK(runtime.drain().ok());
    CHECK(runtime.attachment_count() == 0);
    CHECK(decode_performance_files(root, &samples));
    child_samples = samples_for(samples, producer_id);
    CHECK(child_samples.size() == 2);
    const auto &tail = child_samples[1];
    const auto all_missing =
        static_cast<std::uint32_t>(
            DoctorPerformanceMissing::Cpu) |
        static_cast<std::uint32_t>(
            DoctorPerformanceMissing::Private) |
        static_cast<std::uint32_t>(
            DoctorPerformanceMissing::WorkingSet);
    CHECK(tail.producer_id == first.producer_id);
    CHECK(tail.session_id == first.session_id);
    CHECK(tail.epoch == first.epoch);
    CHECK(tail.sequence == first.sequence + 1);
    CHECK(tail.monotonic_start_ns == first.monotonic_end_ns);
    CHECK(tail.monotonic_end_ns == clock.monotonic_ns());
    CHECK(tail.monotonic_start_ns < tail.monotonic_end_ns);
    CHECK(tail.missing_mask == all_missing);
    CHECK(tail.cpu_delta_100ns == 0);
    CHECK(tail.private_bytes == 0);
    CHECK(tail.working_set_bytes == 0);
    CHECK(performance_roundtrips(tail));

    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(runtime.attachment_count() == 0);
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples_for(samples, producer_id).size() == 2);
    CHECK(facts.ok());
    return 0;
}

static int test_resource_attach_persists_exited_tail_before_reap() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    ProducerProcess child(
        temporary.path() / "resource-attach-ready");
    ProcessProducer next_producer;
    CHECK(child.valid());
    CHECK(next_producer.ensure());
    QueueSnapshot child_view{};
    QueueSnapshot next_view{};
    CHECK(producer_snapshot(
        child.id(), child.creation(), &child_view));
    CHECK(producer_snapshot(
        GetCurrentProcessId(),
        next_producer.process_creation(), &next_view));
    const auto child_producer_id =
        static_cast<std::int64_t>(child_view.producer_id);
    const auto next_producer_id =
        static_cast<std::int64_t>(next_view.producer_id);

    ScriptedProcessFacts facts;
    facts.expect_creation(child.id(), child.creation());
    facts.expect_creation(
        GetCurrentProcessId(),
        next_producer.process_creation());
    facts.set(child.id(),
        resource_facts(100, 1'000, 2'000));
    facts.set(GetCurrentProcessId(),
        resource_facts(500, 3'000, 4'000));
    auto opened = open_resource_runtime(
        root, clock, &ScriptedProcessFacts::read);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(child.id(), child.creation()).ok());
    CHECK(runtime.enable().ok());
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    std::vector<DoctorPerformanceSample> samples;
    CHECK(decode_performance_files(root, &samples));
    auto child_samples =
        samples_for(samples, child_producer_id);
    CHECK(child_samples.size() == 1);
    const auto first = child_samples.front();
    CHECK(child.stop());
    facts.set(child.id(),
        resource_facts(
            1'000, 9'000, 8'000,
            true, true, true, true));
    clock.advance(1);
    CHECK(runtime.attach(
        GetCurrentProcessId(),
        next_producer.process_creation()).ok());
    CHECK(runtime.attachment_count() == 1);
    CHECK(decode_performance_files(root, &samples));
    child_samples = samples_for(samples, child_producer_id);
    CHECK(child_samples.size() == 2);
    const auto &tail = child_samples[1];
    const auto all_missing =
        static_cast<std::uint32_t>(
            DoctorPerformanceMissing::Cpu) |
        static_cast<std::uint32_t>(
            DoctorPerformanceMissing::Private) |
        static_cast<std::uint32_t>(
            DoctorPerformanceMissing::WorkingSet);
    CHECK(tail.producer_id == first.producer_id);
    CHECK(tail.session_id == first.session_id);
    CHECK(tail.epoch == first.epoch);
    CHECK(tail.sequence == first.sequence + 1);
    CHECK(tail.monotonic_start_ns == first.monotonic_end_ns);
    CHECK(tail.monotonic_end_ns == clock.monotonic_ns());
    CHECK(tail.missing_mask == all_missing);

    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples_for(samples, child_producer_id).size() == 2);
    const auto next_samples =
        samples_for(samples, next_producer_id);
    CHECK(next_samples.size() == 1);
    CHECK(next_samples.front().sequence == 1);
    CHECK(next_samples.front().is_missing(
        DoctorPerformanceMissing::Cpu));
    CHECK(next_samples.front().cpu_delta_100ns == 0);
    CHECK(next_samples.front().session_id == tail.session_id);
    CHECK(next_samples.front().epoch == tail.epoch);
    CHECK(facts.ok());
    return 0;
}

static int test_resource_disable_enable_and_clear_lifecycle() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    ScriptedDoctorIoFaults faults;
    ProcessProducer producer;
    CHECK(producer.ensure());
    QueueSnapshot view{};
    CHECK(producer_snapshot(
        GetCurrentProcessId(), producer.process_creation(), &view));
    const auto producer_id =
        static_cast<std::int64_t>(view.producer_id);
    ScriptedProcessFacts facts;
    facts.expect_creation(
        GetCurrentProcessId(), producer.process_creation());
    facts.set(GetCurrentProcessId(),
        resource_facts(100, 1'000, 2'000));
    auto opened = open_resource_runtime(
        root, clock, &ScriptedProcessFacts::read, &faults);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());
    const auto original_epoch = runtime.status().epoch;
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    std::vector<DoctorPerformanceSample> samples;
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 1);
    const auto original = samples.front();
    CHECK(original.sequence == 1);
    CHECK(original.is_missing(DoctorPerformanceMissing::Cpu));

    CHECK(runtime.disable().ok());
    CHECK(!runtime.status().enabled);
    CHECK(!runtime.status().collecting);
    facts.set(GetCurrentProcessId(),
        resource_facts(900, 3'000, 4'000));
    clock.advance(5'000);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 1);

    CHECK(runtime.enable().ok());
    CHECK(runtime.status().epoch == original_epoch);
    const auto resumed_at = clock.monotonic_ns();
    clock.advance(249);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 1);
    clock.advance(1);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 2);
    const auto resumed_samples =
        samples_for(samples, producer_id);
    CHECK(resumed_samples.size() == 2);
    CHECK(same_performance_sample(
        resumed_samples.front(), original));
    CHECK(resumed_samples[1].epoch == original_epoch);
    CHECK(resumed_samples[1].sequence >
        resumed_samples[0].sequence);
    CHECK(resumed_samples[1].sequence == 2);
    CHECK(resumed_samples[1].monotonic_start_ns >= resumed_at);
    CHECK(resumed_samples[1].monotonic_start_ns >
        original.monotonic_end_ns);
    CHECK(resumed_samples[1].is_missing(
        DoctorPerformanceMissing::Cpu));
    CHECK(resumed_samples[1].cpu_delta_100ns == 0);

    faults.fail_next(
        DoctorIoOperation::DeleteOldRecord,
        DoctorStoreFailure::PermissionDenied,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)));
    CHECK(runtime.clear().failure ==
        DoctorStoreFailure::ClearIncomplete);
    const auto pending = runtime.status();
    CHECK(pending.pending_clear);
    CHECK(pending.enabled);
    CHECK(!pending.collecting);
    CHECK(pending.failure == DoctorStoreFailure::ClearIncomplete);
    CHECK(pending.epoch == original_epoch + 1);
    clock.advance(1'000);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 2);

    CHECK(runtime.clear().ok());
    CHECK(!runtime.status().pending_clear);
    CHECK(runtime.status().collecting);
    CHECK(runtime.status().epoch == original_epoch + 1);
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.empty());

    facts.set(GetCurrentProcessId(),
        resource_facts(2'000, 5'000, 6'000));
    const auto cleared_at = clock.monotonic_ns();
    clock.advance(249);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.empty());
    clock.advance(1);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 1);
    CHECK(samples.front().producer_id == producer_id);
    CHECK(samples.front().epoch == original_epoch + 1);
    CHECK(samples.front().sequence == 1);
    CHECK(samples.front().monotonic_start_ns >= cleared_at);
    CHECK(samples.front().is_missing(
        DoctorPerformanceMissing::Cpu));
    CHECK(samples.front().cpu_delta_100ns == 0);
    CHECK(samples.front().private_bytes == 5'000);
    CHECK(samples.front().working_set_bytes == 6'000);
    CHECK(performance_roundtrips(samples.front()));
    CHECK(facts.ok());
    return 0;
}

static int test_resource_append_fault_recovery_advances_only_on_success() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    const auto root = temporary.path() / "store";
    ScriptedDoctorIoFaults faults;
    ProcessProducer producer;
    CHECK(producer.ensure());
    QueueSnapshot view{};
    CHECK(producer_snapshot(
        GetCurrentProcessId(), producer.process_creation(), &view));
    const auto producer_id =
        static_cast<std::int64_t>(view.producer_id);
    ScriptedProcessFacts facts;
    facts.expect_creation(
        GetCurrentProcessId(), producer.process_creation());
    facts.set(GetCurrentProcessId(),
        resource_facts(100, 1'000, 2'000));
    auto opened = open_resource_runtime(
        root, clock, &ScriptedProcessFacts::read, &faults);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());

    std::vector<DoctorPerformanceSample> samples;
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 1);
    const auto first = samples.front();

    facts.set(GetCurrentProcessId(),
        resource_facts(500, 9'999, 8'888));
    faults.fail_next(
        DoctorIoOperation::AppendRecord,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    clock.advance(250);
    const auto failed_interval_end = clock.monotonic_ns();
    const auto failed = resource_maintenance(runtime);
    CHECK(failed.failure == DoctorStoreFailure::DiskFull);
    const auto failed_status = runtime.status();
    CHECK(failed_status.enabled);
    CHECK(!failed_status.collecting);
    CHECK(failed_status.failure == DoctorStoreFailure::DiskFull);
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 1);
    CHECK(same_performance_sample(samples.front(), first));

    facts.set(GetCurrentProcessId(),
        resource_facts(700, 3'000, 4'000));
    CHECK(runtime.enable().ok());
    CHECK(runtime.status().collecting);
    const auto recovered_at = clock.monotonic_ns();
    CHECK(recovered_at == failed_interval_end);
    clock.advance(249);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 1);
    clock.advance(1);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 2);
    const auto recovered = samples.back();
    CHECK(recovered.producer_id == producer_id);
    CHECK(recovered.epoch == first.epoch);
    CHECK(recovered.sequence == first.sequence + 1);
    CHECK(recovered.sequence == 2);
    CHECK(recovered.monotonic_start_ns >= recovered_at);
    CHECK(recovered.monotonic_end_ns > failed_interval_end);
    CHECK(recovered.is_missing(DoctorPerformanceMissing::Cpu));
    CHECK(recovered.cpu_delta_100ns == 0);
    CHECK(recovered.private_bytes == 3'000);
    CHECK(recovered.working_set_bytes == 4'000);

    facts.set(GetCurrentProcessId(),
        resource_facts(710, 3'001, 4'001));
    clock.advance(250);
    CHECK(resource_maintenance(runtime).ok());
    CHECK(decode_performance_files(root, &samples));
    CHECK(samples.size() == 3);
    const auto &delta = samples.back();
    CHECK(delta.sequence == 3);
    CHECK(delta.missing_mask == 0);
    CHECK(delta.cpu_delta_100ns == 10);
    CHECK(delta.monotonic_start_ns ==
        recovered.monotonic_end_ns);
    CHECK(delta.private_bytes == 3'001);
    CHECK(delta.working_set_bytes == 4'001);
    CHECK(std::none_of(
        samples.begin(), samples.end(), [&](const auto &sample) {
            return sample.monotonic_end_ns == failed_interval_end ||
                sample.private_bytes == 9'999 ||
                sample.working_set_bytes == 8'888;
        }));
    for (const auto &sample : samples)
        CHECK(performance_roundtrips(sample));
    CHECK(runtime.status().collecting);
    CHECK(facts.ok());
    return 0;
}

static int test_writer_ownership_is_global_and_precedes_store_open() {
    TempDirectory temporary;
    const std::wstring user_sid = L"S-1-5-21-runtime-owner";
    const auto first_name = DoctorRuntimeOwnership::mutex_name(user_sid);
    const auto second_name =
        DoctorRuntimeOwnership::mutex_name(user_sid + L"-other");
    CHECK(first_name.rfind(L"Global\\", 0) == 0);
    CHECK(first_name.find(user_sid) != std::wstring::npos);
    CHECK(first_name != second_name);

    const fs::path conflict_root = temporary.path() / "conflict-store";
    ManualDoctorClock seed_clock;
    CHECK(seed_pending_clear(conflict_root, seed_clock) == 0);
    const auto before = snapshot_files(conflict_root);
    CHECK(!before.empty());

    const fs::path owner_root = temporary.path() / "owner-store";
    ManualDoctorClock owner_clock;
    auto owner = DoctorRuntimeHolder::open(
        owner_root, kBuild, owner_clock, DoctorStoreLimits::defaults());
    CHECK(owner.ok());

    PROCESS_INFORMATION child{};
    CHECK(start_helper(
        "--ownership-conflict " + quote(conflict_root.string()), &child));
    const bool exited =
        WaitForSingleObject(child.hProcess, 10'000) == WAIT_OBJECT_0;
    if (!exited) {
        TerminateProcess(child.hProcess, 0xfeedbeefUL);
        WaitForSingleObject(child.hProcess, 10'000);
        close_child(&child);
        CHECK(exited);
    }
    DWORD exit_code = 0xffffffffUL;
    CHECK(GetExitCodeProcess(child.hProcess, &exit_code));
    close_child(&child);
    CHECK(exit_code == 0);
    CHECK(snapshot_files(conflict_root) == before);
    return 0;
}

static int test_abandoned_same_user_mutex_is_recovered() {
    TempDirectory temporary;
    const auto root = temporary.path() / "abandoned-store";
    const auto ready = temporary.path() / "helper-ready.txt";
    PROCESS_INFORMATION child{};
    CHECK(start_helper(
        "--ownership-abandon " + quote(root.string()) + " " +
            quote(ready.string()),
        &child));
    const bool ready_file_created = wait_for_file(ready, child.hProcess);
    if (!ready_file_created) {
        TerminateProcess(child.hProcess, 0xfeedbeefUL);
        WaitForSingleObject(child.hProcess, 10'000);
        close_child(&child);
        CHECK(ready_file_created);
    }
    // Keep the kernel object alive after its owner's last process handle closes.
    std::wstring own_sid;
    CHECK(detail::own_user_sid(&own_sid));
    HANDLE retained = OpenMutexW(READ_CONTROL | SYNCHRONIZE, FALSE,
        DoctorRuntimeOwnership::mutex_name(own_sid).c_str());
    CHECK(retained != nullptr);
    CHECK(TerminateProcess(child.hProcess, 0xfeedbeefUL));
    CHECK(WaitForSingleObject(child.hProcess, 10'000) == WAIT_OBJECT_0);
    close_child(&child);

    ManualDoctorClock clock;
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    CHECK(opened.holder);
    CHECK(opened.recovered_abandoned);
    CHECK(!opened.holder->status().enabled);
    CloseHandle(retained);
    return 0;
}

static int test_low_label_writer_object_is_rejected_before_store_open() {
    TempDirectory temporary;
    std::wstring own_sid;
    CHECK(detail::own_user_sid(&own_sid));
    ManualDoctorClock clock;
    auto legitimate = DoctorRuntimeHolder::open(temporary.path() / "original",
        kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(legitimate.ok());
    HANDLE spoofed = OpenMutexW(READ_CONTROL | WRITE_OWNER | SYNCHRONIZE, FALSE,
        DoctorRuntimeOwnership::mutex_name(own_sid).c_str());
    CHECK(spoofed != nullptr);
    legitimate.holder.reset();
    PSECURITY_DESCRIPTOR security = nullptr;
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"S:(ML;;NW;;;LW)",
        SDDL_REVISION_1, &security, nullptr));
    PACL labels = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    CHECK(GetSecurityDescriptorSacl(security, &present, &labels, &defaulted) && present);
    CHECK(SetSecurityInfo(spoofed, SE_KERNEL_OBJECT, LABEL_SECURITY_INFORMATION,
        nullptr, nullptr, nullptr, labels) == ERROR_SUCCESS);
    LocalFree(security);
    // Only the mandatory label changed; the real owner's protected DACL is intact.
    PSECURITY_DESCRIPTOR readback = nullptr;
    CHECK(GetSecurityInfo(spoofed, SE_KERNEL_OBJECT, LABEL_SECURITY_INFORMATION,
        nullptr, nullptr, nullptr, &labels, &readback) == ERROR_SUCCESS);
    CHECK(labels && labels->AceCount == 1);
    void* raw_ace = nullptr;
    CHECK(GetAce(labels, 0, &raw_ace));
    const auto* ace = static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(raw_ace);
    CHECK(ace->Header.AceType == SYSTEM_MANDATORY_LABEL_ACE_TYPE);
    CHECK(*GetSidSubAuthority(const_cast<DWORD*>(&ace->SidStart), 0) == SECURITY_MANDATORY_LOW_RID);
    LocalFree(readback);
    const auto root = temporary.path() / "untouched-store";
    auto opened = DoctorRuntimeHolder::open(root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(!opened.ok());
    CHECK(!fs::exists(root));
    CloseHandle(spoofed);
    return 0;
}

static int test_off_commands_accept_numbers_without_enabling() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(!runtime.status().enabled);
    CHECK(!runtime.status().collecting);

    constexpr std::int64_t selected = 1'764'057'599'000;
    constexpr std::int64_t before = 12'345;
    constexpr std::int64_t after = 6'789;
    const auto snapshot = runtime.prepare(selected, before, after);
    CHECK(snapshot.ok());
    const auto archive = read_bytes(snapshot.value.archive);
    CHECK(archive.find(
        "\"selectedIssueTimeMs\":" + std::to_string(selected)) !=
        std::string::npos);
    CHECK(archive.find("\"beforeMs\":" + std::to_string(before)) !=
        std::string::npos);
    CHECK(archive.find("\"afterMs\":" + std::to_string(after)) !=
        std::string::npos);
    const auto preview = runtime.preview(snapshot.value);
    CHECK(preview.ok());
    CHECK(preview.value.epoch == snapshot.value.epoch);
    CHECK(!runtime.status().enabled);

    const auto destination = temporary.path() / "off-save.zip";
    CHECK(runtime.save(snapshot.value, destination).ok());
    CHECK(read_bytes(destination) == archive);
    CHECK(!fs::exists(snapshot.value.archive));
    CHECK(!runtime.status().enabled);

    const auto cancelled = runtime.prepare(
        clock.wall_utc_ms(), 1'000, 1'000);
    CHECK(cancelled.ok());
    CHECK(runtime.cancel(cancelled.value).ok());
    CHECK(!fs::exists(cancelled.value.archive));
    CHECK(!runtime.status().enabled);

    CHECK(runtime.prepare(-1, 0, 0).failure ==
        DoctorStoreFailure::InvalidSchema);
    const auto old_epoch = runtime.status().epoch;
    CHECK(runtime.clear().ok());
    CHECK(runtime.status().epoch == old_epoch + 1);
    CHECK(!runtime.status().enabled);
    CHECK(!runtime.status().collecting);
    return 0;
}

static int test_queue_drain_uses_canonical_codec_and_suppresses_private_input() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    ProcessProducer producer;
    CHECK(producer.ensure());
    const auto raw_producer_id = producer.producer_id();

    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());
    const auto ordinary_operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(ordinary_operation != 0);
    CHECK(producer.begin_per_key_operation(ScopeClass::Sensitive) == 0);
    CHECK(producer.begin_per_key_operation(ScopeClass::Unknown) == 0);

    CHECK(producer.try_write(queue_event(
        clock, Event::Focus, ScopeClass::Unknown, 901,
        DoctorCallbackSource::Dispatch)) == WriteResult::Written);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        ordinary_operation, DoctorCallbackSource::KeyAction)) ==
        WriteResult::Written);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Sensitive, 902,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Unknown, 903,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(runtime.drain().ok());
    CHECK(runtime.status().collecting);
    opened.holder.reset();

    auto persisted = DoctorStore::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(persisted);
    CHECK(persisted->status().enabled);
    persisted.reset();

    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events));
    CHECK(events.size() == 2);
    for (const auto &envelope : events) {
        CHECK(envelope.build.version == kBuild.version);
        CHECK(envelope.build.source_commit == kBuild.source_commit);
        const auto &event = envelope.event;
        CHECK(event.producer_id > 0);
        CHECK(static_cast<std::uint64_t>(event.producer_id) <=
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max()));
        CHECK(event.session_id > 0);
    }

    const auto masked_producer =
        static_cast<std::int64_t>(
            raw_producer_id &
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max()));
    CHECK(masked_producer > 0);
    CHECK(events[0].event.producer_id == masked_producer);
    CHECK(events[1].event.producer_id == masked_producer);
    DWORD session_id = 0;
    CHECK(ProcessIdToSessionId(GetCurrentProcessId(), &session_id));
    CHECK(events[0].event.session_id ==
        static_cast<std::int64_t>(session_id));
    CHECK(events[0].event.event_code == DoctorEventCode::Focus);
    CHECK(events[0].event.operation_id == 0);
    CHECK(events[0].event.callback_source == DoctorCallbackSource::None);
    CHECK(events[0].event.phase == DoctorEventPhase::Lifecycle);
    CHECK(events[1].event.event_code == DoctorEventCode::KeyDown);
    CHECK(events[1].event.operation_id ==
        static_cast<std::int64_t>(ordinary_operation));
    CHECK(events[1].event.callback_source ==
        DoctorCallbackSource::KeyAction);
    CHECK(events[1].event.scope == DoctorInputScope::Ordinary);
    return 0;
}

static EventRecord edit_event(
    const ManualDoctorClock &clock, Event event, ScopeClass scope,
    std::uint64_t operation, std::int32_t result) {
    auto record = queue_event(
        clock, event, scope, operation, DoctorCallbackSource::SlotForward);
    record.result_code = result;
    return record;
}

static int test_only_ordinary_applied_failure_is_remembered_and_taken_once() {
    TempDirectory temporary;
    ManualDoctorClock clock;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        temporary.path() / "store", kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());
    const auto operation = producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(operation != 0);
    const auto failed = static_cast<std::int32_t>(E_FAIL);
    const auto drain = [&](const EventRecord &record) {
        CHECK(producer.try_write(record) == WriteResult::Written);
        CHECK(runtime.drain().ok());
        return 0;
    };

    // 沒有任何失敗時沒有資料。
    CHECK(!runtime.take_edit_failure());
    // 只有 EditRequest 失敗不算。
    CHECK(drain(edit_event(clock, Event::EditRequest, ScopeClass::Ordinary, operation, failed)) == 0);
    CHECK(!runtime.take_edit_failure());
    // EditApplied 成功、被拒絕（Rejected）或無法使用都不算。
    CHECK(drain(edit_event(clock, Event::EditApplied, ScopeClass::Ordinary, operation, S_OK)) == 0);
    CHECK(drain(edit_event(clock, Event::EditApplied, ScopeClass::Ordinary, operation, E_ABORT)) == 0);
    CHECK(drain(edit_event(clock, Event::EditApplied, ScopeClass::Ordinary, operation, E_NOTIMPL)) == 0);
    // 敏感欄位的事件不會被收集，也就不會被記住。
    CHECK(drain(edit_event(clock, Event::EditApplied, ScopeClass::Sensitive, 77, failed)) == 0);
    CHECK(!runtime.take_edit_failure());
    // 其他事件的失敗不算。
    CHECK(drain(edit_event(clock, Event::KeyDown, ScopeClass::Ordinary, operation, failed)) == 0);
    CHECK(!runtime.take_edit_failure());

    // Ordinary + EditApplied + Failed 會被記住，取出即清除；較新的取代較舊的。
    clock.advance(5);
    CHECK(drain(edit_event(clock, Event::EditApplied, ScopeClass::Ordinary, operation,
                           static_cast<std::int32_t>(E_UNEXPECTED))) == 0);
    const auto wall = clock.wall_utc_ms();
    clock.advance(5);
    CHECK(drain(edit_event(clock, Event::EditApplied, ScopeClass::Ordinary, operation, failed)) == 0);
    const auto taken = runtime.take_edit_failure();
    CHECK(taken);
    CHECK(taken->result == failed);
    CHECK(taken->time_ms > wall);
    CHECK(!runtime.take_edit_failure());

    // 資料期次換過（清除資料）後，舊的失敗不再回報。
    CHECK(drain(edit_event(clock, Event::EditApplied, ScopeClass::Ordinary, operation, failed)) == 0);
    CHECK(runtime.clear().ok());
    CHECK(!runtime.take_edit_failure());
    return 0;
}

static int check_dictionary_load_mapping(
    const fs::path &root,
    std::int32_t platform_result,
    DoctorResultCode expected_result) {
    ManualDoctorClock clock;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(),
        producer.process_creation()).ok());
    CHECK(runtime.enable().ok());

    clock.advance(1);
    const auto start_ns =
        static_cast<std::uint64_t>(clock.monotonic_ns());
    clock.advance(2);
    const auto end_ns =
        static_cast<std::uint64_t>(clock.monotonic_ns());
    const auto record = cold_load_queue_event(
        start_ns, end_ns, platform_result);
    CHECK(record);
    CHECK(record->monotonic_ns == end_ns);
    CHECK(record->duration_us == 2000);
    CHECK(producer.try_write(*record) == WriteResult::Written);

    clock.advance(7);
    const auto drain_wall_ms = clock.wall_utc_ms();
    const auto drain_monotonic_ns = clock.monotonic_ns();
    CHECK(runtime.drain().ok());
    CHECK(runtime.status().collecting);
    opened.holder.reset();

    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events));
    CHECK(events.size() == 1);
    CHECK(dictionary_load_count(events) == 1);
    const auto &event = events.front().event;
    CHECK(event.event_code == DoctorEventCode::DictionaryLoad);
    CHECK(event.scope == DoctorInputScope::Unknown);
    CHECK(event.phase == DoctorEventPhase::Health);
    CHECK(event.operation_id == 0);
    CHECK(event.callback_source == DoctorCallbackSource::None);
    CHECK(event.mode == DoctorEventMode::None);
    CHECK(!event.focus);
    CHECK(!event.handled);
    CHECK(event.monotonic_ns ==
        static_cast<std::int64_t>(end_ns));
    CHECK(event.duration_us == 2000);
    CHECK(event.result_code == expected_result);
    if (platform_result == static_cast<std::int32_t>(S_OK)) {
        CHECK(!event.platform_result_code);
    } else {
        CHECK(platform_result ==
            static_cast<std::int32_t>(E_FAIL));
        CHECK(event.platform_result_code);
        CHECK(*event.platform_result_code ==
            static_cast<std::int32_t>(E_FAIL));
    }
    const auto projected_wall_ms =
        drain_wall_ms -
        (drain_monotonic_ns -
            static_cast<std::int64_t>(end_ns)) / 1'000'000;
    const auto wall_error = event.wall_utc_ms >= projected_wall_ms
        ? event.wall_utc_ms - projected_wall_ms
        : projected_wall_ms - event.wall_utc_ms;
    CHECK(wall_error <= 1);
    return 0;
}

static int test_dictionary_load_mapping_and_gate() {
    TempDirectory temporary;
    CHECK(check_dictionary_load_mapping(
        temporary.path() / "successful-store",
        static_cast<std::int32_t>(S_OK),
        DoctorResultCode::Ok) == 0);
    CHECK(check_dictionary_load_mapping(
        temporary.path() / "failed-store",
        static_cast<std::int32_t>(E_FAIL),
        DoctorResultCode::Failed) == 0);

    const auto root = temporary.path() / "gated-store";
    ManualDoctorClock clock;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(),
        producer.process_creation()).ok());

    const auto pre_enable_end_ns =
        static_cast<std::uint64_t>(
            clock.monotonic_ns() - 1'000'000);
    const auto pre_enable_start_ns =
        pre_enable_end_ns - 1'000'000;
    const auto pre_enable = cold_load_queue_event(
        pre_enable_start_ns, pre_enable_end_ns,
        static_cast<std::int32_t>(S_OK));
    CHECK(pre_enable);
    CHECK(!runtime.status().enabled);
    CHECK(runtime.enable().ok());
    CHECK(producer.try_write(*pre_enable) ==
        WriteResult::Written);
    CHECK(runtime.drain().ok());
    CHECK(runtime.status().collecting);
    {
        std::vector<DoctorEventEnvelope> events;
        CHECK(decode_store_files(root, &events));
        CHECK(dictionary_load_count(events) == 0);
    }

    clock.advance(5);
    const auto pre_clear_start_ns =
        static_cast<std::uint64_t>(clock.monotonic_ns());
    clock.advance(2);
    const auto pre_clear_end_ns =
        static_cast<std::uint64_t>(clock.monotonic_ns());
    const auto pre_clear = cold_load_queue_event(
        pre_clear_start_ns, pre_clear_end_ns,
        static_cast<std::int32_t>(S_OK));
    CHECK(pre_clear);
    clock.advance(1);
    const auto old_epoch = runtime.status().epoch;
    CHECK(runtime.clear().ok());
    CHECK(runtime.status().collecting);
    CHECK(runtime.status().epoch == old_epoch + 1);
    CHECK(producer.try_write(*pre_clear) ==
        WriteResult::Written);

    clock.advance(4);
    const auto post_clear_start_ns =
        static_cast<std::uint64_t>(clock.monotonic_ns());
    clock.advance(2);
    const auto post_clear_end_ns =
        static_cast<std::uint64_t>(clock.monotonic_ns());
    auto canonical = cold_load_queue_event(
        post_clear_start_ns, post_clear_end_ns,
        static_cast<std::int32_t>(S_OK));
    CHECK(canonical);
    auto ordinary = *canonical;
    ordinary.scope =
        static_cast<std::uint32_t>(ScopeClass::Ordinary);
    CHECK(producer.try_write(ordinary) ==
        WriteResult::Written);
    auto sensitive = *canonical;
    sensitive.scope =
        static_cast<std::uint32_t>(ScopeClass::Sensitive);
    CHECK(producer.try_write(sensitive) ==
        WriteResult::Written);
    auto malformed = *canonical;
    malformed.operation_id = 777;
    malformed.callback_source =
        static_cast<std::uint32_t>(
            DoctorCallbackSource::KeyAction);
    malformed.flags =
        doctor_runtime_detail::kFocusFlag |
        doctor_runtime_detail::kEngineFlag |
        doctor_runtime_detail::kHandledFlag;
    CHECK(producer.try_write(malformed) ==
        WriteResult::Written);

    const auto operation =
        producer.begin_per_key_operation(
            ScopeClass::Ordinary);
    CHECK(operation != 0);
    auto unrelated = queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        operation, DoctorCallbackSource::KeyAction);
    unrelated.flags =
        doctor_runtime_detail::kFocusFlag |
        doctor_runtime_detail::kEngineFlag |
        doctor_runtime_detail::kEnglishFlag |
        doctor_runtime_detail::kHandledFlag;
    CHECK(producer.try_write(unrelated) ==
        WriteResult::Written);
    CHECK(runtime.drain().ok());
    CHECK(runtime.status().collecting);
    opened.holder.reset();

    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events));
    CHECK(dictionary_load_count(events) == 0);
    CHECK(events.size() == 1);
    const auto &event = events.front().event;
    CHECK(event.event_code == DoctorEventCode::KeyDown);
    CHECK(event.scope == DoctorInputScope::Ordinary);
    CHECK(event.phase == DoctorEventPhase::Composition);
    CHECK(event.callback_source ==
        DoctorCallbackSource::KeyAction);
    CHECK(event.operation_id ==
        static_cast<std::int64_t>(operation));
    CHECK(event.mode == DoctorEventMode::English);
    CHECK(event.focus);
    CHECK(event.handled);
    return 0;
}

static int test_phase_events_share_operation_and_mapping() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());

    const auto operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(operation != 0);
    const std::vector<std::pair<Event, DoctorEventPhase>> phases{
        {Event::EngineAction, DoctorEventPhase::Composition},
        {Event::CandidateUpdate, DoctorEventPhase::Candidate},
        {Event::CandidatePublish, DoctorEventPhase::Candidate},
        {Event::SettingsReload, DoctorEventPhase::Lifecycle},
    };
    for (std::size_t index = 0; index < phases.size(); ++index) {
        auto record = queue_event(
            clock, phases[index].first, ScopeClass::Ordinary,
            operation, DoctorCallbackSource::None);
        record.flags =
            doctor_runtime_detail::kFocusFlag |
            doctor_runtime_detail::kEngineFlag;
        CHECK(producer.try_write(record) == WriteResult::Written);
        clock.advance(index == 0 ? 0 : 1);
    }
    for (const auto &phase : phases) {
        for (const auto scope : {ScopeClass::Unknown,
                                 ScopeClass::Sensitive}) {
            auto record = queue_event(
                clock, phase.first, scope, 0, DoctorCallbackSource::None);
            record.flags = 0;
            CHECK(producer.try_write(record) == WriteResult::Written);
        }
    }
    CHECK(runtime.drain().ok());
    opened.holder.reset();

    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events));
    CHECK(events.size() == phases.size());
    for (std::size_t index = 0; index < phases.size(); ++index) {
        CHECK(events[index].event.event_code ==
            static_cast<DoctorEventCode>(phases[index].first));
        CHECK(events[index].event.phase == phases[index].second);
        CHECK(events[index].event.operation_id ==
            static_cast<std::int64_t>(operation));
    }
    CHECK(events[0].event.callback_source ==
        DoctorCallbackSource::KeyAction);
    CHECK(events[1].event.callback_source ==
        DoctorCallbackSource::SlotForward);
    CHECK(events[2].event.callback_source ==
        DoctorCallbackSource::Dispatch);
    CHECK(events[3].event.callback_source ==
        DoctorCallbackSource::None);
    CHECK(sizeof(EventRecord) == 64);
    return 0;
}

static int test_disable_discards_pending_queue_and_preserves_history() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());

    const auto first_operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary, first_operation,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(runtime.drain().ok());

    const auto discarded_operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary, discarded_operation,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(runtime.disable().ok());
    CHECK(!runtime.status().enabled);
    CHECK(!runtime.status().collecting);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        producer.begin_per_key_operation(ScopeClass::Ordinary),
        DoctorCallbackSource::KeyAction)) == WriteResult::Disabled);

    CHECK(runtime.enable().ok());
    CHECK(runtime.drain().ok());
    const auto resumed_operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary, resumed_operation,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(runtime.drain().ok());
    opened.holder.reset();

    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events));
    CHECK(events.size() == 2);
    CHECK(events[0].event.operation_id ==
        static_cast<std::int64_t>(first_operation));
    CHECK(events[1].event.operation_id ==
        static_cast<std::int64_t>(resumed_operation));
    CHECK(std::none_of(events.begin(), events.end(), [&](const auto &envelope) {
        return envelope.event.operation_id ==
            static_cast<std::int64_t>(discarded_operation);
    }));
    return 0;
}

static int test_export_snapshot_is_immutable_and_clear_invalidates_old_handle() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());

    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        producer.begin_per_key_operation(ScopeClass::Ordinary),
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(runtime.drain().ok());
    const auto immutable = runtime.prepare(
        clock.wall_utc_ms(), 1'000, 1'000);
    CHECK(immutable.ok());
    const auto immutable_bytes = read_bytes(immutable.value.archive);
    CHECK(runtime.preview(immutable.value).ok());

    clock.advance(10);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        producer.begin_per_key_operation(ScopeClass::Ordinary),
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(runtime.drain().ok());
    CHECK(read_bytes(immutable.value.archive) == immutable_bytes);
    CHECK(runtime.preview(immutable.value).value.record_count == 1);
    CHECK(read_bytes(immutable.value.archive) == immutable_bytes);
    const auto saved = temporary.path() / "selected-output.zip";
    CHECK(runtime.save(immutable.value, saved).ok());
    CHECK(read_bytes(saved) == immutable_bytes);

    const auto stale = runtime.prepare(
        clock.wall_utc_ms(), 10'000, 10'000);
    CHECK(stale.ok());
    const auto stale_operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary, stale_operation,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    const auto old_epoch = runtime.status().epoch;
    CHECK(runtime.clear().ok());
    CHECK(runtime.status().enabled);
    CHECK(runtime.status().collecting);
    CHECK(runtime.status().epoch == old_epoch + 1);
    CHECK(!fs::exists(stale.value.archive));

    const auto current_operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary, current_operation,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);
    CHECK(runtime.drain().ok());

    const auto guarded_destination = temporary.path() / "must-stay.zip";
    CHECK(write_bytes(guarded_destination, "destination sentinel"));
    CHECK(runtime.preview(stale.value).failure ==
        DoctorStoreFailure::EpochMismatch);
    CHECK(runtime.save(stale.value, guarded_destination).failure ==
        DoctorStoreFailure::EpochMismatch);
    CHECK(read_bytes(guarded_destination) == "destination sentinel");

    opened.holder.reset();
    std::vector<DoctorEventEnvelope> events;
    CHECK(decode_store_files(root, &events));
    CHECK(events.size() == 1);
    CHECK(events[0].event.epoch == old_epoch + 1);
    CHECK(events[0].event.operation_id ==
        static_cast<std::int64_t>(current_operation));
    CHECK(events[0].event.operation_id !=
        static_cast<std::int64_t>(stale_operation));
    return 0;
}

static int test_clear_failure_stays_fail_closed_and_discards_queue() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    ScriptedDoctorIoFaults faults;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults(), &faults);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());
    const auto discarded_operation =
        producer.begin_per_key_operation(ScopeClass::Ordinary);
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary, discarded_operation,
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);

    faults.fail_next(
        DoctorIoOperation::CommitEpoch,
        DoctorStoreFailure::IoError,
        static_cast<std::int32_t>(E_FAIL));
    CHECK(runtime.clear().failure == DoctorStoreFailure::EpochCommitFailed);
    auto failed = runtime.status();
    CHECK(!failed.enabled);
    CHECK(!failed.collecting);
    CHECK(!failed.pending_clear);
    CHECK(failed.failure == DoctorStoreFailure::EpochCommitFailed);
    CHECK(failed.platform_result_code ==
        static_cast<std::int32_t>(E_FAIL));
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        producer.begin_per_key_operation(ScopeClass::Ordinary),
        DoctorCallbackSource::KeyAction)) == WriteResult::Disabled);
    CHECK(runtime.drain().ok());

    CHECK(runtime.clear().ok());
    CHECK(!runtime.status().enabled);
    CHECK(!runtime.status().collecting);
    opened.holder.reset();

    auto reopened = DoctorStore::open(
        root, kBuild, clock, DoctorStoreLimits::defaults());
    CHECK(reopened);
    CHECK(!reopened->status().enabled);
    CHECK(reopened->read_records().ok());
    CHECK(reopened->read_records().value.empty());
    return 0;
}

static int test_interrupted_writer_failure_is_visible_and_fail_closed() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    ScriptedDoctorIoFaults faults;
    ProcessProducer producer;
    CHECK(producer.ensure());
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults(), &faults);
    CHECK(opened.ok());
    auto &runtime = *opened.holder;
    CHECK(runtime.attach(
        GetCurrentProcessId(), producer.process_creation()).ok());
    CHECK(runtime.enable().ok());
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        producer.begin_per_key_operation(ScopeClass::Ordinary),
        DoctorCallbackSource::KeyAction)) == WriteResult::Written);

    faults.fail_next(
        DoctorIoOperation::AppendRecord,
        DoctorStoreFailure::DiskFull,
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    const auto drained = runtime.drain();
    CHECK(drained.failure == DoctorStoreFailure::DiskFull);
    const auto status = runtime.status();
    CHECK(status.enabled);
    CHECK(!status.collecting);
    CHECK(status.failure == DoctorStoreFailure::DiskFull);
    CHECK(status.platform_result_code ==
        static_cast<std::int32_t>(
            HRESULT_FROM_WIN32(ERROR_DISK_FULL)));
    CHECK(producer.try_write(queue_event(
        clock, Event::KeyDown, ScopeClass::Ordinary,
        producer.begin_per_key_operation(ScopeClass::Ordinary),
        DoctorCallbackSource::KeyAction)) == WriteResult::Disabled);
    return 0;
}

static int test_all_handler_commands_are_serialized_by_the_holder() {
    TempDirectory temporary;
    const auto root = temporary.path() / "store";
    ManualDoctorClock clock;
    BlockingExportFaults faults;
    auto opened = DoctorRuntimeHolder::open(
        root, kBuild, clock, DoctorStoreLimits::defaults(), &faults);
    CHECK(opened.ok());

    std::atomic<bool> prepare_finished{false};
    std::atomic<int> prepare_result{1};
    std::thread prepare_thread([&] {
        const auto result = opened.holder->prepare(
            clock.wall_utc_ms(), 1'000, 1'000);
        prepare_result.store(result.ok() ? 0 : 1);
        prepare_finished.store(true);
    });
    faults.wait_until_entered();
    const bool prepare_entered = faults.entered();
    if (!prepare_entered) {
        faults.release();
        prepare_thread.join();
        CHECK(prepare_entered);
    }
    const bool prepare_still_blocked = !prepare_finished.load();
    if (!prepare_still_blocked) {
        faults.release();
        prepare_thread.join();
        CHECK(prepare_still_blocked);
    }

    std::atomic<bool> clear_started{false};
    std::atomic<bool> clear_finished{false};
    std::atomic<int> clear_result{1};
    std::thread clear_thread([&] {
        clear_started.store(true);
        const auto result = opened.holder->clear();
        clear_result.store(result.ok() ? 0 : 1);
        clear_finished.store(true);
    });
    while (!clear_started.load()) Sleep(1);
    for (int attempt = 0;
            attempt != 100 && !clear_finished.load();
            ++attempt)
        Sleep(10);
    const bool clear_waited = !clear_finished.load();

    faults.release();
    prepare_thread.join();
    clear_thread.join();
    CHECK(clear_waited);
    CHECK(prepare_finished.load());
    CHECK(clear_finished.load());
    CHECK(prepare_result.load() == 0);
    CHECK(clear_result.load() == 0);
    return 0;
}

struct TestCase {
    const char *name;
    int (*run)();
};

constexpr TestCase kTests[] = {
    {"fixed-health-without-input", test_health_has_fixed_cadence_without_any_input_source},
    {
        "resources-cadence-identity",
        test_resource_sampling_cadence_identity_and_persistence,
    },
    {
        "resources-metric-failures",
        test_resource_metric_failures_rebaseline_without_fail_closed,
    },
    {
        "resources-wrong-creation",
        test_resource_wrong_creation_rejected_without_query,
    },
    {"bounded-producer-lifetime", test_attachment_capacity_reclaims_exited_producers},
    {
        "resources-drain-exited-tail",
        test_resource_drain_persists_exited_tail_before_reap,
    },
    {
        "resources-attach-exited-tail",
        test_resource_attach_persists_exited_tail_before_reap,
    },
    {
        "resources-disable-enable-clear",
        test_resource_disable_enable_and_clear_lifecycle,
    },
    {
        "resources-append-recovery",
        test_resource_append_fault_recovery_advances_only_on_success,
    },
    {
        "writer-ownership-global-conflict",
        test_writer_ownership_is_global_and_precedes_store_open,
    },
    {
        "writer-ownership-abandoned",
        test_abandoned_same_user_mutex_is_recovered,
    },
    {
        "off-commands",
        test_off_commands_accept_numbers_without_enabling,
    },
    {
        "writer-ownership-label",
        test_low_label_writer_object_is_rejected_before_store_open,
    },
    {
        "queue-canonical-drain",
        test_queue_drain_uses_canonical_codec_and_suppresses_private_input,
    },
    {
        "dictionary-load-mapping-gate",
        test_dictionary_load_mapping_and_gate,
    },
    {"phase-event-mapping", test_phase_events_share_operation_and_mapping},
    {"edit-failure-remembered-once", test_only_ordinary_applied_failure_is_remembered_and_taken_once},
    {
        "disable-discards-queue",
        test_disable_discards_pending_queue_and_preserves_history,
    },
    {
        "export-and-clear-epoch",
        test_export_snapshot_is_immutable_and_clear_invalidates_old_handle,
    },
    {
        "clear-failure",
        test_clear_failure_stays_fail_closed_and_discards_queue,
    },
    {
        "interrupted-status",
        test_interrupted_writer_failure_is_visible_and_fail_closed,
    },
    {
        "handler-serialization",
        test_all_handler_commands_are_serialized_by_the_holder,
    },
};

} // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::string(argv[1]) == "--lifetime-producer")
        return child_lifetime_producer(argc, argv);
    if (argc > 1 &&
        std::string(argv[1]) == "--ownership-conflict") {
        return child_ownership_conflict(argc, argv);
    }
    if (argc > 1 &&
        std::string(argv[1]) == "--ownership-abandon") {
        return child_ownership_abandon(argc, argv);
    }
    if (argc > 2) return 2;

    const std::string selected = argc == 2 ? argv[1] : std::string();
    bool found = selected.empty();
    for (const auto &test : kTests) {
        if (!selected.empty() && selected != test.name) continue;
        found = true;
        const int result = test.run();
        if (result != 0) {
            std::cerr << "FAILED: " << test.name << '\n';
            return result;
        }
        std::cout << "PASS: " << test.name << '\n';
    }
    if (!found) {
        std::cerr << "Unknown runtime test case: " << selected << '\n';
        return 2;
    }
    return 0;
}
