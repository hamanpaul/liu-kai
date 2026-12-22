#ifndef BOSHIAMY_TSF_RUNTIME_DIAGNOSTICS_HPP
#define BOSHIAMY_TSF_RUNTIME_DIAGNOSTICS_HPP

#include "../win32.hpp"

#include <charconv>
#include <cstdio>
#include <mutex>

namespace boshiamy::runtime_diagnostics {

// Legacy, explicit marker-file journal for standalone development tools.
// The TSF Service does not call Journal: Doctor transport is the input-path
// contract and avoids callback I/O, mutexes and host COM queries.
inline constexpr wchar_t kMarkerName[] = L"tsf-diagnostics.enabled";
inline constexpr std::string_view kMarkerMagic = "LIUKAI_TSF_DIAGNOSTICS_V1";
inline constexpr std::uint32_t kMaxEvents = 512;
inline constexpr std::int64_t kMaxMarkerLifetimeSeconds = 24 * 60 * 60;

enum class Event : std::uint32_t {
    Created = 1,
    ActivateBegin,
    ActivateEnd,
    KeySinkAdvice,
    Focus,
    TestDown,
    KeyDown,
    EditRequest,
    EditApplied,
    Deactivate,
    ExtendedInterfaceQuery,
    ShiftTestUp,
    ShiftUp
};

enum class HostKind : std::uint32_t { Other, WindowsTerminal, Conhost, Code };

enum class WriteResult { Written, Disabled, LimitReached, IoError };

// Every field is numeric. Callers choose only fixed enum values; this record
// intentionally has no string, text, key, path, or window-title surface.
struct Record {
    Event event = Event::Created;
    HostKind host_kind = HostKind::Other;
    std::uint32_t activation_flags = 0;
    // Last activation call: 0=none, 1=legacy Activate, 2=ActivateEx.
    // Keep the callback argument separate from GetActiveFlags observations.
    std::uint32_t activation_entry_point = 0;
    std::uint32_t activation_argument_flags = 0;
    std::uint32_t context_dynamic_flags = 0;
    std::uint32_t context_static_flags = 0;
    std::uint32_t has_focus = 0;
    std::int32_t keyboard_disabled = -1;
    std::int32_t empty_context = -1;
    std::int32_t result_hr = E_PENDING;
    // For EditRequest, result_hr/session_hr preserve the outer request and
    // edit-session callback results. Context observations stay separate.
    std::int32_t session_hr = E_PENDING;
    std::int32_t context_status_hr = E_PENDING;
    std::int32_t active_flags_hr = E_PENDING;
    std::uint32_t engine_loaded = 0;
    std::uint32_t mode_english = 0;
    std::uint32_t composing = 0;
    std::uint32_t eaten = 0;
};

namespace detail {

inline std::uint64_t ticks(const FILETIME& time) noexcept {
    return static_cast<std::uint64_t>(time.dwHighDateTime) << 32 | time.dwLowDateTime;
}

inline std::int64_t utc_now_seconds() noexcept {
    constexpr std::uint64_t unix_epoch_ticks = 116444736000000000ULL;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return static_cast<std::int64_t>((ticks(now) - unix_epoch_ticks) / 10000000);
}

/** 標記檔只有兩行：識別字串與到期的 Unix 秒數；到期時間不可超過一天。 */
inline bool valid_marker(const std::wstring& directory) {
    char buffer[159];
    DWORD bytes = 0;
    const auto file = win32::open_file(directory + L"\\" + kMarkerName, GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING);
    if (!file || !ReadFile(file.get(), buffer, sizeof(buffer), &bytes, nullptr)) return false;
    std::string_view text(buffer, bytes);
    text = text.substr(0, text.find_last_not_of("\r\n") + 1);
    const auto newline = text.find_first_of("\r\n");
    if (newline == text.npos || text.substr(0, newline) != kMarkerMagic) return false;
    text.remove_prefix(text.find_first_not_of("\r\n", newline));
    std::int64_t expiry = 0;
    const char* const end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, expiry);
    const std::int64_t now = utc_now_seconds();
    return parsed.ec == std::errc{} && parsed.ptr == end && expiry > now && expiry - now <= kMaxMarkerLifetimeSeconds;
}

/** 檔名帶程序建立時間，PID 重複使用時不會接到舊檔後面。 */
inline std::wstring event_file_path(const std::wstring& directory) {
    FILETIME created{}, exited{}, kernel{}, user{};
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    return directory + L"\\tsf-diagnostics-" + std::to_wstring(ticks(created)) + L"-" +
        std::to_wstring(GetCurrentProcessId()) + L".jsonl";
}

inline bool valid(const Record& r) noexcept {
    return r.event >= Event::Created && r.event <= Event::ShiftUp && r.host_kind <= HostKind::Code &&
        r.keyboard_disabled >= -1 && r.keyboard_disabled <= 1 && r.empty_context >= -1 && r.empty_context <= 1 &&
        (r.has_focus | r.engine_loaded | r.mode_english | r.composing | r.eaten) <= 1 && r.activation_entry_point <= 2;
}

} // namespace detail

class Journal final {
    std::mutex mutex_;
    std::wstring directory_;
    std::uint32_t written_ = 0;

public:
    /** 標記的期限一律以寫入當下的時間判斷，第二個參數只為既有呼叫端保留。 */
    explicit Journal(const std::wstring& directory, std::int64_t) : directory_(directory) {}

    bool enabled() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return written_ < kMaxEvents && detail::valid_marker(directory_);
    }

    WriteResult write(const Record& r) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!detail::valid_marker(directory_)) return WriteResult::Disabled;
        if (written_ >= kMaxEvents) return WriteResult::LimitReached;
        if (!detail::valid(r)) return WriteResult::IoError;
        char line[768];
        const int length = std::snprintf(line, sizeof(line),
            "{\"event\":%u,\"pid\":%lu,\"tid\":%lu,\"hostKind\":%u,\"activationFlags\":%u,"
            "\"activationEntryPoint\":%u,\"activationArgumentFlags\":%u,"
            "\"contextDynamicFlags\":%u,\"contextStaticFlags\":%u,\"hasFocus\":%u,\"keyboardDisabled\":%d,"
            "\"emptyContext\":%d,\"resultHr\":%d,\"sessionHr\":%d,\"contextStatusHr\":%d,"
            "\"activeFlagsHr\":%d,\"engineLoaded\":%u,"
            "\"modeEnglish\":%u,\"composing\":%u,\"eaten\":%u}\n",
            static_cast<unsigned>(r.event), GetCurrentProcessId(), GetCurrentThreadId(),
            static_cast<unsigned>(r.host_kind), r.activation_flags, r.activation_entry_point,
            r.activation_argument_flags, r.context_dynamic_flags, r.context_static_flags, r.has_focus,
            r.keyboard_disabled, r.empty_context, r.result_hr, r.session_hr, r.context_status_hr, r.active_flags_hr,
            r.engine_loaded, r.mode_english, r.composing, r.eaten);
        const auto file = win32::open_file(detail::event_file_path(directory_), FILE_APPEND_DATA,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_ALWAYS);
        if (!file || win32::write_all(file.get(), std::string_view(line, length)) != ERROR_SUCCESS)
            return WriteResult::IoError;
        ++written_;
        return WriteResult::Written;
    }
};

} // namespace boshiamy::runtime_diagnostics

#endif
