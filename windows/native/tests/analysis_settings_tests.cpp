#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <inputscope.h>

#include "../analysis_codec.hpp"
#include "../tools/settings_window.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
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

#define CHECK(...) \
    do { \
        if (!(__VA_ARGS__)) { \
            std::cerr << #__VA_ARGS__ << " line " << __LINE__ << '\n'; \
            return 1; \
        } \
    } while (false)

using namespace boshiamy;
using namespace boshiamy::analysis;
namespace fs = std::filesystem;

namespace {

constexpr DWORD kPumpTimeoutMs = 3'000;
constexpr DWORD kBlockedRequestTimeoutMs = 4'000;
constexpr ULONGLONG kCloseMustNotWaitMs = 1'000;
constexpr UINT kUiProbeMessage = WM_APP + 0x71;
constexpr UINT kAnalysisStatusTimer = 3200;
constexpr std::int64_t kGeneration = 7;

class OwnedTempDirectory {
public:
    OwnedTempDirectory() {
        std::error_code error;
        base_ = fs::weakly_canonical(
            fs::temp_directory_path(error), error);
        if (error || !base_.is_absolute()) {
            throw std::runtime_error(
                "Cannot resolve the temp directory");
        }
        for (unsigned attempt = 0; attempt != 64; ++attempt) {
            const auto candidate =
                base_ /
                (L"liu-kai-analysis-settings-tests-" +
                    std::to_wstring(
                        static_cast<unsigned long>(
                            GetCurrentProcessId())) +
                    L"-" + std::to_wstring(GetTickCount64()) +
                    L"-" + std::to_wstring(attempt));
            if (fs::create_directory(candidate, error)) {
                path_ = candidate;
                return;
            }
            error.clear();
        }
        throw std::runtime_error(
            "Cannot create a test temp directory");
    }

    OwnedTempDirectory(const OwnedTempDirectory &) = delete;
    OwnedTempDirectory &operator=(
        const OwnedTempDirectory &) = delete;

    ~OwnedTempDirectory() {
        std::error_code error;
        const auto resolved =
            fs::weakly_canonical(path_, error);
        if (error ||
            !resolved.is_absolute() ||
            resolved.parent_path() != base_ ||
            resolved.filename().wstring().rfind(
                L"liu-kai-analysis-settings-tests-", 0) != 0) {
            return;
        }
        fs::remove_all(resolved, error);
    }

    const fs::path &path() const noexcept {
        return path_;
    }

private:
    fs::path base_;
    fs::path path_;
};

class UiPriorityGuard {
public:
    UiPriorityGuard()
        : thread_(GetCurrentThread()),
          priority_(GetThreadPriority(thread_)) {
        DWORD_PTR process_mask = 0;
        DWORD_PTR system_mask = 0;
        if (GetProcessAffinityMask(
                GetCurrentProcess(),
                &process_mask,
                &system_mask)) {
            const DWORD_PTR one =
                process_mask &
                (~process_mask + 1);
            if (one) {
                target_affinity_ = one;
                affinity_ =
                    SetThreadAffinityMask(
                        thread_, one);
            }
        }
        SetThreadPriority(
            thread_,
            THREAD_PRIORITY_TIME_CRITICAL);
    }

    ~UiPriorityGuard() {
        SetThreadPriority(thread_, priority_);
        if (affinity_) {
            SetThreadAffinityMask(
                thread_, affinity_);
        }
    }

    DWORD_PTR current_affinity() const {
        return target_affinity_;
    }

private:
    HANDLE thread_;
    int priority_;
    DWORD_PTR affinity_ = 0;
    DWORD_PTR target_affinity_ = 0;
};

struct ReplyStep {
    using Responder = std::function<
        AnalysisHostClientResult(
            const AnalysisHostRequest &)>;

    ReplyStep(
        AnalysisHostCommand command_value,
        Responder responder_value,
        bool block_value,
        bool required_value = true)
        : command(command_value),
          respond(std::move(responder_value)),
          block(block_value),
          required(required_value),
          entered(CreateEventW(
              nullptr, TRUE, FALSE, nullptr)),
          release(CreateEventW(
              nullptr, TRUE, FALSE, nullptr)),
          completed(CreateEventW(
              nullptr, TRUE, FALSE, nullptr)) {
        if (!entered || !release || !completed) {
            throw std::runtime_error(
                "Cannot create a controlled request event");
        }
    }

    ~ReplyStep() {
        if (entered) CloseHandle(entered);
        if (release) CloseHandle(release);
        if (completed) CloseHandle(completed);
    }

    AnalysisHostCommand command;
    Responder respond;
    bool block;
    bool required;
    HANDLE entered;
    HANDLE release;
    HANDLE completed;
    std::atomic<DWORD> request_thread{0};
    std::atomic<bool> timed_out{false};
};

class FakeAnalysisState {
public:
    ~FakeAnalysisState() {
        std::lock_guard<std::mutex> guard(mutex_);
        for (const auto &step : steps_) {
            if (step->release) {
                SetEvent(step->release);
            }
        }
    }

    std::shared_ptr<ReplyStep> queue(
        AnalysisHostCommand command,
        AnalysisHostClientResult result,
        bool block = false,
        bool required = true) {
        return queue(
            command,
            [result](const AnalysisHostRequest &) {
                return result;
            },
            block,
            required);
    }

    std::shared_ptr<ReplyStep> queue(
        AnalysisHostCommand command,
        ReplyStep::Responder responder,
        bool block = false,
        bool required = true) {
        auto step = std::make_shared<ReplyStep>(
            command,
            std::move(responder),
            block,
            required);
        std::lock_guard<std::mutex> guard(mutex_);
        steps_.push_back(step);
        return step;
    }

    std::shared_ptr<ReplyStep> queue_optional(
        AnalysisHostCommand command,
        AnalysisHostClientResult result) {
        return queue(
            command,
            std::move(result),
            false,
            false);
    }

    void queue_confirmation(
        AnalysisSettingsConfirmation expected,
        bool accepted) {
        std::lock_guard<std::mutex> guard(mutex_);
        confirmations_.push_back({expected, accepted});
    }

    void queue_picker(
        std::optional<fs::path> selected) {
        std::lock_guard<std::mutex> guard(mutex_);
        pickers_.push_back(std::move(selected));
    }

    void expect_owner(HWND owner) {
        std::lock_guard<std::mutex> guard(mutex_);
        expected_owner_ = owner;
    }

    void fail_scope_call(
        std::size_t call,
        HRESULT result) {
        std::lock_guard<std::mutex> guard(mutex_);
        scope_failures_[call] = result;
    }

    AnalysisHostClientResult request(
        const AnalysisHostRequest &request) {
        std::shared_ptr<ReplyStep> step;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            const std::size_t index = requests_.size();
            requests_.push_back(request);
            if (index >= steps_.size()) {
                unexpected_ = true;
            } else {
                step = steps_[index];
                if (request.command != step->command) {
                    unexpected_ = true;
                }
            }
            if (step) {
                if (active_requests_ != 0) {
                    unexpected_ = true;
                }
                ++active_requests_;
            }
        }
        if (!step) {
            AnalysisHostClientResult rejected;
            rejected.failure =
                AnalysisHostClientFailure::InvalidRequest;
            return rejected;
        }

        step->request_thread.store(
            GetCurrentThreadId());
        SetEvent(step->entered);
        if (step->block &&
            WaitForSingleObject(
                step->release,
                kBlockedRequestTimeoutMs) != WAIT_OBJECT_0) {
            step->timed_out.store(true);
        }
        const AnalysisHostClientResult result =
            step->respond(request);
        {
            std::lock_guard<std::mutex> guard(mutex_);
            --active_requests_;
            if (request.command ==
                    AnalysisHostCommand::ConfirmPair &&
                result.failure ==
                    AnalysisHostClientFailure::None &&
                result.reply.protocol_failure ==
                    AnalysisHostProtocolFailure::None &&
                result.reply.outcome ==
                    AnalysisControlOutcome::Ack &&
                result.reply.failure ==
                    AnalysisStoreFailure::None) {
                ++confirmed_pairs_;
            }
        }
        SetEvent(step->completed);
        return result;
    }

    bool confirm(
        HWND owner,
        AnalysisSettingsConfirmation kind) {
        std::lock_guard<std::mutex> guard(mutex_);
        callback_threads_.push_back(
            GetCurrentThreadId());
        confirmation_kinds_.push_back(kind);
        if (!owner ||
            owner != expected_owner_ ||
            confirmations_.empty()) {
            unexpected_ = true;
            return false;
        }
        const auto reply = confirmations_.front();
        confirmations_.erase(
            confirmations_.begin());
        if (reply.first != kind) {
            unexpected_ = true;
        }
        return reply.second;
    }

    std::optional<fs::path> pick_save_path(
        HWND owner) {
        std::lock_guard<std::mutex> guard(mutex_);
        callback_threads_.push_back(
            GetCurrentThreadId());
        ++picker_calls_;
        if (!owner ||
            owner != expected_owner_ ||
            pickers_.empty()) {
            unexpected_ = true;
            return std::nullopt;
        }
        auto selected = std::move(pickers_.front());
        pickers_.erase(pickers_.begin());
        return selected;
    }

    HRESULT set_input_scope(
        HWND control,
        InputScope scope) {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto call = scope_call_count_++;
        scope_requests_[control].push_back(scope);
        const auto failure =
            scope_failures_.find(call);
        if (failure != scope_failures_.end()) {
            return failure->second;
        }
        return S_OK;
    }

    std::vector<AnalysisHostRequest> requests() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return requests_;
    }

    std::size_t request_count() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return requests_.size();
    }

    std::vector<AnalysisSettingsConfirmation>
    confirmation_kinds() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return confirmation_kinds_;
    }

    std::size_t picker_calls() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return picker_calls_;
    }

    std::size_t confirmed_pairs() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return confirmed_pairs_;
    }

    std::vector<InputScope> scopes_for(HWND control) const {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto found = scope_requests_.find(control);
        return found == scope_requests_.end()
            ? std::vector<InputScope>{}
            : found->second;
    }

    bool callbacks_ran_on(DWORD thread_id) const {
        std::lock_guard<std::mutex> guard(mutex_);
        return std::all_of(
            callback_threads_.begin(),
            callback_threads_.end(),
            [thread_id](DWORD value) {
                return value == thread_id;
            });
    }

    bool valid() const {
        std::lock_guard<std::mutex> guard(mutex_);
        if (unexpected_ ||
            active_requests_ != 0 ||
            requests_.size() >
                steps_.size()) {
            return false;
        }
        for (std::size_t index =
                 requests_.size();
             index < steps_.size();
             ++index) {
            if (steps_[index]->required) {
                return false;
            }
        }
        for (const auto &step : steps_) {
            if (step->timed_out.load()) {
                return false;
            }
        }
        return true;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<ReplyStep>> steps_;
    std::vector<AnalysisHostRequest> requests_;
    std::vector<std::pair<
        AnalysisSettingsConfirmation,
        bool>> confirmations_;
    std::vector<std::optional<fs::path>> pickers_;
    std::vector<AnalysisSettingsConfirmation>
        confirmation_kinds_;
    std::vector<DWORD> callback_threads_;
    std::map<HWND, std::vector<InputScope>>
        scope_requests_;
    std::map<std::size_t, HRESULT>
        scope_failures_;
    std::size_t scope_call_count_ = 0;
    std::size_t picker_calls_ = 0;
    std::size_t confirmed_pairs_ = 0;
    std::size_t active_requests_ = 0;
    HWND expected_owner_ = nullptr;
    bool unexpected_ = false;
};

class FakeAnalysis {
public:
    FakeAnalysis()
        : state_(std::make_shared<
            FakeAnalysisState>()) {}

    AnalysisSettingsUiHooks hooks() const {
        const auto state = state_;
        AnalysisSettingsUiHooks hooks;
        hooks.request =
            [state](const AnalysisHostRequest &request) {
                return state->request(request);
            };
        hooks.confirm =
            [state](
                HWND owner,
                AnalysisSettingsConfirmation kind) {
                return state->confirm(owner, kind);
            };
        hooks.pick_save_path =
            [state](HWND owner) {
                return state->pick_save_path(owner);
            };
        hooks.set_input_scope =
            [state](HWND control, InputScope scope) {
                return state->set_input_scope(
                    control, scope);
            };
        return hooks;
    }

    std::shared_ptr<ReplyStep> queue(
        AnalysisHostCommand command,
        AnalysisHostClientResult result,
        bool block = false,
        bool required = true) {
        return state_->queue(
            command,
            std::move(result),
            block,
            required);
    }

    std::shared_ptr<ReplyStep> queue(
        AnalysisHostCommand command,
        ReplyStep::Responder responder,
        bool block = false,
        bool required = true) {
        return state_->queue(
            command,
            std::move(responder),
            block,
            required);
    }

    std::shared_ptr<ReplyStep> queue_optional(
        AnalysisHostCommand command,
        AnalysisHostClientResult result) {
        return state_->queue_optional(
            command, std::move(result));
    }

    void fail_scope_call(
        std::size_t call,
        HRESULT result) {
        state_->fail_scope_call(call, result);
    }

    void queue_confirmation(
        AnalysisSettingsConfirmation expected,
        bool accepted) {
        state_->queue_confirmation(
            expected, accepted);
    }

    void queue_picker(
        std::optional<fs::path> selected) {
        state_->queue_picker(std::move(selected));
    }

    void expect_owner(HWND owner) {
        state_->expect_owner(owner);
    }

    std::vector<AnalysisHostRequest> requests() const {
        return state_->requests();
    }

    std::size_t request_count() const {
        return state_->request_count();
    }

    std::vector<AnalysisSettingsConfirmation>
    confirmation_kinds() const {
        return state_->confirmation_kinds();
    }

    std::size_t picker_calls() const {
        return state_->picker_calls();
    }

    std::size_t confirmed_pairs() const {
        return state_->confirmed_pairs();
    }

    std::vector<InputScope> scopes_for(
        HWND control) const {
        return state_->scopes_for(control);
    }

    bool callbacks_ran_on(DWORD thread_id) const {
        return state_->callbacks_ran_on(thread_id);
    }

    bool valid() const {
        return state_->valid();
    }

private:
    std::shared_ptr<FakeAnalysisState> state_;
};

template<class Predicate, class Observer>
static bool pump_messages_until(
    HWND dialog,
    Predicate predicate,
    Observer observer,
    DWORD timeout_ms = kPumpTimeoutMs) {
    const ULONGLONG deadline =
        GetTickCount64() + timeout_ms;
    for (;;) {
        if (predicate()) {
            return true;
        }
        MSG message{};
        while (PeekMessageW(
            &message, nullptr, 0, 0, PM_REMOVE)) {
            observer(message);
            if (message.message == WM_QUIT) {
                return predicate();
            }
            if (!IsWindow(dialog) ||
                !IsDialogMessageW(
                    dialog, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        if (predicate()) {
            return true;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            return false;
        }
        const DWORD remaining =
            static_cast<DWORD>(deadline - now);
        const DWORD wait =
            MsgWaitForMultipleObjectsEx(
                0,
                nullptr,
                remaining,
                QS_ALLINPUT,
                MWMO_INPUTAVAILABLE);
        if (wait == WAIT_FAILED ||
            wait == WAIT_TIMEOUT) {
            return predicate();
        }
    }
}

template<class Predicate>
static bool pump_messages_until(
    HWND dialog,
    Predicate predicate,
    DWORD timeout_ms = kPumpTimeoutMs) {
    return pump_messages_until(
        dialog,
        predicate,
        [](const MSG &) {},
        timeout_ms);
}

static bool pump_probe(HWND dialog) {
    bool observed = false;
    if (!PostMessageW(
            dialog, kUiProbeMessage, 0, 0)) {
        return false;
    }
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

static bool wait_for_posted_message(
    HWND window,
    UINT message,
    DWORD timeout_ms = kPumpTimeoutMs) {
    const ULONGLONG deadline =
        GetTickCount64() + timeout_ms;
    for (;;) {
        MSG queued{};
        if (PeekMessageW(
                &queued,
                window,
                message,
                message,
                PM_NOREMOVE)) {
            return true;
        }
        const auto now = GetTickCount64();
        if (now >= deadline) return false;
        const DWORD remaining =
            static_cast<DWORD>(deadline - now);
        const DWORD wait =
            MsgWaitForMultipleObjectsEx(
                0,
                nullptr,
                remaining,
                QS_POSTMESSAGE,
                MWMO_INPUTAVAILABLE);
        if (wait == WAIT_FAILED ||
            wait == WAIT_TIMEOUT) {
            return false;
        }
    }
}

static bool click(HWND control) {
    return control &&
        PostMessageW(
            control, BM_CLICK, 0, 0) != FALSE;
}

static std::wstring control_text(HWND control) {
    if (!control) {
        return {};
    }
    std::wstring text(8192, L'\0');
    const int copied = GetWindowTextW(
        control,
        text.data(),
        static_cast<int>(text.size()));
    text.resize((std::max)(0, copied));
    return text;
}

static bool contains(
    const std::wstring &text,
    const std::wstring &part) {
    return text.find(part) != std::wstring::npos;
}

static std::wstring list_text(
    HWND list,
    int row,
    int column) {
    wchar_t buffer[1024]{};
    LVITEMW item{};
    item.iSubItem = column;
    item.cchTextMax = static_cast<int>(
        std::size(buffer));
    item.pszText = buffer;
    const auto size = SendMessageW(
        list,
        LVM_GETITEMTEXTW,
        static_cast<WPARAM>(row),
        reinterpret_cast<LPARAM>(&item));
    buffer[static_cast<std::size_t>(size)] = L'\0';
    return buffer;
}

static void select_row(HWND list, int row) {
    ListView_SetItemState(
        list,
        row,
        LVIS_SELECTED | LVIS_FOCUSED,
        LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(list, row, FALSE);
}

static AnalysisControllerStatus status(
    bool enabled,
    bool collecting,
    std::int64_t generation = kGeneration) {
    AnalysisControllerStatus value;
    value.enabled = enabled;
    value.collecting = collecting;
    value.generation = generation;
    return value;
}

static bool same_snapshot(
    const AnalysisControllerSnapshot &left,
    const AnalysisControllerSnapshot &right) {
    return left.generation == right.generation &&
        left.handle == right.handle;
}

static AnalysisHostClientResult status_reply(
    const AnalysisControllerStatus &value) {
    AnalysisHostClientResult result;
    result.reply.outcome =
        AnalysisControlOutcome::Ack;
    result.reply.status = value;
    return result;
}

static AnalysisHostClientResult ack_reply(
    const AnalysisControllerStatus &value) {
    return status_reply(value);
}

static AnalysisHostClientResult prepare_reply(
    const AnalysisControllerSnapshot &snapshot,
    std::size_t pair_count,
    std::size_t observation_count) {
    AnalysisHostClientResult result =
        status_reply(
            AnalysisControllerStatus{});
    result.reply.snapshot = snapshot;
    result.reply.preview_pair_count =
        static_cast<std::uint64_t>(pair_count);
    result.reply.preview_observation_count =
        static_cast<std::uint64_t>(
            observation_count);
    return result;
}

static AnalysisHostClientResult preview_reply(
    const AnalysisControllerSnapshot &snapshot,
    const AnalysisSnapshot &value) {
    AnalysisHostClientResult result =
        prepare_reply(
            snapshot,
            value.pairs.size(),
            value.observations.size());
    result.reply.preview_tsv =
        AnalysisCodec::encode(value);
    result.reply.status =
        status(
            value.control.enabled,
            value.control.enabled);
    result.reply.status.generation =
        value.control.generation;
    return result;
}

static AnalysisSnapshot snapshot(
    bool enabled = false) {
    AnalysisSnapshot value;
    value.control = AnalysisControl{
        enabled,
        enabled ? 1 : 0,
        kGeneration,
        0,
        0,
        0,
    };
    return value;
}

static void queue_refresh(
    FakeAnalysis &analysis,
    const AnalysisSnapshot &value,
    std::uint64_t handle) {
    const AnalysisControllerSnapshot identity{
        value.control.generation,
        handle,
    };
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            identity,
            value.pairs.size(),
            value.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(identity, value));
    analysis.queue(
        AnalysisHostCommand::Cancel,
        ack_reply(status(
            value.control.enabled,
            value.control.enabled,
            value.control.generation)));
}

static SettingsWindowOptions analysis_options(
    FakeAnalysis &analysis,
    std::atomic<std::size_t> *doctor_requests =
        nullptr) {
    SettingsWindowOptions options;
    options.initial_page =
        SettingsWindowPage::Analysis;
    options.analysis = analysis.hooks();
    options.doctor.request =
        [doctor_requests](
            const doctor::DoctorHostRequest &) {
            if (doctor_requests) {
                ++*doctor_requests;
            }
            doctor::DoctorHostClientResult result;
            result.failure =
                doctor::DoctorHostClientFailure::
                    InvalidRequest;
            return result;
        };
    options.doctor.confirm =
        [](HWND, DoctorSettingsConfirmation) {
            return false;
        };
    options.doctor.pick_save_path =
        [](HWND) -> std::optional<fs::path> {
            return std::nullopt;
        };
    return options;
}

static bool analysis_ready(
    const SettingsWindow &window,
    const FakeAnalysis &analysis,
    std::size_t expected_requests = 4) {
    KillTimer(
        window.hwnd(),
        kAnalysisStatusTimer);
    return analysis.request_count() ==
            expected_requests &&
        IsWindowEnabled(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_TOGGLE));
}

static bool private_scope_requested(
    const FakeAnalysis &analysis,
    HWND control) {
    if (!control) {
        return false;
    }
    const auto scopes =
        analysis.scopes_for(control);
    return scopes.size() == 1 &&
        scopes.front() == IS_PRIVATE;
}

static AnalysisSnapshot populated_snapshot() {
    AnalysisSnapshot value = snapshot(true);
    value.pairs = {
        {
            {"AbC x", "ABC  x"},
            PairCategory::TYPO,
            3,
            100,
            300,
        },
        {
            {"平麼", "什麼"},
            PairCategory::UNKNOWN,
            9,
            200,
            400,
        },
        {
            {"a", "A"},
            PairCategory::MISSED_INPUT,
            3,
            250,
            300,
        },
    };
    value.observations = {
        {
            {
                ObservationKind::NO_MATCH,
                ObservationReason::
                    NO_MATCH_AT_CONFIRMATION,
                CodeKind::LIU,
                Language::TRADITIONAL,
                std::string("oeK"),
                std::nullopt,
            },
            8,
            100,
            500,
        },
        {
            {
                ObservationKind::REJECTED,
                ObservationReason::UNKNOWN,
                CodeKind::ZHUYIN,
                Language::JAPANESE,
                std::nullopt,
                CodeUnavailableReason::TOO_LONG,
            },
            2,
            200,
            600,
        },
    };
    return value;
}

static int test_default_off_consent_async_and_private_scope() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    std::atomic<std::size_t> doctor_requests{0};
    const auto empty = snapshot(false);
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(false, false)));
    queue_refresh(analysis, empty, 10);
    analysis.queue_confirmation(
        AnalysisSettingsConfirmation::Enable, false);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(
            analysis, &doctor_requests));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));

    CHECK(TabCtrl_GetCurSel(
        window.control(SettingsWindow::ID_TAB)) ==
        static_cast<int>(
            SettingsWindowPage::Analysis));
    CHECK(SendMessageW(
        window.control(
            SettingsWindow::ID_ANALYSIS_TOGGLE),
        BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    CHECK(doctor_requests.load() == 0);
    CHECK(private_scope_requested(
        analysis,
        window.control(
            SettingsWindow::
                ID_ANALYSIS_WRONG)));
    CHECK(private_scope_requested(
        analysis,
        window.control(
            SettingsWindow::
                ID_ANALYSIS_CORRECT)));
    CHECK(private_scope_requested(
        analysis,
        window.control(
            SettingsWindow::
                ID_ANALYSIS_PREVIEW)));
    CHECK(Header_GetItemCount(
        ListView_GetHeader(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_PAIR_LIST))) == 5);
    CHECK(Header_GetItemCount(
        ListView_GetHeader(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_OBSERVATION_LIST))) == 6);

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_TOGGLE)));
    CHECK(pump_probe(hwnd));
    CHECK(analysis.request_count() == 4);
    CHECK(SendMessageW(
        window.control(
            SettingsWindow::ID_ANALYSIS_TOGGLE),
        BM_GETCHECK, 0, 0) == BST_UNCHECKED);

    analysis.queue_confirmation(
        AnalysisSettingsConfirmation::Enable, true);
    auto blocked = analysis.queue(
        AnalysisHostCommand::Enable,
        ack_reply(status(true, true)),
        true);
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_TOGGLE)));
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(
            blocked->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(blocked->request_thread.load() !=
        GetCurrentThreadId());
    CHECK(!IsWindowEnabled(
        window.control(
            SettingsWindow::ID_ANALYSIS_TOGGLE)));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_TOGGLE)));
    CHECK(pump_probe(hwnd));
    CHECK(analysis.request_count() == 5);
    SetEvent(blocked->release);
    CHECK(pump_messages_until(hwnd, [&] {
        return SendMessageW(
            window.control(
                SettingsWindow::ID_ANALYSIS_TOGGLE),
            BM_GETCHECK, 0, 0) == BST_CHECKED &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_TOGGLE));
    }));

    const auto confirmations =
        analysis.confirmation_kinds();
    CHECK(confirmations.size() == 2);
    CHECK(confirmations[0] ==
        AnalysisSettingsConfirmation::Enable);
    CHECK(confirmations[1] ==
        AnalysisSettingsConfirmation::Enable);
    CHECK(doctor_requests.load() == 0);
    CHECK(analysis.callbacks_ran_on(
        GetCurrentThreadId()));
    analysis.queue(
        AnalysisHostCommand::Disable,
        ack_reply(status(false, false)));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_TOGGLE)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            SendMessageW(
                window.control(
                    SettingsWindow::
                        ID_ANALYSIS_TOGGLE),
                BM_GETCHECK,
                0,
                0) == BST_UNCHECKED &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_TOGGLE));
    }));
    CHECK(doctor_requests.load() == 0);
    CHECK(analysis.confirmed_pairs() == 0);
    CHECK(analysis.valid());
    return 0;
}

static int test_private_scope_failure_stays_visible_and_fail_closed() {
    for (std::size_t failed_call = 0;
         failed_call < 3;
         ++failed_call) {
        OwnedTempDirectory temp;
        FakeAnalysis analysis;
        analysis.fail_scope_call(
            failed_call,
            static_cast<HRESULT>(
                E_ACCESSDENIED));
        const auto data =
            populated_snapshot();
        analysis.queue(
            AnalysisHostCommand::Status,
            status_reply(
                status(true, true)));
        queue_refresh(analysis, data, 15);

        SettingsWindow window(
            GetModuleHandleW(nullptr),
            temp.path() /
                (L"privacy-" +
                    std::to_wstring(
                        failed_call) +
                    L".conf"),
            {},
            analysis_options(analysis));
        CHECK(window.create());
        const HWND hwnd = window.hwnd();
        analysis.expect_owner(hwnd);
        CHECK(pump_messages_until(
            hwnd,
            [&] {
                return analysis_ready(
                    window, analysis);
            }));

        const HWND actual[] = {
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_WRONG),
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_CORRECT),
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_PREVIEW),
        };
        for (HWND control : actual) {
            CHECK(private_scope_requested(
                analysis, control));
        }
        CHECK(!IsWindowEnabled(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_WRONG)));
        CHECK(!IsWindowEnabled(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_CORRECT)));
        CHECK(!IsWindowEnabled(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_CONFIRM)));
        CHECK(!IsWindowEnabled(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_PREVIEW)));
        CHECK(!IsWindowEnabled(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT)));
        const auto result_text =
            control_text(window.control(
                SettingsWindow::
                    ID_ANALYSIS_RESULT));
        const auto status_text =
            control_text(window.control(
                SettingsWindow::
                    ID_ANALYSIS_STATUS));
        CHECK(contains(
            result_text, L"私密"));
        CHECK(contains(
            result_text, L"IS_PRIVATE"));
        CHECK(contains(
            status_text, L"私密"));

        const HWND pair_list =
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_PAIR_LIST);
        const HWND observation_list =
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_OBSERVATION_LIST);
        CHECK(ListView_GetItemCount(pair_list) > 0);
        CHECK(ListView_GetItemCount(
            observation_list) > 0);
        select_row(pair_list, 0);
        select_row(observation_list, 0);
        CHECK(SendMessageW(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_CATEGORY),
            CB_SETCURSEL,
            2,
            0) == 2);

        const int blocked_commands[] = {
            SettingsWindow::
                ID_ANALYSIS_CATEGORY_EDIT,
            SettingsWindow::
                ID_ANALYSIS_PAIR_DELETE,
            SettingsWindow::
                ID_ANALYSIS_OBSERVATION_DELETE,
        };
        for (int command : blocked_commands) {
            CHECK(!IsWindowEnabled(
                window.control(command)));
            SendMessageW(
                hwnd,
                WM_COMMAND,
                MAKEWPARAM(
                    command,
                    BN_CLICKED),
                reinterpret_cast<LPARAM>(
                    window.control(command)));
        }

        SendMessageW(
            hwnd,
            WM_COMMAND,
            MAKEWPARAM(
                SettingsWindow::
                    ID_ANALYSIS_CONFIRM,
                BN_CLICKED),
            reinterpret_cast<LPARAM>(
                window.control(
                    SettingsWindow::
                        ID_ANALYSIS_CONFIRM)));
        SendMessageW(
            hwnd,
            WM_COMMAND,
            MAKEWPARAM(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT,
                BN_CLICKED),
            reinterpret_cast<LPARAM>(
                window.control(
                    SettingsWindow::
                        ID_ANALYSIS_EXPORT)));
        CHECK(pump_probe(hwnd));
        CHECK(analysis.request_count() == 4);
        CHECK(analysis.picker_calls() == 0);
        CHECK(analysis.confirmation_kinds()
            .empty());

        analysis.queue(
            AnalysisHostCommand::Status,
            status_reply(
                status(true, true)));
        SendMessageW(
            hwnd,
            WM_TIMER,
            kAnalysisStatusTimer,
            0);
        CHECK(pump_messages_until(hwnd, [&] {
            return analysis.request_count() ==
                    5 &&
                IsWindowEnabled(window.control(
                    SettingsWindow::
                        ID_ANALYSIS_TOGGLE));
        }));
        CHECK(contains(control_text(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_RESULT)),
            L"IS_PRIVATE"));
        CHECK(contains(control_text(
            window.control(
                SettingsWindow::
                    ID_ANALYSIS_STATUS)),
            L"私密"));

        AnalysisHostClientResult timeout;
        timeout.failure =
            AnalysisHostClientFailure::Timeout;
        analysis.queue(
            AnalysisHostCommand::Prepare,
            timeout);
        SendMessageW(
            hwnd,
            WM_COMMAND,
            MAKEWPARAM(
                SettingsWindow::
                    ID_ANALYSIS_REFRESH,
                BN_CLICKED),
            reinterpret_cast<LPARAM>(
                window.control(
                    SettingsWindow::
                        ID_ANALYSIS_REFRESH)));
        CHECK(pump_messages_until(
            hwnd,
            [&] {
                return analysis_ready(
                    window, analysis, 6);
            }));
        const auto refresh_result_text =
            control_text(window.control(
                SettingsWindow::
                    ID_ANALYSIS_RESULT));
        CHECK(contains(
            refresh_result_text, L"私密"));
        CHECK(contains(
            refresh_result_text, L"IS_PRIVATE"));
        CHECK(contains(
            refresh_result_text, L"逾時"));

        analysis.queue(
            AnalysisHostCommand::Status,
            timeout);
        SendMessageW(
            hwnd,
            WM_TIMER,
            kAnalysisStatusTimer,
            0);
        CHECK(pump_messages_until(
            hwnd,
            [&] {
                return analysis.request_count() ==
                        7 &&
                    contains(
                        control_text(
                            window.control(
                                SettingsWindow::
                                    ID_ANALYSIS_STATUS)),
                        L"逾時");
            }));
        const auto timeout_status_text =
            control_text(window.control(
                SettingsWindow::
                    ID_ANALYSIS_STATUS));
        CHECK(contains(
            timeout_status_text, L"私密"));
        CHECK(contains(
            timeout_status_text, L"IS_PRIVATE"));
        CHECK(contains(
            timeout_status_text, L"逾時"));
        CHECK(analysis.valid());
    }
    return 0;
}

static int test_ranked_rows_and_manual_actions() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 20);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));

    const HWND pair_list = window.control(
        SettingsWindow::ID_ANALYSIS_PAIR_LIST);
    const HWND observation_list = window.control(
        SettingsWindow::
            ID_ANALYSIS_OBSERVATION_LIST);
    CHECK(ListView_GetItemCount(pair_list) == 3);
    CHECK(list_text(pair_list, 0, 0) ==
        L"平麼");
    CHECK(list_text(pair_list, 0, 1) ==
        L"什麼");
    CHECK(list_text(pair_list, 1, 0) ==
        L"AbC x");
    CHECK(list_text(pair_list, 2, 0) ==
        L"a");
    CHECK(ListView_GetItemCount(
        observation_list) == 2);
    CHECK(list_text(observation_list, 0, 0) ==
        L"oeK");
    CHECK(list_text(observation_list, 1, 0) ==
        L"無法取得：過長");
    CHECK(list_text(observation_list, 1, 1) ==
        L"UNKNOWN");
    CHECK(analysis.scopes_for(
        window.control(
            SettingsWindow::
                ID_ANALYSIS_PREVIEW)).size() == 1);

    CHECK(SetWindowTextW(
        window.control(
            SettingsWindow::ID_ANALYSIS_WRONG),
        L" A b "));
    CHECK(SetWindowTextW(
        window.control(
            SettingsWindow::ID_ANALYSIS_CORRECT),
        L"a B　"));
    analysis.queue_confirmation(
        AnalysisSettingsConfirmation::ConfirmPair,
        false);
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_CONFIRM)));
    CHECK(pump_probe(hwnd));
    CHECK(analysis.request_count() == 4);
    CHECK(analysis.confirmed_pairs() == 0);

    analysis.queue_confirmation(
        AnalysisSettingsConfirmation::ConfirmPair,
        true);
    auto blocked = analysis.queue(
        AnalysisHostCommand::ConfirmPair,
        ack_reply(status(true, true)),
        true);
    queue_refresh(analysis, data, 21);
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_CONFIRM)));
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(
            blocked->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_CONFIRM)));
    CHECK(pump_probe(hwnd));
    CHECK(analysis.request_count() == 5);
    SetEvent(blocked->release);
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 8 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_CONFIRM));
    }));
    CHECK(analysis.confirmed_pairs() == 1);
    auto requests = analysis.requests();
    CHECK(requests[4].command ==
        AnalysisHostCommand::ConfirmPair);
    CHECK(requests[4].generation == kGeneration);
    CHECK(requests[4].pair.wrong == " A b ");
    CHECK(requests[4].pair.correct ==
        "a B\xe3\x80\x80");

    select_row(pair_list, 0);
    SendMessageW(
        window.control(
            SettingsWindow::ID_ANALYSIS_CATEGORY),
        CB_SETCURSEL,
        static_cast<int>(
            PairCategory::CANDIDATE_SELECTION),
        0);
    analysis.queue(
        AnalysisHostCommand::EditCategory,
        ack_reply(status(true, true)));
    queue_refresh(analysis, data, 22);
    CHECK(click(window.control(
        SettingsWindow::
            ID_ANALYSIS_CATEGORY_EDIT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 12 &&
            ListView_GetItemCount(pair_list) == 3 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_REFRESH)) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    requests = analysis.requests();
    CHECK(requests[8].pair ==
        PairKey{"平麼", "什麼"});
    CHECK(requests[8].category ==
        PairCategory::CANDIDATE_SELECTION);

    select_row(pair_list, 0);
    analysis.queue(
        AnalysisHostCommand::DeletePair,
        ack_reply(status(true, true)));
    queue_refresh(analysis, data, 23);
    CHECK(click(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_DELETE)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 16 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_REFRESH)) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(analysis.requests()[12].pair ==
        PairKey{"平麼", "什麼"});

    select_row(observation_list, 0);
    analysis.queue(
        AnalysisHostCommand::DeleteObservation,
        ack_reply(status(true, true)));
    queue_refresh(analysis, data, 24);
    CHECK(click(window.control(
        SettingsWindow::
            ID_ANALYSIS_OBSERVATION_DELETE)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 20 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_REFRESH)) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(analysis.requests()[16].observation ==
        data.observations[0].key);
    CHECK(analysis.valid());
    return 0;
}

static int test_preview_save_retry_keeps_frozen_snapshot() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 30);

    const AnalysisControllerSnapshot export_snapshot{
        kGeneration, 31};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            export_snapshot,
            data.pairs.size(),
            data.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(export_snapshot, data));
    analysis.queue_picker(std::nullopt);
    const fs::path first =
        temp.path() / L"first.tsv";
    const fs::path retry =
        temp.path() / L"retry.tsv";
    analysis.queue_picker(first);
    AnalysisHostClientResult write_failed;
    write_failed.reply.outcome =
        AnalysisControlOutcome::Failure;
    write_failed.reply.failure =
        AnalysisStoreFailure::PermissionDenied;
    write_failed.reply.platform_result_code = 5;
    write_failed.reply.status =
        status(true, true);
    analysis.queue(
        AnalysisHostCommand::Save,
        write_failed);
    analysis.queue_picker(retry);
    auto retry_save = analysis.queue(
        AnalysisHostCommand::Save,
        ack_reply(status(true, true)),
        true);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT));
    }));
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 3);
    const auto reviewed =
        control_text(window.control(
            SettingsWindow::
                ID_ANALYSIS_PREVIEW));
    CHECK(contains(reviewed, L"LIUKAI_ANALYSIS"));
    CHECK(contains(reviewed, L"平麼"));
    CHECK(contains(reviewed, L"oeK"));

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_probe(hwnd));
    CHECK(analysis.request_count() == 6);
    CHECK(analysis.picker_calls() == 1);
    CHECK(IsWindowEnabled(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_PREVIEW)) ==
        reviewed);
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 3);

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 7 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_PREVIEW)) ==
        reviewed);
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"失敗"));
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 3);

    const auto save_completed = [&] {
        return analysis_ready(
                window, analysis, 8) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    };
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    const bool retry_save_entered =
        pump_messages_until(hwnd, [&] {
            return WaitForSingleObject(
                retry_save->entered, 0) ==
                WAIT_OBJECT_0;
        });
    const bool completed_while_reply_held =
        save_completed();
    SetEvent(retry_save->release);
    CHECK(retry_save_entered);
    CHECK(!completed_while_reply_held);
    CHECK(pump_messages_until(hwnd, save_completed));
    const auto requests = analysis.requests();
    CHECK(requests[4].command ==
        AnalysisHostCommand::Prepare);
    CHECK(requests[5].command ==
        AnalysisHostCommand::Preview);
    CHECK(requests[6].command ==
        AnalysisHostCommand::Save);
    CHECK(requests[7].command ==
        AnalysisHostCommand::Save);
    CHECK(same_snapshot(
        requests[6].snapshot, export_snapshot));
    CHECK(same_snapshot(
        requests[7].snapshot, export_snapshot));
    CHECK(requests[6].destination ==
        first.wstring());
    CHECK(requests[7].destination ==
        retry.wstring());
    CHECK(std::count_if(
        requests.begin(),
        requests.end(),
        [](const auto &request) {
            return request.command ==
                AnalysisHostCommand::Prepare;
        }) == 2);
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"已儲存"));
    CHECK(analysis.valid());
    return 0;
}

static int test_busy_and_cancel_release_only_preview() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    AnalysisHostClientResult busy;
    busy.reply.outcome =
        AnalysisControlOutcome::Busy;
    busy.reply.status = status(true, true);
    analysis.queue(
        AnalysisHostCommand::Prepare,
        busy);
    queue_refresh(analysis, data, 40);
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            AnalysisControllerSnapshot{
                kGeneration, 41},
            data.pairs.size(),
            data.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(
            AnalysisControllerSnapshot{
                kGeneration, 41},
            data));
    analysis.queue(
        AnalysisHostCommand::Cancel,
        ack_reply(status(true, true)));

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd, [&] { return analysis_ready(
            window, analysis, 2); }));
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"忙碌"));
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 0);

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_REFRESH)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 5 &&
            ListView_GetItemCount(window.control(
                SettingsWindow::
                    ID_ANALYSIS_PAIR_LIST)) == 3 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_REFRESH)) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 7 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(click(window.control(
        SettingsWindow::
            ID_ANALYSIS_EXPORT_CANCEL)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis_ready(
                window, analysis, 8) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 3);
    const auto requests = analysis.requests();
    CHECK(std::none_of(
        requests.begin(),
        requests.end(),
        [](const AnalysisHostRequest &request) {
            return request.command ==
                AnalysisHostCommand::
                    ClearAndDisable;
        }));
    CHECK(analysis.valid());
    return 0;
}

static int test_refresh_decode_failure_survives_cancel_success() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto existing =
        populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, existing, 42);
    const AnalysisControllerSnapshot snapshot{
        kGeneration, 43};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            snapshot,
            existing.pairs.size(),
            existing.observations.size()));
    AnalysisHostClientResult invalid_preview =
        preview_reply(
            snapshot,
            existing);
    invalid_preview.reply.preview_tsv =
        "LIUKAI_ANALYSIS\t1\n\377";
    analysis.queue(
        AnalysisHostCommand::Preview,
        invalid_preview);
    analysis.queue(
        AnalysisHostCommand::Cancel,
        ack_reply(status(true, true)));

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 4 &&
            ListView_GetItemCount(
                window.control(
                    SettingsWindow::
                        ID_ANALYSIS_PAIR_LIST)) == 3 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_REFRESH)) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_REFRESH)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 7 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_REFRESH)) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    const auto text = control_text(
        window.control(
            SettingsWindow::
                ID_ANALYSIS_RESULT));
    CHECK(contains(
        text, L"AnalysisCodec"));
    CHECK(!contains(
        text, L"已重新整理"));
    CHECK(!contains(
        text, L"IS_PRIVATE"));
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 3);
    CHECK(analysis.valid());
    return 0;
}

static int test_clear_cancel_failure_and_retry() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 50);
    analysis.queue_confirmation(
        AnalysisSettingsConfirmation::
            ClearAndDisable,
        false);
    analysis.queue_confirmation(
        AnalysisSettingsConfirmation::
            ClearAndDisable,
        true);
    AnalysisHostClientResult failed;
    failed.reply.outcome =
        AnalysisControlOutcome::Failure;
    failed.reply.failure =
        AnalysisStoreFailure::DiskFull;
    failed.reply.platform_result_code = 112;
    failed.reply.status = status(false, false);
    failed.reply.status.failure =
        AnalysisStoreFailure::DiskFull;
    analysis.queue(
        AnalysisHostCommand::ClearAndDisable,
        failed);
    analysis.queue_confirmation(
        AnalysisSettingsConfirmation::
            ClearAndDisable,
        true);
    AnalysisHostClientResult cleared =
        ack_reply(status(false, false, kGeneration + 1));
    cleared.reply.clear_result =
        ClearResult::CLEARED;
    analysis.queue(
        AnalysisHostCommand::ClearAndDisable,
        cleared);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_CLEAR)));
    CHECK(pump_probe(hwnd));
    CHECK(analysis.request_count() == 4);
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"取消"));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_CLEAR)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 5 &&
            contains(control_text(window.control(
                SettingsWindow::
                    ID_ANALYSIS_RESULT)),
                L"失敗");
    }));
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 3);
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_STATUS)),
        L"磁碟"));

    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_CLEAR)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            contains(control_text(window.control(
                SettingsWindow::
                    ID_ANALYSIS_RESULT)),
                L"已清除");
    }));
    CHECK(SendMessageW(
        window.control(
            SettingsWindow::ID_ANALYSIS_TOGGLE),
        BM_GETCHECK, 0, 0) == BST_UNCHECKED);
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 0);
    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_OBSERVATION_LIST)) == 0);
    CHECK(analysis.valid());
    return 0;
}

static int test_stale_save_clears_preview_without_reprepare() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 100);
    const AnalysisControllerSnapshot frozen{
        kGeneration, 101};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            frozen,
            data.pairs.size(),
            data.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(frozen, data));
    const fs::path destination =
        temp.path() / L"stale-analysis.tsv";
    analysis.queue_picker(destination);
    AnalysisHostClientResult stale;
    stale.reply.outcome =
        AnalysisControlOutcome::Failure;
    stale.reply.failure =
        AnalysisStoreFailure::
            GenerationMismatch;
    stale.reply.status =
        status(true, true, kGeneration + 1);
    analysis.queue(
        AnalysisHostCommand::Save,
        stale);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT));
    }));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 7 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT));
    }));

    CHECK(ListView_GetItemCount(window.control(
        SettingsWindow::
            ID_ANALYSIS_PAIR_LIST)) == 3);
    CHECK(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_PREVIEW)) ==
        L"尚未建立固定 TSV 預覽。");
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"過期"));
    CHECK(!contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"已儲存"));
    const auto requests = analysis.requests();
    CHECK(std::count_if(
        requests.begin(),
        requests.end(),
        [](const AnalysisHostRequest &request) {
            return request.command ==
                AnalysisHostCommand::Prepare;
        }) == 2);
    CHECK(requests.back().command ==
        AnalysisHostCommand::Save);
    CHECK(same_snapshot(
        requests.back().snapshot, frozen));
    CHECK(analysis.valid());
    return 0;
}

static int test_invalid_snapshot_refresh_releases_host_lost_preview() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    const AnalysisControllerSnapshot snapshot{
        kGeneration, 102};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(snapshot, 0, 0));
    AnalysisHostClientResult invalid;
    invalid.reply.outcome =
        AnalysisControlOutcome::Failure;
    invalid.reply.failure =
        AnalysisStoreFailure::
            InvalidSnapshot;
    invalid.reply.status =
        status(true, true);
    analysis.queue(
        AnalysisHostCommand::Preview,
        invalid);
    analysis.queue_optional(
        AnalysisHostCommand::Cancel,
        invalid);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() >= 3 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_TOGGLE));
    }));
    CHECK(analysis.request_count() == 3);
    CHECK(!IsWindowEnabled(window.control(
        SettingsWindow::
            ID_ANALYSIS_EXPORT_CANCEL)));
    CHECK(IsWindowEnabled(window.control(
        SettingsWindow::
            ID_ANALYSIS_REFRESH)));
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"過期"));
    CHECK(analysis.valid());
    return 0;
}

static int test_invalid_snapshot_save_releases_preview() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 103);
    const AnalysisControllerSnapshot snapshot{
        kGeneration, 104};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            snapshot,
            data.pairs.size(),
            data.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(snapshot, data));
    analysis.queue_picker(
        temp.path() / L"invalid-snapshot.tsv");
    AnalysisHostClientResult invalid;
    invalid.reply.outcome =
        AnalysisControlOutcome::Failure;
    invalid.reply.failure =
        AnalysisStoreFailure::
            InvalidSnapshot;
    invalid.reply.status =
        status(true, true);
    analysis.queue(
        AnalysisHostCommand::Save,
        invalid);
    analysis.queue_optional(
        AnalysisHostCommand::Cancel,
        invalid);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 7 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_TOGGLE));
    }));
    CHECK(!IsWindowEnabled(window.control(
        SettingsWindow::
            ID_ANALYSIS_EXPORT_CANCEL)));
    CHECK(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_PREVIEW)) ==
        L"尚未建立固定 TSV 預覽。");
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"無效"));
    CHECK(analysis.valid());
    return 0;
}

static int test_transport_timeout_keeps_preview_retryable() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 105);
    const AnalysisControllerSnapshot snapshot{
        kGeneration, 106};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            snapshot,
            data.pairs.size(),
            data.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(snapshot, data));
    analysis.queue_picker(
        temp.path() / L"timeout.tsv");
    AnalysisHostClientResult timeout;
    timeout.failure =
        AnalysisHostClientFailure::Timeout;
    analysis.queue(
        AnalysisHostCommand::Save,
        timeout);
    analysis.queue(
        AnalysisHostCommand::Cancel,
        ack_reply(status(true, true)));

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    const auto reviewed = control_text(
        window.control(
            SettingsWindow::
                ID_ANALYSIS_PREVIEW));
    CHECK(click(window.control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 7 &&
            IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT));
    }));
    CHECK(IsWindowEnabled(window.control(
        SettingsWindow::
            ID_ANALYSIS_EXPORT_CANCEL)));
    CHECK(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_PREVIEW)) ==
        reviewed);
    CHECK(contains(control_text(window.control(
        SettingsWindow::ID_ANALYSIS_RESULT)),
        L"逾時"));
    CHECK(click(window.control(
        SettingsWindow::
            ID_ANALYSIS_EXPORT_CANCEL)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis_ready(
                window, analysis, 8) &&
            !IsWindowEnabled(window.control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(analysis.valid());
    return 0;
}

static int test_two_windows_do_not_duplicate_confirm() {
    OwnedTempDirectory temp;
    UiPriorityGuard priority;
    const DWORD_PTR affinity =
        priority.current_affinity();
    FakeAnalysis first;
    FakeAnalysis second;
    const auto data = populated_snapshot();
    for (auto *analysis : {&first, &second}) {
        analysis->queue(
            AnalysisHostCommand::Status,
            status_reply(status(true, true)));
        queue_refresh(*analysis, data,
            analysis == &first ? 60 : 70);
    }
    first.queue_confirmation(
        AnalysisSettingsConfirmation::
            ConfirmPair,
        true);
    auto blocked = first.queue(
        AnalysisHostCommand::ConfirmPair,
        [affinity](
            const AnalysisHostRequest &) {
            if (affinity) {
                SetThreadAffinityMask(
                    GetCurrentThread(),
                    affinity);
            }
            SetThreadPriority(
                GetCurrentThread(),
                THREAD_PRIORITY_IDLE);
            return ack_reply(
                status(true, true));
        },
        true);
    queue_refresh(first, data, 61);
    second.queue_confirmation(
        AnalysisSettingsConfirmation::
            ConfirmPair,
        true);

    SettingsWindow first_window(
        GetModuleHandleW(nullptr),
        temp.path() / L"first.conf",
        {},
        analysis_options(first));
    SettingsWindow second_window(
        GetModuleHandleW(nullptr),
        temp.path() / L"second.conf",
        {},
        analysis_options(second));
    CHECK(first_window.create());
    CHECK(second_window.create());
    const HWND first_hwnd = first_window.hwnd();
    const HWND second_hwnd = second_window.hwnd();
    first.expect_owner(first_hwnd);
    second.expect_owner(second_hwnd);
    CHECK(pump_messages_until(
        first_hwnd,
        [&] { return analysis_ready(
            first_window, first); }));
    CHECK(pump_messages_until(
        second_hwnd,
        [&] { return analysis_ready(
            second_window, second); }));

    for (auto *window :
        {&first_window, &second_window}) {
        CHECK(SetWindowTextW(
            window->control(
                SettingsWindow::
                    ID_ANALYSIS_WRONG),
            L"跨窗"));
        CHECK(SetWindowTextW(
            window->control(
                SettingsWindow::
                    ID_ANALYSIS_CORRECT),
            L"跨視窗"));
    }
    CHECK(click(first_window.control(
        SettingsWindow::ID_ANALYSIS_CONFIRM)));
    CHECK(pump_messages_until(first_hwnd, [&] {
        return WaitForSingleObject(
            blocked->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(click(second_window.control(
        SettingsWindow::ID_ANALYSIS_CONFIRM)));
    CHECK(pump_probe(second_hwnd));
    CHECK(second.request_count() == 4);
    CHECK(second.confirmation_kinds().empty());
    CHECK(second.confirmed_pairs() == 0);
    CHECK(contains(control_text(
        second_window.control(
            SettingsWindow::
                ID_ANALYSIS_RESULT)),
        L"設定視窗"));

    SetEvent(blocked->release);
    CHECK(pump_messages_until(first_hwnd, [&] {
        return first.request_count() == 8 &&
            IsWindowEnabled(first_window.control(
                SettingsWindow::
                    ID_ANALYSIS_CONFIRM));
    }));
    CHECK(first.confirmed_pairs() == 1);
    CHECK(first.valid());

    second.queue(
        AnalysisHostCommand::ConfirmPair,
        ack_reply(status(true, true)));
    queue_refresh(second, data, 71);
    CHECK(click(second_window.control(
        SettingsWindow::ID_ANALYSIS_CONFIRM)));
    CHECK(pump_messages_until(second_hwnd, [&] {
        return second.request_count() == 8 &&
            IsWindowEnabled(
                second_window.control(
                    SettingsWindow::
                        ID_ANALYSIS_CONFIRM));
    }));
    CHECK(second.confirmed_pairs() == 1);
    CHECK(second.confirmation_kinds().size() == 1);
    CHECK(second.valid());
    return 0;
}

static int test_close_ignores_stale_completion_and_cleans_snapshot() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    AnalysisHostClientResult prepared =
        prepare_reply(
            AnalysisControllerSnapshot{
                kGeneration, 80},
            0,
            0);
    auto blocked = analysis.queue(
        AnalysisHostCommand::Prepare,
        prepared,
        true);
    auto cleanup = analysis.queue(
        AnalysisHostCommand::Cancel,
        ack_reply(status(true, true)));

    bool closed = false;
    auto window = std::make_unique<SettingsWindow>(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        [&] { closed = true; },
        analysis_options(analysis));
    CHECK(window->create());
    const HWND hwnd = window->hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(hwnd, [&] {
        return WaitForSingleObject(
            blocked->entered, 0) == WAIT_OBJECT_0;
    }));
    CHECK(blocked->request_thread.load() !=
        GetCurrentThreadId());
    CHECK(SendMessageW(
        hwnd, WM_CLOSE, 0, 0) == 0);
    CHECK(closed && !IsWindow(hwnd));
    const ULONGLONG started = GetTickCount64();
    window.reset();
    CHECK(GetTickCount64() - started <
        kCloseMustNotWaitMs);

    SetEvent(blocked->release);
    CHECK(WaitForSingleObject(
        blocked->completed,
        kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(
        cleanup->entered,
        kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(
        cleanup->completed,
        kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(analysis.requests().back().command ==
        AnalysisHostCommand::Cancel);
    CHECK(same_snapshot(
        analysis.requests().back().snapshot,
        AnalysisControllerSnapshot{
            kGeneration, 80}));
    CHECK(analysis.callbacks_ran_on(
        GetCurrentThreadId()));
    CHECK(analysis.valid());
    return 0;
}

static int test_ready_preview_close_cancels_once() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 82);
    const AnalysisControllerSnapshot snapshot{
        kGeneration, 83};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            snapshot,
            data.pairs.size(),
            data.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(snapshot, data));
    auto cleanup = analysis.queue(
        AnalysisHostCommand::Cancel,
        ack_reply(status(true, true)));
    auto duplicate_cleanup =
        analysis.queue_optional(
            AnalysisHostCommand::Cancel,
            ack_reply(status(true, true)));

    bool closed = false;
    auto window = std::make_unique<
        SettingsWindow>(
            GetModuleHandleW(nullptr),
            temp.path() / L"settings.conf",
            [&] { closed = true; },
            analysis_options(analysis));
    CHECK(window->create());
    const HWND hwnd = window->hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            *window, analysis); }));
    CHECK(SendMessageW(
        window->control(
            SettingsWindow::
                ID_ANALYSIS_EXPORT),
        BM_CLICK,
        0,
        0) == 0);
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            IsWindowEnabled(window->control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL)) &&
            IsWindowEnabled(window->control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT));
    }));
    CHECK(SendMessageW(
        hwnd, WM_CLOSE, 0, 0) == 0);
    CHECK(closed && !IsWindow(hwnd));
    CHECK(WaitForSingleObject(
        cleanup->completed,
        kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(
        duplicate_cleanup->entered,
        50) == WAIT_TIMEOUT);
    window.reset();
    CHECK(WaitForSingleObject(
        duplicate_cleanup->entered,
        1'000) == WAIT_TIMEOUT);
    CHECK(analysis.request_count() == 7);
    CHECK(analysis.valid());
    return 0;
}

static int test_completed_save_close_does_not_resurrect_cancel() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    const auto data = populated_snapshot();
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(true, true)));
    queue_refresh(analysis, data, 84);
    const AnalysisControllerSnapshot snapshot{
        kGeneration, 85};
    analysis.queue(
        AnalysisHostCommand::Prepare,
        prepare_reply(
            snapshot,
            data.pairs.size(),
            data.observations.size()));
    analysis.queue(
        AnalysisHostCommand::Preview,
        preview_reply(snapshot, data));
    analysis.queue_picker(
        temp.path() / L"complete-before-ui.tsv");
    auto saved = analysis.queue(
        AnalysisHostCommand::Save,
        ack_reply(status(true, true)));
    auto stale_cancel =
        analysis.queue_optional(
            AnalysisHostCommand::Cancel,
            ack_reply(status(true, true)));

    bool closed = false;
    auto window = std::make_unique<
        SettingsWindow>(
            GetModuleHandleW(nullptr),
            temp.path() / L"settings.conf",
            [&] { closed = true; },
            analysis_options(analysis));
    CHECK(window->create());
    const HWND hwnd = window->hwnd();
    analysis.expect_owner(hwnd);
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            *window, analysis); }));
    CHECK(click(window->control(
        SettingsWindow::ID_ANALYSIS_EXPORT)));
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 6 &&
            IsWindowEnabled(window->control(
                SettingsWindow::
                    ID_ANALYSIS_EXPORT_CANCEL));
    }));
    CHECK(SendMessageW(
        window->control(
            SettingsWindow::
                ID_ANALYSIS_EXPORT),
        BM_CLICK,
        0,
        0) == 0);
    CHECK(WaitForSingleObject(
        saved->completed,
        kPumpTimeoutMs) == WAIT_OBJECT_0);
    CHECK(wait_for_posted_message(
        hwnd,
        analysis_settings_ui_detail::
            AnalysisAsyncState::
                kCompletionMessage));
    CHECK(SendMessageW(
        hwnd, WM_CLOSE, 0, 0) == 0);
    CHECK(closed && !IsWindow(hwnd));
    window.reset();
    CHECK(WaitForSingleObject(
        stale_cancel->entered,
        1'000) == WAIT_TIMEOUT);
    CHECK(analysis.request_count() == 7);
    CHECK(analysis.valid());
    return 0;
}

static int test_status_poll_only_when_visible_and_errors_visible() {
    OwnedTempDirectory temp;
    FakeAnalysis analysis;
    analysis.queue(
        AnalysisHostCommand::Status,
        status_reply(status(false, false)));
    queue_refresh(analysis, snapshot(false), 90);
    AnalysisHostClientResult disconnected;
    disconnected.failure =
        AnalysisHostClientFailure::
            EndpointUnavailable;
    analysis.queue(
        AnalysisHostCommand::Status,
        disconnected);

    SettingsWindow window(
        GetModuleHandleW(nullptr),
        temp.path() / L"settings.conf",
        {},
        analysis_options(analysis));
    CHECK(window.create());
    const HWND hwnd = window.hwnd();
    CHECK(pump_messages_until(
        hwnd,
        [&] { return analysis_ready(
            window, analysis); }));

    TabCtrl_SetCurSel(
        window.control(SettingsWindow::ID_TAB),
        static_cast<int>(
            SettingsWindowPage::General));
    NMHDR notification{
        window.control(SettingsWindow::ID_TAB),
        SettingsWindow::ID_TAB,
        TCN_SELCHANGE,
    };
    SendMessageW(
        hwnd,
        WM_NOTIFY,
        SettingsWindow::ID_TAB,
        reinterpret_cast<LPARAM>(&notification));
    SendMessageW(
        hwnd,
        WM_TIMER,
        kAnalysisStatusTimer,
        0);
    CHECK(pump_probe(hwnd));
    CHECK(analysis.request_count() == 4);

    TabCtrl_SetCurSel(
        window.control(SettingsWindow::ID_TAB),
        static_cast<int>(
            SettingsWindowPage::Analysis));
    SendMessageW(
        hwnd,
        WM_NOTIFY,
        SettingsWindow::ID_TAB,
        reinterpret_cast<LPARAM>(&notification));
    SendMessageW(
        hwnd,
        WM_TIMER,
        kAnalysisStatusTimer,
        0);
    CHECK(pump_messages_until(hwnd, [&] {
        return analysis.request_count() == 5 &&
            contains(control_text(window.control(
                SettingsWindow::
                    ID_ANALYSIS_STATUS)),
                L"無法確認");
    }));
    CHECK(!IsWindowEnabled(window.control(
        SettingsWindow::ID_ANALYSIS_TOGGLE)));
    CHECK(analysis.valid());
    return 0;
}

struct TestCase {
    const char *name;
    int (*run)();
};

constexpr TestCase kTests[] = {
    {
        "default-off-consent-private-scope",
        test_default_off_consent_async_and_private_scope,
    },
    {
        "private-scope-failure-fail-closed",
        test_private_scope_failure_stays_visible_and_fail_closed,
    },
    {
        "ranked-rows-manual-actions",
        test_ranked_rows_and_manual_actions,
    },
    {
        "immutable-preview-save-retry",
        test_preview_save_retry_keeps_frozen_snapshot,
    },
    {
        "busy-and-preview-cancel",
        test_busy_and_cancel_release_only_preview,
    },
    {
        "refresh-decode-failure-stays-visible",
        test_refresh_decode_failure_survives_cancel_success,
    },
    {
        "clear-confirm-failure-retry",
        test_clear_cancel_failure_and_retry,
    },
    {
        "stale-save-no-reprepare",
        test_stale_save_clears_preview_without_reprepare,
    },
    {
        "invalid-snapshot-refresh-releases",
        test_invalid_snapshot_refresh_releases_host_lost_preview,
    },
    {
        "invalid-snapshot-save-releases",
        test_invalid_snapshot_save_releases_preview,
    },
    {
        "transport-timeout-keeps-preview",
        test_transport_timeout_keeps_preview_retryable,
    },
    {
        "two-windows-one-pending-confirm",
        test_two_windows_do_not_duplicate_confirm,
    },
    {
        "close-stale-completion-cleanup",
        test_close_ignores_stale_completion_and_cleans_snapshot,
    },
    {
        "ready-preview-close-once",
        test_ready_preview_close_cancels_once,
    },
    {
        "completed-save-close-no-resurrection",
        test_completed_save_close_does_not_resurrect_cancel,
    },
    {
        "visible-status-poll-and-errors",
        test_status_poll_only_when_visible_and_errors_visible,
    },
};

} // namespace

int main(int argc, char **argv) {
    std::cout << std::unitbuf;
    if (argc > 2) {
        return 2;
    }
    const std::string selected =
        argc == 2 ? argv[1] : std::string();
    bool found = selected.empty();
    for (const auto &test : kTests) {
        if (!selected.empty() &&
            selected != test.name) {
            continue;
        }
        found = true;
        const int result = test.run();
        if (result != 0) {
            std::cerr << "FAILED: "
                      << test.name << '\n';
            return result;
        }
        std::cout << "PASS: "
                  << test.name << '\n';
    }
    if (!found) {
        std::cerr
            << "Unknown analysis settings test case: "
            << selected << '\n';
        return 2;
    }
    return 0;
}
