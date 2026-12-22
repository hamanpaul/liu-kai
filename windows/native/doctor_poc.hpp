#ifndef BOSHIAMY_WINDOWS_DOCTOR_POC_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_POC_HPP

#include "doctor_event.hpp"
#include "doctor_runtime.hpp"
#include "tsf/doctor_transport.hpp"
#include "win32.hpp"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace boshiamy::doctor::poc {

inline constexpr std::uint64_t kMaxEventFileBytes = 4 * 1024 * 1024;
inline constexpr std::uint64_t kStatusIntervalMs = 250;
inline constexpr std::uint64_t kAttachRefreshIntervalMs = 1000;

using CollectorOwnership = DoctorRuntimeOwnership;

/** 先寫到同一資料夾的暫存檔再換上，讀取端不會看到寫到一半的內容。 */
inline bool atomic_write(const std::filesystem::path& path, const std::string& bytes) {
    const std::wstring temporary = path.native() + L".tmp." + std::to_wstring(GetCurrentProcessId());
    auto file = win32::open_file(temporary, GENERIC_WRITE, 0, CREATE_ALWAYS);
    if (!file) return false;
    const bool written = win32::write_all(file.get(), bytes) == ERROR_SUCCESS && FlushFileBuffers(file.get());
    if (CloseHandle(file.release()) && written &&
        MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(temporary.c_str());
    return false;
}

inline bool read_file(const std::filesystem::path& path, std::string* bytes) {
    return win32::read_file(path, std::numeric_limits<std::uint64_t>::max(), bytes) == ERROR_SUCCESS;
}

struct CollectorCounters {
    std::uint64_t events_read = 0;
    std::uint64_t collector_dropped = 0;
    std::uint64_t event_file_bytes = 0;
    std::uint32_t mapping_access_denied = 0;
    std::int32_t event_file_hr = S_OK;
};

struct Attachment {
    DWORD process_id = 0;
    std::uint64_t process_creation = 0;
    std::unique_ptr<ProcessCollectorView> view;
};

inline std::string event_json(const EventRecord& record, std::uint64_t epoch) {
    return doctor_event_detail::write_object([&](const auto& write) {
        write("schemaVersion", record.schema_version);
        write("epoch", epoch);
        write("producerId", record.producer_id);
        write("operationId", record.operation_id);
        write("sequence", record.sequence);
        write("monotonicNs", record.monotonic_ns);
        write("eventCode", record.event_code);
        write("callbackSource", record.callback_source);
        write("scope", record.scope);
        write("resultCode", record.result_code);
        write("durationUs", record.duration_us);
        write("flags", record.flags);
        write("reserved", record.reserved);
    }) + '\n';
}

inline std::string producer_json(const ProcessCollectorView& view, const QueueSnapshot& snapshot) {
    return doctor_event_detail::write_object([&](const auto& write) {
        write("pid", snapshot.process_id);
        write("processCreation", snapshot.process_creation);
        write("producerId", snapshot.producer_id);
        write("hostKind", snapshot.host_kind);
        write("integrityLevelRid", snapshot.integrity_rid);
        write("isAppContainer", snapshot.app_container);
        write("tokenQueryHr", snapshot.token_result_hr);
        write("scopeQueryHr", snapshot.scope_query_hr);
        write("scopeAppPropertyHr", snapshot.scope_app_property_hr);
        write("scopeRequestOuterHr", snapshot.scope_request_outer_hr);
        write("scopeRequestInnerHr", snapshot.scope_request_inner_hr);
        write("scopeRangeHr", snapshot.scope_range_hr);
        write("scopePropertyValueHr", snapshot.scope_property_value_hr);
        write("scopeUnpackHr", snapshot.scope_unpack_hr);
        write("scopeVariantType", snapshot.scope_variant_type);
        write("scopeClass", snapshot.scope_class);
        write("scopeTokenCount", snapshot.scope_token_count);
        write("scopeTruncated", snapshot.scope_truncated);
        write.key("scopeTokens");
        write.text += '[';
        for (std::size_t i = 0; i < snapshot.scope_token_count; ++i) {
            if (i) write.text += ',';
            write.text += std::to_string(snapshot.scope_raw_tokens[i]);
        }
        write.text += ']';
        write("targetValidationHr", view.target_hr());
        write("queueOpenHr", view.mapping_open_hr());
        write("ownerValidationHr", view.owner_hr());
        write("eventsWritten", snapshot.events_written);
        write("queueDropped", snapshot.dropped);
        write("queued", snapshot.queued);
        const auto now = GetTickCount64();
        write("heartbeatAgeMs", now - std::min(now, snapshot.heartbeat_ms));
    });
}

inline std::string status_json(std::uint64_t epoch, const CollectorCounters& counters,
                               const std::vector<Attachment>& attachments, bool owner_recovered, bool alive) {
    std::uint64_t queue_dropped = 0;
    std::string producers;
    for (const auto& attachment : attachments) {
        const auto snapshot = attachment.view->snapshot();
        if (!snapshot.valid) continue;
        queue_dropped += snapshot.dropped;
        producers += (producers.empty() ? "" : ",") + producer_json(*attachment.view, snapshot);
    }
    return doctor_event_detail::write_object([&](const auto& write) {
        write("schemaVersion", 1);
        write("phase", std::string("p0"));
        write("epoch", epoch);
        write("collectorPid", GetCurrentProcessId());
        write("collectorAlive", int{alive});
        write("ownerRecovered", int{owner_recovered});
        write("eventsRead", counters.events_read);
        write("collectorDropped", counters.collector_dropped);
        write("queueDropped", queue_dropped);
        write("eventFileBytes", counters.event_file_bytes);
        write("eventFileHr", counters.event_file_hr);
        write("mappingAccessDenied", counters.mapping_access_denied);
        write.key("producers");
        write.text += '[' + producers + ']';
    });
}

class Collector {
public:
    explicit Collector(std::filesystem::path output) : output_(std::move(output)) {}

    int run() noexcept {
        try {
            if (!output_.is_absolute()) return 2;
            if (!CreateDirectoryW(output_.c_str(), nullptr))
                return GetLastError() == ERROR_ALREADY_EXISTS ? 3 : 2;
            if (!ownership_.try_acquire())
                return ownership_.result() == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) ? 4 : 5;

            std::uint64_t creation = 0;
            if (!detail::process_creation_stamp(&creation))
                creation = static_cast<std::uint64_t>(GetCurrentProcessId()) << 32;
            epoch_ = detail::random_producer_id(creation, GetCurrentProcessId()) ^ GetTickCount64();
            if (epoch_ == 0) epoch_ = 1;

            events_ = win32::open_file(output_ / L"events.jsonl", GENERIC_WRITE, FILE_SHARE_READ, CREATE_NEW);
            if (!events_) return 3;

            std::uint64_t last_status = 0;
            std::uint64_t last_refresh = 0;
            while (GetFileAttributesW((output_ / L"stop.request").c_str()) == INVALID_FILE_ATTRIBUTES) {
                const auto now = GetTickCount64();
                if (now - last_refresh >= kAttachRefreshIntervalMs) {
                    refresh_attachments();
                    last_refresh = now;
                }
                drain();
                if (now - last_status >= kStatusIntervalMs) {
                    write_status(true);
                    last_status = now;
                }
                Sleep(25);
            }
            disable_all();
            drain();
            if (!FlushFileBuffers(events_.get())) counters_.event_file_hr = win32::last_hresult();
            events_.reset();
            return write_status(false) ? 0 : 6;
        } catch (...) {
            disable_all();
            return 7;
        }
    }

private:
    void refresh_attachments() {
        const auto processes = win32::own(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
        if (!processes) return;
        std::set<std::pair<DWORD, std::uint64_t>> current;
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL found = Process32FirstW(processes.get(), &entry); found;
             found = Process32NextW(processes.get(), &entry)) {
            const DWORD process_id = entry.th32ProcessID;
            std::uint64_t creation = 0;
            if (!detail::process_creation_stamp(process_id, &creation)) continue;
            current.emplace(process_id, creation);
            if (std::any_of(attachments_.begin(), attachments_.end(), [&](const Attachment& attachment) {
                    return attachment.process_id == process_id && attachment.process_creation == creation;
                }))
                continue;
            auto view = std::make_unique<ProcessCollectorView>(process_id, creation);
            if (!view->open())
                counters_.mapping_access_denied += view->last_hr() == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
            else if (view->initialize(epoch_, true))
                attachments_.push_back({process_id, creation, std::move(view)});
        }

        const auto ended = std::remove_if(attachments_.begin(), attachments_.end(), [&](const Attachment& attachment) {
            if (current.count({attachment.process_id, attachment.process_creation})) return false;
            attachment.view->disable();
            return true;
        });
        attachments_.erase(ended, attachments_.end());
    }

    void drain() {
        for (const auto& attachment : attachments_) {
            attachment.view->refresh_heartbeat();
            EventRecord record{};
            std::uint64_t epoch = 0;
            for (std::size_t limit = 0; limit < kQueueCapacity * 2; ++limit) {
                if (attachment.view->read(&record, &epoch) != ReadResult::Read) break;
                ++counters_.events_read;
                const auto line = event_json(record, epoch);
                DWORD error = ERROR_FILE_TOO_LARGE;
                if (counters_.event_file_bytes + line.size() <= kMaxEventFileBytes) {
                    error = win32::write_all(events_.get(), line);
                    if (error != ERROR_SUCCESS) counters_.event_file_hr = HRESULT_FROM_WIN32(error);
                }
                if (error == ERROR_SUCCESS) counters_.event_file_bytes += line.size();
                else ++counters_.collector_dropped;
            }
        }
    }

    bool write_status(bool alive) const {
        return atomic_write(output_ / L"status.json", status_json(epoch_, counters_, attachments_,
                                                                  ownership_.recovered_abandoned(), alive));
    }

    void disable_all() noexcept {
        for (const auto& attachment : attachments_) attachment.view->disable();
    }

    std::filesystem::path output_;
    CollectorOwnership ownership_;
    std::uint64_t epoch_ = 0;
    win32::Handle events_;
    std::vector<Attachment> attachments_;
    CollectorCounters counters_;
};

inline int snapshot(const std::filesystem::path& directory) {
    if (!directory.is_absolute()) return 2;
    std::string bytes;
    if (!read_file(directory / L"status.json", &bytes)) return 3;
    return atomic_write(directory / L"snapshot.json", bytes) ? 0 : 4;
}

inline int stop(const std::filesystem::path& directory) {
    if (!directory.is_absolute()) return 2;
    return win32::open_file(directory / L"stop.request", GENERIC_WRITE, 0, CREATE_ALWAYS) ? 0 : 3;
}

inline int access_check(DWORD process_id, std::uint64_t process_creation,
                        const std::filesystem::path& output) noexcept {
    try {
        if (!output.is_absolute()) return 2;
        ProcessCollectorView view(process_id, process_creation, false);
        const bool opened = view.open();
        const auto state = view.snapshot();
        const auto json = doctor_event_detail::write_object([&](const auto& write) {
            write("schemaVersion", 1);
            write("phase", std::string("acl-probe"));
            write("pid", process_id);
            write("processCreation", process_creation);
            write("openHr", view.last_hr());
            write("targetValidationHr", view.target_hr());
            write("mappingOpenHr", view.mapping_open_hr());
            write("ownerValidationHr", view.owner_hr());
            write("opened", int{opened});
            write("producerId", state.valid ? state.producer_id : 0);
        });
        return atomic_write(output, json) ? 0 : 3;
    } catch (...) {
        return 4;
    }
}

enum class CommandKind { None, Collect, Snapshot, Stop, AccessCheck };

struct Command {
    CommandKind kind = CommandKind::None;
    std::filesystem::path output;
    DWORD process_id = 0;
    std::uint64_t process_creation = 0;
};

inline bool is_doctor_argument(const std::wstring& argument) {
    return argument == L"--doctor-collector" || argument == L"--doctor-once" || argument == L"--doctor-probe";
}

inline Command parse(int argc, wchar_t** argv) {
    constexpr std::pair<const wchar_t*, CommandKind> operations[] = {
        {L"collect", CommandKind::Collect},
        {L"snapshot", CommandKind::Snapshot},
        {L"status", CommandKind::Snapshot},
        {L"stop", CommandKind::Stop},
        {L"access-check", CommandKind::AccessCheck},
    };
    const std::vector<std::wstring> arguments(argv, argv + argc);
    if (argc < 2 || !is_doctor_argument(arguments[1])) return {};
    Command command;
    std::size_t next = 2;
    if (arguments[1] == L"--doctor-collector") command.kind = CommandKind::Collect;
    else if (argc > 2) {
        for (const auto& [name, kind] : operations)
            if (arguments[2] == name) command.kind = kind;
        ++next;
    }
    if (command.kind == CommandKind::None) return {};
    for (; next < arguments.size(); next += 2) {
        if (next + 1 == arguments.size()) return {};
        const auto& option = arguments[next];
        const auto& value = arguments[next + 1];
        if (option == L"--output" || option == L"--output-dir") command.output = value;
        else if (option == L"--pid") command.process_id = std::stoul(value, nullptr, 0);
        else if (option == L"--process-creation") command.process_creation = std::stoull(value, nullptr, 0);
        else return {};
    }
    if (command.output.empty() ||
        (command.kind == CommandKind::AccessCheck && (!command.process_id || !command.process_creation)))
        command.kind = CommandKind::None;
    return command;
}

inline int run(int argc, wchar_t** argv) noexcept {
    try {
        const auto command = parse(argc, argv);
        switch (command.kind) {
        case CommandKind::Collect:
            return Collector(command.output).run();
        case CommandKind::Snapshot:
            return snapshot(command.output);
        case CommandKind::Stop:
            return stop(command.output);
        case CommandKind::AccessCheck:
            return access_check(command.process_id, command.process_creation, command.output);
        default:
            return 2;
        }
    } catch (...) {
        return 7;
    }
}

} // namespace boshiamy::doctor::poc

#endif
