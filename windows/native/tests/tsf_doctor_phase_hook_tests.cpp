#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <msctf.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "../tsf/service.cpp"
#include "../doctor_runtime.hpp"
#include "tsf_test_manager.hpp"

namespace fs = std::filesystem;
using namespace boshiamy::doctor;

namespace {

class TestFailure final : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message)
        : std::runtime_error(message) {}
};

[[noreturn]] void fail_test(
    const char* expression, int line, const char* file) {
    throw TestFailure(
        std::string(expression) + " (at " + file + ":" +
        std::to_string(line) + ")");
}

std::string utf16_code_units(const std::wstring& text) {
    std::string result = "[";
    for (std::size_t index = 0;
         index < text.size(); ++index) {
        char unit[16]{};
        std::snprintf(
            unit, sizeof(unit), "0x%04X",
            static_cast<unsigned int>(
                static_cast<std::uint16_t>(
                    text[index])));
        if (index != 0) result += ",";
        result += unit;
    }
    return result + "]";
}

void require_exact_text(
    const std::wstring& actual,
    const std::wstring& expected,
    int line) {
    if (actual == expected) return;
    throw TestFailure(
        "exact TSF text mismatch at line " +
        std::to_string(line) +
        ": expected " + utf16_code_units(expected) +
        ", actual " + utf16_code_units(actual));
}

#define REQUIRE(value) \
    do { \
        if (!(value)) fail_test(#value, __LINE__, __FILE__); \
    } while (false)

static_assert(sizeof(EventRecord) == 64, "doctor transport ABI");

template<class Interface>
struct ComRelease {
    void operator()(Interface* value) const {
        if (value) value->Release();
    }
};

template<class Interface>
using ComPointer = std::unique_ptr<Interface, ComRelease<Interface>>;

class ScopedEnvironment final {
public:
    ScopedEnvironment(const wchar_t* name, const std::wstring& value)
        : name_(name) {
        DWORD needed = GetEnvironmentVariableW(
            name, nullptr, 0);
        if (needed != 0) {
            old_.resize(needed);
            DWORD copied = GetEnvironmentVariableW(
                name, old_.data(), needed);
            if (copied == 0 || copied >= needed)
                throw TestFailure("failed to save environment");
            old_.resize(copied);
            had_old_ = true;
        } else if (GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            throw TestFailure("failed to inspect environment");
        }
        if (!SetEnvironmentVariableW(name, value.c_str()))
            throw TestFailure("failed to set environment");
    }

    ScopedEnvironment(const ScopedEnvironment&) = delete;
    ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;

    ~ScopedEnvironment() {
        SetEnvironmentVariableW(
            name_.c_str(), had_old_ ? old_.c_str() : nullptr);
    }

private:
    std::wstring name_;
    std::wstring old_;
    bool had_old_ = false;
};

class ScopedCom final {
public:
    ScopedCom() {
        const HRESULT result = CoInitializeEx(
            nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(result))
            throw TestFailure("CoInitializeEx failed");
        initialized_ = true;
    }

    ScopedCom(const ScopedCom&) = delete;
    ScopedCom& operator=(const ScopedCom&) = delete;

    ~ScopedCom() {
        if (initialized_) CoUninitialize();
    }

private:
    bool initialized_ = false;
};

class FixtureClock final : public DoctorClock {
public:
    std::int64_t wall_utc_ms() const override {
        FILETIME file_time{};
        GetSystemTimeAsFileTime(&file_time);
        ULARGE_INTEGER value{};
        value.LowPart = file_time.dwLowDateTime;
        value.HighPart = file_time.dwHighDateTime;
        constexpr std::uint64_t kUnixEpochOffset = 11644473600000ULL;
        return static_cast<std::int64_t>(
            value.QuadPart / 10000ULL - kUnixEpochOffset);
    }

    std::int64_t monotonic_ns() const override {
        const auto value = monotonic_nanoseconds();
        constexpr auto maximum =
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max());
        return value > maximum
            ? std::numeric_limits<std::int64_t>::max()
            : static_cast<std::int64_t>(value);
    }
};

class ContextRead final : public ITfEditSession {
public:
    explicit ContextRead(ITfContext* context)
        : context_(context) {
        context_->AddRef();
    }

    ~ContextRead() {
        context_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) &&
            !IsEqualIID(iid, IID_ITfEditSession))
            return E_NOINTERFACE;
        *output = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining =
            refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (!remaining) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE DoEditSession(
        TfEditCookie cookie) override {
        ITfRange* start = nullptr;
        ITfRange* end = nullptr;
        HRESULT result = context_->GetStart(cookie, &start);
        if (SUCCEEDED(result))
            result = context_->GetEnd(cookie, &end);
        if (SUCCEEDED(result))
            result = start->ShiftEndToRange(
                cookie, end, TF_ANCHOR_END);
        if (SUCCEEDED(result)) {
            wchar_t buffer[1024]{};
            ULONG count = 0;
            result = start->GetText(
                cookie, 0, buffer,
                static_cast<ULONG>(std::size(buffer)), &count);
            if (SUCCEEDED(result))
                value.assign(buffer, count);
        }
        if (end) end->Release();
        if (start) start->Release();
        return result;
    }

    std::wstring value;

private:
    std::atomic<ULONG> refs_{1};
    ITfContext* context_ = nullptr;
};

class ContextClear final : public ITfEditSession {
public:
    explicit ContextClear(ITfContext* context)
        : context_(context) {
        context_->AddRef();
    }

    ~ContextClear() {
        context_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) &&
            !IsEqualIID(iid, IID_ITfEditSession))
            return E_NOINTERFACE;
        *output = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining =
            refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (!remaining) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE DoEditSession(
        TfEditCookie cookie) override {
        ITfRange* start = nullptr;
        ITfRange* end = nullptr;
        HRESULT result = context_->GetStart(cookie, &start);
        if (SUCCEEDED(result))
            result = context_->GetEnd(cookie, &end);
        if (SUCCEEDED(result))
            result = start->ShiftEndToRange(
                cookie, end, TF_ANCHOR_END);
        if (SUCCEEDED(result))
            result = start->SetText(cookie, 0, L"", 0);
        if (end) end->Release();
        if (start) start->Release();
        return result;
    }

private:
    std::atomic<ULONG> refs_{1};
    ITfContext* context_ = nullptr;
};

HRESULT read_context(
    ITfContext* context,
    TfClientId client,
    std::wstring* value) {
    auto* read = new ContextRead(context);
    HRESULT session = E_FAIL;
    const HRESULT outer = context->RequestEditSession(
        client, read, TF_ES_SYNC | TF_ES_READ, &session);
    if (SUCCEEDED(outer) && SUCCEEDED(session))
        *value = read->value;
    read->Release();
    return FAILED(outer) ? outer : session;
}

HRESULT clear_context(
    ITfContext* context, TfClientId client) {
    auto* edit = new ContextClear(context);
    HRESULT session = E_FAIL;
    const HRESULT outer = context->RequestEditSession(
        client, edit, TF_ES_SYNC | TF_ES_READWRITE, &session);
    edit->Release();
    return FAILED(outer) ? outer : session;
}

HRESULT set_context_compartment(
    ITfContext* context,
    TfClientId client,
    REFGUID id,
    LONG value) {
    ITfCompartmentMgr* manager = nullptr;
    HRESULT result = context->QueryInterface(
        IID_ITfCompartmentMgr,
        reinterpret_cast<void**>(&manager));
    if (FAILED(result)) return result;
    ITfCompartment* compartment = nullptr;
    result = manager->GetCompartment(id, &compartment);
    manager->Release();
    if (FAILED(result)) return result;
    VARIANT data{};
    VariantInit(&data);
    data.vt = VT_I4;
    data.lVal = value;
    result = compartment->SetValue(client, &data);
    VariantClear(&data);
    compartment->Release();
    return result;
}

struct QueueState {
    bool valid = false;
    bool enabled = false;
    std::uint64_t epoch = 0;
    std::uint64_t write_index = 0;
    std::uint64_t read_index = 0;
    std::uint64_t events_written = 0;
    std::uint64_t dropped = 0;
    std::uint64_t producer_id = 0;
    std::uint64_t operation_index = 0;
    ScopeClass scope = ScopeClass::Unknown;

    std::uint64_t queued() const {
        return write_index >= read_index
            ? write_index - read_index
            : 0;
    }
};

class QueueView final {
public:
    using Queue = SharedQueue<kQueueCapacity>;

    QueueView(DWORD process_id, std::uint64_t process_creation) {
        const auto name =
            detail::local_mapping_name(
                process_id, process_creation);
        REQUIRE(!name.empty());
        mapping_ = OpenFileMappingW(
            FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
        if (!mapping_)
            throw TestFailure("process producer mapping unavailable");
        view_ = MapViewOfFile(
            mapping_,
            FILE_MAP_READ | FILE_MAP_WRITE,
            0, 0,
            Queue::storage_bytes());
        if (!view_) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
            throw TestFailure("process producer mapping view failed");
        }
    }

    QueueView(const QueueView&) = delete;
    QueueView& operator=(const QueueView&) = delete;

    ~QueueView() {
        if (view_) UnmapViewOfFile(view_);
        if (mapping_) CloseHandle(mapping_);
    }

    QueueState state() const {
        const auto* storage =
            static_cast<const Queue::Storage*>(view_);
        MemoryBarrier();
        QueueState result;
        result.valid =
            static_cast<std::uint64_t>(
                storage->control.magic) ==
                static_cast<std::uint64_t>(
                    detail::kStorageReady) &&
            static_cast<std::uint32_t>(
                storage->control.protocol) ==
                kProtocolVersion &&
            static_cast<std::uint32_t>(
                storage->control.capacity) ==
                kQueueCapacity;
        result.enabled =
            static_cast<LONG>(storage->control.enabled) != 0;
        result.epoch = static_cast<std::uint64_t>(
            storage->control.epoch);
        result.write_index = static_cast<std::uint64_t>(
            storage->control.write_index);
        result.read_index = static_cast<std::uint64_t>(
            storage->control.read_index);
        result.events_written = static_cast<std::uint64_t>(
            storage->control.events_written);
        result.dropped = static_cast<std::uint64_t>(
            storage->control.dropped);
        result.producer_id = static_cast<std::uint64_t>(
            storage->control.producer_id);
        result.operation_index = static_cast<std::uint64_t>(
            storage->control.operation_index);
        result.scope = static_cast<ScopeClass>(
            static_cast<std::uint32_t>(
                storage->control.scope_class));
        MemoryBarrier();
        return result;
    }

    std::vector<EventRecord> records_between(
        const QueueState& before,
        const QueueState& after) const {
        REQUIRE(before.valid && after.valid);
        REQUIRE(before.read_index == after.read_index);
        REQUIRE(after.write_index >= before.write_index);
        const auto count =
            after.write_index - before.write_index;
        REQUIRE(count <= kQueueCapacity);
        std::vector<EventRecord> records;
        records.reserve(static_cast<std::size_t>(count));
        const auto* storage =
            static_cast<const Queue::Storage*>(view_);
        MemoryBarrier();
        for (std::uint64_t position = before.write_index;
             position < after.write_index;
             ++position) {
            const auto& slot = storage->slots[
                static_cast<std::size_t>(
                    position % kQueueCapacity)];
            if (static_cast<std::uint64_t>(slot.sequence) !=
                    position + 1 ||
                static_cast<LONG>(slot.accepted) == 0 ||
                static_cast<std::uint64_t>(slot.epoch) !=
                    after.epoch)
                continue;
            EventRecord record{};
            std::memcpy(
                &record, &slot.record, sizeof(record));
            records.push_back(record);
        }
        MemoryBarrier();
        return records;
    }

    WriteResult write(EventRecord record) {
        Queue queue(view_);
        return queue.try_write(record);
    }

    WriteResult write_fixture_focus() {
        const auto current = state();
        REQUIRE(current.valid);
        EventRecord record{};
        record.producer_id = current.producer_id;
        record.monotonic_ns =
            static_cast<std::uint64_t>(
                monotonic_nanoseconds());
        record.schema_version = kSchemaVersion;
        record.event_code =
            static_cast<std::uint32_t>(Event::Focus);
        record.callback_source = 0;
        record.scope =
            static_cast<std::uint32_t>(ScopeClass::Unknown);
        record.result_code =
            static_cast<std::int32_t>(S_OK);
        return write(record);
    }

private:
    HANDLE mapping_ = nullptr;
    void* view_ = nullptr;
};

struct PressObservation {
    WPARAM key = 0;
    HRESULT test_down = E_UNEXPECTED;
    BOOL test_eaten = FALSE;
    HRESULT key_down = E_UNEXPECTED;
    BOOL key_eaten = FALSE;
    HRESULT test_up = E_UNEXPECTED;
    BOOL test_up_eaten = FALSE;
    HRESULT key_up = E_UNEXPECTED;
    BOOL key_up_eaten = FALSE;
    std::wstring text;

    bool operator==(const PressObservation& other) const {
        return key == other.key &&
            test_down == other.test_down &&
            test_eaten == other.test_eaten &&
            key_down == other.key_down &&
            key_eaten == other.key_eaten &&
            test_up == other.test_up &&
            test_up_eaten == other.test_up_eaten &&
            key_up == other.key_up &&
            key_up_eaten == other.key_up_eaten &&
            text == other.text;
    }
};

struct RawPress {
    PressObservation observation;
    QueueState before;
    QueueState after;
    std::vector<EventRecord> records;
};

struct FlowObservation {
    std::vector<PressObservation> presses;
    std::wstring text;

    bool operator==(const FlowObservation& other) const {
        return presses == other.presses && text == other.text;
    }
};

struct NestedTestDownObservation {
    bool armed = false;
    bool called = false;
    WPARAM key = 0;
    HRESULT result = E_UNEXPECTED;
    BOOL eaten = TRUE;
};

enum class FixtureStartup {
    LegacyServiceBeforeConsent,
    ConsentBeforeService,
    OffBeforeService
};

class Fixture final {
public:
    explicit Fixture(const fs::path& directory)
        : directory_(directory.lexically_normal()),
          local_app_data_(
              directory_ / L"private-local-app-data"),
          store_root_(directory_ / L"doctor-store"),
          dictionary_path_(directory_ / L"dictionary.tsv"),
          readings_path_(directory_ / L"readings.tsv"),
          settings_path_(
              local_app_data_ / L"LiuKai" /
              L"settings.conf") {}

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    ~Fixture() {
        shutdown_unchecked();
    }

    void initialize(
        FixtureStartup startup =
            FixtureStartup::LegacyServiceBeforeConsent,
        bool activate = true) {
        wchar_t executable[32768]{};
        const DWORD length = GetModuleFileNameW(
            nullptr, executable,
            static_cast<DWORD>(std::size(executable)));
        REQUIRE(length > 0 &&
            length < static_cast<DWORD>(
                std::size(executable)));
        const auto executable_directory =
            fs::path(executable).parent_path()
                .lexically_normal();
        REQUIRE(_wcsicmp(
            executable_directory.c_str(),
            directory_.c_str()) == 0);
        REQUIRE(directory_.filename().wstring().rfind(
                    L"tsf-doctor-phase-fixture-", 0) == 0);

        std::error_code error;
        fs::create_directories(local_app_data_, error);
        REQUIRE(!error);
        write_dictionary_fixture();

        environment_ = std::make_unique<ScopedEnvironment>(
            L"LOCALAPPDATA", local_app_data_.wstring());
        boshiamy::Settings settings;
        settings.default_english = false;
        settings.default_language =
            boshiamy::Mode::Traditional;
        settings.inherit_system = false;
        settings.shift_toggle = false;
        settings.save(settings_path_);
        settings_ = settings;

        com_ = std::make_unique<ScopedCom>();
        ITfThreadMgr* raw_manager = nullptr;
        REQUIRE(CoCreateInstance(
            CLSID_TF_ThreadMgr,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_ITfThreadMgr,
            reinterpret_cast<void**>(&raw_manager)) == S_OK);
        manager_.reset(raw_manager);
        ITfThreadMgrEx* raw_extended = nullptr;
        REQUIRE(manager_->QueryInterface(
            IID_ITfThreadMgrEx,
            reinterpret_cast<void**>(&raw_extended)) == S_OK);
        ComPointer<ITfThreadMgrEx> extended(raw_extended);
        REQUIRE(extended->ActivateEx(
            &client_,
            TF_TMAE_NOACTIVATETIP |
                TF_TMAE_UIELEMENTENABLEDONLY) == S_OK);
        native_manager_active_ = true;

        ITfDocumentMgr* raw_document = nullptr;
        REQUIRE(manager_->CreateDocumentMgr(
            &raw_document) == S_OK);
        document_.reset(raw_document);
        ITfContext* raw_context = nullptr;
        REQUIRE(document_->CreateContext(
            client_, 0, nullptr, &raw_context,
            &edit_cookie_) == S_OK);
        context_.reset(raw_context);
        REQUIRE(document_->Push(context_.get()) == S_OK);
        context_pushed_ = true;
        REQUIRE(manager_->SetFocus(document_.get()) == S_OK);
        REQUIRE(set_context_compartment(
            context_.get(), client_,
            GUID_COMPARTMENT_KEYBOARD_DISABLED, 0) == S_OK);
        REQUIRE(set_context_compartment(
            context_.get(), client_,
            GUID_COMPARTMENT_EMPTYCONTEXT, 0) == S_OK);

        scope_state_ =
            std::make_shared<ScopeObservation>();
        *scope_state_ = ordinary_scope();
        if (startup ==
            FixtureStartup::LegacyServiceBeforeConsent) {
            construct_service();
        } else {
            producer_ = std::make_unique<ProcessProducer>();
            REQUIRE(producer_->ensure());
        }
        std::uint64_t creation = 0;
        if (producer_) {
            creation = producer_->process_creation();
        } else {
            REQUIRE(detail::process_creation_stamp(
                &creation));
        }
        REQUIRE(creation != 0);
        queue_ = std::make_unique<QueueView>(
            GetCurrentProcessId(), creation);
        REQUIRE(queue_->state().valid);

        const DoctorBuildMetadata build{
            boshiamy::build_info::product_version,
            boshiamy::build_info::source_commit};
        auto opened = DoctorRuntimeHolder::open(
            store_root_,
            build,
            clock_,
            DoctorStoreLimits::defaults(),
            nullptr,
            1);
        if (!opened.ok()) {
            throw TestFailure(
                "runtime-owner precondition failed " +
                std::to_string(
                    static_cast<int>(opened.failure)) +
                " HRESULT " +
                std::to_string(
                    opened.platform_result_code));
        }
        runtime_ = std::move(opened.holder);
        REQUIRE(runtime_->attach(
            GetCurrentProcessId(), creation).ok());
        REQUIRE(runtime_->attachment_count() == 1);
        if (startup != FixtureStartup::OffBeforeService)
            REQUIRE(runtime_->enable().ok());

        if (startup !=
            FixtureStartup::LegacyServiceBeforeConsent)
            construct_service();
        if (activate)
            activate_service();
    }

    Service* service() const {
        return service_.get();
    }

    TsfTestManager* test_manager() const {
        return test_manager_.get();
    }

    DoctorRuntimeHolder& runtime() const {
        return *runtime_;
    }

    void nest_test_down_on_next_edit(WPARAM key) {
        REQUIRE(!nested_test_down_on_edit_.armed);
        nested_test_down_on_edit_ = {};
        nested_test_down_on_edit_.armed = true;
        nested_test_down_on_edit_.key = key;
    }

    const NestedTestDownObservation&
    nested_test_down_on_edit() const {
        return nested_test_down_on_edit_;
    }

    QueueView& queue() const {
        return *queue_;
    }

    const QueueState& constructor_before() const {
        return constructor_before_;
    }

    const QueueState& constructor_after() const {
        return constructor_after_;
    }

    const std::vector<EventRecord>&
    constructor_records() const {
        return constructor_records_;
    }

    void deactivate_service() {
        REQUIRE(service_ && service_active_);
        REQUIRE(service_->Deactivate() == S_OK);
        service_active_ = false;
        REQUIRE(test_manager_);
        REQUIRE(test_manager_->unadvised_once());
        REQUIRE(test_manager_->preserved_key_count() == 0);
        REQUIRE(test_manager_->ref_count() == 1);
        test_manager_.reset();
    }

    void activate_service() {
        REQUIRE(service_ && !service_active_);
        REQUIRE(!test_manager_);
        test_manager_ = std::make_unique<TsfTestManager>(
            manager_.get(), client_);
        REQUIRE(service_->ActivateEx(
            test_manager_->get(),
            client_,
            TF_TMAE_UIELEMENTENABLEDONLY) == S_OK);
        service_active_ = true;
        REQUIRE(test_manager_->advised_once_to(
            client_, static_cast<ITfKeyEventSink*>(
                service_.get())));
        REQUIRE(test_manager_->preserved_key_count() == 2);
        REQUIRE(service_->settings_load_error().empty());
        REQUIRE(boshiamy::Settings::load(
            settings_path_) == settings_);
        const auto current = queue_->state();
        REQUIRE(current.valid);
        REQUIRE(current.enabled ==
            runtime_->status().enabled);
        REQUIRE(current.scope == ScopeClass::Ordinary);
    }

    void replace_service() {
        REQUIRE(service_ && !service_active_);
        REQUIRE(!test_manager_);
        service_.reset();
        construct_service();
    }

    void remove_dictionary() {
        std::error_code error;
        REQUIRE(fs::remove(dictionary_path_, error));
        REQUIRE(!error);
    }

    void restore_dictionary() {
        write_dictionary_fixture();
    }

    void corrupt_optional_readings() {
        std::ofstream readings(
            readings_path_,
            std::ios::binary | std::ios::trunc);
        REQUIRE(readings.good());
        readings.put(static_cast<char>(0xff));
        readings.write("\tbroken\n", 8);
        REQUIRE(readings.good());
    }

    ITfContext* context() const {
        return context_.get();
    }

    ComPointer<ITfContext> push_secondary_context() const {
        ITfContext* raw_context = nullptr;
        TfEditCookie cookie = 0;
        REQUIRE(document_->CreateContext(
            client_, 0, nullptr, &raw_context,
            &cookie) == S_OK);
        ComPointer<ITfContext> context(raw_context);
        REQUIRE(document_->Push(context.get()) == S_OK);
        return context;
    }

    void pop_secondary_context() const {
        REQUIRE(document_->Pop(0) == S_OK);
    }

    const fs::path& store_root() const {
        return store_root_;
    }

    const fs::path& settings_path() const {
        return settings_path_;
    }

    ScopeObservation ordinary_scope() const {
        ScopeObservation scope{};
        scope.context_available = true;
        scope.query_result =
            static_cast<std::int32_t>(S_OK);
        scope.token_count = 1;
        scope.tokens[0] = ScopeToken::Default;
        return scope;
    }

    ScopeObservation unknown_scope() const {
        ScopeObservation scope{};
        scope.context_available = true;
        scope.query_result =
            static_cast<std::int32_t>(E_UNEXPECTED);
        return scope;
    }

    ScopeObservation password_scope() const {
        ScopeObservation scope{};
        scope.context_available = true;
        scope.query_result =
            static_cast<std::int32_t>(S_OK);
        scope.token_count = 1;
        scope.tokens[0] = ScopeToken::Password;
        return scope;
    }

    void set_scope(const ScopeObservation& scope) {
        *scope_state_ = scope;
        REQUIRE(service_->OnSetFocus(TRUE) == S_OK);
    }

    PressObservation press(WPARAM key) {
        PressObservation observation;
        observation.key = key;
        observation.test_down = service_->OnTestKeyDown(
            context_.get(), key, 0,
            &observation.test_eaten);
        observation.key_down = service_->OnKeyDown(
            context_.get(), key, 0,
            &observation.key_eaten);
        observation.test_up = service_->OnTestKeyUp(
            context_.get(), key, 0,
            &observation.test_up_eaten);
        observation.key_up = service_->OnKeyUp(
            context_.get(), key, 0,
            &observation.key_up_eaten);
        REQUIRE(read_context(
            context_.get(), client_,
            &observation.text) == S_OK);
        return observation;
    }

    RawPress press_raw(WPARAM key) {
        RawPress capture;
        capture.before = queue_->state();
        capture.observation = press(key);
        capture.after = queue_->state();
        REQUIRE(capture.after.valid);
        REQUIRE(capture.after.read_index ==
            capture.before.read_index);
        REQUIRE(capture.after.events_written >=
            capture.before.events_written);
        capture.records = queue_->records_between(
            capture.before, capture.after);
        return capture;
    }

    FlowObservation run_flow() {
        constexpr WPARAM keys[] = {
            'A', VK_SPACE, 'O', 'E', 'K', VK_SPACE
        };
        FlowObservation result;
        for (const auto key : keys)
            result.presses.push_back(press(key));
        result.text = result.presses.empty()
            ? std::wstring{}
            : result.presses.back().text;
        return result;
    }

    std::wstring text() const {
        std::wstring result;
        REQUIRE(read_context(
            context_.get(), client_, &result) == S_OK);
        return result;
    }

    void clear_text() {
        REQUIRE(clear_context(
            context_.get(), client_) == S_OK);
        REQUIRE(text().empty());
    }

    void verify_shutdown() {
        shutdown_result_ = S_OK;
        if (service_active_) {
            shutdown_result_ = service_->Deactivate();
            service_active_ = false;
        }
        service_.reset();
        REQUIRE(shutdown_result_ == S_OK);
        REQUIRE(!service_);
        REQUIRE(test_manager_);
        REQUIRE(test_manager_->unadvised_once());
        REQUIRE(test_manager_->preserved_key_count() == 0);
        REQUIRE(test_manager_->ref_count() == 1);
        REQUIRE(DllCanUnloadNow() == S_OK);
    }

private:
    void write_dictionary_fixture() {
        std::ofstream dictionary(
            dictionary_path_,
            std::ios::binary | std::ios::trunc);
        REQUIRE(dictionary.good());
        dictionary <<
            "section\tcode\ttext\tfreq\torder\n"
            "TRADITIONAL\ta\t" << std::string(
                u8"\u5c0d") <<
            "\t100\t0\n"
            "TRADITIONAL\toek\t" << std::string(
                u8"\u5638") <<
            "\t100\t1\n";
        REQUIRE(dictionary.good());
        dictionary.close();
        REQUIRE(!dictionary.fail());
    }

    void construct_service() {
        REQUIRE(!service_);
        constructor_records_.clear();
        constructor_before_ = {};
        constructor_after_ = {};
        if (queue_)
            constructor_before_ = queue_->state();
        const auto captured_context = context_.get();
        const auto captured_scope = scope_state_;
        DoctorScopeReader scope_reader =
            [captured_context, captured_scope](
                ITfThreadMgr*,
                TfClientId,
                ITfContext** output) {
                if (output) {
                    *output = captured_context;
                    captured_context->AddRef();
                }
                return *captured_scope;
            };
        AnalysisServiceTestHooks test_hooks;
        test_hooks.request_edit =
            [this](
                ITfContext* context,
                TfClientId callback_client,
                ITfEditSession* edit,
                DWORD flags,
                HRESULT* session) {
                const HRESULT request =
                    context->RequestEditSession(
                        callback_client, edit, flags,
                        session);
                auto& observation =
                    nested_test_down_on_edit_;
                if (observation.armed) {
                    observation.armed = false;
                    observation.called = true;
                    observation.result =
                        service_->OnTestKeyDown(
                            context, observation.key, 0,
                            &observation.eaten);
                }
                return request;
            };
        service_.reset(new Service(
            [](const fs::path&) { return S_OK; },
            settings_path_,
            boshiamy::AssociatedPhrases{},
            std::move(scope_reader),
            [](const fs::path&, const std::wstring&) {
                return S_OK;
            },
            std::move(test_hooks)));
        if (queue_) {
            constructor_after_ = queue_->state();
            REQUIRE(constructor_before_.valid);
            REQUIRE(constructor_after_.valid);
            constructor_records_ =
                queue_->records_between(
                    constructor_before_,
                    constructor_after_);
        }
    }

    void shutdown_unchecked() {
        if (shutdown_started_) return;
        shutdown_started_ = true;
        shutdown_result_ = S_OK;
        if (service_) {
            if (service_active_) {
                shutdown_result_ = service_->Deactivate();
                service_active_ = false;
            }
            service_.reset();
        }
        runtime_.reset();
        queue_.reset();
        producer_.reset();
        if (test_manager_)
            test_manager_.reset();
        if (document_ && context_pushed_) {
            document_->Pop(TF_POPF_ALL);
            context_pushed_ = false;
        }
        context_.reset();
        document_.reset();
        if (manager_) {
            if (native_manager_active_)
                manager_->Deactivate();
            native_manager_active_ = false;
            manager_.reset();
        }
        com_.reset();
        environment_.reset();
    }

    fs::path directory_;
    fs::path local_app_data_;
    fs::path store_root_;
    fs::path dictionary_path_;
    fs::path readings_path_;
    fs::path settings_path_;
    std::unique_ptr<ScopedEnvironment> environment_;
    std::unique_ptr<ScopedCom> com_;
    ComPointer<ITfThreadMgr> manager_;
    ComPointer<ITfDocumentMgr> document_;
    ComPointer<ITfContext> context_;
    ComPointer<Service> service_;
    std::unique_ptr<TsfTestManager> test_manager_;
    std::unique_ptr<DoctorRuntimeHolder> runtime_;
    std::unique_ptr<QueueView> queue_;
    std::unique_ptr<ProcessProducer> producer_;
    std::shared_ptr<ScopeObservation> scope_state_;
    NestedTestDownObservation nested_test_down_on_edit_;
    QueueState constructor_before_{};
    QueueState constructor_after_{};
    std::vector<EventRecord> constructor_records_;
    FixtureClock clock_;
    boshiamy::Settings settings_;
    TfClientId client_ = 0;
    TfEditCookie edit_cookie_ = 0;
    bool native_manager_active_ = false;
    bool context_pushed_ = false;
    bool service_active_ = false;
    bool shutdown_started_ = false;
    HRESULT shutdown_result_ = S_OK;
};

std::string read_bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw TestFailure("failed to read store file");
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

std::vector<DoctorEventEnvelope> decode_store_files(
    const fs::path& root) {
    std::vector<fs::path> files;
    std::error_code error;
    const auto records = root / "records";
    const bool records_exist = fs::exists(records, error);
    REQUIRE(!error);
    if (!records_exist) return {};
    const bool records_are_directory =
        fs::is_directory(records, error);
    REQUIRE(!error);
    if (!records_are_directory) return {};
    fs::directory_iterator current(records, error);
    const fs::directory_iterator end;
    while (!error && current != end) {
        const auto name =
            current->path().filename().string();
        if (current->is_regular_file(error) &&
            !error &&
            name.rfind("doctor-record-", 0) == 0 &&
            name.size() >= 6 &&
            name.substr(name.size() - 6) == ".jsonl") {
            files.push_back(current->path());
        }
        current.increment(error);
    }
    REQUIRE(!error);
    std::sort(files.begin(), files.end());
    std::vector<DoctorEventEnvelope> events;
    for (const auto& path : files) {
        const auto decoded =
            DoctorEventCodec::decode_jsonl(
                read_bytes(path));
        REQUIRE(decoded.failure ==
            DoctorEventFailure::None);
        events.insert(
            events.end(),
            decoded.events.begin(),
            decoded.events.end());
    }
    return events;
}

std::vector<const EventRecord*>
raw_dictionary_load_records(
    const std::vector<EventRecord>& records) {
    std::vector<const EventRecord*> result;
    for (const auto& record : records) {
        if (record.event_code ==
            static_cast<std::uint32_t>(
                Event::DictionaryLoad))
            result.push_back(&record);
    }
    return result;
}

const EventRecord& require_single_raw_dictionary_load(
    const std::vector<EventRecord>& records,
    std::int32_t result) {
    const auto matches =
        raw_dictionary_load_records(records);
    REQUIRE(matches.size() == 1);
    const auto& record = *matches.front();
    REQUIRE(record.schema_version == kSchemaVersion);
    REQUIRE(record.event_code ==
        static_cast<std::uint32_t>(
            Event::DictionaryLoad));
    REQUIRE(record.scope ==
        static_cast<std::uint32_t>(ScopeClass::Unknown));
    REQUIRE(record.operation_id == 0);
    REQUIRE(record.callback_source == 0);
    REQUIRE(record.result_code == result);
    REQUIRE(record.monotonic_ns != 0);
    REQUIRE(record.flags == 0);
    REQUIRE(record.reserved == 0);
    return record;
}

std::vector<const DoctorEventRecord*>
persisted_dictionary_loads(
    const std::vector<DoctorEventEnvelope>& events) {
    std::vector<const DoctorEventRecord*> result;
    for (const auto& envelope : events) {
        if (envelope.event.event_code ==
            DoctorEventCode::DictionaryLoad)
            result.push_back(&envelope.event);
    }
    return result;
}

void verify_persisted_dictionary_load(
    const DoctorEventRecord& event,
    std::int32_t platform_result) {
    REQUIRE(event.event_code ==
        DoctorEventCode::DictionaryLoad);
    REQUIRE(event.scope == DoctorInputScope::Unknown);
    REQUIRE(event.phase == DoctorEventPhase::Health);
    REQUIRE(event.operation_id == 0);
    REQUIRE(event.callback_source ==
        DoctorCallbackSource::None);
    REQUIRE(event.mode == DoctorEventMode::None);
    REQUIRE(!event.focus);
    REQUIRE(!event.handled);
    REQUIRE(event.monotonic_ns > 0);
    REQUIRE(event.duration_us >= 0);
    if (platform_result ==
        static_cast<std::int32_t>(S_OK)) {
        REQUIRE(event.result_code ==
            DoctorResultCode::Ok);
        REQUIRE(!event.platform_result_code);
    } else {
        REQUIRE(platform_result ==
            static_cast<std::int32_t>(E_FAIL));
        REQUIRE(event.result_code ==
            DoctorResultCode::Failed);
        REQUIRE(event.platform_result_code);
        REQUIRE(*event.platform_result_code ==
            static_cast<std::int32_t>(E_FAIL));
    }
}

bool is_phase_event(DoctorEventCode event) {
    return event == DoctorEventCode::EngineAction ||
        event == DoctorEventCode::CandidateUpdate ||
        event == DoctorEventCode::CandidatePublish ||
        event == DoctorEventCode::SettingsReload;
}

bool is_phase_event(Event event) {
    return event == Event::EngineAction ||
        event == Event::CandidateUpdate ||
        event == Event::CandidatePublish ||
        event == Event::SettingsReload;
}

DoctorEventPhase expected_phase(Event event) {
    switch (event) {
    case Event::EngineAction:
        return DoctorEventPhase::Composition;
    case Event::CandidateUpdate:
    case Event::CandidatePublish:
        return DoctorEventPhase::Candidate;
    case Event::SettingsReload:
        return DoctorEventPhase::Lifecycle;
    default:
        throw TestFailure("invalid expected phase");
    }
}

DoctorCallbackSource expected_callback(Event event) {
    switch (event) {
    case Event::EngineAction:
        return DoctorCallbackSource::KeyAction;
    case Event::CandidateUpdate:
        return DoctorCallbackSource::SlotForward;
    case Event::CandidatePublish:
        return DoctorCallbackSource::Dispatch;
    case Event::SettingsReload:
        return DoctorCallbackSource::None;
    default:
        throw TestFailure("invalid expected callback");
    }
}

DoctorResultCode expected_result(std::int32_t platform_result) {
    const HRESULT result =
        static_cast<HRESULT>(platform_result);
    if (SUCCEEDED(result))
        return DoctorResultCode::Ok;
    if (result == E_ABORT ||
        result == E_ACCESSDENIED ||
        result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return DoctorResultCode::Rejected;
    if (result == E_PENDING ||
        result == E_NOTIMPL ||
        result ==
            HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED))
        return DoctorResultCode::Unavailable;
    return DoctorResultCode::Failed;
}

std::vector<const EventRecord*> raw_phase_records(
    const std::vector<EventRecord>& records,
    Event event,
    std::uint64_t operation) {
    std::vector<const EventRecord*> result;
    for (const auto& record : records) {
        if (record.event_code ==
            static_cast<std::uint32_t>(event)) {
            REQUIRE(record.operation_id == operation);
            REQUIRE(record.schema_version == kSchemaVersion);
            REQUIRE(record.reserved == 0);
            result.push_back(&record);
        }
    }
    REQUIRE(!result.empty());
    return result;
}

std::vector<const EventRecord*> raw_entry_records(
    const std::vector<EventRecord>& records,
    Event event,
    std::uint64_t operation) {
    REQUIRE(event == Event::KeyDown ||
        event == Event::EditRequest ||
        event == Event::EditApplied);
    std::vector<const EventRecord*> result;
    for (const auto& record : records) {
        if (record.event_code !=
                static_cast<std::uint32_t>(event))
            continue;
        REQUIRE(record.operation_id == operation);
        REQUIRE(record.schema_version == kSchemaVersion);
        REQUIRE(record.reserved == 0);
        result.push_back(&record);
    }
    REQUIRE(!result.empty());
    return result;
}

std::vector<const EventRecord*> raw_event_records(
    const std::vector<EventRecord>& records,
    Event event) {
    std::vector<const EventRecord*> result;
    for (const auto& record : records) {
        if (record.event_code ==
            static_cast<std::uint32_t>(event))
            result.push_back(&record);
    }
    return result;
}

const EventRecord& require_single_raw_event(
    const std::vector<EventRecord>& records,
    Event event) {
    const auto matches =
        raw_event_records(records, event);
    REQUIRE(matches.size() == 1);
    REQUIRE(matches.front()->schema_version ==
        kSchemaVersion);
    REQUIRE(matches.front()->reserved == 0);
    REQUIRE(matches.front()->operation_id != 0);
    REQUIRE(matches.front()->operation_id <=
        static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max()));
    return *matches.front();
}

std::uint64_t operation_from_test_down(
    const std::vector<EventRecord>& records) {
    std::uint64_t operation = 0;
    std::size_t count = 0;
    for (const auto& record : records) {
        if (record.event_code ==
            static_cast<std::uint32_t>(Event::TestDown)) {
            ++count;
            operation = record.operation_id;
        }
    }
    REQUIRE(count == 1);
    REQUIRE(operation != 0);
    REQUIRE(operation <=
        static_cast<std::uint64_t>(
            std::numeric_limits<std::int64_t>::max()));
    return operation;
}

const DoctorEventRecord& persisted_for_raw(
    const std::vector<DoctorEventEnvelope>& events,
    const EventRecord& raw) {
    const auto event_code =
        static_cast<DoctorEventCode>(raw.event_code);
    const auto sequence = static_cast<std::int64_t>(
        raw.sequence);
    const auto* result = static_cast<
        const DoctorEventRecord*>(nullptr);
    for (const auto& envelope : events) {
        if (envelope.event.sequence == sequence &&
            envelope.event.event_code == event_code) {
            REQUIRE(!result);
            result = &envelope.event;
        }
    }
    REQUIRE(result);
    return *result;
}

void verify_persisted_phase(
    const std::vector<DoctorEventEnvelope>& events,
    const EventRecord& raw,
    Event expected) {
    const auto& persisted =
        persisted_for_raw(events, raw);
    REQUIRE(persisted.event_code ==
        static_cast<DoctorEventCode>(expected));
    REQUIRE(persisted.operation_id ==
        static_cast<std::int64_t>(raw.operation_id));
    REQUIRE(persisted.scope ==
        static_cast<DoctorInputScope>(raw.scope));
    REQUIRE(persisted.phase == expected_phase(expected));
    REQUIRE(persisted.callback_source ==
        expected_callback(expected));
    REQUIRE(persisted.result_code ==
        expected_result(raw.result_code));
    REQUIRE(persisted.duration_us ==
        static_cast<std::int64_t>(raw.duration_us));
    if (raw.result_code ==
        static_cast<std::int32_t>(S_OK)) {
        REQUIRE(!persisted.platform_result_code);
    } else {
        REQUIRE(persisted.platform_result_code);
        REQUIRE(*persisted.platform_result_code ==
            raw.result_code);
    }
}

void verify_persisted_entry(
    const std::vector<DoctorEventEnvelope>& events,
    const EventRecord& raw,
    Event expected) {
    REQUIRE(expected == Event::KeyDown ||
        expected == Event::EditRequest ||
        expected == Event::EditApplied);
    const auto& persisted =
        persisted_for_raw(events, raw);
    REQUIRE(persisted.event_code ==
        static_cast<DoctorEventCode>(expected));
    REQUIRE(persisted.operation_id ==
        static_cast<std::int64_t>(raw.operation_id));
    REQUIRE(persisted.scope ==
        static_cast<DoctorInputScope>(raw.scope));
    REQUIRE(persisted.result_code ==
        expected_result(raw.result_code));
    REQUIRE(persisted.duration_us ==
        static_cast<std::int64_t>(raw.duration_us));
    if (raw.result_code ==
        static_cast<std::int32_t>(S_OK)) {
        REQUIRE(!persisted.platform_result_code);
    } else {
        REQUIRE(persisted.platform_result_code);
        REQUIRE(*persisted.platform_result_code ==
            raw.result_code);
    }
}

void verify_persisted_raw_attribution(
    const std::vector<DoctorEventEnvelope>& events,
    const EventRecord& raw,
    Event expected) {
    const auto& persisted =
        persisted_for_raw(events, raw);
    REQUIRE(persisted.event_code ==
        static_cast<DoctorEventCode>(expected));
    REQUIRE(persisted.operation_id ==
        static_cast<std::int64_t>(raw.operation_id));
    REQUIRE(persisted.scope ==
        static_cast<DoctorInputScope>(raw.scope));
    REQUIRE(persisted.handled ==
        ((raw.flags &
            doctor_runtime_detail::kHandledFlag) != 0));
    REQUIRE(persisted.mode ==
        ((raw.flags &
            doctor_runtime_detail::kEnglishFlag) != 0
            ? DoctorEventMode::English
            : DoctorEventMode::Liu));
    REQUIRE(persisted.result_code ==
        expected_result(raw.result_code));
    REQUIRE(persisted.duration_us ==
        static_cast<std::int64_t>(raw.duration_us));
    if (raw.result_code ==
        static_cast<std::int32_t>(S_OK)) {
        REQUIRE(!persisted.platform_result_code);
    } else {
        REQUIRE(persisted.platform_result_code);
        REQUIRE(*persisted.platform_result_code ==
            raw.result_code);
    }
}

void verify_phase_set(
    const std::vector<DoctorEventEnvelope>& events,
    const std::vector<EventRecord>& raw,
    std::uint64_t operation) {
    const Event expected[] = {
        Event::EngineAction,
        Event::CandidateUpdate,
        Event::CandidatePublish,
        Event::SettingsReload
    };
    for (const auto event : expected) {
        const auto records =
            raw_phase_records(raw, event, operation);
        for (const auto* record : records)
            verify_persisted_phase(
                events, *record, event);
    }
}

void require_accepted(const PressObservation& press) {
    REQUIRE(press.test_down == S_OK);
    REQUIRE(press.test_eaten);
    REQUIRE(press.key_down == S_OK);
    REQUIRE(press.key_eaten);
    REQUIRE(press.test_up == S_OK);
    REQUIRE(press.key_up == S_OK);
}

void require_canonical_flow(const FlowObservation& flow) {
    REQUIRE(flow.presses.size() == 6);
    const std::wstring expected_texts[] = {
        L"A",
        L"\u5c0d",
        L"\u5c0dO",
        L"\u5c0dOE",
        L"\u5c0dOEK",
        L"\u5c0d\u5638"
    };
    for (std::size_t index = 0;
         index < flow.presses.size(); ++index) {
        require_accepted(flow.presses[index]);
        require_exact_text(
            flow.presses[index].text,
            expected_texts[index],
            __LINE__);
    }
    REQUIRE(flow.text == L"\u5c0d\u5638");
}

std::size_t persisted_phase_count(
    const std::vector<DoctorEventEnvelope>& events) {
    return static_cast<std::size_t>(
        std::count_if(
            events.begin(),
            events.end(),
            [](const DoctorEventEnvelope& envelope) {
                return is_phase_event(
                    envelope.event.event_code);
            }));
}

void require_no_raw_phase_events(
    const std::vector<EventRecord>& records) {
    for (const auto& record : records) {
        const auto event = static_cast<Event>(
            record.event_code);
        REQUIRE(!is_phase_event(event));
    }
}

constexpr LPARAM kPendingShiftDownLParam =
    0x002a0001;
constexpr LPARAM kPendingShiftUpLParam =
    static_cast<LPARAM>(0xc02a0001);

EventRecord claim_shift_release(Fixture& fixture) {
    BOOL down_eaten = TRUE;
    REQUIRE(fixture.service()->OnTestKeyDown(
        fixture.context(), VK_SHIFT,
        kPendingShiftDownLParam, &down_eaten) == S_OK);
    REQUIRE(!down_eaten);

    const auto before = fixture.queue().state();
    BOOL test_up_eaten = FALSE;
    REQUIRE(fixture.service()->OnTestKeyUp(
        fixture.context(), VK_SHIFT,
        kPendingShiftUpLParam, &test_up_eaten) == S_OK);
    REQUIRE(test_up_eaten);
    const auto after = fixture.queue().state();
    const auto records =
        fixture.queue().records_between(before, after);
    const auto result = require_single_raw_event(
        records, Event::ShiftTestUp);
    REQUIRE((result.flags &
        doctor_runtime_detail::kHandledFlag) != 0);
    return result;
}

void case_ordinary_true_flow(Fixture& fixture) {
    const PressObservation shift =
        fixture.press(VK_SHIFT);
    REQUIRE(shift.test_down == S_OK);
    REQUIRE(!shift.test_eaten);
    REQUIRE(shift.key_down == S_OK);
    REQUIRE(!shift.key_eaten);
    REQUIRE(shift.test_up == S_OK);
    REQUIRE(!shift.test_up_eaten);
    REQUIRE(shift.key_up == S_OK);
    REQUIRE(!shift.key_up_eaten);
    REQUIRE(shift.text.empty());
    const auto ordinary_before = fixture.queue().state();
    RawPress a = fixture.press_raw('A');
    REQUIRE(a.after.events_written >
        ordinary_before.events_written);
    REQUIRE(a.after.queued() >
        ordinary_before.queued());
    const auto operation = operation_from_test_down(
        a.records);
    REQUIRE(!a.records.empty());
    require_accepted(a.observation);

    FlowObservation rest;
    constexpr WPARAM keys[] = {
        VK_SPACE, 'O', 'E', 'K', VK_SPACE
    };
    for (const auto key : keys)
        rest.presses.push_back(fixture.press(key));
    REQUIRE(rest.presses.back().text ==
        L"\u5c0d\u5638");
    FlowObservation full;
    full.presses.push_back(a.observation);
    full.presses.insert(
        full.presses.end(),
        rest.presses.begin(),
        rest.presses.end());
    full.text = full.presses.back().text;
    require_canonical_flow(full);

    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_phase_set(events, a.records, operation);
    for (const auto* raw : raw_phase_records(
             a.records,
             Event::SettingsReload,
             operation)) {
        REQUIRE(raw->result_code ==
            static_cast<std::int32_t>(S_OK));
    }
    REQUIRE(fixture.service()
        ->settings_load_error().empty());
    REQUIRE(boshiamy::Settings::load(
        fixture.settings_path()).default_english ==
            false);
    REQUIRE(boshiamy::Settings::load(
        fixture.settings_path()).inherit_system ==
            false);
    REQUIRE(boshiamy::Settings::load(
        fixture.settings_path()).default_language ==
            boshiamy::Mode::Traditional);
    REQUIRE(boshiamy::Settings::load(
        fixture.settings_path()).shift_toggle ==
            false);
}

struct ErrorInjectionObservation {
    RawPress begin_failure;
    std::size_t begin_observer_calls = 0;
};

ErrorInjectionObservation inject_candidate_errors(
    Fixture& fixture) {
    PressObservation baseline_a =
        fixture.press('A');
    require_exact_text(
        fixture.text(), L"A", __LINE__);
    PressObservation baseline_space =
        fixture.press(VK_SPACE);
    REQUIRE(fixture.text() == L"\u5c0d");
    require_accepted(baseline_a);
    require_accepted(baseline_space);
    fixture.clear_text();
    REQUIRE(fixture.text().empty());

    ErrorInjectionObservation result;
    fixture.test_manager()->observe_next_ui_publication(
        TsfTestManager::UiPublication::Begin,
        [&](TsfTestManager::UiPublication call) {
            REQUIRE(call ==
                TsfTestManager::UiPublication::Begin);
            ++result.begin_observer_calls;
        });
    fixture.test_manager()->override_next_ui_publication(
        TsfTestManager::UiPublication::Begin,
        E_ACCESSDENIED);
    result.begin_failure = fixture.press_raw('A');
    REQUIRE(!fixture.test_manager()
        ->ui_test_controls_pending());
    REQUIRE(result.begin_observer_calls == 1);
    REQUIRE(result.begin_failure.observation ==
        baseline_a);
    require_exact_text(
        fixture.text(), L"A", __LINE__);
    const PressObservation failure_space =
        fixture.press(VK_SPACE);
    REQUIRE(failure_space == baseline_space);
    REQUIRE(fixture.text() == L"\u5c0d");
    return result;
}

void verify_error_publication(
    const std::vector<DoctorEventEnvelope>& events,
    const RawPress& press) {
    const auto operation = operation_from_test_down(
        press.records);
    const auto records = raw_phase_records(
        press.records,
        Event::CandidatePublish,
        operation);
    bool saw_rejection = false;
    for (const auto* raw : records) {
        if (raw->result_code ==
            static_cast<std::int32_t>(E_ACCESSDENIED)) {
            saw_rejection = true;
            verify_persisted_phase(
                events,
                *raw,
                Event::CandidatePublish);
            const auto& persisted =
                persisted_for_raw(events, *raw);
            REQUIRE(persisted.result_code ==
                DoctorResultCode::Rejected);
            REQUIRE(persisted.platform_result_code);
            REQUIRE(*persisted.platform_result_code ==
                static_cast<std::int32_t>(
                    E_ACCESSDENIED));
        }
    }
    REQUIRE(saw_rejection);
}

void case_com_error_hresult(Fixture& fixture) {
    const auto failures =
        inject_candidate_errors(fixture);
    REQUIRE(failures.begin_failure.after.events_written >
        failures.begin_failure.before.events_written);
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_error_publication(
        events, failures.begin_failure);
}

void case_reentrant_entry_operation(Fixture& fixture) {
    bool observer_called = false;
    HRESULT nested_result = E_UNEXPECTED;
    BOOL nested_eaten = TRUE;
    fixture.test_manager()->observe_next_ui_publication(
        TsfTestManager::UiPublication::Begin,
        [&](TsfTestManager::UiPublication call) {
            REQUIRE(call ==
                TsfTestManager::UiPublication::Begin);
            observer_called = true;
            nested_result =
                fixture.service()->OnTestKeyDown(
                    fixture.context(), 'O', 0,
                    &nested_eaten);
        });
    RawPress a = fixture.press_raw('A');
    REQUIRE(observer_called);
    REQUIRE(!fixture.test_manager()
        ->ui_test_controls_pending());
    REQUIRE(nested_result == S_OK);
    REQUIRE(!nested_eaten);
    require_exact_text(
        a.observation.text, L"A", __LINE__);
    const auto operation = operation_from_test_down(
        a.records);
    const Event entry_events[] = {
        Event::KeyDown,
        Event::EditRequest,
        Event::EditApplied
    };
    for (const auto event : entry_events) {
        REQUIRE(raw_entry_records(
            a.records,
            event,
            operation).size() == 1);
    }
    raw_phase_records(
        a.records,
        Event::EngineAction,
        operation);
    raw_phase_records(
        a.records,
        Event::CandidatePublish,
        operation);
    PressObservation space = fixture.press(VK_SPACE);
    require_accepted(space);
    REQUIRE(space.text == L"\u5c0d");
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    for (const auto event : entry_events) {
        for (const auto* raw : raw_entry_records(
                 a.records, event, operation)) {
            verify_persisted_entry(
                events, *raw, event);
        }
    }
    for (const auto* raw : raw_phase_records(
             a.records,
             Event::EngineAction,
             operation)) {
        verify_persisted_phase(
            events, *raw, Event::EngineAction);
    }
    for (const auto* raw : raw_phase_records(
             a.records,
             Event::CandidatePublish,
             operation)) {
        verify_persisted_phase(
            events, *raw, Event::CandidatePublish);
    }
}

void case_declined_test_preserved_fresh_operation(
    Fixture& fixture) {
    fixture.clear_text();
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto same_display =
        [](const boshiamy::LanguageBarDisplay& left,
           const boshiamy::LanguageBarDisplay& right) {
            return left.mode == right.mode &&
                left.english == right.english &&
                left.fullwidth == right.fullwidth;
        };
    const auto initial_display =
        language_bar->display_state();

    const auto control_before =
        fixture.queue().state();
    BOOL control_eaten = FALSE;
    const HRESULT control_result =
        fixture.service()->OnPreservedKey(
            fixture.context(),
            boshiamy::preserved_keys::
                kLanguageToggleCommand,
            &control_eaten);
    const auto control_text = fixture.text();
    const auto control_display =
        language_bar->display_state();
    const auto control_after =
        fixture.queue().state();
    const auto control_records =
        fixture.queue().records_between(
            control_before, control_after);
    const auto& control_key =
        require_single_raw_event(
            control_records, Event::KeyDown);
    REQUIRE(control_result == S_OK);
    REQUIRE(control_eaten);
    REQUIRE(control_text.empty());
    REQUIRE(control_display.english !=
        initial_display.english);
    REQUIRE(control_display.mode ==
        initial_display.mode);
    REQUIRE(control_display.fullwidth ==
        initial_display.fullwidth);

    BOOL reset_eaten = FALSE;
    REQUIRE(fixture.service()->OnPreservedKey(
        fixture.context(),
        boshiamy::preserved_keys::
            kLanguageToggleCommand,
        &reset_eaten) == S_OK);
    REQUIRE(reset_eaten);
    REQUIRE(same_display(
        language_bar->display_state(),
        initial_display));
    REQUIRE(fixture.text().empty());

    const auto declined_before =
        fixture.queue().state();
    BOOL declined_eaten = TRUE;
    const HRESULT declined_result =
        fixture.service()->OnTestKeyDown(
            fixture.context(), VK_F1, 0,
            &declined_eaten);
    const auto declined_after =
        fixture.queue().state();
    const auto declined_records =
        fixture.queue().records_between(
            declined_before, declined_after);
    REQUIRE(declined_result == S_OK);
    REQUIRE(!declined_eaten);
    REQUIRE(fixture.text().empty());
    REQUIRE(same_display(
        language_bar->display_state(),
        initial_display));
    const auto& declined_test =
        require_single_raw_event(
            declined_records, Event::TestDown);
    REQUIRE(declined_test.result_code ==
        static_cast<std::int32_t>(S_FALSE));
    REQUIRE((declined_test.flags &
        doctor_runtime_detail::kHandledFlag) == 0);

    const auto preserved_before =
        fixture.queue().state();
    BOOL preserved_eaten = FALSE;
    const HRESULT preserved_result =
        fixture.service()->OnPreservedKey(
            fixture.context(),
            boshiamy::preserved_keys::
                kLanguageToggleCommand,
            &preserved_eaten);
    const auto preserved_text = fixture.text();
    const auto preserved_display =
        language_bar->display_state();
    const auto preserved_after =
        fixture.queue().state();
    const auto preserved_records =
        fixture.queue().records_between(
            preserved_before, preserved_after);
    const auto& preserved_key =
        require_single_raw_event(
            preserved_records, Event::KeyDown);
    REQUIRE(preserved_result == control_result);
    REQUIRE(preserved_eaten == control_eaten);
    REQUIRE(preserved_text == control_text);
    REQUIRE(same_display(
        preserved_display, control_display));
    REQUIRE(preserved_key.operation_id !=
        declined_test.operation_id);

    BOOL cleanup_eaten = FALSE;
    REQUIRE(fixture.service()->OnPreservedKey(
        fixture.context(),
        boshiamy::preserved_keys::
            kLanguageToggleCommand,
        &cleanup_eaten) == S_OK);
    REQUIRE(cleanup_eaten);
    REQUIRE(same_display(
        language_bar->display_state(),
        initial_display));
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events, control_key, Event::KeyDown);
    verify_persisted_raw_attribution(
        events, declined_test, Event::TestDown);
    verify_persisted_raw_attribution(
        events, preserved_key, Event::KeyDown);
    const auto& persisted_declined =
        persisted_for_raw(events, declined_test);
    const auto& persisted_preserved =
        persisted_for_raw(events, preserved_key);
    REQUIRE(persisted_declined.operation_id !=
        persisted_preserved.operation_id);
}

void case_preserved_shape_keeps_pending_test(Fixture& fixture) {
    REQUIRE(fixture.text().empty());
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto initial_display =
        language_bar->display_state();

    const auto sequence_before =
        fixture.queue().state();
    BOOL accepted_eaten = FALSE;
    const HRESULT accepted_result =
        fixture.service()->OnTestKeyDown(
            fixture.context(), 'A', 0,
            &accepted_eaten);
    REQUIRE(accepted_result == S_OK);
    REQUIRE(accepted_eaten);

    BOOL preserved_eaten = FALSE;
    const HRESULT preserved_result =
        fixture.service()->OnPreservedKey(
            fixture.context(),
            boshiamy::preserved_keys::
                kShapeToggleCommand,
            &preserved_eaten);
    REQUIRE(preserved_result == S_OK);
    REQUIRE(preserved_eaten);
    REQUIRE(fixture.text().empty());
    const auto toggled_display =
        language_bar->display_state();
    REQUIRE(toggled_display.mode ==
        initial_display.mode);
    REQUIRE(toggled_display.english ==
        initial_display.english);
    REQUIRE(toggled_display.fullwidth !=
        initial_display.fullwidth);

    BOOL matching_eaten = FALSE;
    const HRESULT matching_result =
        fixture.service()->OnKeyDown(
            fixture.context(), 'A', 0,
            &matching_eaten);
    REQUIRE(matching_result == S_OK);
    REQUIRE(matching_eaten);
    require_exact_text(
        fixture.text(), L"A", __LINE__);
    const auto composed_display =
        language_bar->display_state();
    REQUIRE(composed_display.mode ==
        initial_display.mode);
    REQUIRE(composed_display.english ==
        initial_display.english);
    REQUIRE(composed_display.fullwidth !=
        initial_display.fullwidth);

    const auto sequence_after =
        fixture.queue().state();
    const auto records =
        fixture.queue().records_between(
            sequence_before, sequence_after);
    const auto& accepted_test =
        require_single_raw_event(
            records, Event::TestDown);
    const auto key_downs =
        raw_event_records(records, Event::KeyDown);
    REQUIRE(key_downs.size() == 2);
    const auto& preserved_key = *key_downs.front();
    const auto& matching_key = *key_downs.back();
    REQUIRE((accepted_test.flags &
        doctor_runtime_detail::kHandledFlag) != 0);
    REQUIRE((preserved_key.flags &
        doctor_runtime_detail::kHandledFlag) != 0);
    REQUIRE(preserved_key.operation_id != 0);
    REQUIRE(preserved_key.operation_id !=
        accepted_test.operation_id);
    REQUIRE((matching_key.flags &
        doctor_runtime_detail::kHandledFlag) != 0);
    REQUIRE(matching_key.operation_id ==
        accepted_test.operation_id);
    REQUIRE(matching_key.operation_id !=
        preserved_key.operation_id);

    const PressObservation escape =
        fixture.press(VK_ESCAPE);
    require_accepted(escape);
    REQUIRE(escape.text.empty());
    BOOL restored_eaten = FALSE;
    REQUIRE(fixture.service()->OnPreservedKey(
        fixture.context(),
        boshiamy::preserved_keys::
            kShapeToggleCommand,
        &restored_eaten) == S_OK);
    REQUIRE(restored_eaten);
    const auto restored_display =
        language_bar->display_state();
    REQUIRE(restored_display.mode ==
        initial_display.mode);
    REQUIRE(restored_display.english ==
        initial_display.english);
    REQUIRE(restored_display.fullwidth ==
        initial_display.fullwidth);
    REQUIRE(fixture.text().empty());

    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events, accepted_test, Event::TestDown);
    verify_persisted_raw_attribution(
        events, preserved_key, Event::KeyDown);
    verify_persisted_raw_attribution(
        events, matching_key, Event::KeyDown);
    const auto& persisted_test =
        persisted_for_raw(events, accepted_test);
    const auto& persisted_preserved =
        persisted_for_raw(events, preserved_key);
    const auto& persisted_matching =
        persisted_for_raw(events, matching_key);
    REQUIRE(persisted_matching.operation_id ==
        persisted_test.operation_id);
    REQUIRE(persisted_preserved.operation_id !=
        persisted_test.operation_id);
}

void case_shift_reentry_retires_unavailable_release(
    Fixture& fixture) {
    fixture.clear_text();
    fixture.service()->set_shift_toggle_enabled(true);
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto initial_display =
        language_bar->display_state();
    constexpr LPARAM kShiftDownFlags =
        0x002a0001;
    constexpr LPARAM kShiftReleaseFlags =
        static_cast<LPARAM>(0xc02a0001);

    BOOL shift_down_eaten = TRUE;
    REQUIRE(fixture.service()->OnTestKeyDown(
        fixture.context(), VK_SHIFT,
        kShiftDownFlags, &shift_down_eaten) ==
            S_OK);
    REQUIRE(!shift_down_eaten);
    const auto tested_release_before =
        fixture.queue().state();
    BOOL shift_test_up_eaten = FALSE;
    const HRESULT shift_test_up_result =
        fixture.service()->OnTestKeyUp(
            fixture.context(), VK_SHIFT,
            kShiftReleaseFlags,
            &shift_test_up_eaten);
    const auto tested_release_after =
        fixture.queue().state();
    const auto tested_release_records =
        fixture.queue().records_between(
            tested_release_before,
            tested_release_after);
    REQUIRE(shift_test_up_result == S_OK);
    REQUIRE(shift_test_up_eaten);
    const auto& tested_release =
        require_single_raw_event(
            tested_release_records,
            Event::ShiftTestUp);

    struct ReentryObservation {
        bool called = false;
        QueueState before;
        QueueState after_null_key_up;
        QueueState after_null_test_up;
        QueueState after_key_up;
        HRESULT null_key_up = E_UNEXPECTED;
        HRESULT null_test_up = E_UNEXPECTED;
        HRESULT test_up = E_UNEXPECTED;
        HRESULT key_up = E_UNEXPECTED;
        BOOL test_up_eaten = TRUE;
        BOOL key_up_eaten = TRUE;
    } reentry;
    fixture.test_manager()->observe_next_ui_publication(
        TsfTestManager::UiPublication::Begin,
        [&](TsfTestManager::UiPublication call) {
            if (call !=
                TsfTestManager::UiPublication::Begin)
                return;
            reentry.called = true;
            reentry.before =
                fixture.queue().state();
            reentry.null_key_up =
                fixture.service()->OnKeyUp(
                    fixture.context(), VK_SHIFT,
                    kShiftReleaseFlags, nullptr);
            reentry.after_null_key_up =
                fixture.queue().state();
            reentry.null_test_up =
                fixture.service()->OnTestKeyUp(
                    fixture.context(), VK_SHIFT,
                    kShiftReleaseFlags, nullptr);
            reentry.after_null_test_up =
                fixture.queue().state();
            reentry.test_up =
                fixture.service()->OnTestKeyUp(
                    fixture.context(), VK_SHIFT,
                    kShiftReleaseFlags,
                    &reentry.test_up_eaten);
            reentry.key_up =
                fixture.service()->OnKeyUp(
                    fixture.context(), VK_SHIFT,
                    kShiftReleaseFlags,
                    &reentry.key_up_eaten);
            reentry.after_key_up =
                fixture.queue().state();
        });

    RawPress a = fixture.press_raw('A');
    REQUIRE(reentry.called);
    REQUIRE(!fixture.test_manager()
        ->ui_test_controls_pending());
    REQUIRE(reentry.null_key_up == E_POINTER);
    REQUIRE(reentry.null_test_up == E_POINTER);
    REQUIRE(reentry.test_up == S_OK);
    REQUIRE(!reentry.test_up_eaten);
    REQUIRE(reentry.key_up == S_OK);
    REQUIRE(!reentry.key_up_eaten);
    REQUIRE(reentry.before.operation_index ==
        reentry.after_null_key_up.operation_index);
    REQUIRE(reentry.before.events_written ==
        reentry.after_null_key_up.events_written);
    REQUIRE(reentry.before.operation_index ==
        reentry.after_null_test_up.operation_index);
    REQUIRE(reentry.before.events_written ==
        reentry.after_null_test_up.events_written);
    REQUIRE(reentry.before.operation_index ==
        reentry.after_key_up.operation_index);
    REQUIRE(reentry.before.events_written ==
        reentry.after_key_up.events_written);
    REQUIRE(raw_event_records(
        a.records, Event::ShiftTestUp).empty());
    REQUIRE(raw_event_records(
        a.records, Event::ShiftUp).empty());
    require_accepted(a.observation);
    require_exact_text(
        a.observation.text, L"A", __LINE__);

    const auto released_before =
        fixture.queue().state();
    BOOL shift_up_eaten = FALSE;
    const HRESULT shift_up_result =
        fixture.service()->OnKeyUp(
            fixture.context(), VK_SHIFT,
            kShiftReleaseFlags, &shift_up_eaten);
    const auto released_after =
        fixture.queue().state();
    const auto released_records =
        fixture.queue().records_between(
            released_before, released_after);
    REQUIRE(shift_up_result == S_OK);
    REQUIRE(!shift_up_eaten);
    const auto& shifted_up =
        require_single_raw_event(
            released_records, Event::ShiftUp);
    REQUIRE(shifted_up.operation_id !=
        tested_release.operation_id);
    const auto unchanged_display =
        language_bar->display_state();
    REQUIRE(unchanged_display.english ==
        initial_display.english);
    REQUIRE(unchanged_display.mode ==
        initial_display.mode);
    REQUIRE(unchanged_display.fullwidth ==
        initial_display.fullwidth);

    const auto standalone_before =
        fixture.queue().state();
    BOOL standalone_down_eaten = TRUE;
    const HRESULT standalone_down_result =
        fixture.service()->OnTestKeyDown(
            fixture.context(), VK_SHIFT,
            kShiftDownFlags,
            &standalone_down_eaten);
    BOOL standalone_test_up_eaten = FALSE;
    const HRESULT standalone_test_up_result =
        fixture.service()->OnTestKeyUp(
            fixture.context(), VK_SHIFT,
            kShiftReleaseFlags,
            &standalone_test_up_eaten);
    BOOL standalone_up_eaten = FALSE;
    const HRESULT standalone_up_result =
        fixture.service()->OnKeyUp(
            fixture.context(), VK_SHIFT,
            kShiftReleaseFlags,
            &standalone_up_eaten);
    const auto standalone_after =
        fixture.queue().state();
    const auto standalone_records =
        fixture.queue().records_between(
            standalone_before, standalone_after);
    REQUIRE(standalone_down_result == S_OK);
    REQUIRE(!standalone_down_eaten);
    REQUIRE(standalone_test_up_result == S_OK);
    REQUIRE(standalone_test_up_eaten);
    REQUIRE(standalone_up_result == S_OK);
    REQUIRE(standalone_up_eaten);
    const auto& standalone_down =
        require_single_raw_event(
            standalone_records, Event::TestDown);
    const auto& standalone_test_up =
        require_single_raw_event(
            standalone_records, Event::ShiftTestUp);
    const auto& standalone_up =
        require_single_raw_event(
            standalone_records, Event::ShiftUp);
    REQUIRE(standalone_down.operation_id != 0);
    REQUIRE(standalone_up.operation_id ==
        standalone_test_up.operation_id);
    const auto toggled_display =
        language_bar->display_state();
    REQUIRE(toggled_display.english !=
        initial_display.english);
    REQUIRE(toggled_display.mode ==
        initial_display.mode);
    REQUIRE(toggled_display.fullwidth ==
        initial_display.fullwidth);
    require_exact_text(fixture.text(), L"a", __LINE__);
    fixture.clear_text();

    fixture.service()->set_shift_toggle_enabled(false);
    BOOL reset_eaten = FALSE;
    REQUIRE(fixture.service()->OnPreservedKey(
        fixture.context(),
        boshiamy::preserved_keys::
            kLanguageToggleCommand,
        &reset_eaten) == S_OK);
    REQUIRE(reset_eaten);
    const auto restored_display =
        language_bar->display_state();
    REQUIRE(restored_display.mode ==
        initial_display.mode);
    REQUIRE(restored_display.english ==
        initial_display.english);
    REQUIRE(restored_display.fullwidth ==
        initial_display.fullwidth);
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events, tested_release, Event::ShiftTestUp);
    verify_persisted_raw_attribution(
        events, shifted_up, Event::ShiftUp);
    verify_persisted_raw_attribution(
        events, standalone_down, Event::TestDown);
    verify_persisted_raw_attribution(
        events, standalone_test_up,
        Event::ShiftTestUp);
    verify_persisted_raw_attribution(
        events, standalone_up, Event::ShiftUp);
}

void case_unclaimed_shift_test_up_keeps_pending(
    Fixture& fixture) {
    fixture.service()->set_shift_toggle_enabled(true);
    REQUIRE(fixture.text().empty());
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto initial_display =
        language_bar->display_state();
    constexpr LPARAM kShiftDownFlags =
        0x002a0001;
    constexpr LPARAM kShiftReleaseFlags =
        static_cast<LPARAM>(0xc02a0001);

    BOOL shift_down_eaten = TRUE;
    REQUIRE(fixture.service()->OnTestKeyDown(
        fixture.context(), VK_SHIFT,
        kShiftDownFlags, &shift_down_eaten) ==
            S_OK);
    REQUIRE(!shift_down_eaten);

    const auto sequence_before =
        fixture.queue().state();
    BOOL claimed_eaten = FALSE;
    REQUIRE(fixture.service()->OnTestKeyUp(
        fixture.context(), VK_SHIFT,
        kShiftReleaseFlags, &claimed_eaten) ==
            S_OK);
    REQUIRE(claimed_eaten);

    const RawPress a = fixture.press_raw('A');
    require_accepted(a.observation);
    require_exact_text(
        a.observation.text, L"A", __LINE__);
    REQUIRE(raw_event_records(
        a.records, Event::ShiftTestUp).empty());

    BOOL declined_eaten = TRUE;
    REQUIRE(fixture.service()->OnTestKeyUp(
        fixture.context(), VK_SHIFT,
        kShiftReleaseFlags, &declined_eaten) ==
            S_OK);
    REQUIRE(!declined_eaten);

    BOOL released_eaten = TRUE;
    REQUIRE(fixture.service()->OnKeyUp(
        fixture.context(), VK_SHIFT,
        kShiftReleaseFlags, &released_eaten) ==
            S_OK);
    REQUIRE(!released_eaten);
    const auto sequence_after =
        fixture.queue().state();
    const auto records =
        fixture.queue().records_between(
            sequence_before, sequence_after);
    const auto test_ups =
        raw_event_records(
            records, Event::ShiftTestUp);
    REQUIRE(test_ups.size() == 2);
    const auto& claimed_release = *test_ups.front();
    const auto& declined_release = *test_ups.back();
    const auto& released_shift =
        require_single_raw_event(
            records, Event::ShiftUp);
    REQUIRE(claimed_release.operation_id != 0);
    REQUIRE((claimed_release.flags &
        doctor_runtime_detail::kHandledFlag) != 0);
    REQUIRE(declined_release.operation_id != 0);
    REQUIRE(declined_release.result_code ==
        static_cast<std::int32_t>(S_FALSE));
    REQUIRE((declined_release.flags &
        doctor_runtime_detail::kHandledFlag) == 0);
    REQUIRE(declined_release.operation_id !=
        claimed_release.operation_id);
    REQUIRE((released_shift.flags &
        doctor_runtime_detail::kHandledFlag) == 0);
    REQUIRE(released_shift.operation_id ==
        claimed_release.operation_id);
    REQUIRE(released_shift.operation_id !=
        declined_release.operation_id);
    const auto released_display =
        language_bar->display_state();
    REQUIRE(released_display.mode ==
        initial_display.mode);
    REQUIRE(released_display.english ==
        initial_display.english);
    REQUIRE(released_display.fullwidth ==
        initial_display.fullwidth);

    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events, claimed_release, Event::ShiftTestUp);
    verify_persisted_raw_attribution(
        events, declined_release, Event::ShiftTestUp);
    verify_persisted_raw_attribution(
        events, released_shift, Event::ShiftUp);
    const auto& persisted_claimed =
        persisted_for_raw(events, claimed_release);
    const auto& persisted_declined =
        persisted_for_raw(events, declined_release);
    const auto& persisted_released =
        persisted_for_raw(events, released_shift);
    REQUIRE(persisted_released.operation_id ==
        persisted_claimed.operation_id);
    REQUIRE(persisted_released.operation_id !=
        persisted_declined.operation_id);

    const PressObservation escape =
        fixture.press(VK_ESCAPE);
    require_accepted(escape);
    REQUIRE(escape.text.empty());
    fixture.service()->set_shift_toggle_enabled(false);
    REQUIRE(fixture.text().empty());
    REQUIRE(fixture.runtime().drain().ok());
}

void case_scope_change_retires_pending_release(
    Fixture& fixture) {
    fixture.clear_text();
    fixture.service()->set_shift_toggle_enabled(true);
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto initial_display =
        language_bar->display_state();

    const EventRecord restricted_pending =
        claim_shift_release(fixture);
    REQUIRE(fixture.runtime().drain().ok());
    const auto before_restricted =
        decode_store_files(fixture.store_root());
    const auto shift_up_count =
        [](const std::vector<DoctorEventEnvelope>&
               events) {
            return std::count_if(
                events.begin(),
                events.end(),
                [](const DoctorEventEnvelope& envelope) {
                    return envelope.event.event_code ==
                        DoctorEventCode::ShiftUp;
                });
        };
    const auto restricted_shift_up_baseline =
        shift_up_count(before_restricted);
    const auto restricted_phase_baseline =
        persisted_phase_count(before_restricted);

    fixture.set_scope(fixture.password_scope());
    REQUIRE(fixture.queue().state().scope ==
        ScopeClass::Sensitive);
    const auto restricted_before =
        fixture.queue().state();
    BOOL restricted_eaten = FALSE;
    REQUIRE(fixture.service()->OnKeyUp(
        fixture.context(), VK_SHIFT,
        kPendingShiftUpLParam,
        &restricted_eaten) == S_OK);
    const auto restricted_after =
        fixture.queue().state();
    const auto restricted_records =
        fixture.queue().records_between(
            restricted_before, restricted_after);
    REQUIRE(restricted_eaten);
    REQUIRE(restricted_records.empty());
    REQUIRE(fixture.text().empty());
    const auto restricted_display =
        language_bar->display_state();
    REQUIRE(restricted_display.mode ==
        initial_display.mode);
    REQUIRE(restricted_display.english !=
        initial_display.english);
    REQUIRE(restricted_display.fullwidth ==
        initial_display.fullwidth);

    REQUIRE(fixture.runtime().drain().ok());
    const auto after_restricted =
        decode_store_files(fixture.store_root());
    REQUIRE(shift_up_count(after_restricted) ==
        restricted_shift_up_baseline);
    REQUIRE(persisted_phase_count(after_restricted) ==
        restricted_phase_baseline);
    verify_persisted_raw_attribution(
        after_restricted,
        restricted_pending,
        Event::ShiftTestUp);

    fixture.set_scope(fixture.ordinary_scope());
    REQUIRE(fixture.queue().state().scope ==
        ScopeClass::Ordinary);
    const auto unrelated_before =
        fixture.queue().state();
    BOOL unrelated_eaten = TRUE;
    REQUIRE(fixture.service()->OnKeyUp(
        fixture.context(), VK_SHIFT,
        kPendingShiftUpLParam,
        &unrelated_eaten) == S_OK);
    const auto unrelated_after =
        fixture.queue().state();
    const auto unrelated_records =
        fixture.queue().records_between(
            unrelated_before, unrelated_after);
    REQUIRE(!unrelated_eaten);
    const auto& unrelated_release =
        require_single_raw_event(
            unrelated_records, Event::ShiftUp);
    REQUIRE(unrelated_release.operation_id !=
        restricted_pending.operation_id);
    REQUIRE(fixture.text().empty());
    const auto unrelated_display =
        language_bar->display_state();
    REQUIRE(unrelated_display.mode ==
        restricted_display.mode);
    REQUIRE(unrelated_display.english ==
        restricted_display.english);
    REQUIRE(unrelated_display.fullwidth ==
        restricted_display.fullwidth);

    BOOL restore_eaten = FALSE;
    REQUIRE(fixture.service()->OnPreservedKey(
        fixture.context(),
        boshiamy::preserved_keys::
            kLanguageToggleCommand,
        &restore_eaten) == S_OK);
    REQUIRE(restore_eaten);
    const auto restored_display =
        language_bar->display_state();
    REQUIRE(restored_display.mode ==
        initial_display.mode);
    REQUIRE(restored_display.english ==
        initial_display.english);
    REQUIRE(restored_display.fullwidth ==
        initial_display.fullwidth);

    const EventRecord replaced_pending =
        claim_shift_release(fixture);
    auto secondary =
        fixture.push_secondary_context();
    REQUIRE(secondary.get() != fixture.context());
    REQUIRE(fixture.queue().state().scope ==
        ScopeClass::Ordinary);
    const auto different_before =
        fixture.queue().state();
    BOOL different_eaten = TRUE;
    REQUIRE(fixture.service()->OnKeyUp(
        secondary.get(), VK_SHIFT,
        kPendingShiftUpLParam,
        &different_eaten) == S_OK);
    const auto different_after =
        fixture.queue().state();
    const auto different_records =
        fixture.queue().records_between(
            different_before, different_after);
    REQUIRE(!different_eaten);
    REQUIRE(raw_event_records(
        different_records, Event::ShiftUp).size() == 1);
    const auto& different_release =
        require_single_raw_event(
            different_records, Event::ShiftUp);
    REQUIRE(different_release.operation_id !=
        replaced_pending.operation_id);

    fixture.pop_secondary_context();
    fixture.set_scope(fixture.ordinary_scope());
    REQUIRE(fixture.queue().state().scope ==
        ScopeClass::Ordinary);
    const auto detached_before =
        fixture.queue().state();
    BOOL detached_eaten = TRUE;
    REQUIRE(fixture.service()->OnKeyUp(
        fixture.context(), VK_SHIFT,
        kPendingShiftUpLParam,
        &detached_eaten) == S_OK);
    const auto detached_after =
        fixture.queue().state();
    const auto detached_records =
        fixture.queue().records_between(
            detached_before, detached_after);
    REQUIRE(!detached_eaten);
    REQUIRE(raw_event_records(
        detached_records, Event::ShiftUp).size() == 1);
    const auto& detached_release =
        require_single_raw_event(
            detached_records, Event::ShiftUp);
    REQUIRE(detached_release.operation_id !=
        replaced_pending.operation_id);
    REQUIRE(fixture.text().empty());
    REQUIRE(language_bar->display_state().mode ==
        initial_display.mode);
    REQUIRE(language_bar->display_state().english ==
        initial_display.english);
    REQUIRE(language_bar->display_state().fullwidth ==
        initial_display.fullwidth);

    fixture.service()->set_shift_toggle_enabled(false);
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events,
        restricted_pending,
        Event::ShiftTestUp);
    verify_persisted_raw_attribution(
        events,
        unrelated_release,
        Event::ShiftUp);
    verify_persisted_raw_attribution(
        events,
        replaced_pending,
        Event::ShiftTestUp);
    verify_persisted_raw_attribution(
        events,
        different_release,
        Event::ShiftUp);
    verify_persisted_raw_attribution(
        events,
        detached_release,
        Event::ShiftUp);
    const auto& persisted_unrelated =
        persisted_for_raw(events, unrelated_release);
    const auto& persisted_restricted =
        persisted_for_raw(events, restricted_pending);
    REQUIRE(persisted_unrelated.operation_id !=
        persisted_restricted.operation_id);
    const auto& persisted_replaced =
        persisted_for_raw(events, replaced_pending);
    REQUIRE(persisted_for_raw(
        events, different_release).operation_id !=
            persisted_replaced.operation_id);
    REQUIRE(persisted_for_raw(
        events, detached_release).operation_id !=
            persisted_replaced.operation_id);
}

void case_unavailable_key_up_retires_pending_release(
    Fixture& fixture) {
    fixture.clear_text();
    fixture.service()->set_shift_toggle_enabled(true);
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto initial_display =
        language_bar->display_state();
    const EventRecord pending =
        claim_shift_release(fixture);

    struct UnavailableObservation {
        bool called = false;
        QueueState before;
        QueueState after;
        HRESULT result = E_UNEXPECTED;
        BOOL eaten = TRUE;
    } unavailable;
    fixture.test_manager()->observe_next_ui_publication(
        TsfTestManager::UiPublication::Begin,
        [&](TsfTestManager::UiPublication call) {
            REQUIRE(call ==
                TsfTestManager::UiPublication::Begin);
            unavailable.called = true;
            unavailable.before =
                fixture.queue().state();
            unavailable.result =
                fixture.service()->OnKeyUp(
                    fixture.context(), VK_SHIFT,
                    kPendingShiftUpLParam,
                    &unavailable.eaten);
            unavailable.after =
                fixture.queue().state();
        });

    RawPress a = fixture.press_raw('A');
    REQUIRE(unavailable.called);
    REQUIRE(!fixture.test_manager()
        ->ui_test_controls_pending());
    REQUIRE(unavailable.result == S_OK);
    REQUIRE(!unavailable.eaten);
    const auto unavailable_records =
        fixture.queue().records_between(
            unavailable.before, unavailable.after);
    REQUIRE(unavailable_records.empty());
    require_accepted(a.observation);
    require_exact_text(
        a.observation.text, L"A", __LINE__);
    REQUIRE(fixture.text() == L"A");
    REQUIRE(language_bar->display_state().mode ==
        initial_display.mode);
    REQUIRE(language_bar->display_state().english ==
        initial_display.english);
    REQUIRE(language_bar->display_state().fullwidth ==
        initial_display.fullwidth);

    const auto unrelated_before =
        fixture.queue().state();
    BOOL unrelated_eaten = TRUE;
    REQUIRE(fixture.service()->OnKeyUp(
        fixture.context(), VK_SHIFT,
        kPendingShiftUpLParam,
        &unrelated_eaten) == S_OK);
    const auto unrelated_after =
        fixture.queue().state();
    const auto unrelated_records =
        fixture.queue().records_between(
            unrelated_before, unrelated_after);
    REQUIRE(!unrelated_eaten);
    const auto& unrelated_release =
        require_single_raw_event(
            unrelated_records, Event::ShiftUp);
    REQUIRE(unrelated_release.operation_id !=
        pending.operation_id);
    REQUIRE(fixture.text() == L"A");
    REQUIRE(language_bar->display_state().mode ==
        initial_display.mode);
    REQUIRE(language_bar->display_state().english ==
        initial_display.english);
    REQUIRE(language_bar->display_state().fullwidth ==
        initial_display.fullwidth);

    const PressObservation escape =
        fixture.press(VK_ESCAPE);
    require_accepted(escape);
    require_exact_text(
        escape.text, L"", __LINE__);
    fixture.service()->set_shift_toggle_enabled(false);
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events, pending, Event::ShiftTestUp);
    verify_persisted_raw_attribution(
        events,
        unrelated_release,
        Event::ShiftUp);
    const auto& persisted_pending =
        persisted_for_raw(events, pending);
    const auto& persisted_unrelated =
        persisted_for_raw(events, unrelated_release);
    REQUIRE(persisted_unrelated.operation_id !=
        persisted_pending.operation_id);
    REQUIRE(fixture.text().empty());
}

void case_unavailable_test_key_up_retires_pending_release(
    Fixture& fixture) {
    fixture.clear_text();
    fixture.service()->set_shift_toggle_enabled(true);
    const EventRecord pending =
        claim_shift_release(fixture);
    bool unavailable_called = false;
    fixture.test_manager()->observe_next_ui_publication(
        TsfTestManager::UiPublication::Begin,
        [&](TsfTestManager::UiPublication call) {
            REQUIRE(call ==
                TsfTestManager::UiPublication::Begin);
            unavailable_called = true;
            BOOL eaten = TRUE;
            REQUIRE(fixture.service()->OnTestKeyUp(
                fixture.context(), VK_SHIFT,
                kPendingShiftUpLParam,
                &eaten) == S_OK);
            REQUIRE(!eaten);
        });
    const RawPress a = fixture.press_raw('A');
    REQUIRE(unavailable_called);
    require_accepted(a.observation);

    const auto before = fixture.queue().state();
    BOOL eaten = TRUE;
    REQUIRE(fixture.service()->OnKeyUp(
        fixture.context(), VK_SHIFT,
        kPendingShiftUpLParam,
        &eaten) == S_OK);
    const auto records = fixture.queue().records_between(
        before, fixture.queue().state());
    const auto& unrelated = require_single_raw_event(
        records, Event::ShiftUp);
    REQUIRE(unrelated.operation_id != pending.operation_id);
    fixture.service()->set_shift_toggle_enabled(false);
    REQUIRE(fixture.runtime().drain().ok());
    const auto events = decode_store_files(
        fixture.store_root());
    REQUIRE(persisted_for_raw(
        events, unrelated).operation_id !=
        persisted_for_raw(events, pending).operation_id);
    const PressObservation escape =
        fixture.press(VK_ESCAPE);
    require_accepted(escape);
    REQUIRE(fixture.text().empty());
}

void case_nested_test_survives_outer_edit(
    Fixture& fixture) {
    fixture.clear_text();
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto initial_display =
        language_bar->display_state();

    fixture.nest_test_down_on_next_edit('O');
    RawPress outer = fixture.press_raw('A');
    const auto& nested =
        fixture.nested_test_down_on_edit();
    REQUIRE(nested.called);
    REQUIRE(!nested.armed);
    REQUIRE(nested.result == S_OK);
    REQUIRE(nested.eaten);
    require_accepted(outer.observation);
    require_exact_text(
        outer.observation.text, L"A", __LINE__);
    const auto test_downs =
        raw_event_records(
            outer.records, Event::TestDown);
    REQUIRE(test_downs.size() == 2);
    const auto* outer_test =
        test_downs.front();
    const auto* nested_test =
        test_downs.back();
    REQUIRE(outer_test->operation_id != 0);
    REQUIRE(nested_test->operation_id != 0);
    REQUIRE(outer_test->operation_id !=
        nested_test->operation_id);
    const auto outer_operation =
        outer_test->operation_id;
    const auto nested_operation =
        nested_test->operation_id;
    const Event entry_events[] = {
        Event::KeyDown,
        Event::EditRequest,
        Event::EditApplied
    };
    for (const auto event : entry_events) {
        REQUIRE(raw_entry_records(
            outer.records, event,
            outer_operation).size() == 1);
    }

    const auto matching_before =
        fixture.queue().state();
    BOOL matching_eaten = FALSE;
    const HRESULT matching_result =
        fixture.service()->OnKeyDown(
            fixture.context(), 'O', 0,
            &matching_eaten);
    const auto matching_after =
        fixture.queue().state();
    const auto matching_records =
        fixture.queue().records_between(
            matching_before, matching_after);
    REQUIRE(matching_result == S_OK);
    REQUIRE(matching_eaten);
    REQUIRE(fixture.text() == L"AO");
    REQUIRE(language_bar->display_state().mode ==
        initial_display.mode);
    REQUIRE(language_bar->display_state().english ==
        initial_display.english);
    REQUIRE(language_bar->display_state().fullwidth ==
        initial_display.fullwidth);
    const auto& matching_key =
        require_single_raw_event(
            matching_records, Event::KeyDown);
    REQUIRE(matching_key.operation_id ==
        nested_operation);
    for (const auto event : {
             Event::EditRequest,
             Event::EditApplied
         }) {
        REQUIRE(raw_entry_records(
            matching_records, event,
            nested_operation).size() == 1);
    }

    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events, *nested_test, Event::TestDown);
    for (const auto event : entry_events) {
        for (const auto* raw : raw_entry_records(
                 outer.records, event,
                 outer_operation)) {
            verify_persisted_entry(
                events, *raw, event);
        }
    }
    verify_persisted_entry(
        events, matching_key, Event::KeyDown);
    for (const auto event : {
             Event::EditRequest,
             Event::EditApplied
         }) {
        for (const auto* raw : raw_entry_records(
                 matching_records, event,
                 nested_operation)) {
            verify_persisted_entry(
                events, *raw, event);
        }
    }
    const auto& persisted_nested =
        persisted_for_raw(events, *nested_test);
    const auto& persisted_matching =
        persisted_for_raw(events, matching_key);
    REQUIRE(persisted_nested.operation_id ==
        persisted_matching.operation_id);

    const PressObservation escape =
        fixture.press(VK_ESCAPE);
    require_accepted(escape);
    require_exact_text(
        escape.text, L"", __LINE__);
    REQUIRE(fixture.text().empty());
}

void case_declined_test_down_keeps_pending_test(
    Fixture& fixture) {
    REQUIRE(fixture.text().empty());
    auto* language_bar =
        fixture.service()->language_bar_item();
    REQUIRE(language_bar);
    const auto initial_display =
        language_bar->display_state();

    const auto sequence_before =
        fixture.queue().state();
    BOOL accepted_eaten = FALSE;
    REQUIRE(fixture.service()->OnTestKeyDown(
        fixture.context(), 'A', 0,
        &accepted_eaten) == S_OK);
    REQUIRE(accepted_eaten);

    BOOL declined_eaten = TRUE;
    REQUIRE(fixture.service()->OnTestKeyDown(
        fixture.context(), VK_F1, 0,
        &declined_eaten) == S_OK);
    REQUIRE(!declined_eaten);

    BOOL matching_eaten = FALSE;
    REQUIRE(fixture.service()->OnKeyDown(
        fixture.context(), 'A', 0,
        &matching_eaten) == S_OK);
    REQUIRE(matching_eaten);
    require_exact_text(
        fixture.text(), L"A", __LINE__);
    const auto composed_display =
        language_bar->display_state();
    REQUIRE(composed_display.mode ==
        initial_display.mode);
    REQUIRE(composed_display.english ==
        initial_display.english);
    REQUIRE(composed_display.fullwidth ==
        initial_display.fullwidth);

    const auto sequence_after =
        fixture.queue().state();
    const auto records =
        fixture.queue().records_between(
            sequence_before, sequence_after);
    const auto test_downs =
        raw_event_records(records, Event::TestDown);
    REQUIRE(test_downs.size() == 2);
    const auto& accepted_test = *test_downs.front();
    const auto& declined_test = *test_downs.back();
    const auto& matching_key =
        require_single_raw_event(
            records, Event::KeyDown);
    REQUIRE(accepted_test.operation_id != 0);
    REQUIRE((accepted_test.flags &
        doctor_runtime_detail::kHandledFlag) != 0);
    REQUIRE(declined_test.operation_id != 0);
    REQUIRE(declined_test.result_code ==
        static_cast<std::int32_t>(S_FALSE));
    REQUIRE((declined_test.flags &
        doctor_runtime_detail::kHandledFlag) == 0);
    REQUIRE(declined_test.operation_id !=
        accepted_test.operation_id);
    REQUIRE((matching_key.flags &
        doctor_runtime_detail::kHandledFlag) != 0);
    REQUIRE(matching_key.operation_id ==
        accepted_test.operation_id);
    REQUIRE(matching_key.operation_id !=
        declined_test.operation_id);

    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    verify_persisted_raw_attribution(
        events, accepted_test, Event::TestDown);
    verify_persisted_raw_attribution(
        events, declined_test, Event::TestDown);
    verify_persisted_raw_attribution(
        events, matching_key, Event::KeyDown);
    const auto& persisted_test =
        persisted_for_raw(events, accepted_test);
    const auto& persisted_declined =
        persisted_for_raw(events, declined_test);
    const auto& persisted_matching =
        persisted_for_raw(events, matching_key);
    REQUIRE(persisted_matching.operation_id ==
        persisted_test.operation_id);
    REQUIRE(persisted_matching.operation_id !=
        persisted_declined.operation_id);

    const PressObservation escape =
        fixture.press(VK_ESCAPE);
    require_accepted(escape);
    REQUIRE(escape.text.empty());
    REQUIRE(fixture.text().empty());
    REQUIRE(fixture.runtime().drain().ok());
}

std::uint64_t qpc_elapsed_us(
    const LARGE_INTEGER& begin,
    const LARGE_INTEGER& end) {
    LARGE_INTEGER frequency{};
    REQUIRE(QueryPerformanceFrequency(&frequency));
    REQUIRE(frequency.QuadPart > 0);
    REQUIRE(end.QuadPart >= begin.QuadPart);
    const auto ticks = static_cast<std::uint64_t>(
        end.QuadPart - begin.QuadPart);
    const auto whole = ticks /
        static_cast<std::uint64_t>(frequency.QuadPart);
    const auto remainder = ticks %
        static_cast<std::uint64_t>(frequency.QuadPart);
    return whole * 1000000ULL +
        remainder * 1000000ULL /
        static_cast<std::uint64_t>(frequency.QuadPart);
}

void case_real_duration(Fixture& fixture) {
    LARGE_INTEGER observer_begin{};
    LARGE_INTEGER observer_end{};
    bool observer_timed = false;
    fixture.test_manager()->observe_next_ui_publication(
        TsfTestManager::UiPublication::Begin,
        [&](TsfTestManager::UiPublication call) {
            REQUIRE(call ==
                TsfTestManager::UiPublication::Begin);
            REQUIRE(QueryPerformanceCounter(
                &observer_begin));
            Sleep(15);
            REQUIRE(QueryPerformanceCounter(
                &observer_end));
            observer_timed = true;
        });
    RawPress a = fixture.press_raw('A');
    REQUIRE(observer_timed);
    REQUIRE(!fixture.test_manager()
        ->ui_test_controls_pending());
    const auto operation = operation_from_test_down(
        a.records);
    const auto observer_us =
        qpc_elapsed_us(observer_begin, observer_end);
    REQUIRE(observer_us > 0);
    bool covered = false;
    for (const auto* raw : raw_phase_records(
             a.records,
             Event::CandidatePublish,
             operation)) {
        if (raw->duration_us + 1 >= observer_us)
            covered = true;
    }
    REQUIRE(covered);
    REQUIRE(fixture.press(VK_SPACE).text ==
        L"\u5c0d");
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    for (const auto* raw : raw_phase_records(
             a.records,
             Event::CandidatePublish,
             operation)) {
        verify_persisted_phase(
            events,
            *raw,
            Event::CandidatePublish);
    }
}

void check_restricted_scope(
    Fixture& fixture,
    const ScopeObservation& scope,
    ScopeClass expected_scope,
    const FlowObservation& baseline) {
    fixture.clear_text();
    const auto before_focus = fixture.queue().state();
    fixture.set_scope(scope);
    REQUIRE(fixture.queue().state().scope ==
        expected_scope);
    const auto before_input = fixture.queue().state();
    const auto focus_records =
        fixture.queue().records_between(
            before_focus, before_input);
    require_no_raw_phase_events(focus_records);
    FlowObservation restricted = fixture.run_flow();
    const auto after_input = fixture.queue().state();
    REQUIRE(after_input.read_index ==
        before_input.read_index);
    const auto input_records =
        fixture.queue().records_between(
            before_input, after_input);
    require_no_raw_phase_events(input_records);
    REQUIRE(restricted == baseline);
    REQUIRE(restricted.text == L"\u5c0d\u5638");
    REQUIRE(fixture.runtime().drain().ok());
    const auto events =
        decode_store_files(fixture.store_root());
    for (const auto& envelope : events) {
        if (is_phase_event(envelope.event.event_code))
            REQUIRE(envelope.event.scope ==
                DoctorInputScope::Ordinary);
    }
}

void case_restricted_gate(Fixture& fixture) {
    FlowObservation baseline = fixture.run_flow();
    require_canonical_flow(baseline);
    REQUIRE(fixture.runtime().drain().ok());
    const auto baseline_events =
        decode_store_files(fixture.store_root());
    const auto baseline_phase_count =
        persisted_phase_count(baseline_events);

    check_restricted_scope(
        fixture,
        fixture.unknown_scope(),
        ScopeClass::Unknown,
        baseline);
    const auto unknown_events =
        decode_store_files(fixture.store_root());
    REQUIRE(persisted_phase_count(unknown_events) ==
        baseline_phase_count);

    check_restricted_scope(
        fixture,
        fixture.password_scope(),
        ScopeClass::Sensitive,
        baseline);
    const auto password_events =
        decode_store_files(fixture.store_root());
    REQUIRE(persisted_phase_count(password_events) ==
        baseline_phase_count);
}

void case_off_on_full(Fixture& fixture) {
    const auto original_epoch =
        fixture.queue().state().epoch;
    REQUIRE(fixture.runtime().disable().ok());
    REQUIRE(fixture.runtime().drain().ok());
    REQUIRE(!fixture.queue().state().enabled);
    const auto off_before = fixture.queue().state();
    const FlowObservation off = fixture.run_flow();
    const auto off_after = fixture.queue().state();
    require_canonical_flow(off);
    REQUIRE(fixture.queue().state().enabled == false);
    REQUIRE(off_after.events_written ==
        off_before.events_written);
    REQUIRE(off_after.queued() ==
        off_before.queued());

    fixture.clear_text();
    REQUIRE(fixture.runtime().enable().ok());
    REQUIRE(fixture.queue().state().enabled);
    REQUIRE(fixture.queue().state().epoch ==
        original_epoch);
    const auto on_before = fixture.queue().state();
    const FlowObservation on = fixture.run_flow();
    const auto on_after = fixture.queue().state();
    REQUIRE(on == off);
    REQUIRE(on_after.events_written >
        on_before.events_written);
    REQUIRE(fixture.runtime().drain().ok());

    fixture.clear_text();
    QueueState fill_before = fixture.queue().state();
    REQUIRE(fill_before.queued() == 0);
    // Focus is fixture-control filler, never a fabricated phase hook.
    for (std::size_t index = 0;
         index < kQueueCapacity; ++index) {
        REQUIRE(fixture.queue()
            .write_fixture_focus() ==
                WriteResult::Written);
    }
    const auto full = fixture.queue().state();
    REQUIRE(full.enabled);
    REQUIRE(full.queued() == kQueueCapacity);
    REQUIRE(fixture.queue().write_fixture_focus() ==
        WriteResult::Full);
    const auto full_before_input =
        fixture.queue().state();

    const FlowObservation under_full =
        fixture.run_flow();
    const auto full_after_input =
        fixture.queue().state();
    REQUIRE(under_full == off);
    REQUIRE(full_after_input.queued() ==
        kQueueCapacity);
    REQUIRE(full_after_input.events_written ==
        full_before_input.events_written);
    REQUIRE(full_after_input.dropped >=
        full_before_input.dropped);
    REQUIRE(full_after_input.epoch ==
        original_epoch);
    REQUIRE(fixture.runtime().drain().ok());
    REQUIRE(fixture.queue().state().queued() == 0);

    REQUIRE(fixture.runtime().status().epoch ==
        static_cast<std::int64_t>(original_epoch));
}

void case_dictionary_load_constructor(Fixture& fixture) {
    const auto& first_before =
        fixture.constructor_before();
    const auto& first_after =
        fixture.constructor_after();
    REQUIRE(first_before.valid && first_after.valid);
    REQUIRE(first_after.events_written >
        first_before.events_written);
    (void)require_single_raw_dictionary_load(
        fixture.constructor_records(),
        static_cast<std::int32_t>(S_OK));
    REQUIRE(fixture.runtime().drain().ok());
    {
        const auto events =
            decode_store_files(fixture.store_root());
        const auto loads =
            persisted_dictionary_loads(events);
        REQUIRE(loads.size() == 1);
        verify_persisted_dictionary_load(
            *loads.front(),
            static_cast<std::int32_t>(S_OK));
    }

    fixture.remove_dictionary();
    const auto initial_activation_before =
        fixture.queue().state();
    fixture.activate_service();
    const auto initial_activation_after =
        fixture.queue().state();
    const auto initial_activation_records =
        fixture.queue().records_between(
            initial_activation_before,
            initial_activation_after);
    REQUIRE(raw_dictionary_load_records(
        initial_activation_records).empty());
    const FlowObservation after_dictionary_removal =
        fixture.run_flow();
    require_canonical_flow(after_dictionary_removal);
    fixture.clear_text();
    REQUIRE(fixture.runtime().drain().ok());

    fixture.deactivate_service();
    const auto reactivation_before =
        fixture.queue().state();
    fixture.activate_service();
    const auto reactivation_after =
        fixture.queue().state();
    const auto reactivation_records =
        fixture.queue().records_between(
            reactivation_before, reactivation_after);
    REQUIRE(raw_dictionary_load_records(
        reactivation_records).empty());
    const FlowObservation retained =
        fixture.run_flow();
    require_canonical_flow(retained);
    REQUIRE(fixture.runtime().drain().ok());
    {
        const auto events =
            decode_store_files(fixture.store_root());
        const auto loads =
            persisted_dictionary_loads(events);
        REQUIRE(loads.size() == 1);
        verify_persisted_dictionary_load(
            *loads.front(),
            static_cast<std::int32_t>(S_OK));
    }

    fixture.clear_text();
    fixture.deactivate_service();
    fixture.replace_service();
    (void)require_single_raw_dictionary_load(
        fixture.constructor_records(),
        static_cast<std::int32_t>(E_FAIL));
    REQUIRE(fixture.runtime().drain().ok());
    {
        const auto events =
            decode_store_files(fixture.store_root());
        const auto loads =
            persisted_dictionary_loads(events);
        REQUIRE(loads.size() == 2);
        verify_persisted_dictionary_load(
            *loads.front(),
            static_cast<std::int32_t>(S_OK));
        verify_persisted_dictionary_load(
            *loads.back(),
            static_cast<std::int32_t>(E_FAIL));
    }

    fixture.restore_dictionary();
    fixture.corrupt_optional_readings();
    fixture.replace_service();
    (void)require_single_raw_dictionary_load(
        fixture.constructor_records(),
        static_cast<std::int32_t>(S_OK));
    REQUIRE(fixture.runtime().drain().ok());
    {
        const auto events =
            decode_store_files(fixture.store_root());
        const auto loads =
            persisted_dictionary_loads(events);
        REQUIRE(loads.size() == 3);
        REQUIRE(std::count_if(
            loads.begin(), loads.end(),
            [](const DoctorEventRecord* event) {
                return event->result_code ==
                    DoctorResultCode::Failed;
            }) == 1);
        verify_persisted_dictionary_load(
            *loads[0],
            static_cast<std::int32_t>(S_OK));
        verify_persisted_dictionary_load(
            *loads[1],
            static_cast<std::int32_t>(E_FAIL));
        verify_persisted_dictionary_load(
            *loads[2],
            static_cast<std::int32_t>(S_OK));
    }
    fixture.activate_service();
    const FlowObservation optional_readings =
        fixture.run_flow();
    require_canonical_flow(optional_readings);
    REQUIRE(fixture.runtime().drain().ok());
}

void case_dictionary_load_off_gate(Fixture& fixture) {
    const auto constructed_off =
        fixture.queue().state();
    REQUIRE(!constructed_off.enabled);
    REQUIRE(fixture.constructor_before().valid);
    REQUIRE(fixture.constructor_before().events_written ==
        0);
    REQUIRE(fixture.constructor_before().queued() == 0);
    REQUIRE(constructed_off.events_written ==
        fixture.constructor_before().events_written);
    REQUIRE(constructed_off.queued() ==
        fixture.constructor_before().queued());
    REQUIRE(raw_dictionary_load_records(
        fixture.constructor_records()).empty());
    REQUIRE(fixture.runtime().drain().ok());
    REQUIRE(persisted_dictionary_loads(
        decode_store_files(fixture.store_root())).empty());

    const auto verify_restricted_callback =
        [&fixture](
            const ScopeObservation& scope,
            ScopeClass expected_scope) {
            fixture.set_scope(scope);
            REQUIRE(!fixture.queue().state().enabled);
            REQUIRE(fixture.runtime().enable().ok());
            const auto before = fixture.queue().state();
            BOOL eaten = FALSE;
            REQUIRE(fixture.service()->OnTestKeyDown(
                fixture.context(), 'A', 0,
                &eaten) == S_OK);
            const auto after = fixture.queue().state();
            const auto records =
                fixture.queue().records_between(
                    before, after);
            REQUIRE(after.scope == expected_scope);
            REQUIRE(raw_dictionary_load_records(
                records).empty());
            REQUIRE(fixture.runtime().drain().ok());
            REQUIRE(persisted_dictionary_loads(
                decode_store_files(
                    fixture.store_root())).empty());
            REQUIRE(fixture.runtime().disable().ok());
            REQUIRE(!fixture.queue().state().enabled);
        };
    verify_restricted_callback(
        fixture.password_scope(),
        ScopeClass::Sensitive);
    verify_restricted_callback(
        fixture.unknown_scope(),
        ScopeClass::Unknown);

    fixture.set_scope(fixture.ordinary_scope());
    REQUIRE(fixture.runtime().enable().ok());
    BOOL eaten = FALSE;
    REQUIRE(fixture.service()->OnTestKeyDown(
        fixture.context(), 'A', 0,
        &eaten) == S_OK);
    REQUIRE(fixture.runtime().drain().ok());
    REQUIRE(fixture.runtime().status().collecting);
    REQUIRE(persisted_dictionary_loads(
        decode_store_files(fixture.store_root())).empty());
}

int run_case(const std::wstring& name, Fixture& fixture) {
    if (name == L"A") {
        case_ordinary_true_flow(fixture);
    } else if (name == L"B") {
        case_com_error_hresult(fixture);
    } else if (name == L"C") {
        case_reentrant_entry_operation(fixture);
    } else if (name == L"G") {
        case_declined_test_preserved_fresh_operation(
            fixture);
        case_preserved_shape_keeps_pending_test(
            fixture);
    } else if (name == L"H") {
        case_shift_reentry_retires_unavailable_release(
            fixture);
        case_unclaimed_shift_test_up_keeps_pending(
            fixture);
    } else if (name == L"I") {
        case_nested_test_survives_outer_edit(fixture);
        case_declined_test_down_keeps_pending_test(
            fixture);
    } else if (name == L"J") {
        case_scope_change_retires_pending_release(
            fixture);
    } else if (name == L"K") {
        case_unavailable_key_up_retires_pending_release(
            fixture);
        case_unavailable_test_key_up_retires_pending_release(
            fixture);
    } else if (name == L"D") {
        case_real_duration(fixture);
    } else if (name == L"E") {
        case_restricted_gate(fixture);
    } else if (name == L"F") {
        case_off_on_full(fixture);
    } else if (name == L"L") {
        case_dictionary_load_constructor(fixture);
    } else if (name == L"M") {
        case_dictionary_load_off_gate(fixture);
    } else {
        return 2;
    }
    fixture.verify_shutdown();
    std::wcout << L"TSF doctor phase hook case "
        << name << L" passed\n";
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    try {
        const auto directory =
            fs::absolute(argv[1]).lexically_normal();
        Fixture fixture(directory);
        const std::wstring name(argv[2]);
        auto startup =
            FixtureStartup::LegacyServiceBeforeConsent;
        if (name == L"L") {
            startup =
                FixtureStartup::ConsentBeforeService;
        } else if (name == L"M") {
            startup =
                FixtureStartup::OffBeforeService;
        }
        fixture.initialize(startup, name != L"L");
        return run_case(name, fixture);
    } catch (const std::exception& error) {
        std::cerr << "TSF doctor phase hook test failed: "
            << error.what() << '\n';
        return 1;
    } catch (...) {
        std::cerr
            << "TSF doctor phase hook test failed: "
               "unknown exception\n";
        return 1;
    }
}
