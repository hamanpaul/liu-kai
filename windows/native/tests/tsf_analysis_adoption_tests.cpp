#define WIN32_LEAN_AND_MEAN
#define LIUKAI_TSF_ANALYSIS_SERVICE_TESTING 1
#include <windows.h>
#include <msctf.h>
#include <objbase.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../analysis_transport.hpp"
#include "../tsf/service.cpp"
#include "tsf_test_manager.hpp"

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return false; \
    } \
} while (0)

namespace {

using boshiamy::analysis::AnalysisQueue;
using boshiamy::analysis::AnalysisProducer;
using boshiamy::analysis::AnalysisQueuedObservation;
using boshiamy::analysis::AnalysisReadResult;
using boshiamy::analysis::AnalysisWriteResult;
using boshiamy::doctor::ScopeClass;
using boshiamy::doctor::ScopeObservation;
using boshiamy::doctor::ScopeToken;

class ContextRead final : public ITfEditSession {
    std::atomic<ULONG> refs{1};
    ITfContext* context_;
public:
    std::wstring value;
    explicit ContextRead(ITfContext* context) : context_(context) {
        context_->AddRef();
    }
    ~ContextRead() { context_->Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) &&
            !IsEqualIID(iid, IID_ITfEditSession)) {
            return E_NOINTERFACE;
        }
        *output = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG result = --refs;
        if (!result) delete this;
        return result;
    }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
        ITfRange* start = nullptr;
        ITfRange* end = nullptr;
        HRESULT result = context_->GetStart(cookie, &start);
        if (SUCCEEDED(result)) result = context_->GetEnd(cookie, &end);
        if (SUCCEEDED(result)) {
            result = start->ShiftEndToRange(cookie, end, TF_ANCHOR_END);
        }
        if (SUCCEEDED(result)) {
            wchar_t buffer[1024]{};
            ULONG count = 0;
            result = start->GetText(
                cookie, 0, buffer,
                static_cast<ULONG>(std::size(buffer)), &count);
            if (SUCCEEDED(result)) {
                value.assign(buffer, buffer + count);
            }
        }
        if (end) end->Release();
        if (start) start->Release();
        return result;
    }
};

static HRESULT read_context(
    ITfContext* context,
    TfClientId client,
    std::wstring* output) {
    auto* read = new ContextRead(context);
    HRESULT inner = E_FAIL;
    const HRESULT outer = context->RequestEditSession(
        client, read, TF_ES_SYNC | TF_ES_READ, &inner);
    if (SUCCEEDED(outer) && SUCCEEDED(inner)) output->assign(read->value);
    read->Release();
    return FAILED(outer) ? outer : inner;
}

class RepeatEditSession final : public ITfEditSession {
    std::atomic<ULONG> refs{1};
    ITfEditSession* target_;
public:
    explicit RepeatEditSession(ITfEditSession* target) : target_(target) {
        target_->AddRef();
    }
    ~RepeatEditSession() { target_->Release(); }
    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) &&
            !IsEqualIID(iid, IID_ITfEditSession)) {
            return E_NOINTERFACE;
        }
        *output = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG result = --refs;
        if (!result) delete this;
        return result;
    }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
        const HRESULT first = target_->DoEditSession(cookie);
        const HRESULT second = target_->DoEditSession(cookie);
        return FAILED(first) ? first : second;
    }
};

struct DoctorProbe {
    HANDLE mapping = nullptr;
    void* view = nullptr;

    bool open() {
        std::uint64_t creation = 0;
        if (!boshiamy::doctor::detail::process_creation_stamp(&creation)) {
            return false;
        }
        const auto name = boshiamy::doctor::detail::local_mapping_name(
            GetCurrentProcessId(), creation);
        mapping = OpenFileMappingW(
            FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
            FALSE, name.c_str());
        if (!mapping) return false;
        view = MapViewOfFile(
            mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
            boshiamy::doctor::SharedQueue<
                boshiamy::doctor::kQueueCapacity>::storage_bytes());
        return view != nullptr;
    }

    ~DoctorProbe() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
    }

    boshiamy::doctor::SharedQueue<
        boshiamy::doctor::kQueueCapacity> queue() {
        return boshiamy::doctor::SharedQueue<
            boshiamy::doctor::kQueueCapacity>(view);
    }
};

struct AnalysisScenario {
    AnalysisQueue::Storage owned_storage{};
    AnalysisQueue::Storage* storage = nullptr;
    ITfThreadMgr* manager = nullptr;
    ITfThreadMgrEx* extended = nullptr;
    ITfDocumentMgr* document = nullptr;
    ITfContext* context = nullptr;
    TfClientId client = 0;
    Service* service = nullptr;
    std::unique_ptr<TsfTestManager> service_manager;
    std::shared_ptr<ScopeObservation> scope =
        std::make_shared<ScopeObservation>();
    HRESULT start_result = E_UNEXPECTED;
    bool com_initialized = false;

    bool start(
        bool analysis_enabled,
        AnalysisQueue::Storage* shared_storage = nullptr,
        const AnalysisServiceTestHooks::EditRequester& requester = {}) {
        storage = shared_storage ? shared_storage : &owned_storage;
        AnalysisQueue queue(storage);
        if (!queue.initialize_if_empty() ||
            !queue.publish_permit(
                7, analysis_enabled, GetTickCount64())) {
            return false;
        }
        const HRESULT com_result = CoInitializeEx(
            nullptr, COINIT_APARTMENTTHREADED);
        if (com_result != S_OK && com_result != S_FALSE) {
            return false;
        }
        com_initialized = true;
        if (CoCreateInstance(
                CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
                IID_ITfThreadMgr,
                reinterpret_cast<void**>(&manager)) != S_OK) {
            return false;
        }
        if (manager->QueryInterface(
                IID_ITfThreadMgrEx,
                reinterpret_cast<void**>(&extended)) != S_OK ||
            extended->ActivateEx(
                &client,
                TF_TMAE_NOACTIVATETIP |
                    TF_TMAE_UIELEMENTENABLEDONLY) != S_OK) {
            return false;
        }
        if (manager->CreateDocumentMgr(&document) != S_OK) return false;
        TfEditCookie cookie = 0;
        if (document->CreateContext(
                client, 0, nullptr, &context, &cookie) != S_OK ||
            document->Push(context) != S_OK ||
            manager->SetFocus(document) != S_OK) {
            return false;
        }
        scope->context_available = true;
        scope->query_result = S_OK;
        scope->token_count = 1;
        scope->tokens[0] = ScopeToken::Default;
        auto reader = [this](
            ITfThreadMgr*, TfClientId, ITfContext** output)
                -> ScopeObservation {
            if (output) {
                *output = context;
                context->AddRef();
            }
            return *scope;
        };
        AnalysisServiceTestHooks hooks;
        hooks.analysis_storage = storage;
        hooks.request_edit = requester;
        service = new Service(
            launch_tool_process,
            std::filesystem::path{},
            boshiamy::AssociatedPhrases{},
            std::move(reader),
            launch_tool_process_arguments,
            std::move(hooks));
        service_manager =
            std::make_unique<TsfTestManager>(manager, client);
        start_result = service->ActivateEx(
            service_manager->get(), client,
            TF_TMAE_UIELEMENTENABLEDONLY);
        return start_result == S_OK &&
            service->ActivateEx(
                service_manager->get(), client,
                TF_TMAE_UIELEMENTENABLEDONLY) == S_OK &&
            service_manager->advised_once_to(
                client, static_cast<ITfKeyEventSink*>(service)) &&
            service_manager->preserved_key_count() == 2 &&
            service->OnPushContext(context) == S_OK;
    }

    ~AnalysisScenario() {
        HRESULT deactivate_result = S_OK;
        bool key_cleanup_ok = true;
        if (service) {
            deactivate_result = service->Deactivate();
            if (start_result == S_OK) {
                key_cleanup_ok =
                    service_manager->unadvised_once() &&
                    service_manager->preserved_key_count() == 0;
            }
            service->Release();
        }
        const bool manager_ref_cleanup_ok =
            !service_manager || service_manager->ref_count() == 1;
        const bool cleanup_failed =
            start_result == S_OK &&
            (deactivate_result != S_OK ||
             !key_cleanup_ok ||
             !manager_ref_cleanup_ok);
        if (cleanup_failed) {
            std::cerr
                << "AnalysisScenario TSF key manager cleanup failed\n";
        }
        service_manager.reset();
        if (cleanup_failed) std::abort();
        if (document) document->Pop(TF_POPF_ALL);
        if (context) context->Release();
        if (document) document->Release();
        if (extended) extended->Release();
        if (manager) {
            manager->Deactivate();
            manager->Release();
        }
        if (com_initialized) CoUninitialize();
    }

    bool press(WPARAM key, bool* eaten = nullptr) {
        BOOL tested = FALSE;
        HRESULT result = service->OnTestKeyDown(
            context, key, 0, &tested);
        if (result != S_OK || !tested) return false;
        BOOL handled = FALSE;
        result = service->OnKeyDown(
            context, key, 0, &handled);
        if (result != S_OK) return false;
        const bool down_handled = handled != FALSE;
        if (eaten) *eaten = down_handled;
        const LPARAM released =
            static_cast<LPARAM>(0xc0000001);
        service->OnTestKeyUp(context, key, released, &tested);
        service->OnKeyUp(context, key, released, &handled);
        return down_handled;
    }

    bool no_match() {
        bool first = press('X');
        bool second = press(VK_SPACE);
        return first && second;
    }
};

static std::vector<AnalysisQueuedObservation> analysis_observations(
    AnalysisQueue::Storage* storage) {
    std::vector<AnalysisQueuedObservation> result;
    AnalysisQueue queue(storage);
    for (;;) {
        AnalysisQueuedObservation observation{};
        const auto read = queue.read(
            &observation, GetTickCount64());
        if (read == AnalysisReadResult::Empty) break;
        if (read == AnalysisReadResult::Read) {
            result.push_back(observation);
        } else {
            result.clear();
            return result;
        }
    }
    return result;
}

template <class Condition>
static bool wait_for_signal(Condition condition) {
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(10);
    while (!condition()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(
            std::chrono::milliseconds(1));
    }
    return true;
}

static bool checked_analysis_observations(
    AnalysisQueue::Storage* storage,
    std::vector<AnalysisQueuedObservation>* output) {
    if (!storage || !output) return false;
    output->clear();
    AnalysisQueue queue(storage);
    if (!queue.valid()) return false;
    for (;;) {
        AnalysisQueuedObservation observation{};
        const auto read = queue.read(
            &observation, GetTickCount64());
        if (read == AnalysisReadResult::Empty) return true;
        if (read != AnalysisReadResult::Read) {
            output->clear();
            return false;
        }
        output->push_back(observation);
    }
}

static bool exactly_one_x(
    const std::vector<AnalysisQueuedObservation>& observations) {
    return observations.size() == 1 &&
        observations[0].code_available == 1 &&
        observations[0].code_length == 1 &&
        observations[0].code_bytes[0] == 'x';
}

static bool accepted_once_and_behavior_unchanged() {
    std::wstring off_text_copy;
    {
        AnalysisScenario off;
        CHECK(off.start(false));
        CHECK(off.no_match());
        std::wstring off_text;
        CHECK(read_context(off.context, off.client, &off_text) == S_OK);
        CHECK(analysis_observations(off.storage).empty());
        off_text_copy = off_text;
    }

    {
        AnalysisScenario on;
        CHECK(on.start(true));
        CHECK(on.no_match());
        std::wstring on_text;
        CHECK(read_context(on.context, on.client, &on_text) == S_OK);
        CHECK(on_text == off_text_copy);
        const auto observations = analysis_observations(on.storage);
        CHECK(observations.size() == 1);
        CHECK(observations[0].code_length == 1);
        CHECK(observations[0].code_bytes[0] == 'x');
    }
    return true;
}

static bool outer_and_inner_rejections_emit_nothing() {
    for (int failure_mode = 0; failure_mode != 2; ++failure_mode) {
        std::size_t request_count = 0;
        AnalysisServiceTestHooks::EditRequester requester =
            [failure_mode, &request_count](
                ITfContext* context,
                TfClientId client,
                ITfEditSession* edit,
                DWORD flags,
                HRESULT* inner) -> HRESULT {
                ++request_count;
                if (request_count == 1) {
                    return context->RequestEditSession(
                        client, edit, flags, inner);
                }
                if (failure_mode == 0) {
                    if (inner) *inner = E_ABORT;
                    return E_ABORT;
                }
                const HRESULT failed = edit->DoEditSession(
                    static_cast<TfEditCookie>(-1));
                if (inner) *inner = failed;
                return S_OK;
            };
        AnalysisScenario scenario;
        CHECK(scenario.start(true, nullptr, requester));
        CHECK(scenario.press('X'));
        bool eaten = true;
        CHECK(!scenario.press(VK_SPACE, &eaten));
        CHECK(analysis_observations(scenario.storage).empty());
    }
    return true;
}

static bool duplicate_callback_offers_once() {
    std::size_t request_count = 0;
    AnalysisServiceTestHooks::EditRequester requester =
        [&request_count](
            ITfContext* context,
            TfClientId client,
            ITfEditSession* edit,
            DWORD flags,
            HRESULT* inner) -> HRESULT {
            ++request_count;
            if (request_count == 1) {
                return context->RequestEditSession(
                    client, edit, flags, inner);
            }
            auto* repeat = new RepeatEditSession(edit);
            const HRESULT result = context->RequestEditSession(
                client, repeat, flags, inner);
            repeat->Release();
            return result;
        };
    AnalysisScenario scenario;
    CHECK(scenario.start(true, nullptr, requester));
    CHECK(scenario.no_match());
    const auto observations = analysis_observations(
        scenario.storage);
    CHECK(observations.size() == 1);
    return true;
}

static bool stale_focus_and_scope_emit_nothing() {
    for (int stale_mode = 0; stale_mode != 2; ++stale_mode) {
        AnalysisScenario* owner = nullptr;
        std::size_t request_count = 0;
        AnalysisServiceTestHooks::EditRequester requester =
            [stale_mode, &owner, &request_count](
                ITfContext* context,
                TfClientId client,
                ITfEditSession* edit,
                DWORD flags,
                HRESULT* inner) -> HRESULT {
                ++request_count;
                if (request_count != 1) {
                    if (stale_mode == 0) {
                        owner->service->OnSetFocus(FALSE);
                    } else {
                        owner->scope->tokens[0] = ScopeToken::Private;
                        owner->service->OnPushContext(context);
                    }
                }
                return context->RequestEditSession(
                    client, edit, flags, inner);
            };
        AnalysisScenario scenario;
        owner = &scenario;
        CHECK(scenario.start(true, nullptr, requester));
        CHECK(scenario.press('X'));
        scenario.press(VK_SPACE);
        CHECK(analysis_observations(
            scenario.storage).empty());
    }
    return true;
}

static bool no_capture_paths_emit_nothing() {
    AnalysisScenario scenario;
    CHECK(scenario.start(true));
    BOOL tested = FALSE;
    CHECK(scenario.service->OnTestKeyDown(
        scenario.context, 'X', 0, &tested) == S_OK && tested);
    CHECK(analysis_observations(scenario.storage).empty());

    CHECK(scenario.press('X'));
    CHECK(analysis_observations(scenario.storage).empty());

    BOOL shifted = FALSE;
    CHECK(scenario.service->key_down_for_state(
        scenario.context, 'A', true, false, false, &shifted) == S_OK &&
        shifted);
    CHECK(analysis_observations(scenario.storage).empty());

    CHECK(scenario.service->menu_command(
        boshiamy::MenuCommand::English) == S_OK);
    BOOL english = TRUE;
    CHECK(scenario.service->key_down_for_state(
        scenario.context, 'B', false, false, false, &english) == S_OK &&
        !english);
    CHECK(analysis_observations(scenario.storage).empty());
    return true;
}

static bool doctor_and_analysis_are_independent() {
    {
        AnalysisScenario analysis_only;
        CHECK(analysis_only.start(true));
        DoctorProbe disabled_doctor;
        CHECK(disabled_doctor.open());
        CHECK(disabled_doctor.queue().set_enabled(false));
        const auto doctor_before =
            disabled_doctor.queue().snapshot().events_written;
        CHECK(analysis_only.no_match());
        CHECK(analysis_observations(
            analysis_only.storage).size() == 1);
        CHECK(disabled_doctor.queue().snapshot().events_written ==
            doctor_before);
    }

    {
        AnalysisScenario doctor_only;
        CHECK(doctor_only.start(false));
        DoctorProbe enabled_doctor;
        CHECK(enabled_doctor.open());
        CHECK(enabled_doctor.queue().initialize(
            0x12345678ULL, true));
        const auto enabled_before =
            enabled_doctor.queue().snapshot().events_written;
        CHECK(doctor_only.no_match());
        CHECK(analysis_observations(
            doctor_only.storage).empty());
        CHECK(enabled_doctor.queue().snapshot().events_written >
            enabled_before);
    }
    return true;
}

static bool full_queue_does_not_change_input() {
    AnalysisScenario scenario;
    CHECK(scenario.start(true));
    AnalysisQueue queue(scenario.storage);
    ScopeObservation ordinary{};
    ordinary.context_available = true;
    ordinary.query_result = S_OK;
    ordinary.token_count = 1;
    ordinary.tokens[0] = ScopeToken::Default;
    boshiamy::analysis::AnalysisPublisherToken filler;
    CHECK(queue.claim_publisher(
        ordinary, true, &filler));
    const auto capture = queue.capture(
        filler, GetTickCount64());
    CHECK(capture.valid());
    boshiamy::analysis::ObservationKey key{
        boshiamy::analysis::ObservationKind::NO_MATCH,
        boshiamy::analysis::ObservationReason::NO_MATCH_AT_CONFIRMATION,
        boshiamy::analysis::CodeKind::LIU,
        boshiamy::analysis::Language::TRADITIONAL,
        std::string("full"),
        std::nullopt,
    };
    for (std::size_t index = 0;
            index < boshiamy::analysis::kAnalysisQueueCapacity;
            ++index) {
        CHECK(queue.offer(
            capture, key, GetTickCount64()) ==
            AnalysisWriteResult::Written);
    }
    CHECK(scenario.no_match());
    std::wstring text;
    CHECK(read_context(
        scenario.context, scenario.client, &text) == S_OK);
    CHECK(text.empty());
    return true;
}

static bool two_services_share_analysis_transport() {
    AnalysisQueue::Storage shared{};
    AnalysisScenario first;
    CHECK(first.start(true, &shared));

    const auto wait_until = [](auto condition) {
        const auto deadline =
            std::chrono::steady_clock::now() +
            std::chrono::seconds(10);
        while (!condition()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            std::this_thread::sleep_for(
                std::chrono::milliseconds(1));
        }
        return true;
    };

    std::atomic<bool> second_ready{false};
    std::atomic<bool> run_second{false};
    std::atomic<bool> second_finished{false};
    std::atomic<bool> release_second{false};
    std::atomic<bool> second_setup_ok{false};
    std::atomic<bool> second_execution_ok{false};

    std::thread second_thread([&] {
        AnalysisScenario second;
        const bool setup_ok = second.start(true, &shared);
        second_setup_ok.store(
            setup_ok, std::memory_order_release);
        second_ready.store(true, std::memory_order_release);
        if (!setup_ok) {
            return;
        }

        const bool requested = wait_until([&] {
            return run_second.load(std::memory_order_acquire) ||
                release_second.load(std::memory_order_acquire);
        });
        if (!requested ||
            !run_second.load(std::memory_order_acquire)) {
            return;
        }

        second_execution_ok.store(
            second.no_match(), std::memory_order_release);
        second_finished.store(
            true, std::memory_order_release);
        (void)wait_until([&] {
            return release_second.load(
                std::memory_order_acquire);
        });
    });

    const bool second_ready_in_time = wait_until([&] {
        return second_ready.load(std::memory_order_acquire);
    });
    bool first_execution_ok = false;
    bool second_finished_in_time = false;
    bool observations_match_while_live = false;
    if (second_ready_in_time &&
        second_setup_ok.load(std::memory_order_acquire)) {
        first_execution_ok = first.no_match();
        run_second.store(true, std::memory_order_release);
        second_finished_in_time = wait_until([&] {
            return second_finished.load(
                std::memory_order_acquire);
        });
        if (second_finished_in_time) {
            observations_match_while_live =
                analysis_observations(&shared).size() == 2;
        }
    }

    release_second.store(true, std::memory_order_release);
    second_thread.join();

    CHECK(second_ready_in_time);
    CHECK(second_setup_ok.load(std::memory_order_acquire));
    CHECK(first_execution_ok);
    CHECK(second_finished_in_time);
    CHECK(second_execution_ok.load(std::memory_order_acquire));
    CHECK(observations_match_while_live);
    return true;
}

static bool inactive_service_teardown() {
    AnalysisQueue::Storage shared{};
    AnalysisScenario first;
    CHECK(first.start(true, &shared));

    std::atomic<bool> second_ready{false};
    std::atomic<bool> run_second{false};
    std::atomic<bool> second_finished{false};
    std::atomic<bool> release_second{false};
    std::atomic<bool> second_setup_ok{false};
    std::atomic<bool> second_inactive_ok{false};
    std::thread second_thread([&] {
        {
            AnalysisScenario second;
            const bool setup_ok = second.start(true, &shared);
            second_setup_ok.store(
                setup_ok, std::memory_order_release);
            const bool inactive_ok =
                setup_ok &&
                second.service->OnSetFocus(FALSE) == S_OK;
            second_inactive_ok.store(
                inactive_ok, std::memory_order_release);
            second_ready.store(
                true, std::memory_order_release);
            (void)wait_for_signal([&] {
                return run_second.load(
                        std::memory_order_acquire) ||
                    release_second.load(
                        std::memory_order_acquire);
            });
        }
        second_finished.store(
            true, std::memory_order_release);
    });

    const bool second_ready_in_time = wait_for_signal([&] {
        return second_ready.load(std::memory_order_acquire);
    });
    bool first_focus_ok = false;
    bool first_scope_ok = false;
    bool first_execution_ok = false;
    bool first_text_ok = false;
    if (second_ready_in_time &&
        second_setup_ok.load(std::memory_order_acquire) &&
        second_inactive_ok.load(std::memory_order_acquire)) {
        first_focus_ok =
            first.service->OnSetFocus(TRUE) == S_OK;
        first_scope_ok =
            first.service->OnPushContext(
                first.context) == S_OK;
        if (first_focus_ok && first_scope_ok) {
            first_execution_ok = first.no_match();
            std::wstring text;
            first_text_ok =
                read_context(
                    first.context, first.client, &text) == S_OK &&
                text.empty();
        }
    }
    const bool established_foreground =
        first_focus_ok &&
        first_scope_ok &&
        first_execution_ok;
    if (established_foreground) {
        run_second.store(true, std::memory_order_release);
    } else {
        release_second.store(true, std::memory_order_release);
    }

    const bool second_finished_in_time = wait_for_signal([&] {
        return second_finished.load(std::memory_order_acquire);
    });
    release_second.store(true, std::memory_order_release);
    second_thread.join();

    std::vector<AnalysisQueuedObservation> first_observations;
    bool first_drain_ok = false;
    bool second_execution_ok = false;
    bool second_text_ok = false;
    std::vector<AnalysisQueuedObservation> second_observations;
    bool second_drain_ok = false;
    if (established_foreground && second_finished_in_time) {
        first_drain_ok = checked_analysis_observations(
            &shared, &first_observations);
        second_execution_ok = first.no_match();
        std::wstring text;
        second_text_ok =
            read_context(
                first.context, first.client, &text) == S_OK &&
            text.empty();
        second_drain_ok = checked_analysis_observations(
            &shared, &second_observations);
    }

    CHECK(second_ready_in_time);
    CHECK(second_setup_ok.load(std::memory_order_acquire));
    CHECK(second_inactive_ok.load(
        std::memory_order_acquire));
    CHECK(first_focus_ok);
    CHECK(first_scope_ok);
    CHECK(first_execution_ok);
    CHECK(first_text_ok);
    CHECK(second_finished_in_time);
    CHECK(first_drain_ok);
    CHECK(exactly_one_x(first_observations));
    CHECK(second_execution_ok);
    CHECK(second_text_ok);
    CHECK(second_drain_ok);
    CHECK(exactly_one_x(second_observations));
    return true;
}

static bool private_ordinary_services() {
    AnalysisQueue::Storage shared{};
    AnalysisScenario first;
    CHECK(first.start(true, &shared));

    std::atomic<bool> second_ready{false};
    std::atomic<bool> run_second{false};
    std::atomic<bool> second_finished{false};
    std::atomic<bool> release_second{false};
    std::atomic<bool> second_setup_ok{false};
    std::atomic<bool> second_ordinary_ok{false};
    std::atomic<bool> second_execution_ok{false};
    std::atomic<bool> second_text_ok{false};

    std::thread second_thread([&] {
        {
            AnalysisScenario second;
            const bool setup_ok = second.start(true, &shared);
            second_setup_ok.store(
                setup_ok, std::memory_order_release);
            const bool ordinary_ok =
                setup_ok &&
                second.service->OnPushContext(
                    second.context) == S_OK;
            second_ordinary_ok.store(
                ordinary_ok, std::memory_order_release);
            second_ready.store(
                true, std::memory_order_release);

            const bool requested = wait_for_signal([&] {
                return run_second.load(
                        std::memory_order_acquire) ||
                    release_second.load(
                        std::memory_order_acquire);
            });
            if (requested &&
                run_second.load(std::memory_order_acquire)) {
                second_execution_ok.store(
                    second.no_match(),
                    std::memory_order_release);
                std::wstring text;
                second_text_ok.store(
                    read_context(
                        second.context,
                        second.client,
                        &text) == S_OK &&
                        text.empty(),
                    std::memory_order_release);
            }
            second_finished.store(
                true, std::memory_order_release);
            (void)wait_for_signal([&] {
                return release_second.load(
                    std::memory_order_acquire);
            });
        }
    });

    const bool second_ready_in_time = wait_for_signal([&] {
        return second_ready.load(std::memory_order_acquire);
    });
    bool first_private_ok = false;
    bool first_execution_ok = false;
    bool first_text_ok = false;
    std::vector<AnalysisQueuedObservation> private_observations;
    bool private_drain_ok = false;
    if (second_ready_in_time &&
        second_setup_ok.load(std::memory_order_acquire) &&
        second_ordinary_ok.load(std::memory_order_acquire)) {
        first.scope->tokens[0] = ScopeToken::Private;
        first_private_ok =
            first.service->OnPushContext(
                first.context) == S_OK;
        if (first_private_ok) {
            first_execution_ok = first.no_match();
            std::wstring text;
            first_text_ok =
                read_context(
                    first.context,
                    first.client,
                    &text) == S_OK &&
                text.empty();
            private_drain_ok =
                checked_analysis_observations(
                    &shared, &private_observations);
        }
    }
    const bool private_sequence_ok =
        first_private_ok &&
        first_execution_ok &&
        first_text_ok &&
        private_drain_ok &&
        private_observations.empty();
    if (private_sequence_ok) {
        run_second.store(true, std::memory_order_release);
    } else {
        release_second.store(true, std::memory_order_release);
    }

    const bool second_finished_in_time = wait_for_signal([&] {
        return second_finished.load(std::memory_order_acquire);
    });
    std::vector<AnalysisQueuedObservation> ordinary_observations;
    bool ordinary_drain_ok = false;
    if (private_sequence_ok && second_finished_in_time) {
        ordinary_drain_ok =
            checked_analysis_observations(
                &shared, &ordinary_observations);
    }

    release_second.store(true, std::memory_order_release);
    second_thread.join();

    CHECK(second_ready_in_time);
    CHECK(second_setup_ok.load(std::memory_order_acquire));
    CHECK(second_ordinary_ok.load(
        std::memory_order_acquire));
    CHECK(first_private_ok);
    CHECK(first_execution_ok);
    CHECK(first_text_ok);
    CHECK(private_drain_ok);
    CHECK(private_observations.empty());
    CHECK(second_finished_in_time);
    CHECK(second_execution_ok.load(
        std::memory_order_acquire));
    CHECK(second_text_ok.load(std::memory_order_acquire));
    CHECK(ordinary_drain_ok);
    CHECK(exactly_one_x(ordinary_observations));
    return true;
}

static bool publisher_slots_exhausted_does_not_change_input() {
    AnalysisQueue::Storage shared{};
    AnalysisQueue queue(&shared);
    CHECK(queue.initialize_if_empty());
    std::vector<std::unique_ptr<AnalysisProducer>>
        publishers;
    for (std::size_t index = 0;
            index <
                boshiamy::analysis::
                    kAnalysisPublisherCapacity;
            ++index) {
        auto publisher =
            std::make_unique<AnalysisProducer>();
        CHECK(publisher->ensure(&shared));
        publishers.push_back(std::move(publisher));
    }

    AnalysisScenario scenario;
    CHECK(scenario.start(true, &shared));
    CHECK(scenario.no_match());
    std::wstring text;
    CHECK(read_context(
        scenario.context, scenario.client, &text) == S_OK);
    CHECK(text.empty());
    CHECK(analysis_observations(&shared).empty());
    return true;
}

static bool write_dictionary(const std::filesystem::path& path) {
    std::ofstream output(path, std::ios::binary);
    output << "section\tcode\ttext\tfreq\torder\n"
           << "TRADITIONAL\ta\t"
              "\xe5\xb0\x8d"
              "\t100\t0\n";
    return output.good();
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 && argc != 3) return 2;
    const auto directory =
        std::filesystem::absolute(argv[1]).lexically_normal();
    wchar_t executable[32768]{};
    const DWORD length = GetModuleFileNameW(
        nullptr, executable, static_cast<DWORD>(std::size(executable)));
    if (length == 0 ||
        length >= std::size(executable) ||
        _wcsicmp(
            std::filesystem::path(executable)
                .parent_path().lexically_normal().c_str(),
            directory.c_str()) != 0) {
        return 3;
    }
    if (!write_dictionary(directory / L"dictionary.tsv")) return 4;

    struct TestCase {
        const wchar_t* name;
        bool (*run)();
    };
    const TestCase tests[] = {
        {L"accepted-once-and-behavior-unchanged",
            accepted_once_and_behavior_unchanged},
        {L"outer-and-inner-rejections-emit-nothing",
            outer_and_inner_rejections_emit_nothing},
        {L"duplicate-callback-offers-once",
            duplicate_callback_offers_once},
        {L"stale-focus-and-scope-emit-nothing",
            stale_focus_and_scope_emit_nothing},
        {L"no-capture-paths-emit-nothing",
            no_capture_paths_emit_nothing},
        {L"doctor-and-analysis-are-independent",
            doctor_and_analysis_are_independent},
        {L"full-queue-does-not-change-input",
            full_queue_does_not_change_input},
        {L"two-services-share-analysis-transport",
            two_services_share_analysis_transport},
        {L"inactive-service-teardown",
            inactive_service_teardown},
        {L"private-ordinary-services",
            private_ordinary_services},
        {L"publisher-slots-exhausted-input-unchanged",
            publisher_slots_exhausted_does_not_change_input},
    };

    if (argc == 3) {
        bool selected = false;
        for (const auto& test : tests) {
            if (std::wstring(argv[2]) != test.name) continue;
            selected = true;
            if (!test.run()) return 1;
            break;
        }
        if (!selected) {
            std::wcerr << L"Unknown TSF analysis adoption case: "
                       << argv[2] << L'\n';
            return 2;
        }
    } else {
        for (const auto& test : tests) {
            if (!test.run()) return 1;
        }
    }
    std::cout << "TSF analysis adoption controls passed\n";
    return 0;
}
