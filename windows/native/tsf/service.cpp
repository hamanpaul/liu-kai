#include <windows.h>
#include <initguid.h>
#include <objbase.h>
#include <msctf.h>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>
#include "../analysis_transport.hpp"
#include "../build_info.hpp"
#include "../doctor_paths.hpp"
#include "../engine_loader.hpp"
#include "../keyboard_modes.hpp"
#include "../settings.hpp"
#include "../shift_toggle.hpp"
#include "../win32.hpp"
#include "activation_diagnostics.hpp"
#include "candidate_ui_element.hpp"
#include "candidate_window.hpp"
#include "cold_start_summary.hpp"
#include "com_support.hpp"
#include "compartment_ids.hpp"
#include "doctor_scope.hpp"
#include "edit_steps.hpp"
#include "language_bar.hpp"
#include "open_close_binding.hpp"
#include "preserved_keys.hpp"
#include "text_layout.hpp"

static const CLSID CLSID_BoshiamyTsf = {
    0x5d7c4291, 0x2b34, 0x4ce8, {0x8a, 0x11, 0x39, 0x62, 0x71, 0x05, 0xc4, 0x2e}};
static const GUID GUID_BoshiamyProfile = {
    0x7254a21f, 0x6eb1, 0x4217, {0xa4, 0x2c, 0xc2, 0x73, 0x01, 0x17, 0x5d, 0x90}};

namespace boshiamy::text_service {
using cold_start::CallbackDisposition;
using doctor::Event;
using doctor::monotonic_nanoseconds;
using doctor::ScopeClass;
using doctor::ScopeObservation;
using win32::to_wide;
using Path = std::filesystem::path;
using OperationId = std::uint64_t; // 0 表示不記錄。

std::atomic<long> objects{0}, locks{0};
struct ModuleObjectLifetime {
    ModuleObjectLifetime() { ++objects; }
    ~ModuleObjectLifetime() { --objects; }
};

HMODULE dll_module() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&CLSID_BoshiamyTsf), &self);
    return self;
}
Path dll_directory() {
    wchar_t path[MAX_PATH]{};
    const HMODULE self = dll_module();
    if (!self || !GetModuleFileNameW(self, path, MAX_PATH)) return {};
    return Path(path).parent_path();
}

HRESULT launch_tool_process_arguments(const Path& executable, const std::wstring& argument) {
    std::wstring command = L"\"" + executable.wstring() + L"\"";
    if (!argument.empty()) command += L" " + argument;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        executable.parent_path().c_str(), &startup, &process))
        return HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return S_OK;
}
HRESULT launch_tool_process(const Path& executable) {
    return launch_tool_process_arguments(executable, L"");
}

using ToolLauncher = std::function<HRESULT(const Path&)>;
using DoctorLauncher = std::function<HRESULT(const Path&, const std::wstring&)>;
using DoctorScopeReader = std::function<ScopeObservation(ITfThreadMgr*, TfClientId, ITfContext**)>;
struct AnalysisServiceTestHooks {
    using EditRequester = std::function<HRESULT(ITfContext*, TfClientId, ITfEditSession*, DWORD, HRESULT*)>;
    std::function<Settings(const Path&)> settings_loader;
    std::function<void()> language_bar_sync;
    analysis::AnalysisQueue::Storage* analysis_storage = nullptr;
    EditRequester request_edit;
};

/** 判斷設定檔是否換過；全部是 DWORD，沒有填補位元組，可以整塊比較。 */
struct SettingsFileStamp {
    DWORD present = FALSE, volume_serial = 0, index_high = 0, index_low = 0, attributes = 0;
    FILETIME created{}, last_written{};
    DWORD size_high = 0, size_low = 0;
    bool operator==(const SettingsFileStamp& other) const noexcept { return !std::memcmp(this, &other, sizeof(other)); }
    bool operator!=(const SettingsFileStamp& other) const noexcept { return !(*this == other); }
};
static_assert(std::has_unique_object_representations_v<SettingsFileStamp>);

/** 檔案不存在也是一種已知狀態；無法判斷時為空。 */
std::optional<SettingsFileStamp> settings_file_stamp(const Path& path) noexcept {
    const auto file = win32::open_file(path.native(), FILE_READ_ATTRIBUTES,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING);
    const DWORD error = GetLastError();
    if (!file && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) return SettingsFileStamp{};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || !GetFileInformationByHandle(file.get(), &info)) return std::nullopt;
    return SettingsFileStamp{TRUE, info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
                             info.dwFileAttributes, info.ftCreationTime, info.ftLastWriteTime,
                             info.nFileSizeHigh, info.nFileSizeLow};
}

bool pressed(int key) { return (GetKeyState(key) & 0x8000) != 0; }
bool learning_hint(const Outcome& out) { return out.composition.empty() && !out.hint.empty(); }

struct AnalysisEditCapture {
    analysis::AnalysisCaptureContext permit{};
    std::uint64_t scope_generation = 0;
};

/** 測試按鍵階段開始、留給真正按鍵接續的 Doctor 作業。 */
struct PendingOperation {
    OperationId id = 0;
    ITfContext* context = nullptr; // 只比較位址，不持有參考。

    OperationId take(ITfContext* from) noexcept {
        if (!from || context != from) return 0;
        context = nullptr;
        return std::exchange(id, 0);
    }
};

class Service final : public ITfTextInputProcessorEx, public ITfKeyEventSink, public ITfTextLayoutSink,
                      public ITfThreadMgrEventSink, public ITfTextEditSink {
    /** 交給主機的回呼只認得這個物件；元件結束時清掉 owner，之後的呼叫就不會碰到服務。 */
    struct Target {
        Service* owner;
    };
    class CompositionSink final : public ComObject<ITfCompositionSink, IID_ITfCompositionSink> {
        const ComPtr<Service> owner;

    public:
        explicit CompositionSink(Service* service) : owner(share(service)) {}
        STDMETHODIMP OnCompositionTerminated(TfEditCookie, ITfComposition* ended) override {
            owner->clear_composition(ended);
            return S_OK;
        }
    };
    template <typename Controller> struct UiElement {
        std::shared_ptr<Controller> controller;
        std::shared_ptr<candidate_ui::Callbacks> callbacks;
        std::shared_ptr<Target> target;
        bool missing() const { return !controller || controller->id() == 0xffffffffu; }
        bool suppressed() const { return controller && controller->suppressed(); }
    };
    struct CandidatePlacement {
        HWND owner = nullptr; // 沒有可用位置時為空。
        RECT anchor{}, workarea{};
        UINT dpi = 96;
    };
    // GetUpdatedFlags 的組合：選取與目前頁；再加上數量、字串與分頁。
    static constexpr DWORD kSelectionChanged = 0x24, kContentChanged = 0x3e;

    // 最先宣告、最後釋放：其他成員釋放期間 DLL 不可被卸載。主機留住的物件也各持有一份。
    const std::shared_ptr<void> module_pin = std::make_shared<ModuleObjectLifetime>();
    std::atomic<ULONG> refs{1};
    const AnalysisServiceTestHooks test_hooks;
    const ToolLauncher launch_tool;
    const DoctorLauncher launch_doctor_tool;

    doctor::ProcessProducer doctor_producer;
    analysis::AnalysisProducer analysis_producer;
    doctor::ContextScopeCache scope_cache;
    const DoctorScopeReader scope_reader;
    const std::shared_ptr<Target> lifetime = std::make_shared<Target>(Target{this});
    PendingOperation pending_test, pending_release;
    bool doctor_composing = false, gate_blocked = false;
    OpenCloseBinding gate_bindings[2];
    SinkSubscription thread_events, context_events, layout_events;
    ComPtr<ITfContext> doctor_context;
    ComPtr<ITfReadOnlyProperty> tracked_property;

    ComPtr<ITfThreadMgr> mgr;
    ComPtr<ITfKeystrokeMgr> keys;
    TfClientId client = 0;
    bool advised = false, has_focus = true, ui_elements_only = false;
    preserved_keys::PreservedKeys shortcuts;

    std::unique_ptr<Engine> engine;
    KeyboardModes modes;
    ShiftToggleTracker shift_toggle;
    ComPtr<ITfContext> shift_context, query_release_context;
    unsigned query_release_keys = 0;
    bool shift_uppercase = false, shift_lower_symbols = false;
    const Path settings_path;
    std::optional<Settings> applied_settings;
    std::optional<SettingsFileStamp> applied_stamp;
    std::string settings_error;
    bool initial_settings_applied = false;

    OpenCloseBinding open_close, conversion;
    HRESULT conversion_status = E_UNEXPECTED;
    bool publishing_open = false, publishing_conversion = false, handling_open_change = false;
    std::optional<bool> pending_open;

    ComPtr<ITfComposition> composition;
    ComPtr<ITfDocumentMgr> composing_document;
    ComPtr<CompositionSink> composition_sink;
    ComPtr<ITfContext> candidate_context;
    bool layout_refresh_pending = false, layout_subscription_active = false;
    std::size_t layout_generation = 0;

    std::unique_ptr<CandidateWindow> candidate_window;
    CandidatePlacement candidate_placement;
    UiElement<candidate_ui::CandidateUiController> candidates;
    UiElement<candidate_ui::ReadingUiController> reading;
    std::optional<std::vector<std::wstring>> published_strings;
    bool candidate_ui_publishing = false;
    // A Show request changes native visibility, not the host notification role
    // selected by BeginUIElement. Only its synchronous publication uses this.
    int candidate_ui_show_request = -1;

    std::shared_ptr<Target> menu_target;
    ComPtr<LanguageBarItem> language_bar;
    ComPtr<ITfLangBarItemMgr> language_bar_manager;
    HRESULT language_bar_status = E_UNEXPECTED;

    bool composing() const { return engine && !engine->snapshot().composition.empty(); }
    bool displayable(const Outcome& out) const {
        return has_focus && (learning_hint(out) || (composition && !out.composition.empty()));
    }
    void clear_phonetic_key() {
        if (engine) engine->clear_phonetic_confirmation_key();
    }

    // ---- Doctor 與使用分析 ----

    bool ensure_analysis() noexcept {
        auto* const storage = test_hooks.analysis_storage;
        return storage ? analysis_producer.ensure(storage) : analysis_producer.ensure();
    }
    bool ensure_scope_transports() noexcept {
        const bool doctor_ready = doctor_producer.ensure();
        return ensure_analysis() || doctor_ready;
    }
    void publish_scope(const ScopeObservation& scope) noexcept {
        doctor_producer.publish_scope(scope);
        analysis_producer.publish_scope(scope);
    }
    ScopeClass scope_of(ITfContext* context) const noexcept {
        return gate_blocked ? ScopeClass::Sensitive : scope_cache.classify(context);
    }
    bool analysis_allowed(ITfContext* context) const noexcept {
        return has_focus && scope_of(context) == ScopeClass::Ordinary;
    }
    AnalysisEditCapture begin_analysis_edit(ITfContext* context) noexcept {
        if (!analysis_allowed(context)) return {};
        return {analysis_producer.capture(), scope_cache.generation()};
    }
    void offer_analysis(ITfContext* context, const AnalysisEditCapture& capture, const Outcome& outcome) noexcept {
        if (outcome.no_match && capture.permit.valid() && analysis_allowed(context) &&
            scope_cache.generation() == capture.scope_generation)
            analysis_producer.offer(capture.permit, *outcome.no_match);
    }

    void scope_completed(ITfContext* context, std::uint64_t generation, const ScopeObservation& scope) noexcept {
        if (!scope_cache.complete(context, generation, scope)) return;
        if (gate_blocked && !scope.context_disabled) return observe_blocked_context(context);
        publish_scope(scope);
    }
    void observe_blocked_context(ITfContext* context) noexcept {
        gate_blocked = true;
        ScopeObservation blocked;
        blocked.context_available = blocked.context_disabled = true;
        blocked.query_result = E_PENDING;
        blocked.app_property_hr = S_OK;
        if (context) scope_cache.replace(context, blocked);
        publish_scope(blocked);
    }
    void request_scope(ITfContext* context) noexcept {
        if (!ensure_scope_transports()) return;
        if (gate_blocked) return observe_blocked_context(context);
        const auto generation = scope_cache.invalidate(context);
        ScopeObservation result = scope_cache.observation();
        publish_scope(result);
        try {
            if (scope_reader) {
                ComPtr<ITfContext> read_context;
                result = scope_reader(mgr, client, read_context.out());
            } else {
                doctor::ScopeRequestResult status;
                const auto completion = [target = lifetime](ITfContext* completed, std::uint64_t completed_generation,
                                                            const ScopeObservation& scope) {
                    if (target->owner) target->owner->scope_completed(completed, completed_generation, scope);
                };
                const HRESULT hr =
                    doctor::request_input_scope(client, context, generation, completion, &status, module_pin);
                if (FAILED(hr)) result.query_result = hr;
                // 主機同步執行時結果已經寫入，不可再用等待中的狀態蓋掉。
                else if (scope_cache.observation().query_result != E_PENDING) return;
                result.request_outer_hr = status.outer;
                result.request_inner_hr = status.inner;
            }
        } catch (...) {
            result.query_result = result.request_outer_hr = E_UNEXPECTED;
        }
        scope_completed(context, generation, result);
    }

    static bool gates_open(const tsf_activation::ContextGates& gates) noexcept {
        const auto known = [](HRESULT hr) { return hr == S_OK || hr == S_FALSE; };
        const auto readable = [known](const tsf_activation::ContextFlag& flag) {
            return known(flag.enumerate_result) && (!flag.present || known(flag.value_result));
        };
        return gates.manager_query_result == S_OK && gates.enumeration_result == S_OK &&
            readable(gates.keyboard_disabled) && readable(gates.empty_context) &&
            tsf_activation::classify_context(gates) != tsf_activation::ContextDisposition::Blocked;
    }
    void detach_gates() noexcept {
        for (auto& binding : gate_bindings) binding.detach();
    }
    HRESULT bind_gates(ITfContext* context) {
        const GUID* const ids[] = {&GUID_COMPARTMENT_KEYBOARD_DISABLED, &GUID_COMPARTMENT_EMPTYCONTEXT};
        const auto changed = [target = lifetime] {
            if (target->owner) target->owner->context_gate_changed();
        };
        ComPtr<ITfCompartmentMgr> manager;
        ComPtr<ITfCompartment> gates[2];
        HRESULT hr = query(context, IID_ITfCompartmentMgr, manager);
        for (int i = 0; i < 2 && SUCCEEDED(hr); ++i) hr = manager->GetCompartment(*ids[i], gates[i].out());
        for (int i = 0; i < 2 && SUCCEEDED(hr); ++i)
            hr = gate_bindings[i].attach(gates[i], client, changed, module_pin, *ids[i]);
        return hr;
    }
    void attach_gates(ITfContext* context) noexcept {
        detach_gates();
        gate_blocked = false;
        HRESULT hr = E_OUTOFMEMORY;
        try {
            hr = bind_gates(context);
        } catch (...) {
        }
        if (FAILED(hr)) detach_gates();
        if (FAILED(hr) || !gates_open(tsf_activation::read_context_gates(context))) observe_blocked_context(context);
    }
    void context_gate_changed() noexcept {
        if (!doctor_context) return;
        const auto pin = share(this);
        gate_blocked = !gates_open(tsf_activation::read_context_gates(doctor_context));
        if (gate_blocked) observe_blocked_context(doctor_context);
        else request_scope(doctor_context);
    }

    void detach_doctor_context() noexcept {
        pending_test.take(doctor_context);
        pending_release.take(doctor_context);
        detach_gates();
        context_events.cancel();
        tracked_property.reset();
        doctor_context.reset();
    }
    void clear_doctor_scope() noexcept {
        pending_test = pending_release = {};
        detach_doctor_context();
        scope_cache.clear();
        gate_blocked = false;
        publish_scope(scope_cache.observation());
    }
    void attach_doctor_context(ITfContext* context, bool request = true) noexcept {
        if (!context) return clear_doctor_scope();
        if (!scope_cache.is_context(context)) scope_cache.invalidate(context);
        if (!same_object(doctor_context, context)) {
            detach_doctor_context();
            doctor_context = share(context);
            attach_gates(context);
            const GUID* tracked[] = {&GUID_PROP_INPUTSCOPE};
            context->TrackProperties(nullptr, 0, tracked, 1, tracked_property.out());
            context_events.advise(context, IID_ITfTextEditSink, static_cast<ITfTextEditSink*>(this));
        }
        if (request) request_scope(context);
    }
    void refresh_doctor_scope() noexcept {
        if (!ensure_scope_transports()) return;
        attach_doctor_context(ComPtr<ITfContext>(doctor::focused_context(mgr)));
    }

    OperationId begin_operation(ITfContext* context) noexcept {
        return doctor_producer.begin_per_key_operation(scope_of(context));
    }
    OperationId continue_operation(ITfContext* context, PendingOperation& pending) noexcept {
        const auto operation = pending.take(context);
        return operation && scope_of(context) == ScopeClass::Ordinary ? operation : begin_operation(context);
    }
    void write_event(Event event, ScopeClass scope, OperationId operation, HRESULT code, bool eaten = false,
                     std::uint32_t duration_us = 0) noexcept {
        if (!operation) return;
        doctor::EventRecord record;
        record.operation_id = operation;
        record.monotonic_ns = monotonic_nanoseconds();
        record.event_code = record.callback_source = static_cast<std::uint32_t>(event);
        record.scope = static_cast<std::uint32_t>(scope);
        record.result_code = code;
        record.duration_us = duration_us;
        record.flags = (has_focus ? 1 : 0) | (engine ? 2 : 0) | (modes.english() ? 4 : 0) |
            (doctor_composing ? 8 : 0) | (eaten ? 16 : 0);
        doctor_producer.try_write(record);
    }
    void trace_lifecycle(Event event, HRESULT hr = S_OK) noexcept {
        write_event(event, scope_of(nullptr), doctor_producer.begin_operation(), FAILED(hr) ? hr : S_FALSE);
    }
    /** 按鍵相關事件只記錄一般輸入欄位。 */
    void trace_key(Event event, ITfContext* context, OperationId operation, HRESULT code, std::uint64_t started,
                   bool eaten = false) noexcept {
        if (!operation || scope_of(context) != ScopeClass::Ordinary) return;
        const auto now = monotonic_nanoseconds();
        const std::uint64_t elapsed_us = now >= started ? (now - started) / 1000 : 0;
        write_event(event, ScopeClass::Ordinary, operation, code, eaten,
                    static_cast<std::uint32_t>(std::min<std::uint64_t>(elapsed_us, 0xffffffff)));
    }

    // ---- 中英、全半形與設定 ----

    void observe_mode_state() noexcept { cold_recorder.mode_state(modes.english(), modes.fullwidth()); }
    void observe_decline(bool routed) noexcept {
        cold_recorder.callback_disposition(routed && modes.english() ? CallbackDisposition::English
                                                                     : CallbackDisposition::Unhandled);
    }
    void update_language_bar() {
        if (language_bar) language_bar->update_display(engine->snapshot().mode, modes);
    }
    void sync_language_bar() {
        if (test_hooks.language_bar_sync) test_hooks.language_bar_sync();
        apply_pending_open();
        publish_open();
        publish_fullshape();
        observe_mode_state();
        update_language_bar();
    }
    void apply_pending_open() {
        if (!pending_open || composing()) return;
        const bool open = *pending_open;
        pending_open.reset();
        reset_shift_gesture();
        if (modes.english() == open) {
            dismiss_learning_hint();
            modes.toggle_english();
        }
        observe_mode_state();
        update_language_bar();
        publish_open();
        publish_fullshape();
    }
    void open_close_changed() {
        if (publishing_open || handling_open_change || !mgr) return;
        const auto pin = share(this);
        const ValueScope handling(handling_open_change, true);
        bool open = false;
        if (open_close.read(open) != S_OK) return;
        pending_open = open;
        apply_pending_open();
    }
    void publish_open() {
        if (publishing_open || pending_open || !open_close.subscribed()) return;
        const ValueScope publishing(publishing_open, true);
        open_close.write(!modes.english());
    }
    void conversion_changed() {
        if (publishing_conversion || handling_open_change || !mgr) return;
        const auto pin = share(this);
        const ValueScope handling(handling_open_change, true);
        LONG flags = 0;
        conversion_status = conversion.read_long(flags);
        if (conversion_status != S_OK) return;
        modes.set_fullwidth(flags & kFullshapeMask);
        observe_mode_state();
        pending_open = (flags & kNativeMask) != 0;
        apply_pending_open();
        update_language_bar();
    }
    void publish_fullshape() {
        if (publishing_conversion || !conversion.subscribed()) return;
        const ValueScope publishing(publishing_conversion, true);
        // Keep a host's requested language bit while an active composition defers it.
        const DWORD mask = pending_open ? kFullshapeMask : kFullshapeMask | kNativeMask;
        const DWORD bits = (modes.fullwidth() ? kFullshapeMask : 0) | (modes.english() ? 0 : kNativeMask);
        conversion_status = conversion.update_bits(mask, bits);
    }
    void attach_open_close() {
        if (SUCCEEDED(open_close.attach(mgr, client, [this] { open_close_changed(); }, module_pin))) publish_open();
        conversion_status =
            conversion.attach(mgr, client, [this] { conversion_changed(); }, module_pin, kConversionCompartment);
        if (SUCCEEDED(conversion_status)) publish_fullshape();
    }

    /** 啟用時主機已有的 compartment 整數；只有 S_OK 時 value 有效，尚未設定是 S_FALSE。 */
    HRESULT read_inherited(REFGUID id, LONG& value) {
        ComPtr<ITfCompartmentMgr> manager;
        ComPtr<ITfCompartment> compartment;
        HRESULT hr = query(mgr, IID_ITfCompartmentMgr, manager);
        if (SUCCEEDED(hr)) hr = manager->GetCompartment(id, compartment.out());
        if (!compartment) return first_failure({hr, E_UNEXPECTED});
        VARIANT stored;
        VariantInit(&stored);
        hr = compartment->GetValue(&stored);
        if (hr == S_OK) hr = stored.vt == VT_I4 ? S_OK : stored.vt == VT_EMPTY ? S_FALSE : DISP_E_TYPEMISMATCH;
        if (hr == S_OK) value = stored.lVal;
        VariantClear(&stored);
        return hr;
    }
    void inherit_system_modes() {
        LONG value = 0;
        HRESULT hr = read_inherited(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, value);
        cold_recorder.inherited_open(hr, hr == S_OK ? value != 0 : -1);
        if (hr == S_OK) modes.set_english(!value);
        observe_mode_state();
        hr = read_inherited(kConversionCompartment, value);
        const bool fullwidth = value & kFullshapeMask;
        cold_recorder.inherited_conversion(hr, hr == S_OK ? fullwidth : -1);
        if (hr == S_OK) modes.set_fullwidth(fullwidth);
        observe_mode_state();
    }
    void load_settings(bool initial, const std::optional<SettingsFileStamp>& observed) {
        const auto& loader = test_hooks.settings_loader;
        auto next = loader ? loader(settings_path) : Settings::load(settings_path);
        if (next.reverse_mode == ReverseMode::Associated) next.reverse_mode = ReverseMode::Recommended;
        if (applied_settings != next) {
            if (!applied_settings || applied_settings->shift_toggle != next.shift_toggle)
                set_shift_toggle_enabled(next.shift_toggle);
            shift_uppercase = next.shift_uppercase;
            shift_lower_symbols = next.shift_lower_symbols;
            engine->set_show_extensions(next.show_extensions);
            engine->set_speed_hint_only(next.speed_hint_only);
            engine->set_reverse_mode(next.reverse_mode);
            applied_settings = next;
        }
        if (initial && !initial_settings_applied) {
            if (next.inherit_system) {
                inherit_system_modes();
            } else {
                modes.set_english(next.default_english);
                engine->set_mode(next.default_language);
                composing_document.reset();
            }
            initial_settings_applied = true;
        }
        settings_error.clear();
        sync_language_bar();
        // 讀取期間檔案又換過就不記住，下一次按鍵會重讀。
        const auto loaded = settings_file_stamp(settings_path);
        applied_stamp = observed == loaded ? loaded : std::nullopt;
    }
    void reload_settings(bool initial = false, ITfContext* context = nullptr, OperationId operation = 0) {
        if (settings_path.empty() || !engine) return;
        const auto started = monotonic_nanoseconds();
        const auto observed = settings_file_stamp(settings_path);
        HRESULT result = S_OK;
        if (initial || !observed || observed != applied_stamp) {
            try {
                load_settings(initial, observed);
            } catch (const std::exception& error) {
                applied_stamp.reset();
                settings_error = error.what();
                result = E_FAIL;
            }
        }
        trace_key(Event::SettingsReload, context, operation, result, started);
    }

    // ---- 按鍵放開的歸屬與 Shift 手勢 ----

    static unsigned release_bit(WPARAM key) {
        return key == VK_RETURN ? 1 : key == VK_LEFT ? 2 : key == VK_PRIOR ? 4 : key == VK_NEXT ? 8 : 0;
    }
    void clear_query_releases() {
        query_release_keys = 0;
        query_release_context.reset();
    }
    void forget_query_release(WPARAM key) {
        query_release_keys &= ~release_bit(key);
        if (!query_release_keys) clear_query_releases();
    }
    void remember_query_release(ITfContext* ctx, WPARAM key) {
        if (!same_object(ctx, query_release_context)) {
            clear_query_releases();
            query_release_context = share(ctx);
        }
        query_release_keys |= release_bit(key);
    }
    void reset_shift_gesture() {
        shift_toggle.reset();
        shift_context.reset();
    }
    static unsigned shift_key(WPARAM key, LPARAM flags) {
        const auto scan = (flags >> 16) & 0xff;
        if (key == VK_SHIFT && scan == 0x2a) return VK_LSHIFT;
        if (key == VK_SHIFT && scan == 0x36) return VK_RSHIFT;
        return static_cast<unsigned>(key);
    }
    static bool is_shift(WPARAM key) { return key == VK_SHIFT || key == VK_LSHIFT || key == VK_RSHIFT; }
    void observe_shift_down(ITfContext* ctx, WPARAM key, LPARAM flags, bool control, bool alt, bool is_composing) {
        if (!has_focus || !shift_toggle.enabled()) return reset_shift_gesture();
        if (shift_context && !same_object(ctx, shift_context)) reset_shift_gesture();
        const unsigned observed = shift_key(key, flags);
        // Use the state attached to this queued key message. The physical state
        // may already reflect a later press when fast taps are processed.
        const bool other_shift_down = is_shift(observed) && (observed == VK_LSHIFT || pressed(VK_LSHIFT)) &&
            (observed == VK_RSHIFT || pressed(VK_RSHIFT));
        shift_toggle.key_down(observed, control, alt, is_composing, (flags & (1 << 30)) != 0, other_shift_down);
        if (shift_toggle.pending() && !shift_context) shift_context = share(ctx);
    }
    // Some TSF hosts omit WM_KEYDOWN's previous-state bit on repeats. Keep the
    // engine's confirmation key pending until this context reports its release.
    bool owns_phonetic_confirmation_key(ITfContext* ctx, WPARAM key) const {
        const char confirming = engine->phonetic_confirmation_key();
        return confirming && key == static_cast<WPARAM>(confirming) && same_object(ctx, candidate_context);
    }

    // ---- 候選位置與版面更新 ----

    HRESULT stop_watching_context() {
        ++layout_generation;
        layout_refresh_pending = layout_subscription_active = false;
        const HRESULT hr = layout_events.unadvise();
        if (FAILED(hr)) return hr;
        const auto context = std::move(candidate_context);
        layout_events.drop();
        return S_OK;
    }
    void watch_context(ITfContext* ctx) {
        const bool same = same_object(ctx, candidate_context);
        if (layout_subscription_active && same) return;
        if (candidate_context && !same) clear_phonetic_key();
        if (FAILED(stop_watching_context())) return;
        candidate_context = share(ctx);
        layout_subscription_active =
            SUCCEEDED(layout_events.advise(ctx, layout_sink_iid, static_cast<ITfTextLayoutSink*>(this)));
    }
    bool layout_refreshable() const {
        return mgr && layout_subscription_active && has_focus &&
            (composition || !engine->snapshot().hint.empty());
    }
    void request_candidate_refresh() {
        if (!layout_refreshable() || !candidate_context || layout_refresh_pending) return;
        const auto generation = layout_generation;
        const auto read = edit_session(
            [this, pin = share(this), context = candidate_context, generation](TfEditCookie ec) {
                if (generation != layout_generation) return S_FALSE;
                layout_refresh_pending = false;
                if (!layout_refreshable() || !same_object(context, candidate_context)) return S_FALSE;
                update_candidate(context, ec, engine->snapshot(), false);
                return S_OK;
            });
        if (!read) return;
        layout_refresh_pending = true;
        HRESULT session = E_FAIL;
        const HRESULT hr =
            candidate_context->RequestEditSession(client, read, TF_ES_ASYNC | TF_ES_READ, &session);
        if ((FAILED(hr) || FAILED(session)) && generation == layout_generation) {
            layout_refresh_pending = false;
            hide_candidate();
        }
    }
    HRESULT locate_candidate(ITfContext* ctx, TfEditCookie ec, const Outcome& out, bool in_edit) {
        const bool hint = learning_hint(out);
        ComPtr<ITfContextView> view;
        ComPtr<ITfRange> range, caret;
        TF_SELECTION selection{};
        RECT anchor{};
        BOOL clipped = FALSE;
        HWND owner = nullptr;
        HRESULT hr = ctx->GetActiveView(view.out());
        if (SUCCEEDED(hr)) hr = hint ? read_selection(ctx, ec, selection, range) : composition->GetRange(range.out());
        if (SUCCEEDED(hr)) hr = range->Clone(caret.out());
        if (SUCCEEDED(hr)) hr = caret->Collapse(ec, hint ? TF_ANCHOR_END : TF_ANCHOR_START);
        if (SUCCEEDED(hr)) hr = view->GetTextExt(ec, caret, &anchor, &clipped);
        if (SUCCEEDED(hr) && (FAILED(view->GetWnd(&owner)) || !owner)) owner = GetFocus();
        // A host can finish layout only after this write session ends. Queue one
        // read instead of leaving the popup hidden until another physical key.
        // The read path does not retry itself, so a persistently missing layout
        // cannot create an endless chain of edit sessions.
        if (hr == TF_E_NOLAYOUT && in_edit) request_candidate_refresh();
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (FAILED(hr) || !IsWindow(owner) || anchor.bottom <= anchor.top || anchor.right < anchor.left ||
            !GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor)) {
            hide_candidate();
            return FAILED(hr) ? hr : S_FALSE;
        }
        using DpiForWindow = UINT(WINAPI*)(HWND);
        const auto dpi_for_window =
            reinterpret_cast<DpiForWindow>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        const UINT dpi = dpi_for_window ? dpi_for_window(owner) : 0;
        candidate_placement = {owner, anchor, monitor.rcWork, dpi ? dpi : 96};
        return S_OK;
    }
    void update_candidate(ITfContext* ctx, TfEditCookie ec, const Outcome& out, bool in_edit,
                          OperationId operation = 0) {
        const auto started = monotonic_nanoseconds();
        candidate_placement = {};
        if (displayable(out)) {
            const HRESULT located = locate_candidate(ctx, ec, out, in_edit);
            trace_key(Event::CandidateUpdate, ctx, operation, located, started, located == S_OK);
        } else {
            hide_candidate();
        }
        // Publish only after the accepted trial has become the engine state. A host
        // can call SetPageIndex synchronously from Begin/Update; committing a stale
        // trial after that callback would silently discard the host's page layout.
        if (!in_edit) publish_candidate(ctx, operation);
    }

    // ---- 候選視窗與 UIElement ----

    void hide_candidate() {
        if (candidate_window) candidate_window->hide();
    }
    void paint_candidate() {
        const auto place = candidate_placement;
        if (!IsWindow(place.owner)) return hide_candidate();
        const auto out = engine->snapshot();
        const bool hint = learning_hint(out);
        const bool missing = hint ? reading.missing() : candidates.missing();
        if (!displayable(out) || (hint ? reading.suppressed() : candidates.suppressed()) ||
            (ui_elements_only && missing))
            return hide_candidate();
        if (!candidate_window || !candidate_window->hwnd() || candidate_window->owner() != place.owner)
            candidate_window = std::make_unique<CandidateWindow>(place.owner);
        candidate_window->update(out, place.anchor, place.dpi, place.workarea);
    }
    /** 沒有可用的 UIElement 時，只有不受限的主機可以看到自繪視窗。 */
    HRESULT paint_without_element() {
        if (ui_elements_only) hide_candidate();
        else paint_candidate();
        return S_FALSE;
    }
    template <typename Element> HRESULT end_element(Element& element) {
        if (element.target) element.target->owner = nullptr;
        element.target.reset();
        element.callbacks.reset();
        const auto controller = element.controller;
        const ValueScope publishing(candidate_ui_publishing, true);
        return controller ? controller->end() : S_OK;
    }
    HRESULT end_reading_ui() { return end_element(reading); }
    HRESULT end_candidate_ui() {
        published_strings.reset();
        return end_element(candidates);
    }
    void end_candidates() {
        candidate_placement = {};
        hide_candidate();
        end_candidate_ui();
        end_reading_ui();
    }

    /** 元件已結束就回傳 fallback，否則呼叫期間保留服務。 */
    template <typename... Arguments>
    static auto bound(const std::shared_ptr<Target>& target, HRESULT (Service::*method)(Arguments...),
                      HRESULT fallback = E_UNEXPECTED) {
        return [target, method, fallback](Arguments... arguments) {
            if (!target->owner) return fallback;
            const auto service = share(target->owner);
            return (*service.*method)(arguments...);
        };
    }
    template <typename Element> candidate_ui::Callbacks& open_callbacks(Element& element) {
        element.target = std::make_shared<Target>(Target{this});
        element.callbacks = std::make_shared<candidate_ui::Callbacks>();
        element.callbacks->show = bound(element.target, &Service::show_requested);
        element.callbacks->is_shown = bound(element.target, &Service::report_shown, S_FALSE);
        return *element.callbacks;
    }
    HRESULT show_requested(BOOL show) {
        if (!show) hide_candidate();
        const ValueScope request(candidate_ui_show_request, show ? 1 : 0);
        publish_candidate(candidate_context);
        return S_OK;
    }
    HRESULT report_shown(BOOL* shown) {
        *shown = candidate_window && candidate_window->visible();
        return S_OK;
    }
    HRESULT set_page_indices(const std::vector<UINT>& starts) {
        if (!composition || !has_focus) return E_UNEXPECTED;
        // The UIElement setter writes its own page map after this callback.
        // Setter-only changes send no Update and do not resize the native popup;
        // the next accepted edit refreshes its contents and page selection.
        return engine->set_candidate_page_indices({starts.begin(), starts.end()}) ? S_OK : E_INVALIDARG;
    }
    bool behavior_ready() const { return mgr && composition && has_focus && candidate_context; }
    HRESULT behavior_set_selection(UINT index) {
        if (!behavior_ready()) return E_UNEXPECTED;
        if (!engine->set_candidate_selection_global(index)) return E_INVALIDARG;
        publish_candidate(candidate_context);
        return S_OK;
    }
    HRESULT behavior_finalize(UINT index) {
        if (!behavior_ready() || candidate_ui_publishing) return E_UNEXPECTED;
        Engine trial = *engine;
        Outcome out;
        if (!trial.finalize_candidate_selection_global(index, out)) return E_INVALIDARG;
        return adopt_now(candidate_context, std::move(trial), out, begin_operation(candidate_context));
    }
    HRESULT behavior_abort() {
        if (!behavior_ready() || candidate_ui_publishing) return E_UNEXPECTED;
        Engine trial = *engine;
        const auto out = trial.key(Key::Escape);
        return adopt_now(candidate_context, std::move(trial), out, begin_operation(candidate_context));
    }

    static candidate_ui::Snapshot empty_snapshot(ITfDocumentMgr* document) {
        candidate_ui::Snapshot snapshot;
        snapshot.description = L"嘸．改";
        snapshot.guid = {0x22fa1048, 0xf1d3, 0x465c, {0x92, 0xc8, 0xee, 0xb1, 0xd5, 0x86, 0x86, 0xe1}};
        snapshot.document = document;
        return snapshot;
    }
    candidate_ui::Snapshot candidate_snapshot(ITfDocumentMgr* document) const {
        auto snapshot = empty_snapshot(document);
        const auto& out = engine->snapshot();
        if (out.layout_candidates)
            for (const auto& value : *out.layout_candidates)
                snapshot.strings.push_back(to_wide(candidate_display_text(value)));
        // An active empty list still describes page zero. Keep the same host object
        // and its Show/Begin policy while the user edits an unmatched composition.
        if (snapshot.strings.empty()) snapshot.page_starts = {0};
        else snapshot.page_starts.assign(out.candidate_page_indices.begin(), out.candidate_page_indices.end());
        snapshot.current_page = static_cast<UINT>(out.page);
        if (out.candidate_selection < snapshot.strings.size())
            snapshot.selection = static_cast<UINT>(out.candidate_selection);
        return snapshot;
    }
    void publish_candidate(ITfContext* context, OperationId operation = 0) noexcept {
        if (candidate_ui_publishing) return;
        const auto started = monotonic_nanoseconds();
        HRESULT hr = E_FAIL;
        try {
            hr = publish_elements(context);
        } catch (...) {
            end_candidates();
        }
        trace_key(Event::CandidatePublish, context, operation, hr, started, hr == S_OK);
    }
    HRESULT publish_elements(ITfContext* context) {
        const auto pin = share(this);
        const ValueScope publishing(candidate_ui_publishing, true);
        if (!displayable(engine->snapshot())) {
            end_candidate_ui();
            end_reading_ui();
            hide_candidate();
            return S_FALSE;
        }
        if (learning_hint(engine->snapshot())) {
            end_candidate_ui();
            return publish_reading(context);
        }
        end_reading_ui();
        return publish_list(context);
    }
    HRESULT publish_reading(ITfContext* context) {
        const auto controller = reading.controller;
        if (!controller || !context) return paint_without_element();
        const auto& out = engine->snapshot();
        const wchar_t* label = out.hint_kind == HintKind::Recommended ? L"建議碼："
            : out.hint_kind == HintKind::All                          ? L"所有拆碼："
                                                                      : L"最簡碼：";
        const candidate_ui::ReadingSnapshot snapshot{context, label + to_wide(composition_display(out.hint))};
        if (!reading.callbacks) open_callbacks(reading);
        const HRESULT hr =
            reading.missing() ? controller->begin(snapshot, reading.callbacks) : controller->update(snapshot);
        if (reading.controller != controller || !mgr || !has_focus) return hr;
        if (FAILED(hr)) {
            end_reading_ui();
            paint_without_element();
        } else if (!reading.missing()) {
            paint_candidate();
        }
        return hr;
    }
    HRESULT publish_list(ITfContext* context) {
        const auto controller = candidates.controller;
        if (!controller) return paint_without_element();
        ComPtr<ITfDocumentMgr> document;
        HRESULT hr = context ? context->GetDocumentMgr(document.out()) : E_POINTER;
        if (FAILED(hr) || !document) {
            end_candidate_ui();
            hide_candidate();
            return FAILED(hr) ? hr : S_FALSE;
        }
        // A host sink can synchronously deactivate the TIP during Begin/Update.
        const auto current = [&] { return candidates.controller == controller && mgr && has_focus; };
        const auto live = [&] { return SUCCEEDED(hr) && current() && !candidates.missing(); };
        if (!candidates.callbacks) {
            auto& callbacks = open_callbacks(candidates);
            callbacks.set_page_indices = bound(candidates.target, &Service::set_page_indices);
            callbacks.set_selection = bound(candidates.target, &Service::behavior_set_selection);
            callbacks.finalize = bound(candidates.target, &Service::behavior_finalize);
            callbacks.abort = bound(candidates.target, &Service::behavior_abort);
            // 先以空清單開始，主機在 Begin 內設定的分頁才會反映在第一次內容。
            auto empty = empty_snapshot(document);
            hr = controller->begin(empty, candidates.callbacks);
            const bool notify = controller->host_notifications();
            if (notify && live() && candidates.callbacks) {
                empty.updated_flags = kSelectionChanged;
                hr = controller->update(empty);
            }
            if (live() && candidates.callbacks) {
                auto accepted = candidate_snapshot(document);
                const bool filled = notify && !accepted.strings.empty();
                accepted.updated_flags = filled ? kContentChanged : notify ? kSelectionChanged : 0;
                hr = filled ? controller->update(accepted) : controller->silent_replace(accepted);
            }
        } else {
            auto snapshot = candidate_snapshot(document);
            const bool hiding = candidate_ui_show_request == 0;
            if (hiding || (candidate_ui_show_request < 0 && controller->host_notifications())) {
                snapshot.updated_flags =
                    hiding || published_strings == snapshot.strings ? kSelectionChanged : kContentChanged;
                hr = controller->update(snapshot);
            } else {
                hr = controller->silent_replace(snapshot, true);
            }
        }
        if (FAILED(hr)) {
            end_candidate_ui();
            hide_candidate();
            return hr;
        }
        if (live()) published_strings = candidate_snapshot(document).strings;
        if (current()) paint_candidate();
        return hr;
    }

    // ---- 語言列 ----

    void detach_language_bar() {
        if (menu_target) menu_target->owner = nullptr;
        if (language_bar_manager && SUCCEEDED(language_bar_status)) language_bar_manager->RemoveItem(language_bar);
        language_bar_manager.reset();
        language_bar.reset();
        menu_target.reset();
        language_bar_status = E_UNEXPECTED;
    }
    void attach_language_bar() {
        menu_target = std::make_shared<Target>(Target{this});
        const auto target = menu_target;
        language_bar = ComPtr<LanguageBarItem>(new LanguageBarItem(
            CLSID_BoshiamyTsf,
            [target](MenuCommand command) {
                return target->owner ? target->owner->menu_command(command) : E_UNEXPECTED;
            },
            IconSource::from_resource(dll_module(), 101), module_pin));
        const auto version = to_wide(build_info::product_version);
        try {
            language_bar->set_doctor_metadata(version, doctor::doctor_directory().wstring());
            language_bar->set_doctor_status_reader(
                [target] { return target->owner && target->owner->doctor_producer.can_write(); });
        } catch (...) {
            language_bar->set_doctor_metadata(version, L"無法取得資料夾");
        }
        sync_language_bar();
        HRESULT hr = query(mgr, IID_ITfLangBarItemMgr, language_bar_manager);
        if (SUCCEEDED(hr)) hr = language_bar_manager->AddItem(language_bar);
        language_bar_status = hr;
    }

    // ---- 組字與文件寫入 ----

    void dismiss_learning_hint(bool stop_watch = true) {
        if (engine && !engine->snapshot().hint.empty()) {
            engine->dismiss_hint();
            if (stop_watch && !composition) stop_watching_context();
            hide_candidate();
        }
        end_reading_ui();
    }
    void clear_composition(ITfComposition* ended) {
        if (!ended || composition != ended) return;
        const auto pin = share(this);
        composition.reset();
        stop_watching_context();
        end_candidates();
    }
    bool key_has_new_focused_document(ITfContext* context) const {
        if (!composing_document || !composing()) return false;
        ComPtr<ITfDocumentMgr> key_document, focused;
        return SUCCEEDED(context->GetDocumentMgr(key_document.out())) &&
            !same_object(key_document, composing_document) && SUCCEEDED(mgr->GetFocus(focused.out())) &&
            same_object(key_document, focused);
    }
    ComPtr<ITfContext> composition_owner() const {
        ComPtr<ITfRange> range;
        ComPtr<ITfContext> owner;
        if (composition && SUCCEEDED(composition->GetRange(range.out())) && range) range->GetContext(owner.out());
        return owner;
    }
    bool composition_matches_context(ITfContext* context) const {
        return !composition || same_object(composition_owner(), context);
    }
    // A composition belongs to the context that created its range.  When a host
    // replaces that context, finish the old composition with an edit cookie from
    // its own context; never use the new key's cookie on the old range.
    void retire_composition() {
        const auto owner = composition_owner();
        ComPtr<ITfEditSession> cleanup;
        if (owner) cleanup = edit_session([retired = composition](TfEditCookie ec) {
            ComPtr<ITfRange> range;
            HRESULT hr = retired->GetRange(range.out());
            if (SUCCEEDED(hr)) hr = range ? write_text(range, ec, {}) : E_UNEXPECTED;
            return SUCCEEDED(hr) ? retired->EndComposition(ec) : hr;
        });
        // Keep the cleanup's own reference before dropping the service's slot.
        // A late OnCompositionTerminated for old cannot clear a new composition.
        clear_composition(composition);
        if (!cleanup) return;
        // A key callback precedes the new context's write session.  Try to remove
        // the old provisional text now, so a late cleanup cannot race the new key.
        HRESULT session = E_FAIL;
        const HRESULT hr = owner->RequestEditSession(client, cleanup, TF_ES_SYNC | TF_ES_READWRITE, &session);
        if (FAILED(hr) || FAILED(session))
            owner->RequestEditSession(client, cleanup, TF_ES_ASYNC | TF_ES_READWRITE, &session);
    }
    /** 離開組字所在的文件：只收回文件裡的組字，字根由下一個按鍵決定去留。 */
    void leave_composition() {
        retire_composition();
        clear_phonetic_key();
        doctor_composing = false;
        clear_query_releases();
        reset_shift_gesture();
    }

    /** 送出前半段並讓組字只剩後半段；中途失敗時還原原文字、組字範圍與選取。 */
    HRESULT write_committed_prefix(EditSteps& edit, const std::wstring& commit, const std::wstring& combined) {
        if (!edit.ok(EditStage::no_composition, composition ? S_OK : E_UNEXPECTED)) return edit.result;
        const TfEditCookie ec = edit.cookie;
        ComPtr<ITfRange> range, original_start, next, selected;
        ComPtr<ITfRangeBackup> backup;
        TF_SELECTION before{};
        std::wstring original;
        const auto back_up = [&] {
            const HRESULT hr = edit.context->CreateRangeBackup(ec, range, backup.out());
            if (hr != E_NOTIMPL) return edit.ok(EditStage::create_range_backup, hr);
            // 主機不支援備份時自己記住原文字；裝不下就不動文件。
            wchar_t text[512]{};
            ULONG length = 0;
            if (!edit.ok(EditStage::get_text, range->GetText(ec, 0, text, 512, &length)) ||
                !edit.ok(EditStage::validate_length, length < 512 ? S_OK : E_INVALIDARG))
                return false;
            original.assign(text, length);
            return true;
        };
        if (!edit.ok(EditStage::composition_get_range, composition->GetRange(range.out())) ||
            !edit.ok(EditStage::clone_range, range->Clone(original_start.out())) ||
            !edit.ok(EditStage::collapse, original_start->Collapse(ec, TF_ANCHOR_START)) ||
            !edit.get_selection(before, selected) || !back_up() || !edit.set_text(range, combined))
            return edit.result;
        const LONG length = static_cast<LONG>(commit.size());
        LONG shifted = 0;
        if (edit.ok(EditStage::clone_range, range->Clone(next.out())) &&
            edit.ok(EditStage::shift_range_start, next->ShiftStart(ec, length, &shifted, nullptr)) &&
            edit.ok(EditStage::shift_range_start, shifted == length ? S_OK : E_FAIL) &&
            edit.ok(EditStage::shift_composition_start, composition->ShiftStart(ec, next)) &&
            edit.place_caret_after(next))
            return edit.result;
        const HRESULT start_restored = composition->ShiftStart(ec, original_start);
        const HRESULT text_restored = backup ? backup->Restore(ec, range) : write_text(range, ec, original);
        const HRESULT selection_restored = edit.context->SetSelection(ec, 1, &before);
        return first_failure({start_restored, text_restored, selection_restored, edit.result});
    }
    HRESULT apply_edit(EditSteps& edit, const Outcome& out) {
        // Every route below may touch the active composition.  Its range must
        // belong to the context that issued this edit cookie.
        if (!composition_matches_context(edit.context)) return TF_E_NOLOCK;
        const std::wstring commit = to_wide(out.commit);
        const std::wstring text = commit + to_wide(composition_display(out.composition));
        const bool fits = text.size() <= static_cast<std::size_t>(MAXLONG);
        if (!edit.ok(EditStage::validate_length, fits ? S_OK : E_INVALIDARG)) return edit.result;

        const bool commits = !out.commit.empty(), composes = text.size() > commit.size();
        const EditRoute route = !commit.empty() && composes ? EditRoute::committed_prefix
            : commits     ? (composition ? EditRoute::commit_existing : EditRoute::commit_direct)
            : composition ? (composes ? EditRoute::update_existing : EditRoute::clear_existing)
            : composes    ? EditRoute::start_composition
                          : EditRoute::no_op;
        edit.observe("route", static_cast<std::uint64_t>(route));
        ComPtr<ITfRange> range;
        TF_SELECTION selection{};
        if (route == EditRoute::no_op) return S_OK;
        if (route == EditRoute::committed_prefix) return write_committed_prefix(edit, commit, text);
        if (!composition && !edit.get_selection(selection, range)) return edit.result;
        if (route == EditRoute::commit_direct) {
            if (edit.set_text(range, commit)) edit.select_end(range);
            return edit.result;
        }
        if (route == EditRoute::start_composition) {
            ComPtr<ITfContextComposition> host;
            if (!edit.ok(EditStage::query_context_composition,
                         query(edit.context, IID_ITfContextComposition, host)) ||
                !edit.ok(EditStage::start_composition,
                         host->StartComposition(edit.cookie, range, composition_sink, composition.out())))
                return edit.result;
        }
        if (!edit.ok(EditStage::composition_get_range, composition->GetRange(range.out()))) return edit.result;
        if (route == EditRoute::commit_existing || route == EditRoute::update_existing)
            edit.observe_owner(mgr, range);
        if (!edit.set_text(range, commits ? commit : text)) return edit.result;
        if (!commits && composes) {
            edit.place_caret_after(range);
            return edit.result;
        }
        ITfComposition* const ended = composition;
        const bool closed = edit.ok(EditStage::end_composition, ended->EndComposition(edit.cookie));
        // 文字已經送出，就算主機拒絕結束也不可再當成組字改寫。
        if (commits || closed) clear_composition(ended);
        if (commits && closed) edit.select_end(range);
        return edit.result;
    }
    void adopt_composing_document(ITfContext* context, const Outcome& outcome) {
        ComPtr<ITfDocumentMgr> document;
        if (!outcome.composition.empty()) context->GetDocumentMgr(document.out());
        composing_document = std::move(document);
    }
    /** 寫入文件，成功後才採用試算的引擎；配置失敗時為空。 */
    ComPtr<ITfEditSession> edit_request(ITfContext* ctx, const Outcome& accepted, Engine&& accepted_engine,
                                        OperationId operation, const AnalysisEditCapture& allowed = {}) {
        return edit_session([this, pin = share(this), context = share(ctx), out = accepted,
                             trial = std::move(accepted_engine), operation,
                             capture = allowed](TfEditCookie ec) mutable {
            const auto started = monotonic_nanoseconds();
            EditSteps edit(context, ec, client);
            const HRESULT hr = apply_edit(edit, out);
            edit.finish(hr, operation);
            doctor_composing = !out.composition.empty();
            trace_key(Event::EditApplied, context, operation, FAILED(hr) ? hr : S_OK, started, SUCCEEDED(hr));
            if (FAILED(hr)) return hr;
            cold_recorder.edit_applied();
            *engine = std::move(trial);
            adopt_composing_document(context, out);
            // 主機可能重複執行同一個 session，觀察只提供一次。
            offer_analysis(context, std::exchange(capture, {}), out);
            if (mgr) {
                if (!out.composition.empty() || !out.hint.empty()) watch_context(context);
                update_candidate(context, ec, out, true, operation);
            }
            return hr;
        });
    }
    HRESULT run_edit(ITfContext* context, ITfEditSession* edit, OperationId operation) {
        const auto started = monotonic_nanoseconds();
        cold_recorder.edit_requested();
        constexpr DWORD flags = TF_ES_SYNC | TF_ES_READWRITE;
        HRESULT session = E_FAIL;
        const HRESULT outer = test_hooks.request_edit
            ? test_hooks.request_edit(context, client, edit, flags, &session)
            : context->RequestEditSession(client, edit, flags, &session);
        const HRESULT hr = FAILED(outer) ? outer : session;
        if (FAILED(hr)) cold_recorder.edit_failed(outer, FAILED(outer) ? cold_start::kUnobservedHresult : session);
        trace_key(Event::EditRequest, context, operation, hr, started, SUCCEEDED(hr));
        return hr;
    }
    /** 立即套用並回報主機的結果，供預覽鍵與主機的選字要求使用。 */
    HRESULT adopt_now(ITfContext* ctx, Engine&& trial, const Outcome& out, OperationId operation) {
        doctor_composing = !out.composition.empty();
        const auto edit = edit_request(ctx, out, std::move(trial), operation);
        if (!edit) return E_OUTOFMEMORY;
        const HRESULT hr = run_edit(ctx, edit, operation);
        if (FAILED(hr)) return hr;
        if (mgr) {
            publish_candidate(ctx, operation);
            sync_language_bar();
        }
        clear_query_releases();
        return S_OK;
    }

    // ---- 按鍵 ----

    /** 組字會用到的字元；數字鍵盤與其他按鍵是 0。 */
    static char input_symbol(WPARAM key) {
        const bool typing = (key >= '0' && key <= 'Z') || key >= VK_OEM_1;
        const char symbol = typing ? printable_ascii(key, false, false).value_or(0) : 0;
        return std::string_view("=`\\<").find(symbol) == std::string_view::npos ? symbol : 0;
    }
    static std::optional<Key> control_key(WPARAM key) {
        static constexpr std::pair<WPARAM, Key> table[] = {
            {VK_SPACE, Key::Space}, {VK_RETURN, Key::Enter}, {VK_BACK, Key::Backspace}, {VK_ESCAPE, Key::Escape},
            {VK_PRIOR, Key::PageUp}, {VK_NEXT, Key::PageDown}, {VK_UP, Key::Up}, {VK_DOWN, Key::Down}};
        for (const auto& [code, action] : table)
            if (code == key) return action;
        return std::nullopt;
    }
    bool handles_key(WPARAM w, bool shift, bool control, bool alt, const Outcome& state, bool english) const {
        const bool active = !state.composition.empty(), listed = !state.candidates.empty();
        if (alt) return false;
        if (control) return w == VK_SPACE && !shift && !active;
        if (w == VK_SPACE && shift) return true;
        if (english) return modes.fullwidth() && printable_ascii(w, shift, false);
        switch (w) {
        case VK_SPACE:
        case VK_RETURN:
        case VK_BACK:
        case VK_ESCAPE: return active;
        case VK_LEFT: return !shift && state.query_preview;
        case VK_UP:
        case VK_DOWN: return !shift && listed && state.query == QueryStage::Homophones;
        case VK_PRIOR:
        case VK_NEXT: return listed || (active && state.query == QueryStage::None);
        }
        const char symbol = input_symbol(w);
        if (symbol >= '0' && symbol <= '9') return active;
        if (symbol == ';' || symbol == '/' || symbol == '-') return active && !shift;
        if (symbol == ',' || symbol == '.') return !shift || listed || shift_lower_symbols;
        return symbol != 0;
    }
    /** 主機的輸入限制在每個按鍵前重查，焦點事件不一定先到。 */
    bool key_available(ITfContext* ctx) {
        if (!engine || !mgr || !ctx || candidate_ui_publishing) {
            observe_decline(false);
            return false;
        }
        const auto gates = tsf_activation::read_context_gates(ctx);
        if (tsf_activation::classify_context(gates) != tsf_activation::ContextDisposition::Blocked) return true;
        cold_recorder.callback_disposition(CallbackDisposition::Gate);
        observe_blocked_context(ctx);
        return false;
    }
    bool repeats_phonetic_confirmation(ITfContext* ctx, WPARAM key, bool modified) const {
        return !modified && has_focus && owns_phonetic_confirmation_key(ctx, key);
    }
    static bool finishes_preview(const Outcome& state, WPARAM key, bool modified) {
        return state.query_preview && !modified && (key == VK_TAB || (key >= '0' && key <= '9'));
    }
    HRESULT finish_query_preview(ITfContext* ctx, bool preserve, OperationId operation) {
        const auto started = monotonic_nanoseconds();
        Engine trial = *engine;
        const auto out = preserve ? trial.commit_query_preview() : trial.key(Key::Escape);
        trace_key(Event::EngineAction, ctx, operation, S_OK, started);
        return adopt_now(ctx, std::move(trial), out, operation);
    }
    template <typename Body> HRESULT traced_key_down(Event event, ITfContext* ctx, BOOL* eaten, Body body) {
        cold_recorder.callback();
        if (!eaten) return E_POINTER;
        *eaten = FALSE;
        const auto pin = share(this);
        const auto started = monotonic_nanoseconds();
        OperationId operation = 0;
        const HRESULT hr = body(operation);
        trace_key(event, ctx, operation, FAILED(hr) ? hr : S_FALSE, started, *eaten);
        if (event == Event::TestDown && *eaten) pending_test = {operation, ctx};
        return hr;
    }
    bool key_up_available(ITfContext* ctx) const noexcept {
        return engine && mgr && ctx && has_focus && !candidate_ui_publishing;
    }
    /** 放開的按鍵是否屬於先前吃掉的按下；consume 表示真正的放開，同時結束這個歸屬。 */
    bool claims_release(ITfContext* ctx, WPARAM w, bool modified, bool consume) {
        if (query_release_context && !same_object(ctx, query_release_context)) clear_query_releases();
        if (modified) forget_query_release(w);
        if (query_release_keys & release_bit(w)) {
            if (consume) forget_query_release(w);
            return true;
        }
        if (owns_phonetic_confirmation_key(ctx, w)) {
            if (consume) clear_phonetic_key();
            return true;
        }
        return composing() && !modified && (w == VK_SPACE || w == VK_BACK);
    }
    HRESULT ignore_key_up() {
        pending_release = {};
        clear_query_releases();
        reset_shift_gesture();
        return S_OK;
    }

    // ---- 啟用與停用 ----

    HRESULT activate_from(ITfThreadMgr* manager, TfClientId id, std::uint32_t entry, DWORD flags) {
        const bool ui_only = (flags & TF_TMAE_UIELEMENTENABLEDONLY) != 0;
        ui_elements_only = ui_only;
        cold_recorder.activation_begin(entry, flags);
        observe_mode_state();
        trace_lifecycle(Event::ActivateBegin);
        const HRESULT hr = activate_impl(manager, id, ui_only);
        trace_lifecycle(Event::ActivateEnd, hr);
        cold_recorder.activation_end(hr);
        if (FAILED(hr)) cold_recorder.publish();
        return hr;
    }
    HRESULT activate_impl(ITfThreadMgr* manager, TfClientId id, bool ui_only) {
        if (!manager) return E_INVALIDARG;
        if (mgr == manager) {
            ensure_analysis();
            analysis_producer.publish_focus(has_focus);
            refresh_doctor_scope();
            return S_OK;
        }
        if (mgr || keys || layout_events || candidate_context || candidates.controller || reading.controller ||
            open_close.subscribed() || conversion.subscribed()) {
            const HRESULT cleanup = Deactivate();
            if (FAILED(cleanup)) return cleanup;
        }
        has_focus = true;
        analysis_producer.publish_focus(true);
        ensure_analysis();
        ui_elements_only = ui_only;
        mgr = share(manager);
        client = id;
        thread_events.advise(mgr, IID_ITfThreadMgrEventSink, static_cast<ITfThreadMgrEventSink*>(this));
        refresh_doctor_scope();
        reload_settings(true);
        composition_sink = ComPtr<CompositionSink>(new (std::nothrow) CompositionSink(this));
        if (!composition_sink) {
            Deactivate();
            return E_OUTOFMEMORY;
        }
        // With no local dictionary, activation succeeds while every key remains available to the application.
        if (!engine) return S_OK;
        ComPtr<ITfUIElementMgr> ui_manager;
        query(manager, IID_ITfUIElementMgr, ui_manager);
        try {
            candidates.controller = candidate_ui::CandidateUiController::Create(ui_manager, module_pin);
            reading.controller = candidate_ui::ReadingUiController::Create(ui_manager, module_pin);
        } catch (...) {
            Deactivate();
            return E_OUTOFMEMORY;
        }
        HRESULT hr = query(manager, IID_ITfKeystrokeMgr, keys);
        if (SUCCEEDED(hr)) hr = keys->AdviseKeyEventSink(id, this, TRUE);
        trace_lifecycle(Event::KeySinkAdvice, hr);
        cold_recorder.key_sink_advice(hr);
        if (FAILED(hr)) {
            Deactivate();
            return hr;
        }
        advised = true;
        shortcuts.register_all(*keys, client);
        attach_open_close();
        attach_language_bar();
        return S_OK;
    }
    HRESULT deactivate_impl() {
        has_focus = false;
        analysis_producer.publish_focus(false);
        clear_doctor_scope();
        thread_events.cancel();
        clear_phonetic_key();
        candidate_placement = {};
        hide_candidate();
        const HRESULT reading_ended = end_reading_ui();
        const HRESULT candidates_ended = end_candidate_ui();
        if (SUCCEEDED(candidates_ended)) candidates.controller.reset();
        if (SUCCEEDED(reading_ended)) reading.controller.reset();
        clear_query_releases();
        dismiss_learning_hint(false);
        const HRESULT conversion_detached = conversion.detach();
        const HRESULT open_close_detached = open_close.detach();
        pending_open.reset();
        reset_shift_gesture();
        const HRESULT layout_stopped = stop_watching_context();
        detach_language_bar();
        candidate_window.reset();
        ui_elements_only = false;
        HRESULT shortcuts_cleared = S_OK, keys_unadvised = S_OK;
        if (keys) {
            shortcuts_cleared = shortcuts.clear(*keys).operation;
            if (advised) keys_unadvised = keys->UnadviseKeyEventSink(client);
            advised = false;
            // 還有快速鍵沒取消時留住管理員，下次啟用前可以重試。
            if (SUCCEEDED(shortcuts_cleared)) keys.reset();
        }
        composing_document.reset();
        composition.reset();
        composition_sink.reset();
        mgr.reset();
        client = 0;
        analysis_producer.deactivate();
        return first_failure({candidates_ended, reading_ended, layout_stopped, conversion_detached,
                              open_close_detached, shortcuts_cleared, keys_unadvised});
    }

    // 主機沒有呼叫 Deactivate 就釋放時由這裡收尾；此時參考計數已是 0，不可再 share(this)。
    ~Service() {
        lifetime->owner = nullptr;
        clear_doctor_scope();
        analysis_producer.deactivate();
        thread_events.cancel();
        end_reading_ui();
        end_candidate_ui();
        reading.controller.reset();
        candidates.controller.reset();
        conversion.detach();
        open_close.detach();
        reset_shift_gesture();
        clear_query_releases();
        stop_watching_context();
        composing_document.reset();
        detach_language_bar();
        candidate_window.reset();
        composition.reset();
        composition_sink.reset();
        if (keys) shortcuts.clear(*keys);
        keys.reset();
        mgr.reset();
        cold_recorder.publish();
    }

public:
    explicit Service(ToolLauncher launcher = launch_tool_process, Path configuration = {}, AssociatedPhrases = {},
                     DoctorScopeReader reader = {}, DoctorLauncher doctor_launcher = launch_tool_process_arguments,
                     AnalysisServiceTestHooks hooks = {})
        : test_hooks(std::move(hooks)), launch_tool(std::move(launcher)),
          launch_doctor_tool(std::move(doctor_launcher)), scope_reader(std::move(reader)),
          settings_path(std::move(configuration)) {
        // Without a usable dictionary every key stays available to the application.
        doctor::ColdLoad load;
        engine = doctor::measure_cold_load(load, [] { return load_engine_from(dll_directory()); });
        const bool doctor_ready = doctor_producer.ensure();
        const auto record = doctor::make_cold_load_record(load);
        if (doctor_ready && record && doctor_producer.can_write()) doctor_producer.try_write(*record);
        shift_toggle.set_enabled(true);
        trace_lifecycle(Event::Created);
    }

    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        const struct {
            const IID& id;
            void* value;
        } interfaces[] = {
            {IID_IUnknown, static_cast<ITfTextInputProcessor*>(this)},
            {IID_ITfTextInputProcessor, static_cast<ITfTextInputProcessor*>(this)},
            {tsf_activation::kTextInputProcessorExIid, static_cast<ITfTextInputProcessorEx*>(this)},
            {IID_ITfKeyEventSink, static_cast<ITfKeyEventSink*>(this)},
            {IID_ITfThreadMgrEventSink, static_cast<ITfThreadMgrEventSink*>(this)},
            {IID_ITfTextEditSink, static_cast<ITfTextEditSink*>(this)},
            {layout_sink_iid, static_cast<ITfTextLayoutSink*>(this)},
        };
        for (const auto& entry : interfaces)
            if (IsEqualIID(id, entry.id)) *out = entry.value;
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG left = --refs;
        if (!left) delete this;
        return left;
    }
    STDMETHODIMP Activate(ITfThreadMgr* manager, TfClientId id) override {
        return activate_from(manager, id, 1, 0);
    }
    STDMETHODIMP ActivateEx(ITfThreadMgr* manager, TfClientId id, DWORD flags) override {
        return activate_from(manager, id, 2, flags);
    }
    STDMETHODIMP Deactivate() override {
        const auto pin = share(this);
        const HRESULT hr = deactivate_impl();
        trace_lifecycle(Event::Deactivate, hr);
        cold_recorder.publish();
        return hr;
    }

    LanguageBarItem* language_bar_item() const { return language_bar; }
    HRESULT language_bar_result() const { return language_bar_status; }
    HRESULT conversion_result() const { return conversion_status; }
    const std::string& settings_load_error() const { return settings_error; }
    void set_shift_uppercase(bool uppercase) { shift_uppercase = uppercase; }
    void set_shift_toggle_enabled(bool enabled) {
        reset_shift_gesture();
        shift_toggle.set_enabled(enabled);
    }
    HRESULT menu_command(MenuCommand command) {
        if (!engine || !mgr) return E_UNEXPECTED;
        const auto settings = dll_directory() / L"LiuKaiSettings.exe";
        if (command == MenuCommand::DoctorSettings) return launch_doctor_tool(settings, L"--doctor-settings");
        if (command == MenuCommand::DoctorFolder) return launch_doctor_tool(settings, L"--doctor-folder");
        apply_pending_open();
        if (composing()) return E_PENDING;
        dismiss_learning_hint();
        switch (command) {
        case MenuCommand::Settings: return launch_tool(settings);
        case MenuCommand::Lookup: return launch_tool(dll_directory() / L"LiuKaiLookup.exe");
        case MenuCommand::Traditional: engine->set_mode(Mode::Traditional); break;
        case MenuCommand::Simplified: engine->set_mode(Mode::Simplified); break;
        case MenuCommand::TradToSimplified: engine->set_mode(Mode::TradToSimplified); break;
        case MenuCommand::Japanese: engine->set_mode(Mode::Japanese); break;
        case MenuCommand::Fast: engine->set_mode(Mode::Fast); break;
        case MenuCommand::English: modes.set_english(true); break;
        case MenuCommand::Chinese: modes.set_english(false); break;
        case MenuCommand::Fullwidth: modes.set_fullwidth(true); break;
        case MenuCommand::Halfwidth: modes.set_fullwidth(false); break;
        default: return E_INVALIDARG;
        }
        composing_document.reset();
        sync_language_bar();
        return S_OK;
    }

    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr* document) override {
        const ComPtr<ITfContext> context(doctor::document_context(document));
        if (scope_cache.is_context(context)) clear_doctor_scope();
        return S_OK;
    }
    STDMETHODIMP OnSetFocus(ITfDocumentMgr* focus, ITfDocumentMgr*) override {
        const auto pin = share(this);
        // Focus may round-trip while the same field is active.  Retire only the
        // TSF composition; the next key resets roots if its focused document differs.
        if (composing() && composing_document && !same_object(focus, composing_document)) leave_composition();
        attach_doctor_context(ComPtr<ITfContext>(doctor::document_context(focus)));
        return S_OK;
    }
    STDMETHODIMP OnPushContext(ITfContext* context) override {
        if (!context) return E_POINTER;
        const ComPtr<ITfContext> focused(doctor::focused_context(mgr));
        if (same_object(focused, context)) attach_doctor_context(context);
        return S_OK;
    }
    STDMETHODIMP OnPopContext(ITfContext* context) override {
        if (scope_cache.is_context(context)) refresh_doctor_scope();
        return S_OK;
    }
    STDMETHODIMP OnEndEdit(ITfContext* context, TfEditCookie cookie, ITfEditRecord* record) override {
        if (!context) return E_POINTER;
        const bool invalid = scope_cache.needs_refresh(context);
        if (!scope_cache.is_context(context)) attach_doctor_context(context, false);
        if (invalid || doctor::input_scope_property_changed(record)) {
            const auto generation = scope_cache.invalidate(context);
            scope_completed(context, generation, doctor::read_input_scope_with_cookie(context, cookie));
        }
        return S_OK;
    }
    STDMETHODIMP OnSetFocus(BOOL focused) override {
        const auto pin = share(this);
        has_focus = focused != FALSE;
        analysis_producer.publish_focus(has_focus);
        if (has_focus) {
            refresh_doctor_scope();
            if (!composing()) reload_settings();
            request_candidate_refresh();
        } else {
            clear_doctor_scope();
            clear_phonetic_key();
            clear_query_releases();
            dismiss_learning_hint();
            reset_shift_gesture();
            ++layout_generation;
            layout_refresh_pending = false;
            end_candidate_ui();
            if (candidate_window) candidate_window->on_focus_lost();
        }
        trace_lifecycle(Event::Focus);
        return S_OK;
    }
    STDMETHODIMP OnLayoutChange(ITfContext* ctx, TfLayoutCode code, ITfContextView*) override {
        if (!layout_subscription_active || !same_object(ctx, candidate_context)) return S_OK;
        if (code != TF_LC_DESTROY) {
            request_candidate_refresh();
            return S_OK;
        }
        const auto pin = share(this);
        clear_phonetic_key();
        if (!composition) engine->dismiss_hint();
        stop_watching_context();
        end_candidates();
        return S_OK;
    }

    HRESULT test_key_down_for_state(ITfContext* ctx, WPARAM w, LPARAM flags, bool shift, bool control, bool alt,
                                    BOOL* eaten) {
        return traced_key_down(Event::TestDown, ctx, eaten, [&](OperationId& operation) {
            if (!key_available(ctx)) return S_OK;
            const bool modified = control || alt;
            operation = begin_operation(ctx);
            apply_pending_open();
            const bool new_document = key_has_new_focused_document(ctx);
            if (new_document || !composing()) reload_settings(false, ctx, operation);
            if (repeats_phonetic_confirmation(ctx, w, shift || modified)) {
                *eaten = TRUE;
                return S_OK;
            }
            const Outcome state = new_document ? Engine(*engine).key(Key::Escape) : engine->snapshot();
            doctor_composing = !state.composition.empty();
            observe_shift_down(ctx, w, flags, control, alt, doctor_composing);
            if (finishes_preview(state, w, modified)) return finish_query_preview(ctx, w == VK_TAB, operation);
            const bool english = new_document && pending_open ? !*pending_open : modes.english();
            *eaten = handles_key(w, shift, control, alt, state, english);
            if (!*eaten) {
                observe_decline(!modified);
                dismiss_learning_hint();
            }
            return S_OK;
        });
    }
    HRESULT key_down_for_state(ITfContext* ctx, WPARAM w, bool shift, bool control, bool alt, BOOL* eaten,
                               bool caps = false, LPARAM flags = 0, bool independent_operation = false) {
        return traced_key_down(Event::KeyDown, ctx, eaten, [&](OperationId& operation) {
            if (!key_available(ctx)) return S_OK;
            const bool modified = control || alt;
            if (key_has_new_focused_document(ctx)) {
                // The focus event may arrive after this key.  Reset now when TSF already
                // reports the new document as focused, then process this same key below.
                leave_composition();
                engine->key(Key::Escape);
                composing_document.reset();
                end_candidates();
            } else if (!composition_matches_context(ctx)) {
                // WPF can replace an edit context while the focused document is unchanged.
                // Keep the roots and rebuild their TSF range for this key's context.
                retire_composition();
            }
            operation = independent_operation ? begin_operation(ctx) : continue_operation(ctx, pending_test);
            apply_pending_open();
            if (!composing()) reload_settings(false, ctx, operation);
            const Outcome& current = engine->snapshot();
            const bool active = composing();
            doctor_composing = active;
            if (repeats_phonetic_confirmation(ctx, w, shift || modified)) {
                *eaten = TRUE;
                return S_OK;
            }
            if (finishes_preview(current, w, modified)) return finish_query_preview(ctx, w == VK_TAB, operation);
            dismiss_learning_hint();
            observe_shift_down(ctx, w, flags, control, alt, active);
            if (!handles_key(w, shift, control, alt, current, modes.english())) {
                observe_decline(!modified);
                return S_OK;
            }
            if (w == VK_LEFT) {
                remember_query_release(ctx, w);
                *eaten = TRUE;
                return S_OK;
            }
            if (w == VK_SPACE && (control || shift)) {
                if (control) modes.toggle_english();
                else modes.toggle_fullwidth();
                sync_language_bar();
                *eaten = TRUE;
                return S_OK;
            }
            const auto capture = begin_analysis_edit(ctx);
            const bool observed = capture.permit.valid();
            const auto started = monotonic_nanoseconds();
            Engine trial = *engine;
            Outcome out;
            if (modes.english()) {
                out = trial.snapshot();
                out.commit = fullwidth_utf8(w, shift, caps);
            } else if (shift && w >= 'A' && w <= 'Z') {
                out = trial.key(Key::Escape, false, observed);
                // Shift requests literal English in Chinese mode. CapsLock still controls
                // case; the explicit uppercase preference inverts that base consistently.
                const char literal = *printable_ascii(w, shift_uppercase, caps);
                if (active && !engine->is_phonetic_input())
                    out.commit = composition_display(current.composition) + literal;
                else if (modes.fullwidth()) out.commit = fullwidth_utf8(w, shift_uppercase, caps);
                else out.commit.assign(1, literal);
            } else if (const auto action = control_key(w)) {
                out = trial.key(*action, false, observed);
            } else {
                out = trial.key(input_symbol(w), shift, shift_lower_symbols, observed);
            }
            trace_key(Event::EngineAction, ctx, operation, S_OK, started);
            const auto edit = edit_request(ctx, out, std::move(trial), operation, capture);
            if (!edit) return E_OUTOFMEMORY;
            if (FAILED(run_edit(ctx, edit, operation))) return S_OK;
            *eaten = TRUE;
            if (!mgr) return S_OK;
            publish_candidate(ctx, operation);
            sync_language_bar();
            forget_query_release(w);
            const bool paging = w == VK_PRIOR || w == VK_NEXT || w == VK_UP || w == VK_DOWN;
            if ((w == VK_RETURN && out.query_preview) || (paging && !out.composition.empty()))
                remember_query_release(ctx, w);
            return S_OK;
        });
    }
    HRESULT test_key_up_for_state(ITfContext* ctx, WPARAM w, LPARAM flags, bool control, bool alt, BOOL* eaten) {
        if (!eaten) return E_POINTER;
        *eaten = FALSE;
        if (!key_up_available(ctx)) return ignore_key_up();
        const unsigned key = shift_key(w, flags);
        const bool same = same_object(ctx, shift_context);
        *eaten = claims_release(ctx, w, control || alt, false) ||
            (same && shift_toggle.would_toggle(key, control, alt, composing()));
        if (*eaten) return S_OK;
        // Unclaimed releases still update modifier tracking; they will not reach OnKeyUp.
        if (same || !shift_context) shift_toggle.key_up(key, control, alt, composing());
        if (!same || !shift_toggle.pending()) reset_shift_gesture();
        return S_OK;
    }
    HRESULT key_up_for_state(ITfContext* ctx, WPARAM w, LPARAM flags, bool control, bool alt, BOOL* eaten,
                             OperationId operation = 0) {
        const auto pin = share(this);
        if (!eaten) return E_POINTER;
        *eaten = FALSE;
        if (!key_up_available(ctx)) return ignore_key_up();
        if (!composition_matches_context(ctx)) retire_composition();
        *eaten = claims_release(ctx, w, control || alt, true);
        if (*eaten) return S_OK;
        const bool same = same_object(ctx, shift_context);
        const bool toggle = shift_toggle.key_up(shift_key(w, flags), control, alt, composing());
        if (!shift_toggle.pending()) reset_shift_gesture();
        if (!same || !toggle) return S_OK;
        if (composing()) {
            const auto started = monotonic_nanoseconds();
            // Only live Chinese roots use Enter's raw input. Never replay a retired
            // range, query marker, preview or selected character into the document.
            const auto& state = engine->snapshot();
            const bool commit_roots = composition && !modes.english() && state.mode != Mode::Japanese &&
                state.query == QueryStage::None && state.composition != "'" && !state.query_preview;
            Engine trial = *engine;
            const auto out = trial.key(commit_roots ? Key::Enter : Key::Escape);
            trace_key(Event::EngineAction, ctx, operation, S_OK, started);
            const auto edit = edit_request(ctx, out, std::move(trial), operation);
            if (!edit) return E_OUTOFMEMORY;
            if (FAILED(run_edit(ctx, edit, operation))) return S_OK;
            publish_candidate(ctx, operation);
        }
        pending_open.reset();
        modes.toggle_english();
        sync_language_bar();
        *eaten = TRUE;
        return S_OK;
    }

    STDMETHODIMP OnTestKeyDown(ITfContext* ctx, WPARAM w, LPARAM flags, BOOL* eaten) override {
        return test_key_down_for_state(ctx, w, flags, pressed(VK_SHIFT), pressed(VK_CONTROL), pressed(VK_MENU), eaten);
    }
    STDMETHODIMP OnKeyDown(ITfContext* ctx, WPARAM w, LPARAM flags, BOOL* eaten) override {
        return key_down_for_state(ctx, w, pressed(VK_SHIFT), pressed(VK_CONTROL), pressed(VK_MENU), eaten,
                                  (GetKeyState(VK_CAPITAL) & 1) != 0, flags);
    }
    STDMETHODIMP OnTestKeyUp(ITfContext* ctx, WPARAM w, LPARAM flags, BOOL* eaten) override {
        if (!eaten) return E_POINTER;
        const bool observed = is_shift(w) && key_up_available(ctx);
        const auto started = monotonic_nanoseconds();
        const auto operation = observed ? begin_operation(ctx) : 0;
        const HRESULT hr = test_key_up_for_state(ctx, w, flags, pressed(VK_CONTROL), pressed(VK_MENU), eaten);
        trace_key(Event::ShiftTestUp, ctx, operation, S_FALSE, started, *eaten);
        if (observed && *eaten) pending_release = {operation, ctx};
        return hr;
    }
    STDMETHODIMP OnKeyUp(ITfContext* ctx, WPARAM w, LPARAM flags, BOOL* eaten) override {
        if (!eaten) return E_POINTER;
        const bool observed = is_shift(w) && key_up_available(ctx);
        const auto started = monotonic_nanoseconds();
        const auto operation = observed ? continue_operation(ctx, pending_release) : 0;
        const HRESULT hr = key_up_for_state(ctx, w, flags, pressed(VK_CONTROL), pressed(VK_MENU), eaten, operation);
        trace_key(Event::ShiftUp, ctx, operation, FAILED(hr) ? hr : S_FALSE, started, *eaten);
        return hr;
    }
    STDMETHODIMP OnPreservedKey(ITfContext* context, REFGUID command, BOOL* eaten) override {
        if (!eaten) return E_POINTER;
        *eaten = FALSE;
        const bool language = IsEqualGUID(command, preserved_keys::kLanguageToggleCommand);
        if (!context || !has_focus || (!language && !IsEqualGUID(command, preserved_keys::kShapeToggleCommand)))
            return S_OK;
        return key_down_for_state(context, VK_SPACE, !language, language, false, eaten, false, 0, true);
    }
};

class Factory final : public ComObject<IClassFactory, IID_IClassFactory> {
    const ModuleObjectLifetime module_pin;

public:
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        try {
            const ComPtr<Service> service(new Service(launch_tool_process, settings_file_path()));
            return service->QueryInterface(id, out);
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock) {
            ++locks;
            return S_OK;
        }
        for (long held = locks; held > 0;)
            if (locks.compare_exchange_weak(held, held - 1)) return S_OK;
        return E_UNEXPECTED;
    }
};

} // namespace boshiamy::text_service

// 測試直接引入這個檔案，並以全域名稱使用下列項目。
using boshiamy::text_service::AnalysisServiceTestHooks;
using boshiamy::text_service::dll_directory;
using boshiamy::text_service::DoctorScopeReader;
using boshiamy::text_service::launch_tool_process;
using boshiamy::text_service::launch_tool_process_arguments;
using boshiamy::text_service::ModuleObjectLifetime;
using boshiamy::text_service::Service;
using boshiamy::text_service::settings_file_stamp;
using boshiamy::text_service::to_wide;

extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID id, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!IsEqualCLSID(id, CLSID_BoshiamyTsf)) return CLASS_E_CLASSNOTAVAILABLE;
    using namespace boshiamy::text_service;
    const ComPtr<Factory> factory(new (std::nothrow) Factory);
    return factory ? factory->QueryInterface(iid, out) : E_OUTOFMEMORY;
}
extern "C" __declspec(dllexport) HRESULT WINAPI DllCanUnloadNow() {
    return boshiamy::text_service::objects == 0 && boshiamy::text_service::locks == 0 ? S_OK : S_FALSE;
}
extern "C" __declspec(dllexport) const CLSID* WINAPI BoshiamyTsf_GetClsid() { return &CLSID_BoshiamyTsf; }
extern "C" __declspec(dllexport) const GUID* WINAPI BoshiamyTsf_GetProfileGuid() { return &GUID_BoshiamyProfile; }
