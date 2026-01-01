#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>

#include "../build_info.hpp"
#include "../doctor_host.hpp"
#include "../doctor_local_report.hpp"
#include "../tools/settings_window.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#define CHECK(value) \
    do { \
        if (!(value)) { \
            std::cerr << #value << " line " << __LINE__ << '\n'; \
            return 1; \
        } \
    } while (false)

using namespace boshiamy;
using namespace boshiamy::doctor;
namespace fs = std::filesystem;

namespace {

constexpr DWORD kPumpTimeoutMs = 3'000;
constexpr DWORD kBlockedRequestTimeoutMs = 4'000;
constexpr ULONGLONG kCloseMustNotWaitMs = 1'000;
constexpr UINT kUiProbeMessage = WM_APP + 0x61;
constexpr std::int64_t kMarkActionTimeMs = 1'766'041'234'567LL;
constexpr std::int64_t kEpoch = 0x12345678LL;
constexpr std::uint64_t kSnapshotHandle = 0x1020304050607080ULL;

class OwnedTempDirectory {
public:
    OwnedTempDirectory() {
        std::error_code error;
        const auto base = fs::weakly_canonical(fs::temp_directory_path(error), error);
        if (error || !base.is_absolute())
            throw std::runtime_error("Cannot resolve the temp directory");
        base_ = base;
        for (unsigned attempt = 0; attempt != 64; ++attempt) {
            const auto candidate =
                base / (L"liu-kai-doctor-settings-tests-" +
                    std::to_wstring(
                        static_cast<unsigned long>(GetCurrentProcessId())) +
                    L"-" + std::to_wstring(GetTickCount64()) +
                    L"-" + std::to_wstring(attempt));
            if (fs::create_directory(candidate, error)) {
                path_ = candidate;
                return;
            }
            error.clear();
        }
        throw std::runtime_error("Cannot create a test temp directory");
    }

    OwnedTempDirectory(const OwnedTempDirectory &) = delete;
    OwnedTempDirectory &operator=(const OwnedTempDirectory &) = delete;

    ~OwnedTempDirectory() {
        std::error_code error;
        const auto resolved = fs::weakly_canonical(path_, error);
        if (error || !resolved.is_absolute() || resolved.parent_path() != base_ ||
            resolved.filename().wstring().rfind(L"liu-kai-doctor-settings-tests-", 0) != 0) return;
        fs::remove_all(resolved, error);
    }

    const fs::path &path() const noexcept { return path_; }

private:
    fs::path base_;
    fs::path path_;
};

struct ReplyStep {
    using Responder =
        std::function<DoctorHostClientResult(const DoctorHostRequest &)>;

    ReplyStep(
        DoctorHostCommand command_value,
        Responder responder_value,
        bool block_value)
        : command(command_value),
          respond(std::move(responder_value)),
          block(block_value),
          entered(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          release(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          completed(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
        if (!entered || !release || !completed)
            throw std::runtime_error("Cannot create a controlled request event");
    }

    ~ReplyStep() {
        if (entered) CloseHandle(entered);
        if (release) CloseHandle(release);
        if (completed) CloseHandle(completed);
    }

    DoctorHostCommand command;
    Responder respond;
    bool block;
    HANDLE entered;
    HANDLE release;
    HANDLE completed;
    std::atomic<DWORD> request_thread{0};
    std::atomic<bool> timed_out{false};
};

class FakeDoctorState {
public:
    ~FakeDoctorState() {
        std::lock_guard<std::mutex> guard(mutex_);
        for (const auto &step : steps_) {
            if (step->release) SetEvent(step->release);
        }
    }

    std::shared_ptr<ReplyStep> queue(
        DoctorHostCommand command,
        DoctorHostClientResult result,
        bool block = false) {
        return queue(
            command,
            [result](const DoctorHostRequest &) { return result; },
            block);
    }

    std::shared_ptr<ReplyStep> queue(
        DoctorHostCommand command,
        ReplyStep::Responder responder,
        bool block = false) {
        auto step = std::make_shared<ReplyStep>(
            command, std::move(responder), block);
        std::lock_guard<std::mutex> guard(mutex_);
        steps_.push_back(step);
        return step;
    }

    void queue_confirmation(
        DoctorSettingsConfirmation expected,
        bool accepted) {
        std::lock_guard<std::mutex> guard(mutex_);
        confirmations_.push_back({expected, accepted});
    }

    void queue_picker(std::optional<fs::path> selected) {
        std::lock_guard<std::mutex> guard(mutex_);
        pickers_.push_back(std::move(selected));
    }

    void expect_owner(HWND owner) {
        std::lock_guard<std::mutex> guard(mutex_);
        expected_owner_ = owner;
    }

    DoctorHostClientResult request(const DoctorHostRequest &request) {
        std::shared_ptr<ReplyStep> step;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            const std::size_t index = requests_.size();
            requests_.push_back(request);
            if (index >= steps_.size()) {
                unexpected_ = true;
            } else {
                step = steps_[index];
                if (request.command != step->command) unexpected_ = true;
            }
            if (step) {
                if (active_requests_ != 0) unexpected_ = true;
                ++active_requests_;
            }
        }
        if (!step) {
            DoctorHostClientResult rejected;
            rejected.failure = DoctorHostClientFailure::InvalidRequest;
            return rejected;
        }

        step->request_thread.store(GetCurrentThreadId());
        SetEvent(step->entered);
        if (step->block &&
            WaitForSingleObject(
                step->release, kBlockedRequestTimeoutMs) != WAIT_OBJECT_0) {
            step->timed_out.store(true);
        }
        const DoctorHostClientResult result = step->respond(request);
        {
            std::lock_guard<std::mutex> guard(mutex_);
            --active_requests_;
        }
        SetEvent(step->completed);
        return result;
    }

    bool confirm(HWND owner, DoctorSettingsConfirmation kind) {
        std::lock_guard<std::mutex> guard(mutex_);
        callback_threads_.push_back(GetCurrentThreadId());
        confirmation_kinds_.push_back(kind);
        if (!owner || owner != expected_owner_ || confirmations_.empty()) {
            unexpected_ = true;
            return false;
        }
        const auto reply = confirmations_[0];
        confirmations_.erase(confirmations_.begin());
        if (reply.first != kind) unexpected_ = true;
        return reply.second;
    }

    std::optional<fs::path> pick_save_path(HWND owner) {
        std::lock_guard<std::mutex> guard(mutex_);
        callback_threads_.push_back(GetCurrentThreadId());
        ++picker_calls_;
        if (!owner || owner != expected_owner_ || pickers_.empty()) {
            unexpected_ = true;
            return std::nullopt;
        }
        auto selected = std::move(pickers_.front());
        pickers_.erase(pickers_.begin());
        return selected;
    }

    std::vector<DoctorHostRequest> requests() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return requests_;
    }

    std::vector<DoctorSettingsConfirmation> confirmation_kinds() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return confirmation_kinds_;
    }

    std::size_t request_count() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return requests_.size();
    }

    std::size_t picker_calls() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return picker_calls_;
    }

    bool callbacks_ran_on(DWORD thread_id) const {
        std::lock_guard<std::mutex> guard(mutex_);
        return std::all_of(
            callback_threads_.begin(),
            callback_threads_.end(),
            [thread_id](DWORD value) { return value == thread_id; });
    }

    bool valid() const {
        std::lock_guard<std::mutex> guard(mutex_);
        if (unexpected_ || active_requests_ != 0 ||
            requests_.size() != steps_.size() ||
            !confirmations_.empty() || !pickers_.empty()) {
            return false;
        }
        for (const auto &step : steps_)
            if (step->timed_out.load()) return false;
        return true;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<ReplyStep>> steps_;
    std::vector<DoctorHostRequest> requests_;
    std::vector<std::pair<DoctorSettingsConfirmation, bool>>
        confirmations_;
    std::vector<std::optional<fs::path>> pickers_;
    std::vector<DoctorSettingsConfirmation> confirmation_kinds_;
    std::vector<DWORD> callback_threads_;
    std::size_t picker_calls_ = 0;
    std::size_t active_requests_ = 0;
    HWND expected_owner_ = nullptr;
    bool unexpected_ = false;
};

class FakeDoctor {
public:
    FakeDoctor() : state_(std::make_shared<FakeDoctorState>()) {}

    DoctorSettingsUiHooks hooks() const {
        const auto state = state_;
        DoctorSettingsUiHooks hooks;
        hooks.request =
            [state](const DoctorHostRequest &request) {
                return state->request(request);
            };
        hooks.confirm =
            [state](HWND owner, DoctorSettingsConfirmation kind) {
                return state->confirm(owner, kind);
            };
        hooks.pick_save_path =
            [state](HWND owner) {
                return state->pick_save_path(owner);
            };
        return hooks;
    }

    std::shared_ptr<ReplyStep> queue(
        DoctorHostCommand command,
        DoctorHostClientResult result,
        bool block = false) {
        return state_->queue(command, std::move(result), block);
    }

    std::shared_ptr<ReplyStep> queue(
        DoctorHostCommand command,
        ReplyStep::Responder responder,
        bool block = false) {
        return state_->queue(command, std::move(responder), block);
    }

    void queue_confirmation(
        DoctorSettingsConfirmation expected,
        bool accepted) {
        state_->queue_confirmation(expected, accepted);
    }

    void queue_picker(std::optional<fs::path> selected) {
        state_->queue_picker(std::move(selected));
    }

    void expect_owner(HWND owner) {
        state_->expect_owner(owner);
    }

    std::vector<DoctorHostRequest> requests() const {
        return state_->requests();
    }

    std::vector<DoctorSettingsConfirmation> confirmation_kinds() const {
        return state_->confirmation_kinds();
    }

    std::size_t request_count() const {
        return state_->request_count();
    }

    std::size_t picker_calls() const {
        return state_->picker_calls();
    }

    bool callbacks_ran_on(DWORD thread_id) const {
        return state_->callbacks_ran_on(thread_id);
    }

    bool valid() const {
        return state_->valid();
    }

private:
    std::shared_ptr<FakeDoctorState> state_;
};

template<class Predicate, class Observer>
static bool pump_messages_until(
    HWND dialog,
    Predicate predicate,
    Observer observer,
    DWORD timeout_ms = kPumpTimeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (predicate()) return true;
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            observer(message);
            if (message.message == WM_QUIT) return predicate();
            if (!IsWindow(dialog) ||
                !IsDialogMessageW(dialog, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        if (predicate()) return true;
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return false;
        const DWORD remaining = static_cast<DWORD>(deadline - now);
        const DWORD wait = MsgWaitForMultipleObjectsEx(
            0,
            nullptr,
            remaining,
            QS_ALLINPUT,
            MWMO_INPUTAVAILABLE);
        if (wait == WAIT_FAILED || wait == WAIT_TIMEOUT)
            return predicate();
    }
}

template<class Predicate>
static bool pump_messages_until(
    HWND dialog,
    Predicate predicate,
    DWORD timeout_ms = kPumpTimeoutMs) {
    return pump_messages_until(
        dialog, predicate, [](const MSG &) {}, timeout_ms);
}

static bool pump_probe(HWND dialog) {
    bool observed = false;
    if (!PostMessageW(dialog, kUiProbeMessage, 0, 0)) return false;
    return pump_messages_until(
        dialog,
        [&] { return observed; },
        [&](const MSG &message) {
            if (message.hwnd == dialog &&
                message.message == kUiProbeMessage) {
                observed = true;
            }
        });
}

static bool click(HWND control) {
    return control && PostMessageW(control, BM_CLICK, 0, 0) != FALSE;
}

static std::wstring control_text(HWND control) {
    if (!control) return {};
    std::wstring text(1024, L'\0');
    const int copied =
        GetWindowTextW(control, text.data(), static_cast<int>(text.size()));
    text.resize(std::max(0, copied));
    return text;
}

static bool contains(const std::wstring &text, const std::wstring &part) {
    return text.find(part) != std::wstring::npos;
}

static bool local_epoch_ms(
    const SYSTEMTIME &local,
    std::int64_t *result) {
    if (!result) return false;
    SYSTEMTIME utc{};
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc))
        return false;
    FILETIME file_time{};
    if (!SystemTimeToFileTime(&utc, &file_time)) return false;
    ULARGE_INTEGER value{};
    value.LowPart = file_time.dwLowDateTime;
    value.HighPart = file_time.dwHighDateTime;
    constexpr std::uint64_t kUnixEpochTicks = 116444736000000000ULL;
    if (value.QuadPart < kUnixEpochTicks) return false;
    *result = static_cast<std::int64_t>(
        (value.QuadPart - kUnixEpochTicks) / 10000ULL);
    return true;
}

static std::int64_t system_utc_ms() {
    FILETIME file_time{};
    GetSystemTimeAsFileTime(&file_time);
    ULARGE_INTEGER value{};
    value.LowPart = file_time.dwLowDateTime;
    value.HighPart = file_time.dwHighDateTime;
    constexpr std::uint64_t kUnixEpochTicks =
        116444736000000000ULL;
    return value.QuadPart >= kUnixEpochTicks
        ? static_cast<std::int64_t>(
            (value.QuadPart - kUnixEpochTicks) / 10000ULL)
        : 0;
}

static bool wait_for_clock_after(
    std::int64_t milliseconds,
    DWORD timeout_ms = 1'000) {
    const auto deadline = GetTickCount64() + timeout_ms;
    do {
        if (system_utc_ms() > milliseconds) return true;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    return false;
}

static bool same_mark(
    const DoctorHostMark &left,
    const DoctorHostMark &right) {
    return left.epoch == right.epoch &&
        left.action_time_ms == right.action_time_ms &&
        left.selected_issue_time_ms ==
            right.selected_issue_time_ms &&
        left.before_ms == right.before_ms &&
        left.after_ms == right.after_ms;
}

static DoctorHostClientResult successful_mark(
    const DoctorHostRequest &request,
    std::int64_t epoch = kEpoch,
    std::int64_t action_time_ms = kMarkActionTimeMs) {
    DoctorHostClientResult result;
    result.reply.mark = request.mark;
    result.reply.mark.epoch = epoch;
    result.reply.mark.action_time_ms = action_time_ms;
    return result;
}

static bool choose_specific_issue(
    const SettingsWindow &window,
    const SYSTEMTIME &selected,
    const wchar_t *before,
    const wchar_t *after) {
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_MARK_RECENT),
        BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_MARK_SPECIFIC),
        BM_SETCHECK, BST_CHECKED, 0);
    return SendMessageW(
            window.control(SettingsWindow::ID_DOCTOR_ISSUE_DATE),
            DTM_SETSYSTEMTIME,
            GDT_VALID,
            reinterpret_cast<LPARAM>(
                const_cast<SYSTEMTIME *>(&selected))) != FALSE &&
        SendMessageW(
            window.control(SettingsWindow::ID_DOCTOR_ISSUE_TIME),
            DTM_SETSYSTEMTIME,
            GDT_VALID,
            reinterpret_cast<LPARAM>(
                const_cast<SYSTEMTIME *>(&selected))) != FALSE &&
        SetWindowTextW(
            window.control(SettingsWindow::ID_DOCTOR_BEFORE_SECONDS),
            before) != FALSE &&
        SetWindowTextW(
            window.control(SettingsWindow::ID_DOCTOR_AFTER_SECONDS),
            after) != FALSE;
}

static DoctorStoreState doctor_state(
    bool enabled,
    bool collecting,
    std::int64_t epoch = kEpoch) {
    DoctorStoreState state;
    state.enabled = enabled;
    state.collecting = collecting;
    state.epoch = epoch;
    return state;
}

static DoctorHostClientResult status_reply(
    const DoctorStoreState &state) {
    DoctorHostClientResult result;
    result.reply.status = state;
    return result;
}

static SettingsWindowOptions doctor_options(FakeDoctor &doctor) {
    SettingsWindowOptions options;
    options.initial_page = SettingsWindowPage::Doctor;
    options.doctor = doctor.hooks();
    // 收集中斷與文字寫入失敗的偵測會多送要求；只有專門的案例開啟。
    options.doctor.runtime_report_offers = false;
    // 沒有要測回報的案例也不碰使用者真正的暫存位置。
    options.doctor.report_directory = []() -> std::optional<fs::path> {
        return fs::temp_directory_path() / L"liu-kai-doctor-settings-tests-unused-report";
    };
    // Native confirmation/save dialogs run a nested message loop. A queued
    // status timer must not take the single request slot during that loop.
    const auto confirm = options.doctor.confirm;
    options.doctor.confirm = [confirm](HWND owner, DoctorSettingsConfirmation kind) {
        SendMessageW(owner, WM_TIMER, 3100, 0);
        return confirm(owner, kind);
    };
    const auto picker = options.doctor.pick_save_path;
    options.doctor.pick_save_path = [picker](HWND owner) {
        SendMessageW(owner, WM_TIMER, 3100, 0);
        return picker(owner);
    };
    return options;
}

static bool doctor_ready(
    const SettingsWindow &window,
    const FakeDoctor &doctor) {
    // These tests drive exact timer deliveries, including nested modal loops.
    // Do not let elapsed wall time add uncontrolled fake-host requests.
    KillTimer(window.hwnd(), SettingsWindow::ID_DOCTOR_STATUS_TIMER);
    return doctor.request_count() >= 1 &&
        IsWindowEnabled(window.control(SettingsWindow::ID_DOCTOR_TOGGLE));
}

static void queue_export_through_preview(
    FakeDoctor &doctor,
    std::atomic<std::int64_t> *selected_issue_time = nullptr) {
    doctor.queue(
        DoctorHostCommand::Mark,
        [selected_issue_time](const DoctorHostRequest &request) {
            if (selected_issue_time) {
                selected_issue_time->store(
                    request.mark.selected_issue_time_ms);
            }
            DoctorHostClientResult result;
            result.reply.mark = request.mark;
            result.reply.mark.epoch = kEpoch;
            result.reply.mark.action_time_ms = kMarkActionTimeMs;
            return result;
        });

    DoctorHostClientResult prepared;
    prepared.reply.snapshot = {
        kEpoch, kSnapshotHandle};
    doctor.queue(DoctorHostCommand::Prepare, prepared);

    DoctorHostClientResult previewed;
    previewed.reply.preview = DoctorExportPreview{
        kEpoch, 12, 3, 17'000, 29'000};
    doctor.queue(DoctorHostCommand::Preview, previewed);
}

static void queue_cancelled_export(
    FakeDoctor &doctor,
    const DoctorStoreState &state,
    std::uint64_t snapshot_handle) {
    DoctorHostClientResult prepared;
    prepared.reply.snapshot = {
        state.epoch, snapshot_handle};
    doctor.queue(
        DoctorHostCommand::Prepare, prepared);
    DoctorHostClientResult previewed;
    previewed.reply.preview = DoctorExportPreview{
        state.epoch, 1, 0, 0, 0};
    doctor.queue(
        DoctorHostCommand::Preview, previewed);
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::SaveExport, false);
    doctor.queue(
        DoctorHostCommand::Cancel,
        status_reply(state));
}

static int test_toggle_consent_async_busy_and_status() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    auto state = doctor_state(false, false);
    state.sequence_gap = 17;
    state.ignored_lines = 5;
    doctor.queue(DoctorHostCommand::Status, status_reply(state));
    doctor.queue_confirmation(DoctorSettingsConfirmation::Enable, false);

    bool closed = false;
    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        [&] { closed = true; },
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(hwnd && window.control(SettingsWindow::ID_DOCTOR_STATUS));
    CHECK(TabCtrl_GetCurSel(window.control(SettingsWindow::ID_TAB)) ==
        static_cast<int>(SettingsWindowPage::Doctor));
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));

    const HWND toggle = window.control(SettingsWindow::ID_DOCTOR_TOGGLE);
    CHECK(SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)),
        L"17"));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)),
        L"5"));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)),
        L"關閉"));

    CHECK(click(toggle));
    CHECK(pump_probe(hwnd));
    CHECK(doctor.request_count() == 1);
    CHECK(SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_UNCHECKED);

    doctor.queue_confirmation(DoctorSettingsConfirmation::Enable, true);
    auto blocked_enable = doctor.queue(
        DoctorHostCommand::Enable,
        status_reply(doctor_state(true, true)),
        true);
    CHECK(click(toggle));
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(
            blocked_enable->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(blocked_enable->request_thread.load() != GetCurrentThreadId());
    CHECK(!IsWindowEnabled(toggle));
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_MARK)));

    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_probe(hwnd));
    CHECK(doctor.request_count() == 2);
    CHECK(doctor.confirmation_kinds().size() == 2);
    SetEvent(blocked_enable->release);
    CHECK(WaitForSingleObject(
        blocked_enable->completed, kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(pump_messages_until(hwnd, [&] {
        return SendMessageW(toggle, BM_GETCHECK, 0, 0) ==
                BST_CHECKED &&
            IsWindowEnabled(toggle);
    }));

    doctor.queue(
        DoctorHostCommand::Disable,
        status_reply(doctor_state(false, false)));
    CHECK(click(toggle));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 3 &&
            SendMessageW(toggle, BM_GETCHECK, 0, 0) ==
                BST_UNCHECKED &&
            IsWindowEnabled(toggle);
    }));
    const auto confirmations = doctor.confirmation_kinds();
    CHECK(confirmations.size() == 2);
    CHECK(confirmations[0] == DoctorSettingsConfirmation::Enable);
    CHECK(confirmations[1] == DoctorSettingsConfirmation::Enable);
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());

    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    CHECK(closed && !IsWindow(hwnd));
    return 0;
}

static int test_status_refresh_observes_collector_failure() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    auto failed = doctor_state(true, false);
    failed.failure = DoctorStoreFailure::PermissionDenied;
    failed.platform_result_code =
        static_cast<std::int32_t>(HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION));
    const auto refresh = doctor.queue(DoctorHostCommand::Status, status_reply(failed), true);
    SettingsWindow window(GetModuleHandleW(nullptr), temp.path() / L"settings.conf",
        {}, doctor_options(doctor));
    CHECK(window.create());
    const auto hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(hwnd, [&] { return doctor_ready(window, doctor); }));
    SendMessageW(hwnd, WM_TIMER, 3100, 0);
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(refresh->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(refresh->request_thread.load() != GetCurrentThreadId());
    SendMessageW(hwnd, WM_TIMER, 3100, 0);
    CHECK(doctor.request_count() == 2);
    SetEvent(refresh->release);
    CHECK(pump_messages_until(hwnd, [&] {
        return IsWindowEnabled(window.control(SettingsWindow::ID_DOCTOR_TOGGLE)) &&
            contains(control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)), L"中斷");
    }));
    CHECK(contains(control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)), L"0x80070020"));
    const auto toggle = window.control(SettingsWindow::ID_DOCTOR_TOGGLE);
    CHECK(SendMessageW(toggle, BM_GETCHECK, 0, 0) == BST_CHECKED);
    CHECK(contains(control_text(toggle), L"已停止收集"));
    CHECK(contains(control_text(toggle), L"檔案正被其他程序使用"));
    CHECK(contains(control_text(toggle), L"0x80070020"));
    DoctorHostClientResult disconnected;
    disconnected.failure = DoctorHostClientFailure::EndpointUnavailable;
    doctor.queue(DoctorHostCommand::Status, disconnected);
    SendMessageW(hwnd, WM_TIMER, 3100, 0);
    CHECK(pump_messages_until(hwnd, [&] {
        return contains(control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)), L"無法確認");
    }));
    CHECK(contains(control_text(toggle), L"無法確認"));
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_CLEAR)));
    TabCtrl_SetCurSel(window.control(SettingsWindow::ID_TAB), 0);
    NMHDR notification{window.control(SettingsWindow::ID_TAB), SettingsWindow::ID_TAB, TCN_SELCHANGE};
    SendMessageW(hwnd, WM_NOTIFY, SettingsWindow::ID_TAB, reinterpret_cast<LPARAM>(&notification));
    SendMessageW(hwnd, WM_TIMER, 3100, 0);
    CHECK(pump_probe(hwnd));
    CHECK(doctor.request_count() == 3);
    CHECK(doctor.valid());
    return 0;
}

static int test_background_status_preserves_issue_editing() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)));
    const auto refresh = doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)),
        true);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    window.show(SW_SHOW);

    const HWND recent =
        window.control(SettingsWindow::ID_DOCTOR_MARK_RECENT);
    const HWND specific =
        window.control(SettingsWindow::ID_DOCTOR_MARK_SPECIFIC);
    const HWND issue_date =
        window.control(SettingsWindow::ID_DOCTOR_ISSUE_DATE);
    const HWND issue_time =
        window.control(SettingsWindow::ID_DOCTOR_ISSUE_TIME);
    const HWND before =
        window.control(SettingsWindow::ID_DOCTOR_BEFORE_SECONDS);
    const HWND after =
        window.control(SettingsWindow::ID_DOCTOR_AFTER_SECONDS);
    const HWND editable_controls[] = {
        recent,
        specific,
        issue_date,
        issue_time,
        before,
        after,
    };
    CHECK(std::all_of(
        std::begin(editable_controls),
        std::end(editable_controls),
        [](HWND control) { return IsWindowEnabled(control); }));

    SendMessageW(
        recent, BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(
        specific, BM_SETCHECK, BST_CHECKED, 0);
    SYSTEMTIME selected_date{};
    selected_date.wYear = 2026;
    selected_date.wMonth = 8;
    selected_date.wDay = 12;
    SYSTEMTIME selected_time = selected_date;
    selected_time.wHour = 14;
    selected_time.wMinute = 37;
    selected_time.wSecond = 0;
    CHECK(SendMessageW(
        issue_date,
        DTM_SETSYSTEMTIME,
        GDT_VALID,
        reinterpret_cast<LPARAM>(&selected_date)) != FALSE);
    CHECK(SendMessageW(
        issue_time,
        DTM_SETSYSTEMTIME,
        GDT_VALID,
        reinterpret_cast<LPARAM>(&selected_time)) != FALSE);
    CHECK(SetWindowTextW(before, L"137"));
    CHECK(SetWindowTextW(after, L"41"));
    SetFocus(before);
    CHECK(GetFocus() == before);

    SendMessageW(hwnd, WM_TIMER, 3100, 0);
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(
            refresh->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(refresh->request_thread.load() != GetCurrentThreadId());
    CHECK(pump_probe(hwnd));
    CHECK(std::all_of(
        std::begin(editable_controls),
        std::end(editable_controls),
        [](HWND control) { return IsWindowEnabled(control); }));
    CHECK(GetFocus() == before);
    CHECK(control_text(before) == L"137");
    CHECK(control_text(after) == L"41");
    CHECK(SendMessageW(
        recent, BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    CHECK(SendMessageW(
        specific, BM_GETCHECK, 0, 0) == BST_CHECKED);
    SYSTEMTIME date_during{};
    SYSTEMTIME time_during{};
    CHECK(SendMessageW(
        issue_date,
        DTM_GETSYSTEMTIME,
        0,
        reinterpret_cast<LPARAM>(&date_during)) == GDT_VALID);
    CHECK(SendMessageW(
        issue_time,
        DTM_GETSYSTEMTIME,
        0,
        reinterpret_cast<LPARAM>(&time_during)) == GDT_VALID);
    CHECK(date_during.wYear == selected_date.wYear);
    CHECK(date_during.wMonth == selected_date.wMonth);
    CHECK(date_during.wDay == selected_date.wDay);
    CHECK(time_during.wHour == selected_time.wHour);
    CHECK(time_during.wMinute == selected_time.wMinute);
    CHECK(time_during.wSecond == selected_time.wSecond);

    SetEvent(refresh->release);
    CHECK(WaitForSingleObject(
        refresh->completed,
        kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 2 &&
            IsWindowEnabled(window.control(SettingsWindow::ID_DOCTOR_TOGGLE)) &&
            std::all_of(
                std::begin(editable_controls),
                std::end(editable_controls),
                [](HWND control) {
                    return IsWindowEnabled(control);
                });
    }));
    CHECK(GetFocus() == before);
    CHECK(control_text(before) == L"137");
    CHECK(control_text(after) == L"41");

    const auto mark = doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            DoctorHostClientResult result;
            result.reply.mark = request.mark;
            result.reply.mark.epoch = kEpoch;
            result.reply.mark.action_time_ms =
                kMarkActionTimeMs;
            return result;
        },
        true);
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(
            mark->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(std::all_of(
        std::begin(editable_controls),
        std::end(editable_controls),
        [](HWND control) {
            return !IsWindowEnabled(control);
        }));
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_TOGGLE)));
    SetEvent(mark->release);
    CHECK(WaitForSingleObject(
        mark->completed,
        kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 3 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK));
    }));
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int test_mark_recent_and_specific_local_time() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)));

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)),
        L"收集"));

    CHECK(control_text(
        window.control(SettingsWindow::ID_DOCTOR_BEFORE_SECONDS)) ==
        L"300");
    CHECK(control_text(
        window.control(SettingsWindow::ID_DOCTOR_AFTER_SECONDS)) ==
        L"30");
    CHECK(SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_MARK_RECENT),
        BM_GETCHECK, 0, 0) == BST_CHECKED);

    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            DoctorHostClientResult result;
            result.reply.mark = request.mark;
            result.reply.mark.epoch = kEpoch;
            result.reply.mark.action_time_ms =
                request.mark.selected_issue_time_ms + 123;
            return result;
        });
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 2 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK));
    }));
    auto requests = doctor.requests();
    CHECK(requests.size() == 2);
    CHECK(requests[1].command == DoctorHostCommand::Mark);
    CHECK(requests[1].mark.selected_issue_time_ms > 0);
    CHECK(requests[1].mark.before_ms == 300'000);
    CHECK(requests[1].mark.after_ms == 30'000);

    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_MARK_RECENT),
        BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_MARK_SPECIFIC),
        BM_SETCHECK, BST_CHECKED, 0);
    SYSTEMTIME specific{};
    specific.wYear = 2026;
    specific.wMonth = 2;
    specific.wDay = 14;
    specific.wHour = 13;
    specific.wMinute = 7;
    specific.wSecond = 42;
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_ISSUE_DATE),
        DTM_SETSYSTEMTIME, GDT_VALID,
        reinterpret_cast<LPARAM>(&specific));
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_ISSUE_TIME),
        DTM_SETSYSTEMTIME, GDT_VALID,
        reinterpret_cast<LPARAM>(&specific));
    SetWindowTextW(
        window.control(SettingsWindow::ID_DOCTOR_BEFORE_SECONDS),
        L"90");
    SetWindowTextW(
        window.control(SettingsWindow::ID_DOCTOR_AFTER_SECONDS),
        L"12");

    std::int64_t expected_issue_time = 0;
    CHECK(local_epoch_ms(specific, &expected_issue_time));
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            DoctorHostClientResult result;
            result.reply.mark = request.mark;
            result.reply.mark.epoch = kEpoch + 1;
            result.reply.mark.action_time_ms = kMarkActionTimeMs;
            return result;
        });
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 3 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK));
    }));
    requests = doctor.requests();
    CHECK(requests.size() == 3);
    CHECK(requests[2].mark.selected_issue_time_ms ==
        expected_issue_time);
    CHECK(requests[2].mark.before_ms == 90'000);
    CHECK(requests[2].mark.after_ms == 12'000);
    CHECK(!control_text(
        window.control(SettingsWindow::ID_DOCTOR_RESULT)).empty());
    CHECK(doctor.valid());
    return 0;
}

static int test_off_history_supports_mark_export_and_clear() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    auto off = doctor_state(false, false);
    off.has_retained_range = true;
    off.oldest_retained_ms = 1'700'000'000'000LL;
    off.newest_retained_ms = 1'700'000'060'000LL;
    off.raw_bytes = 4096;
    doctor.queue(DoctorHostCommand::Status, status_reply(off));
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            return successful_mark(
                request, kEpoch, kMarkActionTimeMs);
        });
    queue_cancelled_export(
        doctor, off, kSnapshotHandle);
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            return successful_mark(
                request, kEpoch, kMarkActionTimeMs + 1);
        });
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::Clear, true);
    auto cleared = off;
    cleared.epoch += 1;
    cleared.raw_bytes = 0;
    cleared.has_retained_range = false;
    cleared.oldest_retained_ms = 0;
    cleared.newest_retained_ms = 0;
    doctor.queue(
        DoctorHostCommand::Clear,
        status_reply(cleared));

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));

    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_MARK_RECENT)));
    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_BEFORE_SECONDS)));
    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_AFTER_SECONDS)));

    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 5 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    }));
    auto requests = doctor.requests();
    CHECK(requests[1].command == DoctorHostCommand::Mark);
    auto marked = requests[1].mark;
    marked.epoch = kEpoch;
    marked.action_time_ms = kMarkActionTimeMs;
    CHECK(requests[2].command ==
        DoctorHostCommand::Prepare);
    CHECK(same_mark(requests[2].mark, marked));
    CHECK(requests[3].command ==
        DoctorHostCommand::Preview);
    CHECK(requests[4].command ==
        DoctorHostCommand::Cancel);

    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 6 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK));
    }));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 7 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_CLEAR));
    }));
    requests = doctor.requests();
    CHECK(requests[5].command == DoctorHostCommand::Mark);
    CHECK(requests[6].command == DoctorHostCommand::Clear);
    CHECK(std::none_of(
        requests.begin(),
        requests.end(),
        [](const DoctorHostRequest &request) {
            return request.command ==
                DoctorHostCommand::Enable;
        }));
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int test_export_reuses_unedited_mark_and_tracks_edits() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    const auto on = doctor_state(true, true);
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(on));
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            return successful_mark(
                request, kEpoch, kMarkActionTimeMs);
        });
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(on));
    queue_cancelled_export(
        doctor, on, kSnapshotHandle);
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            return successful_mark(
                request, kEpoch, kMarkActionTimeMs + 1);
        });
    queue_cancelled_export(
        doctor, on, kSnapshotHandle + 1);
    queue_cancelled_export(
        doctor, on, kSnapshotHandle + 2);
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::Clear, true);
    auto next_epoch = on;
    next_epoch.epoch += 1;
    doctor.queue(
        DoctorHostCommand::Clear,
        status_reply(next_epoch));
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            return successful_mark(
                request,
                kEpoch + 1,
                kMarkActionTimeMs + 2);
        });
    queue_cancelled_export(
        doctor, next_epoch, kSnapshotHandle + 3);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));

    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 2 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK));
    }));
    auto first_request = doctor.requests()[1];
    CHECK(first_request.command == DoctorHostCommand::Mark);
    auto first_mark = first_request.mark;
    first_mark.epoch = kEpoch;
    first_mark.action_time_ms = kMarkActionTimeMs;
    CHECK(wait_for_clock_after(
        first_mark.selected_issue_time_ms));

    SendMessageW(hwnd, WM_TIMER, 3100, 0);
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 3 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK));
    }));

    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 6 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    }));
    auto requests = doctor.requests();
    CHECK(requests[2].command ==
        DoctorHostCommand::Status);
    CHECK(requests[3].command ==
        DoctorHostCommand::Prepare);
    CHECK(same_mark(requests[3].mark, first_mark));
    CHECK(requests[4].command ==
        DoctorHostCommand::Preview);
    CHECK(requests[5].command ==
        DoctorHostCommand::Cancel);

    SYSTEMTIME selected{};
    selected.wYear = 2026;
    selected.wMonth = 6;
    selected.wDay = 15;
    selected.wHour = 9;
    selected.wMinute = 8;
    selected.wSecond = 7;
    CHECK(choose_specific_issue(
        window, selected, L"90", L"12"));
    std::int64_t selected_ms = 0;
    CHECK(local_epoch_ms(selected, &selected_ms));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 10 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    }));
    requests = doctor.requests();
    CHECK(requests[6].command == DoctorHostCommand::Mark);
    CHECK(requests[6].mark.selected_issue_time_ms ==
        selected_ms);
    CHECK(requests[6].mark.before_ms == 90'000);
    CHECK(requests[6].mark.after_ms == 12'000);
    auto edited_mark = requests[6].mark;
    edited_mark.epoch = kEpoch;
    edited_mark.action_time_ms =
        kMarkActionTimeMs + 1;
    CHECK(requests[7].command ==
        DoctorHostCommand::Prepare);
    CHECK(same_mark(requests[7].mark, edited_mark));
    CHECK(requests[8].command ==
        DoctorHostCommand::Preview);
    CHECK(requests[9].command ==
        DoctorHostCommand::Cancel);

    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 13 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    }));
    requests = doctor.requests();
    CHECK(requests[10].command ==
        DoctorHostCommand::Prepare);
    CHECK(same_mark(requests[10].mark, edited_mark));
    CHECK(requests[11].command ==
        DoctorHostCommand::Preview);
    CHECK(requests[12].command ==
        DoctorHostCommand::Cancel);

    CHECK(click(window.control(
        SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 14 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_CLEAR));
    }));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 18 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    }));
    requests = doctor.requests();
    CHECK(requests[13].command ==
        DoctorHostCommand::Clear);
    CHECK(requests[14].command ==
        DoctorHostCommand::Mark);
    CHECK(requests[15].command ==
        DoctorHostCommand::Prepare);
    auto after_clear_mark = requests[14].mark;
    after_clear_mark.epoch = kEpoch + 1;
    after_clear_mark.action_time_ms =
        kMarkActionTimeMs + 2;
    CHECK(same_mark(
        requests[15].mark, after_clear_mark));
    CHECK(requests[15].mark.epoch != first_mark.epoch);
    CHECK(std::none_of(
        requests.begin(),
        requests.end(),
        [](const DoctorHostRequest &request) {
            return request.command ==
                DoctorHostCommand::Enable;
        }));
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int test_export_prepare_preview_save() {
    OwnedTempDirectory temp;
    const fs::path destination = temp.path() / L"doctor-export.zip";
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)));
    std::atomic<std::int64_t> selected_issue_time{0};
    queue_export_through_preview(doctor, &selected_issue_time);
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::SaveExport, true);
    doctor.queue_picker(destination);
    const auto save_step = doctor.queue(
        DoctorHostCommand::Save,
        status_reply(doctor_state(true, true)), true);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    SYSTEMTIME selected{};
    selected.wYear = 2024;
    selected.wMonth = 7;
    selected.wDay = 8;
    selected.wHour = 9;
    selected.wMinute = 10;
    selected.wSecond = 11;
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_MARK_RECENT),
        BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_MARK_SPECIFIC),
        BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_ISSUE_DATE),
        DTM_SETSYSTEMTIME, GDT_VALID,
        reinterpret_cast<LPARAM>(&selected));
    SendMessageW(
        window.control(SettingsWindow::ID_DOCTOR_ISSUE_TIME),
        DTM_SETSYSTEMTIME, GDT_VALID,
        reinterpret_cast<LPARAM>(&selected));
    std::int64_t expected_selected = 0;
    CHECK(local_epoch_ms(selected, &expected_selected));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 5 &&
            WaitForSingleObject(save_step->entered, 0) == WAIT_OBJECT_0;
    }));

    const auto requests = doctor.requests();
    CHECK(requests.size() == 5);
    CHECK(requests[1].command == DoctorHostCommand::Mark);
    CHECK(requests[2].command == DoctorHostCommand::Prepare);
    CHECK(requests[3].command == DoctorHostCommand::Preview);
    CHECK(requests[4].command == DoctorHostCommand::Save);
    CHECK(selected_issue_time.load() == expected_selected);
    CHECK(requests[2].mark.epoch == kEpoch);
    CHECK(requests[2].mark.action_time_ms == kMarkActionTimeMs);
    CHECK(requests[2].mark.selected_issue_time_ms ==
        selected_issue_time.load());
    CHECK(requests[2].mark.before_ms == 300'000);
    CHECK(requests[2].mark.after_ms == 30'000);
    CHECK(requests[3].snapshot.epoch == kEpoch);
    CHECK(requests[3].snapshot.handle == kSnapshotHandle);
    CHECK(requests[4].snapshot.epoch == kEpoch);
    CHECK(requests[4].snapshot.handle == kSnapshotHandle);
    CHECK(requests[4].destination == destination.wstring());
    const auto confirmations = doctor.confirmation_kinds();
    CHECK(confirmations.size() == 1);
    CHECK(confirmations[0] ==
        DoctorSettingsConfirmation::SaveExport);
    CHECK(doctor.picker_calls() == 1);
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_PREVIEW)),
        L"12"));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_PREVIEW)),
        L"3"));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_PREVIEW)),
        L"17"));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_PREVIEW)),
        L"29"));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_PREVIEW)),
        L"2024"));
    CHECK(SetEvent(save_step->release));
    CHECK(pump_messages_until(hwnd, [&] {
        return IsWindowEnabled(window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    }));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT)),
        L"已儲存"));
    doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    SendMessageW(hwnd, WM_TIMER, 3100, 0);
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 6 &&
            IsWindowEnabled(window.control(SettingsWindow::ID_DOCTOR_TOGGLE));
    }));
    CHECK(contains(control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT)), L"已儲存"));
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int run_export_cancel_scenario(bool confirm_preview) {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)));
    queue_export_through_preview(doctor);
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::SaveExport,
        confirm_preview);
    if (confirm_preview) doctor.queue_picker(std::nullopt);
    doctor.queue(
        DoctorHostCommand::Cancel,
        status_reply(doctor_state(true, true)));

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    const bool cancelled = pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 5 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    });
    if (!cancelled) {
        std::cerr << "cancel request sequence:";
        for (const auto &request : doctor.requests())
            std::cerr << ' ' << static_cast<unsigned>(request.command);
        std::cerr << "; valid=" << doctor.valid() << '\n';
    }
    CHECK(cancelled);

    const auto requests = doctor.requests();
    CHECK(requests[4].command == DoctorHostCommand::Cancel);
    CHECK(requests[4].snapshot.epoch == kEpoch);
    CHECK(requests[4].snapshot.handle == kSnapshotHandle);
    CHECK(doctor.picker_calls() == (confirm_preview ? 1U : 0U));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT)),
        L"取消"));
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int test_export_preview_and_picker_cancel() {
    CHECK(run_export_cancel_scenario(false) == 0);
    CHECK(run_export_cancel_scenario(true) == 0);
    return 0;
}

static int test_save_stale_epoch_discards_preview_and_never_reports_success() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)));
    queue_export_through_preview(doctor);
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::SaveExport, true);
    doctor.queue_picker(temp.path() / L"stale-doctor-export.zip");

    DoctorHostClientResult stale;
    stale.reply.failure = DoctorStoreFailure::EpochMismatch;
    stale.reply.status = doctor_state(true, true, kEpoch + 1);
    doctor.queue(DoctorHostCommand::Save, stale);
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            DoctorHostClientResult result;
            result.reply.mark = request.mark;
            result.reply.mark.epoch = kEpoch + 1;
            result.reply.mark.action_time_ms = kMarkActionTimeMs + 1;
            return result;
        });

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 5 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT));
    }));

    const auto result_after_save =
        control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT));
    CHECK(!result_after_save.empty());
    CHECK(!contains(result_after_save, L"已儲存"));
    CHECK(control_text(
        window.control(SettingsWindow::ID_DOCTOR_PREVIEW)) ==
        L"尚未建立匯出預覽。");
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL)));
    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 6 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK));
    }));
    const auto requests = doctor.requests();
    CHECK(requests[5].command == DoctorHostCommand::Mark);
    CHECK(requests[5].mark.epoch == 0);
    CHECK(!contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT)),
        L"已儲存"));
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int run_authoritative_export_failure_recovery(
    DoctorHostCommand failed_command) {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)));
    if (failed_command == DoctorHostCommand::Preview) {
        doctor.queue(
            DoctorHostCommand::Mark,
            [](const DoctorHostRequest &request) {
                DoctorHostClientResult result;
                result.reply.mark = request.mark;
                result.reply.mark.epoch = kEpoch;
                result.reply.mark.action_time_ms = kMarkActionTimeMs;
                return result;
            });
        DoctorHostClientResult prepared;
        prepared.reply.snapshot = {
            kEpoch, kSnapshotHandle};
        doctor.queue(DoctorHostCommand::Prepare, prepared);
        DoctorHostClientResult expired;
        expired.reply.failure =
            DoctorStoreFailure::ExportExpired;
        expired.reply.status =
            doctor_state(true, true, kEpoch + 1);
        doctor.queue(DoctorHostCommand::Preview, expired);
    } else {
        queue_export_through_preview(doctor);
        doctor.queue_confirmation(
            DoctorSettingsConfirmation::SaveExport, false);
        DoctorHostClientResult expired;
        expired.reply.failure =
            DoctorStoreFailure::ExportExpired;
        expired.reply.status =
            doctor_state(true, true, kEpoch + 1);
        doctor.queue(failed_command, expired);
    }
    doctor.queue(
        DoctorHostCommand::Mark,
        [](const DoctorHostRequest &request) {
            DoctorHostClientResult result;
            result.reply.mark = request.mark;
            result.reply.mark.epoch = kEpoch + 1;
            result.reply.mark.action_time_ms =
                kMarkActionTimeMs + 1;
            return result;
        });

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    const std::size_t failed_request_count =
        failed_command == DoctorHostCommand::Preview ? 4 : 5;
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() ==
                failed_request_count &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK)) &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_CLEAR));
    }));
    CHECK(control_text(
        window.control(SettingsWindow::ID_DOCTOR_PREVIEW)) ==
        L"尚未建立匯出預覽。");
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL)));
    CHECK(!contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT)),
        L"已儲存"));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() ==
            failed_request_count + 1;
    }));
    CHECK(doctor.requests().back().command ==
        DoctorHostCommand::Mark);
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int test_authoritative_preview_and_cancel_failures_release_preview() {
    CHECK(run_authoritative_export_failure_recovery(
        DoctorHostCommand::Preview) == 0);
    CHECK(run_authoritative_export_failure_recovery(
        DoctorHostCommand::Cancel) == 0);
    return 0;
}

static int run_transport_cancel_failure_keeps_preview(
    DoctorHostClientFailure failure) {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(true, true)));
    queue_export_through_preview(doctor);
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::SaveExport, false);
    DoctorHostClientResult cancelled;
    cancelled.failure = failure;
    doctor.queue(DoctorHostCommand::Cancel, cancelled);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 5 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL));
    }));
    CHECK(!control_text(
        window.control(SettingsWindow::ID_DOCTOR_PREVIEW)).empty());
    CHECK(control_text(window.control(SettingsWindow::ID_DOCTOR_PREVIEW)) !=
        L"尚未建立匯出預覽。");
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(!IsWindowEnabled(
        window.control(SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(!contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT)),
        L"已取消"));
    doctor.queue(
        DoctorHostCommand::Cancel,
        status_reply(doctor_state(true, true)));
    CHECK(click(
        window.control(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 6 &&
            control_text(window.control(
                SettingsWindow::ID_DOCTOR_PREVIEW)) == L"尚未建立匯出預覽。" &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_MARK)) &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_CLEAR));
    }));
    CHECK(doctor.valid());
    return 0;
}

static int test_transport_cancel_failures_keep_preview() {
    CHECK(run_transport_cancel_failure_keeps_preview(
        DoctorHostClientFailure::Timeout) == 0);
    CHECK(run_transport_cancel_failure_keeps_preview(
        DoctorHostClientFailure::Disconnect) == 0);
    CHECK(run_transport_cancel_failure_keeps_preview(
        DoctorHostClientFailure::EndpointUntrusted) == 0);
    return 0;
}

static int test_clear_cancel_and_failure_are_not_reported_as_success() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    auto state = doctor_state(false, false);
    state.raw_bytes = 2048;
    doctor.queue(DoctorHostCommand::Status, status_reply(state));
    doctor.queue_confirmation(
        DoctorSettingsConfirmation::Clear, false);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        doctor_options(doctor));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(window, doctor); }));
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(pump_probe(hwnd));
    CHECK(doctor.request_count() == 1);

    doctor.queue_confirmation(
        DoctorSettingsConfirmation::Clear, true);
    DoctorHostClientResult failed;
    failed.reply.failure = DoctorStoreFailure::ClearIncomplete;
    failed.reply.status = state;
    failed.reply.status.pending_clear = true;
    failed.reply.status.failure =
        DoctorStoreFailure::ClearIncomplete;
    doctor.queue(DoctorHostCommand::Clear, failed);
    CHECK(click(window.control(SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(pump_messages_until(hwnd, [&] {
        return doctor.request_count() == 2 &&
            IsWindowEnabled(
                window.control(SettingsWindow::ID_DOCTOR_CLEAR));
    }));
    const auto result =
        control_text(window.control(SettingsWindow::ID_DOCTOR_RESULT));
    CHECK(contains(result, L"失敗"));
    CHECK(!contains(result, L"已清除"));
    CHECK(contains(
        control_text(window.control(SettingsWindow::ID_DOCTOR_STATUS)),
        L"未完成"));
    CHECK(doctor.confirmation_kinds().size() == 2);
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int test_close_does_not_wait_for_inflight_host_request() {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    doctor.queue(
        DoctorHostCommand::Status,
        status_reply(doctor_state(false, false)));
    doctor.queue_confirmation(DoctorSettingsConfirmation::Enable, true);
    auto blocked_enable = doctor.queue(
        DoctorHostCommand::Enable,
        status_reply(doctor_state(true, true)),
        true);

    bool closed = false;
    auto window = std::make_unique<SettingsWindow>(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        SettingsWindow::CloseCallback([&] { closed = true; }),
        doctor_options(doctor));
    CHECK(window->create());
    const HWND hwnd = window->hwnd();
    doctor.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return doctor_ready(*window, doctor); }));
    CHECK(click(window->control(SettingsWindow::ID_DOCTOR_TOGGLE)));
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(
            blocked_enable->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(blocked_enable->request_thread.load() != GetCurrentThreadId());
    CHECK(pump_probe(hwnd));

    CHECK(SendMessageW(hwnd, WM_CLOSE, 0, 0) == 0);
    CHECK(closed);
    CHECK(!IsWindow(hwnd));
    const ULONGLONG close_started = GetTickCount64();
    window.reset();
    const ULONGLONG close_elapsed = GetTickCount64() - close_started;
    CHECK(close_elapsed < kCloseMustNotWaitMs);
    CHECK(WaitForSingleObject(
        blocked_enable->completed, 0) == WAIT_TIMEOUT);

    SetEvent(blocked_enable->release);
    CHECK(WaitForSingleObject(
        blocked_enable->completed, kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(doctor.valid());
    return 0;
}

static int test_existing_settings_save_and_cancel_still_work() {
    OwnedTempDirectory temp;
    const fs::path settings_path = temp.path() / L"settings.conf";
    Settings initial;
    initial.shift_toggle = false;
    initial.default_english = false;
    initial.save(settings_path);

    bool saved_closed = false;
    {
        SettingsWindow window(
            GetModuleHandleW(nullptr),
            settings_path,
            [&] { saved_closed = true; });
        CHECK(window.create());
        CHECK(TabCtrl_GetCurSel(window.control(SettingsWindow::ID_TAB)) ==
            static_cast<int>(SettingsWindowPage::General));
        SendMessageW(
            window.control(SettingsWindow::ID_SHIFT),
            BM_SETCHECK, BST_CHECKED, 0);
        CHECK(click(window.control(SettingsWindow::ID_OK)));
        CHECK(pump_messages_until(
            window.hwnd(), [&] { return !IsWindow(window.hwnd()); }));
    }
    CHECK(saved_closed);
    const Settings saved = Settings::load(settings_path);
    CHECK(saved.shift_toggle);
    CHECK(!saved.default_english);

    bool cancelled_closed = false;
    {
        SettingsWindow window(
            GetModuleHandleW(nullptr),
            settings_path,
            [&] { cancelled_closed = true; });
        CHECK(window.create());
        SendMessageW(
            window.control(SettingsWindow::ID_SHIFT),
            BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(
            window.control(SettingsWindow::ID_DEFAULT_ENGLISH),
            CB_SETCURSEL, 1, 0);
        CHECK(click(window.control(SettingsWindow::ID_CANCEL)));
        CHECK(pump_messages_until(
            window.hwnd(), [&] { return !IsWindow(window.hwnd()); }));
    }
    CHECK(cancelled_closed);
    CHECK(Settings::load(settings_path) == saved);
    return 0;
}

// ---- 本機錯誤回報 ----

static std::string fake_doctor_zip() {
    return doctor_store_detail::make_zip({
        {"doctor/manifest-v1.json", "{\"fake\":true}"},
        {"doctor/mark-v1.json", "{}"},
        {"doctor/events-v1.jsonl", std::string("a\0b\xff", 4)},
    });
}

static DoctorHostClientResult storage_failure_reply(
    DoctorStoreFailure failure, std::int32_t code) {
    DoctorHostClientResult result;
    result.reply.failure = failure;
    result.reply.platform_result_code = code;
    result.reply.status = doctor_state(true, true);
    return result;
}

static std::string read_bytes(const fs::path &path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(file),
        std::istreambuf_iterator<char>());
}

struct ReportHarness {
    OwnedTempDirectory temp;
    FakeDoctor doctor;
    fs::path report_dir = temp.path() / L"report-draft";
    std::unique_ptr<SettingsWindow> window;
    HWND hwnd = nullptr;
    bool runtime_offers = false;
    bool no_report_directory = false;

    bool open() {
        auto options = doctor_options(doctor);
        options.doctor.runtime_report_offers = runtime_offers;
        options.doctor.report_directory =
            [dir = report_dir, none = no_report_directory]() -> std::optional<fs::path> {
                if (none) return std::nullopt;
                return dir;
            };
        window = std::make_unique<SettingsWindow>(
            GetModuleHandleW(nullptr), temp.path() / L"settings.conf",
            SettingsWindow::CloseCallback{}, options);
        if (!window->create()) return false;
        hwnd = window->hwnd();
        doctor.expect_owner(hwnd);
        return pump_messages_until(
            hwnd, [&] { return doctor_ready(*window, doctor); });
    }
    HWND ctl(int id) const { return window->control(id); }
    std::wstring text(int id) const { return window_text(ctl(id)); }
    bool enabled(int id) const { return IsWindowEnabled(ctl(id)) != FALSE; }
    fs::path draft_file() const { return report_dir / L"local-report-draft.zip"; }
    bool idle() const { return enabled(SettingsWindow::ID_DOCTOR_TOGGLE); }
    bool wait_requests(std::size_t count) {
        return pump_messages_until(hwnd, [&] {
            return doctor.request_count() == count && idle();
        });
    }
};

/** 佇列：Status → 匯出至預覽 → 確認儲存並選位置 → 儲存以指定錯誤失敗。 */
static void queue_failed_save(
    FakeDoctor &doctor,
    const fs::path &destination,
    DoctorStoreFailure failure,
    std::int32_t code) {
    doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    queue_export_through_preview(doctor);
    doctor.queue_confirmation(DoctorSettingsConfirmation::SaveExport, true);
    doctor.queue_picker(destination);
    doctor.queue(DoctorHostCommand::Save, storage_failure_reply(failure, code));
}

/** 再接上：同意建立回報 → 暫存的 Save 寫出 Doctor ZIP。 */
static void queue_report_save(
    FakeDoctor &doctor, const fs::path &draft_file, const std::string &zip) {
    doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
    doctor.queue(
        DoctorHostCommand::Save,
        [draft_file, zip](const DoctorHostRequest &request) {
            if (request.destination == draft_file.wstring()) {
                std::ofstream file(draft_file, std::ios::binary);
                file.write(zip.data(), static_cast<std::streamsize>(zip.size()));
            }
            return status_reply(doctor_state(true, true));
        });
}

static int run_failure_asks(DoctorStoreFailure failure, bool expect_ask) {
    ReportHarness h;
    queue_failed_save(h.doctor, h.temp.path() / L"user.zip", failure, 0x80070070);
    if (expect_ask)
        h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, false);
    h.doctor.queue(DoctorHostCommand::Cancel, status_reply(doctor_state(true, true)));
    CHECK(h.open());
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(5));
    CHECK(pump_probe(h.hwnd));
    const auto asked = h.doctor.confirmation_kinds();
    CHECK(asked.size() == (expect_ask ? 2u : 1u));
    if (expect_ask)
        CHECK(asked.back() == DoctorSettingsConfirmation::CreateReport);
    // 選否或不詢問：預覽保留、沒有草稿、也沒有暫存檔。
    CHECK(h.text(SettingsWindow::ID_DOCTOR_PREVIEW) != L"尚未建立匯出預覽。");
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"預覽保留"));
    CHECK(h.enabled(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(!fs::exists(h.draft_file()));
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL)));
    CHECK(h.wait_requests(6));
    CHECK(h.doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(h.doctor.valid());
    return 0;
}

static int test_report_asked_only_for_storage_failures() {
    CHECK(run_failure_asks(DoctorStoreFailure::DiskFull, true) == 0);
    CHECK(run_failure_asks(DoctorStoreFailure::PermissionDenied, true) == 0);
    CHECK(run_failure_asks(DoctorStoreFailure::IoError, true) == 0);
    CHECK(run_failure_asks(DoctorStoreFailure::ExportLimit, false) == 0);
    CHECK(run_failure_asks(DoctorStoreFailure::InvalidSchema, false) == 0);
    return 0;
}

static int test_report_declined_keeps_retry() {
    ReportHarness h;
    const fs::path destination = h.temp.path() / L"user.zip";
    queue_failed_save(h.doctor, destination, DoctorStoreFailure::IoError, 0x80070057);
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, false);
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::SaveExport, true);
    h.doctor.queue_picker(destination);
    h.doctor.queue(DoctorHostCommand::Save, status_reply(doctor_state(true, true)));
    CHECK(h.open());
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(5));
    CHECK(pump_probe(h.hwnd));
    // 仍用同一份固定快照重試。
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(6));
    const auto requests = h.doctor.requests();
    CHECK(requests[5].command == DoctorHostCommand::Save);
    CHECK(requests[5].snapshot.handle == requests[4].snapshot.handle);
    CHECK(requests[5].destination == destination.wstring());
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"已儲存"));
    CHECK(h.doctor.valid());
    return 0;
}

/** 走到有草稿：第 5 個要求失敗、第 6 個是暫存。 */
static bool reach_draft(ReportHarness &h, const std::string &zip, std::int32_t code) {
    queue_failed_save(h.doctor, h.temp.path() / L"user.zip", DoctorStoreFailure::DiskFull, code);
    queue_report_save(h.doctor, h.draft_file(), zip);
    if (!h.open()) return false;
    return click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)) && h.wait_requests(6) &&
        pump_messages_until(h.hwnd, [&] {
            return h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE);
        });
}

static int test_report_summary_and_two_entry_zip() {
    ReportHarness h;
    const std::string zip = fake_doctor_zip();
    const std::int32_t code = static_cast<std::int32_t>(0x80070070);
    CHECK(reach_draft(h, zip, code));

    const auto requests = h.doctor.requests();
    CHECK(requests[5].command == DoctorHostCommand::Save);
    CHECK(requests[5].snapshot.handle == requests[4].snapshot.handle);
    CHECK(requests[5].snapshot.epoch == requests[4].snapshot.epoch);
    CHECK(requests[5].destination == h.draft_file().wstring());
    const auto kinds = h.doctor.confirmation_kinds();
    CHECK(kinds.size() == 2);
    CHECK(kinds[1] == DoctorSettingsConfirmation::CreateReport);

    const auto sha = sha256_hex(zip);
    CHECK(sha && sha->size() == 64);
    const std::wstring summary = h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY);
    for (const wchar_t *label :
         {L"錯誤說明：匯出儲存失敗", L"原因與 HRESULT：", L"0x80070070", L"磁碟空間不足", L"問題時間：",
          L"資料期次：305419896", L"產品版本與建置識別：", L"Windows 版本：", L"選窗：", L"筆數：12",
          L"序列缺漏：3", L"診斷檔名：doctor-report-", L"大小：", L"SHA-256："})
        CHECK(contains(summary, label));
    CHECK(contains(summary, win32::to_wide(*sha)));
    CHECK(contains(summary, win32::to_wide(build_info::product_version)));
    CHECK(contains(summary, std::to_wstring(zip.size()) + L" bytes"));
    // 隱私：沒有路徑或使用者名稱。
    CHECK(!contains(summary, h.temp.path().wstring()));
    CHECK(!contains(summary, L"\\"));
    CHECK(!contains(summary, L":\\"));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_EXPORT));
    CHECK(h.enabled(SettingsWindow::ID_DOCTOR_REPORT_DISCARD));
    CHECK(fs::exists(h.draft_file()));
    CHECK(read_bytes(h.draft_file()) == zip);

    // 取消選位置、另存失敗：草稿與暫存檔都還在。
    h.doctor.queue_picker(std::nullopt);
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_REPORT_SAVE)));
    CHECK(pump_messages_until(h.hwnd, [&] { return h.doctor.picker_calls() == 2; }));
    CHECK(pump_probe(h.hwnd));
    CHECK(fs::exists(h.draft_file()));
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == summary);
    h.doctor.queue_picker(h.temp.path() / L"missing" / L"report.zip");
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_REPORT_SAVE)));
    CHECK(pump_messages_until(h.hwnd, [&] { return h.doctor.picker_calls() == 3; }));
    CHECK(pump_probe(h.hwnd));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"另存本機錯誤回報失敗"));
    CHECK(fs::exists(h.draft_file()));
    CHECK(h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == summary);

    // 選到草稿暫存檔本身：擋下，內容不變。
    h.doctor.queue_picker(h.draft_file());
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_REPORT_SAVE)));
    CHECK(pump_messages_until(h.hwnd, [&] { return h.doctor.picker_calls() == 4; }));
    CHECK(pump_probe(h.hwnd));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"請另選位置"));
    CHECK(read_bytes(h.draft_file()) == zip);
    CHECK(h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));

    // 同一份草稿另存成功。
    const fs::path report = h.temp.path() / L"report.zip";
    h.doctor.queue_picker(report);
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_REPORT_SAVE)));
    CHECK(pump_messages_until(h.hwnd, [&] { return !fs::exists(h.draft_file()); }));
    CHECK(pump_probe(h.hwnd));
    std::map<std::string, std::string> entries;
    CHECK(read_local_report_zip(read_bytes(report), &entries));
    CHECK(entries.size() == 2);
    CHECK(entries.at("summary.txt") == win32::to_utf8(summary));
    CHECK(entries.at("doctor/doctor-report-" + *sha + ".zip") == zip);
    CHECK(!fs::exists(h.temp.path() / L"report.zip.tmp"));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"已另存"));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_DISCARD));
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == L"尚無本機錯誤回報草稿。");
    CHECK(h.doctor.request_count() == 6);
    CHECK(h.doctor.callbacks_ran_on(GetCurrentThreadId()));
    CHECK(h.doctor.valid());
    return 0;
}

static int test_report_discard_and_leftover_cleanup() {
    ReportHarness h;
    fs::create_directories(h.report_dir);
    { std::ofstream(h.draft_file(), std::ios::binary) << "stale"; }
    // 程式中途結束留下的原子寫入暫存檔也要清；樣式不符的檔案與子目錄內的檔案不得動。
    const fs::path stale_tmp = h.report_dir / L"local-report-draft.zip.doctor-abc123.tmp";
    const fs::path other_file = h.report_dir / L"other.tmp";
    const fs::path other_prefix = h.report_dir / L"local-report-draft.zip.doctor-abc123.bak";
    const fs::path nested = h.report_dir / L"nested" / L"local-report-draft.zip.doctor-x.tmp";
    const fs::path outside = h.temp.path() / L"local-report-draft.zip.doctor-y.tmp";
    fs::create_directories(nested.parent_path());
    for (const auto& file : {stale_tmp, other_file, other_prefix, nested, outside})
        std::ofstream(file, std::ios::binary) << "x";
    CHECK(reach_draft(h, fake_doctor_zip(), 0x80070070));
    CHECK(!fs::exists(stale_tmp));
    CHECK(fs::exists(other_file) && fs::exists(other_prefix) && fs::exists(nested) && fs::exists(outside));
    // 開啟設定時遺留檔已清掉，現在的檔案是這次的草稿。
    CHECK(read_bytes(h.draft_file()) == fake_doctor_zip());
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_REPORT_DISCARD)));
    CHECK(pump_messages_until(h.hwnd, [&] { return !fs::exists(h.draft_file()); }));
    CHECK(pump_probe(h.hwnd));
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == L"尚無本機錯誤回報草稿。");
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"已捨棄"));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(h.doctor.request_count() == 6);
    CHECK(h.doctor.valid());
    return 0;
}

static int test_report_failure_message_follows_snapshot_state() {
    // 暫存的 Save 回報固定快照已過期：不得再說「預覽保留」。
    ReportHarness h;
    queue_failed_save(h.doctor, h.temp.path() / L"user.zip", DoctorStoreFailure::IoError, 0x80070057);
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
    h.doctor.queue(DoctorHostCommand::Save,
                   storage_failure_reply(DoctorStoreFailure::ExportExpired, 0));
    CHECK(h.open());
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(6));
    CHECK(pump_probe(h.hwnd));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"建立本機錯誤回報失敗"));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"已失效"));
    CHECK(!contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"預覽保留"));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(!fs::exists(h.draft_file()));
    CHECK(h.doctor.valid());
    return 0;
}

static int test_report_cleared_with_doctor_data() {
    ReportHarness h;
    CHECK(reach_draft(h, fake_doctor_zip(), 0x80070070));
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::Clear, true);
    h.doctor.queue(DoctorHostCommand::Clear, status_reply(doctor_state(true, true)));
    CHECK(h.enabled(SettingsWindow::ID_DOCTOR_CLEAR));
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_CLEAR)));
    CHECK(h.wait_requests(7));
    CHECK(!fs::exists(h.draft_file()));
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == L"尚無本機錯誤回報草稿。");
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(h.doctor.valid());
    return 0;
}

static int test_report_not_created_when_private_temp_fails() {
    // 暫存的 Save 失敗（例如磁碟已滿）：不產生回報、預覽保留、不再詢問。
    {
        ReportHarness h;
        queue_failed_save(h.doctor, h.temp.path() / L"user.zip", DoctorStoreFailure::IoError, 0x80070057);
        h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
        h.doctor.queue(DoctorHostCommand::Save,
                       storage_failure_reply(DoctorStoreFailure::DiskFull, static_cast<std::int32_t>(0x80070070)));
        h.doctor.queue(DoctorHostCommand::Cancel, status_reply(doctor_state(true, true)));
        CHECK(h.open());
        CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
        CHECK(h.wait_requests(6));
        CHECK(pump_probe(h.hwnd));
        CHECK(h.doctor.confirmation_kinds().size() == 2);
        CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"建立本機錯誤回報失敗"));
        CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"磁碟空間不足"));
        CHECK(!contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"已建立"));
        CHECK(h.text(SettingsWindow::ID_DOCTOR_PREVIEW) != L"尚未建立匯出預覽。");
        CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
        CHECK(!fs::exists(h.draft_file()));
        CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == L"尚無本機錯誤回報草稿。");
        CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL)));
        CHECK(h.wait_requests(7));
        CHECK(h.doctor.valid());
    }
    // 回報成功卻沒有寫出診斷檔：同樣不產生空回報。
    {
        ReportHarness h;
        queue_failed_save(h.doctor, h.temp.path() / L"user.zip", DoctorStoreFailure::IoError, 0x80070057);
        h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
        h.doctor.queue(DoctorHostCommand::Save, status_reply(doctor_state(true, true)));
        CHECK(h.open());
        CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
        CHECK(h.wait_requests(6));
        CHECK(pump_probe(h.hwnd));
        CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"建立本機錯誤回報失敗"));
        CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
        CHECK(!fs::exists(h.draft_file()));
        CHECK(h.doctor.valid());
    }
    return 0;
}


// ---- 規則對照 ----

static const std::string kRuleReportFixture =
    "# 規則與現行字表差異報告：測試用。\n"
    "# 繁中：字碼列數 10、規則推得 8、符號清單 1、例外 1、多產 1、覆蓋率 80.0%、準確率 90.0%\n"
    "# 簡中：字碼列數 20、規則推得 16、符號清單 2、例外 2、多產 2、覆蓋率 80.0%、準確率 87.5%\n"
    "# 打繁出簡：字碼列數 30、規則推得 24、符號清單 3、例外 3、多產 3、覆蓋率 80.0%、準確率 87.5%\n"
    "# 日文：字碼列數 40、規則推得 32、符號清單 4、例外 4、多產 4、覆蓋率 80.0%、準確率 87.5%\n"
    "# 合計：字碼列數 100、規則推得 80、符號清單 10、例外 10、多產 10、覆蓋率 80.0%、準確率 88.0%\n"
    "# 口徑：測試用口徑說明。\n"
    "type\tsection\tcode\ttext\treason\n"
    "exception\t繁中\tabc\t嘸\tliteral\n"
    "overproduce\t簡中\tdef\t蝦\trule\n";

static std::wstring rule_line(const std::string &report, int index) {
    std::size_t start = 0;
    for (int row = 0; row < index; ++row) start = report.find('\n', start) + 1;
    const std::size_t end = report.find('\n', start);
    return win32::to_wide(report.substr(start + 2, end - start - 2));
}

static SettingsWindowOptions rule_options(SettingsWindowPage page = SettingsWindowPage::RuleReport) {
    SettingsWindowOptions options;
    options.initial_page = page;
    options.rule_report.load = [] { return std::optional<std::string>(kRuleReportFixture); };
    return options;
}

static bool rule_visible(const SettingsWindow &window, int id) {
    return (GetWindowLongPtrW(window.control(id), GWL_STYLE) & WS_VISIBLE) != 0;
}

static bool export_and_wait(SettingsWindow &window) {
    SetWindowTextW(window.control(SettingsWindow::ID_RULE_RESULT), L"");
    return click(window.control(SettingsWindow::ID_RULE_EXPORT)) &&
        pump_messages_until(window.hwnd(), [&] {
            return !control_text(window.control(SettingsWindow::ID_RULE_RESULT)).empty();
        });
}

static int test_rule_report_shows_header_lines() {
    OwnedTempDirectory temp;
    SettingsWindow window(GetModuleHandleW(nullptr), temp.path() / L"settings.conf", {}, rule_options());
    CHECK(window.create());
    CHECK(TabCtrl_GetCurSel(window.control(SettingsWindow::ID_TAB)) == static_cast<int>(SettingsWindowPage::RuleReport));
    CHECK(control_text(window.control(SettingsWindow::ID_RULE_TITLE)) == L"拆字規則與字表差異");
    for (int index = 0; index < 5; ++index)
        CHECK(control_text(window.control(SettingsWindow::ID_RULE_LINE_1 + index)) == rule_line(kRuleReportFixture, index + 1));
    CHECK(control_text(window.control(SettingsWindow::ID_RULE_LINE_5)).rfind(L"合計：", 0) == 0);
    CHECK(control_text(window.control(SettingsWindow::ID_RULE_NOTE)) == L"差異清單只供查閱，不含你的輸入內容");
    CHECK(control_text(window.control(SettingsWindow::ID_RULE_EXPORT)) == L"匯出差異清單");
    CHECK(IsWindowEnabled(window.control(SettingsWindow::ID_RULE_EXPORT)));
    CHECK(rule_visible(window, SettingsWindow::ID_RULE_EXPORT));
    CHECK(!rule_visible(window, SettingsWindow::ID_DEFAULT_ENGLISH));

    // 報告缺少或檔頭不合時，不顯示數字、也不能匯出。
    auto broken = rule_options();
    broken.rule_report.load = [] { return std::optional<std::string>("type\tsection\n"); };
    SettingsWindow missing(GetModuleHandleW(nullptr), temp.path() / L"settings.conf", {}, broken);
    CHECK(missing.create());
    CHECK(!IsWindowEnabled(missing.control(SettingsWindow::ID_RULE_EXPORT)));
    CHECK(contains(control_text(missing.control(SettingsWindow::ID_RULE_LINE_1)), L"找不到"));
    return 0;
}

static int test_rule_report_export_is_byte_identical() {
    OwnedTempDirectory temp;
    const fs::path destination = temp.path() / L"liu-kai-rule-report.tsv";
    auto options = rule_options();
    options.rule_report.pick_save_path = [&](HWND) { return std::optional<fs::path>(destination); };
    SettingsWindow window(GetModuleHandleW(nullptr), temp.path() / L"settings.conf", {}, options);
    CHECK(window.create());
    CHECK(export_and_wait(window));
    CHECK(read_bytes(destination) == kRuleReportFixture);
    CHECK(contains(control_text(window.control(SettingsWindow::ID_RULE_RESULT)), L"已匯出"));
    return 0;
}

static int test_rule_report_embedded_resource_matches_source() {
    // 內嵌資源必須與 shared/decoder/rule-report.tsv 位元組相同；原始檔路徑由測試腳本以環境變數提供。
    const wchar_t *source = _wgetenv(L"LIUKAI_RULE_REPORT_SOURCE");
    CHECK(source && *source);
    const auto embedded = load_embedded_rule_report();
    CHECK(embedded.has_value());
    CHECK(*embedded == read_bytes(fs::path(source)));
    return 0;
}

static int test_rule_report_cancel_writes_nothing() {
    OwnedTempDirectory temp;
    int writes = 0;
    auto options = rule_options();
    options.rule_report.pick_save_path = [](HWND) { return std::optional<fs::path>(); };
    options.rule_report.write = [&](const fs::path &, std::string_view) {
        ++writes;
        return DoctorStoreActionResult{};
    };
    SettingsWindow window(GetModuleHandleW(nullptr), temp.path() / L"settings.conf", {}, options);
    CHECK(window.create());
    CHECK(export_and_wait(window));
    CHECK(writes == 0);
    CHECK(contains(control_text(window.control(SettingsWindow::ID_RULE_RESULT)), L"已取消"));
    CHECK(!contains(control_text(window.control(SettingsWindow::ID_RULE_RESULT)), L"已匯出"));
    return 0;
}

static int test_rule_report_write_failure_is_reported() {
    OwnedTempDirectory temp;
    // 注入的寫入失敗。
    auto options = rule_options();
    options.rule_report.pick_save_path = [&](HWND) { return std::optional<fs::path>(temp.path() / L"a.tsv"); };
    options.rule_report.write = [](const fs::path &, std::string_view) {
        return DoctorStoreActionResult{DoctorStoreFailure::DiskFull, static_cast<std::int32_t>(0x80070070)};
    };
    SettingsWindow window(GetModuleHandleW(nullptr), temp.path() / L"settings.conf", {}, options);
    CHECK(window.create());
    CHECK(export_and_wait(window));
    CHECK(contains(control_text(window.control(SettingsWindow::ID_RULE_RESULT)), L"失敗"));
    CHECK(!contains(control_text(window.control(SettingsWindow::ID_RULE_RESULT)), L"已匯出"));
    // 預設寫入到不存在的資料夾：真的失敗，也沒有留下檔案。
    const fs::path missing = temp.path() / L"no-such-dir" / L"a.tsv";
    auto real = rule_options();
    real.rule_report.pick_save_path = [&](HWND) { return std::optional<fs::path>(missing); };
    SettingsWindow second(GetModuleHandleW(nullptr), temp.path() / L"settings.conf", {}, real);
    CHECK(second.create());
    CHECK(export_and_wait(second));
    CHECK(contains(control_text(second.control(SettingsWindow::ID_RULE_RESULT)), L"失敗"));
    CHECK(!fs::exists(missing));
    return 0;
}

static void switch_tab(SettingsWindow &window, int tab) {
    HWND tabs = window.control(SettingsWindow::ID_TAB);
    TabCtrl_SetCurSel(tabs, tab);
    NMHDR header{tabs, static_cast<UINT_PTR>(SettingsWindow::ID_TAB), TCN_SELCHANGE};
    SendMessageW(window.hwnd(), WM_NOTIFY, SettingsWindow::ID_TAB, reinterpret_cast<LPARAM>(&header));
}

static int test_rule_report_tab_switch_keeps_other_pages() {
    OwnedTempDirectory temp;
    SettingsWindow window(GetModuleHandleW(nullptr), temp.path() / L"settings.conf", {},
                          rule_options(SettingsWindowPage::General));
    CHECK(window.create());
    CHECK(TabCtrl_GetItemCount(window.control(SettingsWindow::ID_TAB)) == 5);
    const bool shift = IsDlgButtonChecked(window.hwnd(), SettingsWindow::ID_SHIFT) == BST_CHECKED;
    SendMessageW(window.control(SettingsWindow::ID_SHIFT), BM_SETCHECK, shift ? BST_UNCHECKED : BST_CHECKED, 0);
    SendMessageW(window.control(SettingsWindow::ID_DEFAULT_ENGLISH), CB_SETCURSEL, 1, 0);
    switch_tab(window, static_cast<int>(SettingsWindowPage::RuleReport));
    CHECK(rule_visible(window, SettingsWindow::ID_RULE_EXPORT));
    CHECK(!rule_visible(window, SettingsWindow::ID_SHIFT));
    CHECK(!rule_visible(window, SettingsWindow::ID_DOCTOR_TOGGLE));
    CHECK(!rule_visible(window, SettingsWindow::ID_ANALYSIS_TOGGLE));
    switch_tab(window, static_cast<int>(SettingsWindowPage::General));
    CHECK(!rule_visible(window, SettingsWindow::ID_RULE_EXPORT));
    CHECK(rule_visible(window, SettingsWindow::ID_SHIFT));
    CHECK((IsDlgButtonChecked(window.hwnd(), SettingsWindow::ID_SHIFT) == BST_CHECKED) == !shift);
    CHECK(SendMessageW(window.control(SettingsWindow::ID_DEFAULT_ENGLISH), CB_GETCURSEL, 0, 0) == 1);
    CHECK(control_text(window.control(SettingsWindow::ID_RULE_LINE_5)) == rule_line(kRuleReportFixture, 5));

    // 免安裝版沒有診斷與輸入分析，規則對照仍在，且排在第三個分頁籤。
    auto portable = rule_options(SettingsWindowPage::General);
    portable.portable = true;
    SettingsWindow small(GetModuleHandleW(nullptr), temp.path() / L"portable.conf", {}, portable);
    CHECK(small.create());
    CHECK(TabCtrl_GetItemCount(small.control(SettingsWindow::ID_TAB)) == 3);
    switch_tab(small, 2);
    CHECK(rule_visible(small, SettingsWindow::ID_RULE_EXPORT));
    CHECK(!rule_visible(small, SettingsWindow::ID_DOCTOR_TOGGLE));
    CHECK(IsWindowEnabled(small.control(SettingsWindow::ID_RULE_EXPORT)));
    return 0;
}

// ---- 收集中斷與文字寫入失敗的本機錯誤回報 ----

static constexpr std::int64_t kEditFailureTimeMs = 1'800'000'123'000;
static constexpr std::int32_t kEditFailureCode = static_cast<std::int32_t>(0x80004005);

static DoctorHostClientResult edit_failure_reply(std::int64_t time_ms, std::int32_t code) {
    DoctorHostClientResult result;
    result.reply.status = doctor_state(true, true);
    result.reply.mark.selected_issue_time_ms = time_ms;
    result.reply.platform_result_code = code;
    return result;
}

static DoctorStoreState interrupted_state(DoctorStoreFailure failure = DoctorStoreFailure::DiskFull) {
    auto state = doctor_state(true, false);
    state.failure = failure;
    state.platform_result_code = static_cast<std::int32_t>(0x80070070);
    state.has_retained_range = true;
    state.oldest_retained_ms = 1'799'000'000'000;
    state.newest_retained_ms = 1'800'000'000'000;
    return state;
}

/** 同意建立後的 Mark → Prepare → Preview → 私有暫存 Save。 */
static void queue_runtime_flow(
    FakeDoctor &doctor, const fs::path &draft_file, const std::string &zip, std::uint64_t record_count = 12) {
    doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
    doctor.queue(DoctorHostCommand::Mark, [](const DoctorHostRequest &request) {
        DoctorHostClientResult result;
        result.reply.mark = request.mark;
        result.reply.mark.epoch = kEpoch;
        result.reply.mark.action_time_ms = kMarkActionTimeMs;
        return result;
    });
    DoctorHostClientResult prepared;
    prepared.reply.snapshot = {kEpoch, kSnapshotHandle};
    doctor.queue(DoctorHostCommand::Prepare, prepared);
    DoctorHostClientResult previewed;
    previewed.reply.preview = DoctorExportPreview{kEpoch, record_count, 3, 17'000, 29'000};
    doctor.queue(DoctorHostCommand::Preview, previewed);
    if (!record_count) return;
    doctor.queue(DoctorHostCommand::Save, [draft_file, zip](const DoctorHostRequest &request) {
        if (request.destination == draft_file.wstring()) {
            std::ofstream file(draft_file, std::ios::binary);
            file.write(zip.data(), static_cast<std::streamsize>(zip.size()));
        }
        return status_reply(doctor_state(true, true));
    });
}

static bool tick(ReportHarness &h) {
    SendMessageW(h.hwnd, WM_TIMER, SettingsWindow::ID_DOCTOR_STATUS_TIMER, 0);
    return true;
}

/** 回報草稿還在時不能匯出；先捨棄，等匯出按鈕可按。 */
static bool discard_report(ReportHarness &h) {
    return click(h.ctl(SettingsWindow::ID_DOCTOR_REPORT_DISCARD)) &&
        pump_messages_until(h.hwnd, [&] { return h.enabled(SettingsWindow::ID_DOCTOR_EXPORT); });
}

static int test_runtime_edit_failure_asks_and_builds_draft() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    queue_runtime_flow(h.doctor, h.draft_file(), fake_doctor_zip());
    CHECK(h.open());
    CHECK(h.wait_requests(6));
    CHECK(pump_messages_until(h.hwnd, [&] { return h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE); }));
    const auto kinds = h.doctor.confirmation_kinds();
    CHECK(kinds.size() == 1 && kinds[0] == DoctorSettingsConfirmation::CreateReport);
    const auto requests = h.doctor.requests();
    CHECK(requests[1].command == DoctorHostCommand::TakeEditFailure);
    CHECK(requests[2].command == DoctorHostCommand::Mark);
    // 以失敗時間為問題時間、前 300 秒後 0 秒。
    CHECK(requests[2].mark.selected_issue_time_ms == kEditFailureTimeMs);
    CHECK(requests[2].mark.before_ms == 300'000 && requests[2].mark.after_ms == 0);
    CHECK(requests[5].command == DoctorHostCommand::Save && requests[5].destination == h.draft_file().wstring());
    const auto summary = h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY);
    CHECK(contains(summary, L"錯誤說明：文字寫入失敗"));
    CHECK(contains(summary, L"(0x80004005)"));
    CHECK(!contains(summary, L"匯出儲存失敗"));
    CHECK(contains(summary, L"筆數：12"));
    // 只有固定欄位：沒有路徑。
    CHECK(!contains(summary, L"\\"));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"已建立本機錯誤回報草稿"));
    // 之後使用者自己匯出不會沿用回報的標記。
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_edit_failure_declined_is_not_asked_again() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, false);
    // 收集程式取出即清除：下一次沒有失敗（問題時間為零），不再詢問。
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(0, 0));
    CHECK(h.open());
    CHECK(h.wait_requests(2));
    CHECK(pump_probe(h.hwnd));
    CHECK(h.doctor.confirmation_kinds().size() == 1);
    CHECK(!fs::exists(h.draft_file()));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(tick(h));
    CHECK(h.wait_requests(4));
    CHECK(h.doctor.confirmation_kinds().size() == 1);
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == L"尚無本機錯誤回報草稿。");
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_old_collector_rejecting_command_is_silent() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    DoctorHostClientResult rejected;
    rejected.failure = DoctorHostClientFailure::ProtocolRejected;
    rejected.reply.protocol_failure = DoctorHostProtocolFailure::Command;
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, rejected);
    // 之後不再送新命令。
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    CHECK(h.open());
    CHECK(h.wait_requests(2));
    const auto before = h.text(SettingsWindow::ID_DOCTOR_RESULT);
    CHECK(pump_probe(h.hwnd));
    CHECK(h.doctor.confirmation_kinds().empty());
    CHECK(h.text(SettingsWindow::ID_DOCTOR_RESULT) == before);
    CHECK(!contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"失敗"));
    CHECK(tick(h));
    CHECK(h.wait_requests(3));
    CHECK(h.doctor.requests()[2].command == DoctorHostCommand::Status);
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_interruption_asks_once_and_builds_draft() {
    ReportHarness h;
    h.runtime_offers = true;
    const auto state = interrupted_state();
    h.doctor.queue(DoctorHostCommand::Status, status_reply(state));
    queue_runtime_flow(h.doctor, h.draft_file(), fake_doctor_zip());
    CHECK(h.open());
    CHECK(h.wait_requests(5));
    CHECK(pump_messages_until(h.hwnd, [&] { return h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE); }));
    const auto requests = h.doctor.requests();
    CHECK(requests[1].command == DoctorHostCommand::Mark);
    CHECK(requests[1].mark.selected_issue_time_ms == state.newest_retained_ms);
    CHECK(requests[1].mark.before_ms == 300'000 && requests[1].mark.after_ms == 0);
    const auto summary = h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY);
    CHECK(contains(summary, L"錯誤說明：診斷收集中斷"));
    CHECK(contains(summary, L"磁碟空間不足 (0x80070070)"));
    // 同一個視窗不再問：處理完草稿後狀態仍中斷也不會再問。
    h.doctor.queue(DoctorHostCommand::Status, status_reply(state));
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_REPORT_DISCARD)));
    CHECK(tick(h));
    CHECK(h.wait_requests(6));
    CHECK(h.doctor.confirmation_kinds().size() == 1);
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_interruption_declined_asks_only_once() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(interrupted_state(DoctorStoreFailure::IoError)));
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, false);
    h.doctor.queue(DoctorHostCommand::Status, status_reply(interrupted_state(DoctorStoreFailure::IoError)));
    CHECK(h.open());
    CHECK(h.wait_requests(1));
    CHECK(pump_probe(h.hwnd));
    CHECK(tick(h));
    CHECK(h.wait_requests(2));
    CHECK(h.doctor.confirmation_kinds().size() == 1);
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_no_offer_for_other_states() {
    // 沒同意、非儲存類失敗、沒有可讀記錄、清除未完成：都不問；沒有在收集時也不取文字寫入失敗。
    auto not_consented = interrupted_state();
    not_consented.enabled = false;
    auto other_failure = interrupted_state(DoctorStoreFailure::InvalidSchema);
    auto no_records = interrupted_state();
    no_records.has_retained_range = false;
    no_records.oldest_retained_ms = no_records.newest_retained_ms = 0;
    auto pending_clear = interrupted_state();
    pending_clear.pending_clear = true;
    for (const auto &state : {not_consented, other_failure, no_records, pending_clear}) {
        ReportHarness h;
        h.runtime_offers = true;
        h.doctor.queue(DoctorHostCommand::Status, status_reply(state));
        CHECK(h.open());
        CHECK(h.wait_requests(1));
        CHECK(pump_probe(h.hwnd));
        CHECK(h.doctor.confirmation_kinds().empty());
        CHECK(h.doctor.valid());
    }
    return 0;
}

static int test_runtime_no_offer_while_preview_exists() {
    ReportHarness h;
    h.runtime_offers = true;
    // 使用者自己的匯出停在預覽（儲存失敗但不是儲存類）：狀態中斷與文字寫入失敗都不詢問。
    auto readable = doctor_state(true, false);
    readable.raw_bytes = 1;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(readable));
    queue_export_through_preview(h.doctor);
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::SaveExport, true);
    h.doctor.queue_picker(h.temp.path() / L"user.zip");
    h.doctor.queue(DoctorHostCommand::Save, storage_failure_reply(DoctorStoreFailure::ExportLimit, 0));
    h.doctor.queue(DoctorHostCommand::Status, status_reply(interrupted_state()));
    CHECK(h.open());
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(5));
    CHECK(pump_probe(h.hwnd));
    CHECK(tick(h));
    CHECK(h.wait_requests(6));
    CHECK(pump_probe(h.hwnd));
    const auto kinds = h.doctor.confirmation_kinds();
    CHECK(kinds.size() == 1 && kinds[0] == DoctorSettingsConfirmation::SaveExport);
    CHECK(h.text(SettingsWindow::ID_DOCTOR_PREVIEW) != L"尚未建立匯出預覽。");
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_no_matching_records_makes_no_report() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    queue_runtime_flow(h.doctor, h.draft_file(), fake_doctor_zip(), 0);
    h.doctor.queue(DoctorHostCommand::Cancel, status_reply(doctor_state(true, true)));
    CHECK(h.open());
    CHECK(h.wait_requests(6));
    CHECK(pump_probe(h.hwnd));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"沒有對應的診斷記錄"));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(!fs::exists(h.draft_file()));
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == L"尚無本機錯誤回報草稿。");
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_step_failure_shows_reason_and_makes_no_report() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
    h.doctor.queue(DoctorHostCommand::Mark, storage_failure_reply(DoctorStoreFailure::IoError, 0x80070057));
    CHECK(h.open());
    CHECK(h.wait_requests(3));
    CHECK(pump_probe(h.hwnd));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"建立本機錯誤回報失敗"));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"資料存取失敗"));
    CHECK(!h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE));
    CHECK(!fs::exists(h.draft_file()));
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_storage_unavailable_then_user_mark_makes_no_report() {
    ReportHarness h;
    h.runtime_offers = true;
    h.no_report_directory = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
    h.doctor.queue(DoctorHostCommand::Mark, [](const DoctorHostRequest &request) {
        DoctorHostClientResult result;
        result.reply.mark = request.mark;
        result.reply.mark.epoch = kEpoch;
        result.reply.mark.action_time_ms = kMarkActionTimeMs;
        return result;
    });
    DoctorHostClientResult prepared;
    prepared.reply.snapshot = {kEpoch, kSnapshotHandle};
    h.doctor.queue(DoctorHostCommand::Prepare, prepared);
    DoctorHostClientResult previewed;
    previewed.reply.preview = DoctorExportPreview{kEpoch, 12, 3, 17'000, 29'000};
    h.doctor.queue(DoctorHostCommand::Preview, previewed);
    CHECK(h.open());
    CHECK(h.wait_requests(5));
    CHECK(pump_probe(h.hwnd));
    CHECK(contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"無法決定暫存位置"));
    // 使用者放掉預覽後自己標記：不得自動走回報流程。
    h.doctor.queue(DoctorHostCommand::Cancel, status_reply(doctor_state(true, true)));
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL)));
    CHECK(h.wait_requests(6));
    h.doctor.queue(DoctorHostCommand::Mark, [](const DoctorHostRequest &request) {
        DoctorHostClientResult result;
        result.reply.mark = request.mark;
        result.reply.mark.epoch = kEpoch;
        result.reply.mark.action_time_ms = kMarkActionTimeMs;
        return result;
    });
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(h.wait_requests(7));
    CHECK(pump_probe(h.hwnd));
    CHECK(h.doctor.requests().size() == 7);
    CHECK(h.doctor.confirmation_kinds().size() == 1);
    CHECK(h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY) == L"尚無本機錯誤回報草稿。");
    CHECK(h.doctor.valid());
    return 0;
}

static DoctorHostClientResult echo_mark_reply(const DoctorHostRequest &request) {
    DoctorHostClientResult result;
    result.reply.mark = request.mark;
    result.reply.mark.epoch = kEpoch;
    result.reply.mark.action_time_ms = kMarkActionTimeMs;
    return result;
}

/** 使用者先按「標記」，再由背景回報流程走完；回傳使用者標記的問題時間。 */
static std::int64_t user_mark_then_runtime_report(ReportHarness &h) {
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(0, 0));
    h.doctor.queue(DoctorHostCommand::Mark, echo_mark_reply);
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    queue_runtime_flow(h.doctor, h.draft_file(), fake_doctor_zip());
    if (!h.open() || !click(h.ctl(SettingsWindow::ID_DOCTOR_MARK)) || !h.wait_requests(3)) return -1;
    const auto issue = h.doctor.requests()[2].mark.selected_issue_time_ms;
    if (!tick(h) || !h.wait_requests(9)) return -1;
    return pump_messages_until(h.hwnd, [&] { return h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE); }) ? issue : -1;
}

static int test_runtime_report_keeps_user_mark_for_export() {
    ReportHarness h;
    const auto issue = user_mark_then_runtime_report(h);
    CHECK(issue > 0);
    // 回報自己的標記與使用者的不同，摘要用回報的時間。
    CHECK(h.doctor.requests()[5].mark.selected_issue_time_ms == kEditFailureTimeMs);
    CHECK(issue != kEditFailureTimeMs);
    CHECK(discard_report(h));
    // 使用者匯出：沿用原標記，不重新標記。
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::SaveExport, false);
    h.doctor.queue(DoctorHostCommand::Prepare, [] {
        DoctorHostClientResult prepared;
        prepared.reply.snapshot = {kEpoch, kSnapshotHandle};
        return prepared;
    }());
    DoctorHostClientResult previewed;
    previewed.reply.preview = DoctorExportPreview{kEpoch, 12, 3, 17'000, 29'000};
    h.doctor.queue(DoctorHostCommand::Preview, previewed);
    h.doctor.queue(DoctorHostCommand::Cancel, status_reply(doctor_state(true, true)));
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(12));
    const auto requests = h.doctor.requests();
    CHECK(requests[9].command == DoctorHostCommand::Prepare);
    CHECK(requests[9].mark.selected_issue_time_ms == issue);
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_report_without_user_mark_is_unchanged() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    queue_runtime_flow(h.doctor, h.draft_file(), fake_doctor_zip());
    CHECK(h.open());
    CHECK(h.wait_requests(6));
    CHECK(pump_messages_until(h.hwnd, [&] { return h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE); }));
    CHECK(discard_report(h));
    // 沒有使用者標記：匯出要重新標記，而不是沿用回報的標記。
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::SaveExport, false);
    h.doctor.queue(DoctorHostCommand::Mark, echo_mark_reply);
    DoctorHostClientResult prepared;
    prepared.reply.snapshot = {kEpoch, kSnapshotHandle};
    h.doctor.queue(DoctorHostCommand::Prepare, prepared);
    DoctorHostClientResult previewed;
    previewed.reply.preview = DoctorExportPreview{kEpoch, 12, 3, 17'000, 29'000};
    h.doctor.queue(DoctorHostCommand::Preview, previewed);
    h.doctor.queue(DoctorHostCommand::Cancel, status_reply(doctor_state(true, true)));
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(10));
    const auto requests = h.doctor.requests();
    CHECK(requests[6].command == DoctorHostCommand::Mark);
    CHECK(requests[6].mark.selected_issue_time_ms != kEditFailureTimeMs);
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_no_records_cancel_failure_leaves_no_stale_notice() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    queue_runtime_flow(h.doctor, h.draft_file(), fake_doctor_zip(), 0);
    h.doctor.queue(DoctorHostCommand::Cancel, storage_failure_reply(DoctorStoreFailure::IoError, 0x80070057));
    CHECK(h.open());
    CHECK(h.wait_requests(6));
    CHECK(pump_probe(h.hwnd));
    CHECK(!contains(h.text(SettingsWindow::ID_DOCTOR_RESULT), L"沒有對應的診斷記錄"));
    CHECK(h.enabled(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL));
    // 使用者自己取消預覽：顯示正常的取消訊息。
    h.doctor.queue(DoctorHostCommand::Cancel, status_reply(doctor_state(true, true)));
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL)));
    CHECK(h.wait_requests(7));
    CHECK(pump_probe(h.hwnd));
    const auto result = h.text(SettingsWindow::ID_DOCTOR_RESULT);
    CHECK(contains(result, L"已取消 Doctor 匯出預覽"));
    CHECK(!contains(result, L"沒有對應的診斷記錄"));
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_report_retained_preview_keeps_report_issue_time() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(0, 0));
    h.doctor.queue(DoctorHostCommand::Mark, echo_mark_reply);
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(kEditFailureTimeMs, kEditFailureCode));
    // 回報流程：暫存的 Save 因磁碟已滿失敗，預覽保留。
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
    h.doctor.queue(DoctorHostCommand::Mark, echo_mark_reply);
    DoctorHostClientResult prepared;
    prepared.reply.snapshot = {kEpoch, kSnapshotHandle};
    h.doctor.queue(DoctorHostCommand::Prepare, prepared);
    DoctorHostClientResult previewed;
    previewed.reply.preview = DoctorExportPreview{kEpoch, 12, 3, 17'000, 29'000};
    h.doctor.queue(DoctorHostCommand::Preview, previewed);
    h.doctor.queue(DoctorHostCommand::Save,
                   storage_failure_reply(DoctorStoreFailure::DiskFull, static_cast<std::int32_t>(0x80070070)));
    CHECK(h.open());
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_MARK)));
    CHECK(h.wait_requests(3));
    const auto user_issue = h.doctor.requests()[2].mark.selected_issue_time_ms;
    CHECK(user_issue > 0 && user_issue != kEditFailureTimeMs);
    CHECK(tick(h));
    CHECK(h.wait_requests(9));
    CHECK(pump_probe(h.hwnd));
    CHECK(h.enabled(SettingsWindow::ID_DOCTOR_EXPORT_CANCEL));
    // 使用者儲存預覽也因磁碟錯誤失敗，同意建立回報：摘要仍用回報自己的問題時間。
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::SaveExport, true);
    h.doctor.queue_picker(h.temp.path() / L"user.zip");
    h.doctor.queue(DoctorHostCommand::Save,
                   storage_failure_reply(DoctorStoreFailure::DiskFull, static_cast<std::int32_t>(0x80070070)));
    h.doctor.queue_confirmation(DoctorSettingsConfirmation::CreateReport, true);
    h.doctor.queue(DoctorHostCommand::Save, [draft = h.draft_file(), zip = fake_doctor_zip()](const DoctorHostRequest &request) {
        if (request.destination == draft.wstring()) {
            std::ofstream file(draft, std::ios::binary);
            file.write(zip.data(), static_cast<std::streamsize>(zip.size()));
        }
        return status_reply(doctor_state(true, true));
    });
    CHECK(click(h.ctl(SettingsWindow::ID_DOCTOR_EXPORT)));
    CHECK(h.wait_requests(11));
    CHECK(pump_messages_until(h.hwnd, [&] { return h.enabled(SettingsWindow::ID_DOCTOR_REPORT_SAVE); }));
    const auto summary = h.text(SettingsWindow::ID_DOCTOR_REPORT_SUMMARY);
    CHECK(contains(summary, format_epoch_ms(kEditFailureTimeMs)));
    CHECK(!contains(summary, format_epoch_ms(user_issue)));
    CHECK(h.doctor.valid());
    return 0;
}

static int test_runtime_background_take_preserves_issue_editing() {
    ReportHarness h;
    h.runtime_offers = true;
    h.doctor.queue(DoctorHostCommand::Status, status_reply(doctor_state(true, true)));
    const auto take = h.doctor.queue(DoctorHostCommand::TakeEditFailure, edit_failure_reply(0, 0), true);
    auto options = doctor_options(h.doctor);
    options.doctor.runtime_report_offers = true;
    h.window = std::make_unique<SettingsWindow>(
        GetModuleHandleW(nullptr), h.temp.path() / L"settings.conf", SettingsWindow::CloseCallback{}, options);
    CHECK(h.window->create());
    h.hwnd = h.window->hwnd();
    h.doctor.expect_owner(h.hwnd);
    CHECK(pump_messages_until(h.hwnd, [&] { return WaitForSingleObject(take->entered, 0) == WAIT_OBJECT_0; }));
    CHECK(pump_probe(h.hwnd));
    // 取回進行中，問題時間與前後秒數仍可編輯，不被每次輪詢打斷。
    for (const int id : {SettingsWindow::ID_DOCTOR_MARK_RECENT, SettingsWindow::ID_DOCTOR_MARK_SPECIFIC,
                         SettingsWindow::ID_DOCTOR_ISSUE_DATE, SettingsWindow::ID_DOCTOR_ISSUE_TIME,
                         SettingsWindow::ID_DOCTOR_BEFORE_SECONDS, SettingsWindow::ID_DOCTOR_AFTER_SECONDS})
        CHECK(h.enabled(id));
    SetEvent(take->release);
    CHECK(WaitForSingleObject(take->completed, kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(pump_messages_until(h.hwnd, [&] { return h.idle(); }));
    CHECK(h.doctor.valid());
    return 0;
}

struct TestCase {
    const char *name;
    int (*run)();
};

constexpr TestCase kTests[] = {
    {"rule-report-header-lines", test_rule_report_shows_header_lines},
    {"rule-report-export-bytes", test_rule_report_export_is_byte_identical},
    {"rule-report-embedded-resource", test_rule_report_embedded_resource_matches_source},
    {"rule-report-cancel-writes-nothing", test_rule_report_cancel_writes_nothing},
    {"rule-report-write-failure", test_rule_report_write_failure_is_reported},
    {"rule-report-tab-switch", test_rule_report_tab_switch_keeps_other_pages},
    {"report-asked-only-for-storage-failures", test_report_asked_only_for_storage_failures},
    {"report-declined-keeps-retry", test_report_declined_keeps_retry},
    {"report-summary-and-two-entry-zip", test_report_summary_and_two_entry_zip},
    {"report-discard-and-leftover-cleanup", test_report_discard_and_leftover_cleanup},
    {"report-failure-message-follows-snapshot-state", test_report_failure_message_follows_snapshot_state},
    {"report-cleared-with-doctor-data", test_report_cleared_with_doctor_data},
    {"report-not-created-when-private-temp-fails", test_report_not_created_when_private_temp_fails},
    {"runtime-edit-failure-asks-and-builds-draft", test_runtime_edit_failure_asks_and_builds_draft},
    {"runtime-edit-failure-declined-not-asked-again", test_runtime_edit_failure_declined_is_not_asked_again},
    {"runtime-old-collector-silent", test_runtime_old_collector_rejecting_command_is_silent},
    {"runtime-interruption-asks-once", test_runtime_interruption_asks_once_and_builds_draft},
    {"runtime-interruption-declined-once", test_runtime_interruption_declined_asks_only_once},
    {"runtime-no-offer-other-states", test_runtime_no_offer_for_other_states},
    {"runtime-no-offer-with-preview", test_runtime_no_offer_while_preview_exists},
    {"runtime-no-matching-records", test_runtime_no_matching_records_makes_no_report},
    {"runtime-step-failure", test_runtime_step_failure_shows_reason_and_makes_no_report},
    {"runtime-storage-unavailable-user-mark", test_runtime_storage_unavailable_then_user_mark_makes_no_report},
    {"runtime-report-keeps-user-mark", test_runtime_report_keeps_user_mark_for_export},
    {"runtime-report-without-user-mark", test_runtime_report_without_user_mark_is_unchanged},
    {"runtime-no-records-cancel-failure", test_runtime_no_records_cancel_failure_leaves_no_stale_notice},
    {"runtime-report-retained-preview-issue-time", test_runtime_report_retained_preview_keeps_report_issue_time},
    {"runtime-background-take-preserves-editing", test_runtime_background_take_preserves_issue_editing},
    {"status-refresh-observes-collector-failure", test_status_refresh_observes_collector_failure},
    {
        "background-status-preserves-issue-editing",
        test_background_status_preserves_issue_editing,
    },
    {
        "toggle-consent-async-busy-and-status",
        test_toggle_consent_async_busy_and_status,
    },
    {
        "mark-recent-and-specific-local-time",
        test_mark_recent_and_specific_local_time,
    },
    {
        "off-history-mark-export-clear",
        test_off_history_supports_mark_export_and_clear,
    },
    {
        "export-reuses-unchanged-mark-and-tracks-edits",
        test_export_reuses_unedited_mark_and_tracks_edits,
    },
    {
        "export-prepare-preview-save",
        test_export_prepare_preview_save,
    },
    {
        "export-preview-and-picker-cancel",
        test_export_preview_and_picker_cancel,
    },
    {
        "save-stale-epoch",
        test_save_stale_epoch_discards_preview_and_never_reports_success,
    },
    {
        "authoritative-preview-and-cancel-failures",
        test_authoritative_preview_and_cancel_failures_release_preview,
    },
    {
        "transport-cancel-failures-keep-preview",
        test_transport_cancel_failures_keep_preview,
    },
    {
        "clear-cancel-and-failure",
        test_clear_cancel_and_failure_are_not_reported_as_success,
    },
    {
        "close-with-inflight-request",
        test_close_does_not_wait_for_inflight_host_request,
    },
    {
        "existing-settings-save-and-cancel",
        test_existing_settings_save_and_cancel_still_work,
    },
};

} // namespace

int main(int argc, char **argv) {
    std::cout << std::unitbuf;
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
        std::cerr << "Unknown doctor settings test case: "
                  << selected << '\n';
        return 2;
    }
    return 0;
}
