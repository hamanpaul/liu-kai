#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../analysis_transport.hpp"
#include "analysis_os_qualification_tests.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using boshiamy::analysis::AnalysisIdentityFacts;
using boshiamy::analysis::AnalysisIdentityPolicy;
using boshiamy::analysis::AnalysisMappingSecurity;
using boshiamy::analysis::AnalysisProducer;
using boshiamy::analysis::AnalysisCollectorView;
using boshiamy::analysis::AnalysisQueue;
using boshiamy::analysis::AnalysisPublisherState;
using boshiamy::analysis::kAnalysisPublisherCapacity;
using boshiamy::analysis::
    kInvalidAnalysisPublisherSlot;
using boshiamy::analysis::analysis_mapping_name;
using boshiamy::analysis::analysis_mapping_security_valid;
using boshiamy::analysis::analysis_own_identity;
using boshiamy::doctor::ScopeObservation;
using boshiamy::doctor::ScopeToken;

namespace {

constexpr int kNotCovered = 77;

struct HandleGuard {
    HANDLE value = nullptr;

    explicit HandleGuard(HANDLE handle = nullptr) : value(handle) {}
    HandleGuard(const HandleGuard&) = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;
    ~HandleGuard() {
        if (value && value != INVALID_HANDLE_VALUE) {
            CloseHandle(value);
        }
    }
};

struct ViewGuard {
    void* value = nullptr;

    explicit ViewGuard(void* mapped = nullptr) : value(mapped) {}
    ViewGuard(const ViewGuard&) = delete;
    ViewGuard& operator=(const ViewGuard&) = delete;
    ~ViewGuard() {
        if (value) UnmapViewOfFile(value);
    }
};

struct SecurityDescriptorGuard {
    PSECURITY_DESCRIPTOR value = nullptr;

    explicit SecurityDescriptorGuard(
        PSECURITY_DESCRIPTOR descriptor = nullptr)
        : value(descriptor) {}
    SecurityDescriptorGuard(
        const SecurityDescriptorGuard&) = delete;
    SecurityDescriptorGuard& operator=(
        const SecurityDescriptorGuard&) = delete;
    ~SecurityDescriptorGuard() {
        if (value) LocalFree(value);
    }
};

struct IdentitySnapshot {
    LONG generation = 0;
    DWORD process_id = 0;
    std::uint64_t process_creation = 0;
    std::wstring user_sid;
};

using PublisherSnapshot =
    std::array<std::uint64_t, kAnalysisPublisherCapacity>;

static PublisherSnapshot publisher_snapshot(
    AnalysisQueue::Storage* storage) {
    PublisherSnapshot result{};
    if (!storage) return result;
    for (std::size_t index = 0;
            index < result.size();
            ++index) {
        result[index] =
            boshiamy::analysis::analysis_transport_detail::
                read_i64(
                    &storage->publishers[index].word);
    }
    return result;
}

static bool sole_owned_publisher(
    const PublisherSnapshot& snapshot,
    std::uint32_t* index_output,
    std::uint64_t* word_output) {
    if (!index_output || !word_output) return false;
    std::size_t found = 0;
    for (std::size_t index = 0;
            index < snapshot.size();
            ++index) {
        if (!boshiamy::analysis::
                analysis_publisher_owner_state(
                    boshiamy::analysis::
                        analysis_transport_detail::
                            publisher_state(
                                snapshot[index]))) {
            continue;
        }
        ++found;
        *index_output =
            static_cast<std::uint32_t>(index);
        *word_output = snapshot[index];
    }
    return found == 1;
}

static bool bytes_snapshot(
    const void* data,
    std::size_t size,
    std::vector<unsigned char>* output) {
    if (!data || !size || !output) return false;
    output->assign(
        static_cast<const unsigned char*>(data),
        static_cast<const unsigned char*>(data) + size);
    return output->size() == size;
}

static bool security_snapshot(
    HANDLE mapping,
    std::vector<unsigned char>* output) {
    if (!mapping || !output) return false;
    DWORD needed = 0;
    const SECURITY_INFORMATION requested =
        OWNER_SECURITY_INFORMATION |
        DACL_SECURITY_INFORMATION |
        LABEL_SECURITY_INFORMATION;
    if (GetKernelObjectSecurity(
            mapping, requested, nullptr, 0, &needed) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
        needed == 0) {
        return false;
    }
    output->resize(needed);
    return GetKernelObjectSecurity(
        mapping,
        requested,
        output->data(),
        static_cast<DWORD>(output->size()),
        &needed) != FALSE;
}

static bool read_identity_snapshot(
    AnalysisQueue::Storage* storage,
    IdentitySnapshot* output) {
    if (!storage || !output) return false;
    auto& control = storage->control;
    const LONG before = InterlockedCompareExchange(
        &control.identity_generation, 0, 0);
    if (before & 1) return false;
    IdentitySnapshot candidate;
    candidate.generation = before;
    candidate.process_id = static_cast<DWORD>(
        InterlockedCompareExchange(
            &control.process_id, 0, 0));
    candidate.process_creation = static_cast<std::uint64_t>(
        InterlockedCompareExchange64(
            &control.process_creation, 0, 0));
    const LONG sid_units = InterlockedCompareExchange(
        &control.sid_code_units, 0, 0);
    if (sid_units < 0 ||
        static_cast<std::size_t>(sid_units) >
            boshiamy::analysis::
                kAnalysisMaximumSidCodeUnits) {
        return false;
    }
    candidate.user_sid.assign(
        control.user_sid,
        static_cast<std::size_t>(sid_units));
    const LONG after = InterlockedCompareExchange(
        &control.identity_generation, 0, 0);
    if (before != after) return false;
    *output = std::move(candidate);
    return true;
}

static bool same_identity_snapshot(
    const IdentitySnapshot& left,
    const IdentitySnapshot& right) {
    return left.generation == right.generation &&
        left.process_id == right.process_id &&
        left.process_creation == right.process_creation &&
        left.user_sid == right.user_sid;
}

static bool snapshot_matches(
    const IdentitySnapshot& snapshot,
    const AnalysisIdentityFacts& identity) {
    return snapshot.process_id == identity.process_id &&
        snapshot.process_creation == identity.process_creation &&
        snapshot.user_sid == identity.user_sid;
}

static bool same_facts(
    const AnalysisIdentityFacts& left,
    const AnalysisIdentityFacts& right) {
    return left.process_id == right.process_id &&
        left.process_creation == right.process_creation &&
        left.session_id == right.session_id &&
        left.integrity_rid == right.integrity_rid &&
        left.elevated == right.elevated &&
        left.app_container == right.app_container &&
        left.token_result_hr == right.token_result_hr &&
        left.user_sid == right.user_sid;
}

static void fail_stage(
    const char* stage,
    const char* detail = nullptr) {
    std::cerr << "FAIL stage=" << stage;
    if (detail) std::cerr << " detail=" << detail;
    std::cerr << '\n';
}

static void fail_win32(const char* stage, DWORD error) {
    std::cerr << "FAIL stage=" << stage
              << " win32_error=" << error << '\n';
}

static void fail_hresult(const char* stage, HRESULT result) {
    std::cerr << "FAIL stage=" << stage
              << " hr=0x" << std::hex
              << static_cast<std::uint32_t>(result)
              << std::dec << '\n';
}

static ScopeObservation ordinary_scope() {
    ScopeObservation scope{};
    scope.context_available = true;
    scope.query_result = S_OK;
    scope.token_count = 1;
    scope.tokens[0] = ScopeToken::Default;
    return scope;
}

struct OwnedMapping {
    AnalysisIdentityFacts identity;
    AnalysisProducer first;
    std::wstring name;
    HandleGuard observer;
    ViewGuard view;
    AnalysisQueue::Storage* storage = nullptr;
    IdentitySnapshot baseline;
    std::vector<unsigned char> header_baseline;
    std::vector<unsigned char> security_baseline;
    PublisherSnapshot publisher_baseline{};
};

static int qualify_real_identity(
    AnalysisIdentityFacts* identity) {
    if (!identity) return 1;
    *identity = analysis_own_identity();
    if (!AnalysisIdentityPolicy::qualified(
            *identity, *identity) ||
        identity->process_id != GetCurrentProcessId() ||
        identity->token_result_hr !=
            static_cast<std::int32_t>(S_OK) ||
        identity->process_creation == 0 ||
        identity->session_id == 0 ||
        identity->integrity_rid !=
            static_cast<std::uint32_t>(
                SECURITY_MANDATORY_MEDIUM_RID) ||
        identity->elevated ||
        identity->app_container ||
        identity->user_sid.empty()) {
        std::cerr
            << "NOT_COVERED stage=real-token-qualification"
            << " token_result_hr="
            << identity->token_result_hr
            << " process_id=" << identity->process_id
            << " creation=" << identity->process_creation
            << " session_id=" << identity->session_id
            << " integrity_rid=" << identity->integrity_rid
            << " elevated="
            << static_cast<unsigned>(identity->elevated)
            << " app_container="
            << static_cast<unsigned>(identity->app_container)
            << " sid_code_units="
            << identity->user_sid.size()
            << '\n';
        return kNotCovered;
    }
    return 0;
}

static int committed_mapping_control(
    const AnalysisIdentityFacts& identity,
    const std::wstring& name) {
    auto security =
        AnalysisMappingSecurity::create(identity.user_sid);
    if (FAILED(security.result)) {
        fail_hresult(
            "committed-control-security",
            security.result);
        return 1;
    }
    SetLastError(ERROR_SUCCESS);
    HANDLE raw_mapping = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        &security.attributes,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(
            AnalysisQueue::storage_bytes()),
        name.c_str());
    const DWORD create_error = GetLastError();
    HandleGuard mapping(raw_mapping);
    if (!mapping.value ||
        create_error != ERROR_SUCCESS) {
        fail_win32(
            "committed-control-create",
            create_error);
        return 1;
    }
    void* raw_view = MapViewOfFile(
        mapping.value,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        AnalysisQueue::storage_bytes());
    if (!raw_view) {
        fail_win32(
            "committed-control-map",
            GetLastError());
        return 1;
    }
    ViewGuard view(raw_view);
    if (!analysis_mapping_security_valid(
            mapping.value, identity.user_sid)) {
        fail_win32(
            "committed-control-security-valid",
            GetLastError());
        return 1;
    }
    // This committed control is the view that may be initialized and
    // inspected as AnalysisQueue::Storage.
    auto* storage =
        static_cast<AnalysisQueue::Storage*>(raw_view);
    AnalysisQueue queue(storage);
    if (!queue.initialize_created(
            identity.process_id,
            identity.process_creation,
            identity.user_sid) ||
        !queue.valid() ||
        !queue.identity_valid(
            identity.process_id,
            identity.process_creation,
            identity.user_sid)) {
        fail_stage("committed-control-initialize");
        return 1;
    }
    std::vector<unsigned char> header_before;
    std::vector<unsigned char> security_before;
    if (!bytes_snapshot(
            &storage->control,
            sizeof(storage->control),
            &header_before) ||
        !security_snapshot(
            mapping.value, &security_before)) {
        fail_stage("committed-control-snapshot");
        return 1;
    }
    {
        AnalysisProducer producer;
        if (!producer.ensure()) {
            fail_hresult(
                "committed-control-producer-ensure",
                producer.last_hr());
            return 1;
        }
        if (!producer.qualified() ||
            producer.last_hr() != S_OK) {
            fail_stage(
                "committed-control-producer-state");
            return 1;
        }
    }
    std::vector<unsigned char> header_after;
    std::vector<unsigned char> security_after;
    if (!bytes_snapshot(
            &storage->control,
            sizeof(storage->control),
            &header_after) ||
        header_after != header_before) {
        fail_stage(
            "committed-control-header-changed");
        return 1;
    }
    if (!security_snapshot(
            mapping.value, &security_after) ||
        security_after != security_before) {
        fail_stage(
            "committed-control-security-changed");
        return 1;
    }
    if (!queue.identity_valid(
            identity.process_id,
            identity.process_creation,
            identity.user_sid)) {
        fail_stage("committed-control-identity-changed");
        return 1;
    }
    std::cout << "committed_mapping_control=passed\n";
    return 0;
}

enum class RejectedRawMapping {
    Unready,
    Short,
    Long,
    WrongAbi,
};

static int reject_raw_mapping_unchanged(
    const AnalysisIdentityFacts& identity,
    const std::wstring& name,
    RejectedRawMapping kind,
    const char* stage) {
    auto security =
        AnalysisMappingSecurity::create(identity.user_sid);
    if (FAILED(security.result)) {
        fail_hresult(
            "raw-rejection-security",
            security.result);
        return 1;
    }
    const auto required =
        AnalysisQueue::storage_bytes();
    const auto section_size =
        kind == RejectedRawMapping::Short
            ? required -
                boshiamy::analysis::
                    kAnalysisStorageAlignment
            : (kind == RejectedRawMapping::Long
                ? required + 1
                : required);
    SetLastError(ERROR_SUCCESS);
    HANDLE raw_handle = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        &security.attributes,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(section_size),
        name.c_str());
    const DWORD create_error = GetLastError();
    HandleGuard mapping(raw_handle);
    if (!mapping.value ||
        create_error != ERROR_SUCCESS) {
        fail_win32(
            "raw-rejection-create",
            create_error);
        return 1;
    }
    void* raw_view = MapViewOfFile(
        mapping.value,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        section_size);
    if (!raw_view) {
        fail_win32(
            "raw-rejection-map",
            GetLastError());
        return 1;
    }
    ViewGuard view(raw_view);
    if (kind == RejectedRawMapping::WrongAbi) {
        auto* storage =
            static_cast<AnalysisQueue::Storage*>(
                raw_view);
        InterlockedExchange64(
            &storage->control.magic,
            boshiamy::analysis::
                analysis_transport_detail::kStorageReady);
        InterlockedExchange(
            &storage->control.protocol,
            static_cast<LONG>(
                boshiamy::analysis::
                    kAnalysisTransportProtocol + 1));
        InterlockedExchange(
            &storage->control.capacity,
            static_cast<LONG>(
                AnalysisQueue::capacity()));
        InterlockedExchange64(
            &storage->control.storage_size,
            static_cast<LONG64>(required));
        InterlockedExchange(
            &storage->control.publisher_capacity,
            static_cast<LONG>(
                kAnalysisPublisherCapacity));
    } else if (kind == RejectedRawMapping::Long) {
        AnalysisQueue queue(raw_view);
        if (!queue.initialize_created(
                identity.process_id,
                identity.process_creation,
                identity.user_sid)) {
            fail_stage("long-mapping-initialize");
            return 1;
        }
    }
    std::vector<unsigned char> before;
    if (!bytes_snapshot(
            raw_view, section_size, &before)) {
        fail_stage("raw-rejection-snapshot");
        return 1;
    }

    bool accepted = false;
    HRESULT ensure_hr = E_UNEXPECTED;
    {
        AnalysisProducer producer;
        accepted = producer.ensure();
        ensure_hr = producer.last_hr();
    }
    std::vector<unsigned char> after;
    if (!bytes_snapshot(
            raw_view, section_size, &after)) {
        fail_stage("raw-rejection-readback");
        return 1;
    }
    if (accepted ||
        ensure_hr !=
            static_cast<HRESULT>(
                HRESULT_FROM_WIN32(ERROR_BAD_FORMAT)) ||
        after != before) {
        fail_hresult(stage, ensure_hr);
        if (after != before) {
            fail_stage(
                stage,
                "existing-bytes-changed");
        }
        return 1;
    }
    return 0;
}

static int raw_adopter_rejections_are_immutable(
    const AnalysisIdentityFacts& identity,
    const std::wstring& name) {
    for (const auto& test :
            {
                std::pair<RejectedRawMapping, const char*>{
                    RejectedRawMapping::Unready,
                    "unready-mapping-adopted"},
                std::pair<RejectedRawMapping, const char*>{
                    RejectedRawMapping::Short,
                    "short-mapping-adopted"},
                std::pair<RejectedRawMapping, const char*>{
                    RejectedRawMapping::Long,
                    "long-mapping-adopted"},
                std::pair<RejectedRawMapping, const char*>{
                    RejectedRawMapping::WrongAbi,
                    "wrong-abi-mapping-adopted"},
            }) {
        if (const int rejected =
                reject_raw_mapping_unchanged(
                    identity,
                    name,
                    test.first,
                    test.second)) {
            return rejected;
        }
        SetLastError(ERROR_SUCCESS);
        HANDLE absent = OpenFileMappingW(
            FILE_MAP_READ,
            FALSE,
            name.c_str());
        const DWORD absent_error = GetLastError();
        HandleGuard leaked(absent);
        if (absent ||
            absent_error != ERROR_FILE_NOT_FOUND) {
            fail_win32(
                "raw-rejection-cleanup",
                absent_error);
            return 1;
        }
    }
    return 0;
}

static int prepare_owned_mapping(OwnedMapping* owned) {
    if (!owned) return 1;
    if (const int qualification =
            qualify_real_identity(&owned->identity)) {
        return qualification;
    }
    owned->name = analysis_mapping_name(
        owned->identity.process_id,
        owned->identity.process_creation);
    if (owned->name.empty()) {
        fail_stage("mapping-name");
        return 1;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE existing = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        owned->name.c_str());
    const DWORD absent_error = GetLastError();
    HandleGuard absent_guard(existing);
    if (existing) {
        fail_stage(
            "mapping-absent",
            "owned mapping already exists");
        return 1;
    }
    if (absent_error != ERROR_FILE_NOT_FOUND) {
        fail_win32("mapping-absent", absent_error);
        return 1;
    }
    if (const int rejected =
            raw_adopter_rejections_are_immutable(
                owned->identity, owned->name)) {
        return rejected;
    }

    if (!owned->first.ensure()) {
        fail_hresult(
            "first-producer-ensure",
            owned->first.last_hr());
        return 1;
    }
    if (!owned->first.qualified() ||
        owned->first.last_hr() != S_OK ||
        !same_facts(
            owned->first.identity(), owned->identity)) {
        fail_stage("first-producer-identity");
        return 1;
    }

    owned->observer.value = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        owned->name.c_str());
    if (!owned->observer.value) {
        fail_win32(
            "observer-open", GetLastError());
        return 1;
    }
    if (!analysis_mapping_security_valid(
            owned->observer.value,
            owned->identity.user_sid)) {
        fail_win32(
            "mapping-security-valid",
            GetLastError());
        return 1;
    }
    if (!security_snapshot(
            owned->observer.value,
            &owned->security_baseline)) {
        fail_win32(
            "mapping-security-snapshot",
            GetLastError());
        return 1;
    }
    owned->view.value = MapViewOfFile(
        owned->observer.value,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        AnalysisQueue::storage_bytes());
    if (!owned->view.value) {
        fail_win32("observer-map-view", GetLastError());
        return 1;
    }
    owned->storage = static_cast<AnalysisQueue::Storage*>(
        owned->view.value);
    AnalysisQueue queue(owned->storage);
    if (!queue.valid()) {
        fail_stage("observer-queue-valid");
        return 1;
    }
    if (!queue.identity_valid(
            owned->identity.process_id,
            owned->identity.process_creation,
            owned->identity.user_sid)) {
        fail_stage("observer-real-identity");
        return 1;
    }
    if (!read_identity_snapshot(
            owned->storage, &owned->baseline) ||
        !snapshot_matches(
            owned->baseline, owned->identity)) {
        fail_stage("observer-identity-snapshot");
        return 1;
    }
    if (!bytes_snapshot(
            &owned->storage->control,
            sizeof(owned->storage->control),
            &owned->header_baseline)) {
        fail_stage("observer-header-snapshot");
        return 1;
    }
    owned->publisher_baseline =
        publisher_snapshot(owned->storage);
    return 0;
}

static int pre_ensure_known_state() {
    AnalysisIdentityFacts identity;
    if (const int qualification =
            qualify_real_identity(&identity)) {
        return qualification;
    }
    const auto name = analysis_mapping_name(
        identity.process_id,
        identity.process_creation);
    if (name.empty()) {
        fail_stage("pre-ensure-known-state-name");
        return 1;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE existing = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        name.c_str());
    const DWORD absent_error = GetLastError();
    HandleGuard absent_guard(existing);
    if (existing ||
        absent_error != ERROR_FILE_NOT_FOUND) {
        fail_win32(
            "pre-ensure-known-state-absent",
            absent_error);
        return 1;
    }

    auto security =
        AnalysisMappingSecurity::create(identity.user_sid);
    if (FAILED(security.result)) {
        fail_hresult(
            "pre-ensure-known-state-security",
            security.result);
        return 1;
    }
    SetLastError(ERROR_SUCCESS);
    HANDLE raw_mapping = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        &security.attributes,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(
            AnalysisQueue::storage_bytes()),
        name.c_str());
    const DWORD create_error = GetLastError();
    HandleGuard mapping(raw_mapping);
    if (!mapping.value ||
        create_error != ERROR_SUCCESS) {
        fail_win32(
            "pre-ensure-known-state-create",
            create_error);
        return 1;
    }
    void* raw_view = MapViewOfFile(
        mapping.value,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        AnalysisQueue::storage_bytes());
    if (!raw_view) {
        fail_win32(
            "pre-ensure-known-state-map",
            GetLastError());
        return 1;
    }
    ViewGuard view(raw_view);
    auto* storage =
        static_cast<AnalysisQueue::Storage*>(raw_view);
    AnalysisQueue queue(storage);
    constexpr std::int64_t permit_generation = 41;
    const auto heartbeat = GetTickCount64();
    if (!queue.initialize_created(
            identity.process_id,
            identity.process_creation,
            identity.user_sid) ||
        !queue.publish_permit(
            permit_generation, true, heartbeat)) {
        fail_stage("pre-ensure-known-state-precondition");
        return 1;
    }
    const auto publisher_before =
        publisher_snapshot(storage);

    bool ok = true;
    {
        AnalysisProducer producer;
        const auto scope = ordinary_scope();
        (void)producer.publish_scope(scope);
        (void)producer.publish_focus(true);
        if (publisher_snapshot(storage) !=
            publisher_before) {
            fail_stage(
                "pre-ensure-known-state-claimed-before-ensure");
            ok = false;
        }
        if (!producer.ensure()) {
            fail_hresult(
                "pre-ensure-known-state-ensure",
                producer.last_hr());
            ok = false;
        } else {
            const auto capture = producer.capture();
            std::uint32_t index =
                kInvalidAnalysisPublisherSlot;
            std::uint64_t word = 0;
            const auto publishers =
                publisher_snapshot(storage);
            if (!capture.valid() ||
                capture.generation !=
                    permit_generation) {
                fail_stage(
                    "pre-ensure-known-state-immediate-capture",
                    "known ordinary focus was not retained");
                ok = false;
            }
            if (!sole_owned_publisher(
                    publishers, &index, &word) ||
                index >= kAnalysisPublisherCapacity ||
                boshiamy::analysis::
                        analysis_transport_detail::
                            publisher_state(word) !=
                    AnalysisPublisherState::OrdinaryFocused) {
                fail_stage(
                    "pre-ensure-known-state-publisher",
                    "initial claim was not ordinary focused");
                ok = false;
            }
        }
    }

    AnalysisQueue::Storage failed_storage{};
    AnalysisProducer failed_activation;
    const auto scope = ordinary_scope();
    (void)failed_activation.publish_scope(scope);
    (void)failed_activation.publish_focus(true);
    if (failed_activation.ensure(&failed_storage)) {
        fail_stage(
            "failed-activation-retry-precondition",
            "unready storage was adopted");
        ok = false;
    } else if (
        failed_activation.last_hr() !=
            HRESULT_FROM_WIN32(ERROR_BAD_FORMAT)) {
        fail_hresult(
            "failed-activation-initial-result",
            failed_activation.last_hr());
        ok = false;
    }
    AnalysisQueue retry_queue(&failed_storage);
    if (!retry_queue.initialize_if_empty() ||
        !retry_queue.publish_permit(
            permit_generation, true, GetTickCount64())) {
        fail_stage("failed-activation-valid-replacement");
        return 1;
    }
    const auto retry_publishers_before =
        publisher_snapshot(&failed_storage);
    if (failed_activation.ensure(&failed_storage)) {
        fail_stage(
            "failed-activation-readopted",
            "failed activation was retried");
        ok = false;
    }
    if (failed_activation.capture().valid()) {
        fail_stage(
            "failed-activation-capture",
            "failed activation became usable");
        ok = false;
    }
    if (publisher_snapshot(&failed_storage) !=
        retry_publishers_before) {
        fail_stage(
            "failed-activation-slot-claimed",
            "failed activation claimed a slot");
        ok = false;
    }
    return ok ? 0 : 1;
}

enum class SecurityBeforeHeaderTarget {
    Producer,
    Collector,
};

static int security_before_header(
    SecurityBeforeHeaderTarget target,
    const char* stage) {
    AnalysisIdentityFacts identity;
    if (const int qualification =
            qualify_real_identity(&identity)) {
        return qualification;
    }
    const auto name = analysis_mapping_name(
        identity.process_id,
        identity.process_creation);
    if (name.empty()) {
        fail_stage(stage, "mapping-name-empty");
        return 1;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE initial_existing = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        name.c_str());
    const DWORD initial_error = GetLastError();
    HandleGuard initial_guard(initial_existing);
    if (initial_existing ||
        initial_error != ERROR_FILE_NOT_FOUND) {
        fail_stage(stage, "mapping-not-isolated");
        fail_win32(stage, initial_error);
        return 1;
    }

    const auto broad_sddl =
        L"O:" + identity.user_sid +
        L"D:P(A;;0x6;;;" + identity.user_sid +
        L")(A;;0x6;;;AU)S:(ML;;NW;;;ME)";
    SecurityDescriptorGuard descriptor;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            broad_sddl.c_str(),
            SDDL_REVISION_1,
            &descriptor.value,
            nullptr)) {
        fail_win32(stage, GetLastError());
        return 1;
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor.value;

    SetLastError(ERROR_SUCCESS);
    HANDLE raw_mapping = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        &attributes,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(
            AnalysisQueue::storage_bytes()),
        name.c_str());
    const DWORD create_error = GetLastError();
    HandleGuard mapping(raw_mapping);
    if (!mapping.value ||
        create_error != ERROR_SUCCESS) {
        fail_win32(stage, create_error);
        return 1;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE raw_observer = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        name.c_str());
    const DWORD open_error = GetLastError();
    HandleGuard observer(raw_observer);
    if (!observer.value ||
        open_error != ERROR_SUCCESS) {
        fail_stage(
            stage,
            "loose-dacl-did-not-grant-read-write");
        fail_win32(stage, open_error);
        return 1;
    }
    if (analysis_mapping_security_valid(
            observer.value, identity.user_sid)) {
        fail_stage(
            stage,
            "broad-dacl-precondition-was-accepted");
        return 1;
    }

    void* raw_view = MapViewOfFile(
        observer.value,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        AnalysisQueue::storage_bytes());
    if (!raw_view) {
        fail_stage(stage, "loose-dacl-map-read-write-failed");
        fail_win32(stage, GetLastError());
        return 1;
    }
    ViewGuard view(raw_view);
    auto* storage =
        static_cast<AnalysisQueue::Storage*>(raw_view);
    std::memset(
        storage, 0, AnalysisQueue::storage_bytes());
    InterlockedExchange64(
        &storage->control.magic,
        boshiamy::analysis::analysis_transport_detail::
            kStorageInitializing);
    if (AnalysisQueue(storage).valid() ||
        boshiamy::analysis::analysis_transport_detail::
                read_i64(&storage->control.magic) !=
            static_cast<std::uint64_t>(
                boshiamy::analysis::
                    analysis_transport_detail::
                        kStorageInitializing)) {
        fail_stage(
            stage,
            "unready-header-precondition-failed");
        return 1;
    }

    std::vector<unsigned char> data_before;
    std::vector<unsigned char> security_before;
    if (!bytes_snapshot(
            storage,
            AnalysisQueue::storage_bytes(),
            &data_before) ||
        !security_snapshot(
            observer.value, &security_before)) {
        fail_stage(stage, "baseline-snapshot-failed");
        return 1;
    }
    const auto publishers_before =
        publisher_snapshot(storage);

    bool accepted = false;
    HRESULT result_hr = E_UNEXPECTED;
    AnalysisProducer producer;
    AnalysisCollectorView collector(
        identity.process_id,
        identity.process_creation);
    if (target == SecurityBeforeHeaderTarget::Producer) {
        accepted = producer.ensure();
        result_hr = producer.last_hr();
    } else {
        accepted = collector.open();
        result_hr = collector.last_hr();
    }

    bool ok = true;
    if (accepted) {
        fail_stage(stage, "untrusted-mapping-accepted");
        ok = false;
    }
    if (result_hr != E_ACCESSDENIED) {
        fail_hresult(stage, result_hr);
        ok = false;
    }
    std::vector<unsigned char> data_after;
    std::vector<unsigned char> security_after;
    if (!bytes_snapshot(
            storage,
            AnalysisQueue::storage_bytes(),
            &data_after) ||
        data_after != data_before) {
        fail_stage(stage, "mapping-data-changed");
        ok = false;
    }
    if (!security_snapshot(
            observer.value, &security_after) ||
        security_after != security_before) {
        fail_stage(stage, "mapping-security-changed");
        ok = false;
    }
    if (publisher_snapshot(storage) !=
            publishers_before ||
        boshiamy::analysis::analysis_transport_detail::
                read_i64(&storage->control.enabled) != 0 ||
        boshiamy::analysis::analysis_transport_detail::
                read_i64(&storage->control.generation) != 0 ||
        boshiamy::analysis::analysis_transport_detail::
                read_i64(
                    &storage->control.heartbeat_ms) != 0) {
        fail_stage(
            stage,
            "slot-or-permit-claimed");
        ok = false;
    }
    return ok ? 0 : 1;
}

static int producer_security_before_header() {
    return security_before_header(
        SecurityBeforeHeaderTarget::Producer,
        "producer-security-before-header");
}

static int collector_security_before_header() {
    return security_before_header(
        SecurityBeforeHeaderTarget::Collector,
        "collector-security-before-header");
}

static int observe_native_existing_create(
    OwnedMapping& owned) {
    auto security = AnalysisMappingSecurity::create(
        owned.identity.user_sid);
    if (FAILED(security.result)) {
        fail_hresult(
            "native-existing-security",
            security.result);
        return 1;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE raw = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        &security.attributes,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(
            AnalysisQueue::storage_bytes()),
        owned.name.c_str());
    const DWORD create_error = GetLastError();
    HandleGuard native_handle(raw);
    if (!raw &&
        create_error == ERROR_ACCESS_DENIED) {
        std::cout
            << "native_existing_create="
               "ERROR_ACCESS_DENIED\n";
        return 0;
    }
    if (create_error == ERROR_ALREADY_EXISTS) {
        std::cerr
            << "NOT_COVERED "
               "stage=native-existing-create "
               "native_return="
            << (raw ? "HANDLE" : "NULL")
            << " "
               "native_result=ERROR_ALREADY_EXISTS"
            << " win32_error=" << create_error << '\n';
        return kNotCovered;
    }
    std::cerr
        << "NOT_COVERED "
           "stage=native-existing-create "
           "native_return="
        << (raw ? "HANDLE" : "NULL")
        << " win32_error=" << create_error
        << " expected=ERROR_ACCESS_DENIED\n";
    return kNotCovered;
}

static bool verify_reopened_mapping(
    OwnedMapping& owned,
    const IdentitySnapshot& expected,
    std::uint64_t expected_creation) {
    SetLastError(ERROR_SUCCESS);
    HANDLE raw = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        owned.name.c_str());
    if (!raw) {
        fail_win32("reopen-mapping", GetLastError());
        return false;
    }
    HandleGuard reopened(raw);
    if (!analysis_mapping_security_valid(
            reopened.value, owned.identity.user_sid)) {
        fail_win32(
            "reopen-security",
            GetLastError());
        return false;
    }
    void* mapped = MapViewOfFile(
        reopened.value,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        AnalysisQueue::storage_bytes());
    if (!mapped) {
        fail_win32("reopen-map-view", GetLastError());
        return false;
    }
    ViewGuard reopened_view(mapped);
    auto* storage =
        static_cast<AnalysisQueue::Storage*>(mapped);
    AnalysisQueue queue(storage);
    IdentitySnapshot snapshot;
    if (!queue.valid()) {
        fail_stage("reopen-queue-valid");
        return false;
    }
    if (!queue.identity_valid(
            owned.identity.process_id,
            expected_creation,
            owned.identity.user_sid)) {
        fail_stage("reopen-identity-valid");
        return false;
    }
    if (!read_identity_snapshot(storage, &snapshot)) {
        fail_stage("reopen-identity-snapshot");
        return false;
    }
    if (!same_identity_snapshot(expected, snapshot)) {
        fail_stage(
            "reopen-identity-unchanged",
            "snapshot changed");
        return false;
    }
    return true;
}

static int reserved_section_producer_rejected() {
    constexpr UINT error_mode =
        SEM_FAILCRITICALERRORS |
        SEM_NOGPFAULTERRORBOX;
    const UINT previous_error_mode =
        SetErrorMode(error_mode);
    SetErrorMode(previous_error_mode | error_mode);

    AnalysisIdentityFacts identity;
    if (const int qualification =
            qualify_real_identity(&identity)) {
        return qualification;
    }
    const auto name = analysis_mapping_name(
        identity.process_id,
        identity.process_creation);
    if (name.empty()) {
        fail_stage("reserved-mapping-name");
        return 1;
    }
    SetLastError(ERROR_SUCCESS);
    HANDLE initial_existing = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        name.c_str());
    const DWORD initial_error = GetLastError();
    HandleGuard initial_guard(initial_existing);
    if (initial_existing ||
        initial_error != ERROR_FILE_NOT_FOUND) {
        fail_win32(
            "reserved-mapping-absent-before-control",
            initial_error);
        return 1;
    }
    if (const int control =
            committed_mapping_control(
                identity, name)) {
        return control;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE after_control = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        name.c_str());
    const DWORD after_control_error = GetLastError();
    HandleGuard after_control_guard(after_control);
    if (after_control ||
        after_control_error != ERROR_FILE_NOT_FOUND) {
        fail_win32(
            "reserved-mapping-absent-after-control",
            after_control_error);
        return 1;
    }

    auto security =
        AnalysisMappingSecurity::create(identity.user_sid);
    if (FAILED(security.result)) {
        fail_hresult(
            "reserved-mapping-security",
            security.result);
        return 1;
    }
    const auto required =
        AnalysisQueue::storage_bytes();
    SetLastError(ERROR_SUCCESS);
    HANDLE raw_mapping = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        &security.attributes,
        PAGE_READWRITE | SEC_RESERVE,
        0,
        static_cast<DWORD>(required),
        name.c_str());
    const DWORD create_error = GetLastError();
    HandleGuard mapping(raw_mapping);
    if (!mapping.value) {
        const char* stage =
            "reserved-mapping-create";
        if (create_error == ERROR_INVALID_PARAMETER ||
            create_error == ERROR_NOT_SUPPORTED) {
            std::cerr
                << "NOT_COVERED stage="
                << stage
                << " win32_error="
                << create_error << '\n';
            return kNotCovered;
        }
        fail_win32(stage, create_error);
        return 1;
    }
    if (create_error != ERROR_SUCCESS) {
        fail_win32(
            "reserved-mapping-create-result",
            create_error);
        return 1;
    }
    if (!analysis_mapping_security_valid(
            mapping.value, identity.user_sid)) {
        fail_win32(
            "reserved-mapping-security-valid",
            GetLastError());
        return 1;
    }
    void* raw_view = MapViewOfFile(
        mapping.value,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        required);
    if (!raw_view) {
        const DWORD map_error = GetLastError();
        if (map_error == ERROR_INVALID_PARAMETER ||
            map_error == ERROR_NOT_SUPPORTED) {
            std::cerr
                << "NOT_COVERED "
                   "stage=reserved-mapping-map "
                   "win32_error="
                << map_error << '\n';
            return kNotCovered;
        }
        fail_win32(
            "reserved-mapping-map",
            map_error);
        return 1;
    }
    ViewGuard view(raw_view);
    // The SEC_RESERVE view is metadata-only; never dereference it.
    MEMORY_BASIC_INFORMATION before{};
    if (VirtualQuery(
            view.value,
            &before,
            sizeof(before)) !=
        sizeof(before)) {
        const DWORD query_error = GetLastError();
        std::cerr
            << "NOT_COVERED "
               "stage=reserved-mapping-virtual-query "
               "win32_error="
            << query_error << '\n';
        return kNotCovered;
    }
    std::cout
        << "reserved_section_created"
        << " size=" << required
        << " win32_error=" << create_error
        << '\n'
        << "reserved_section_token"
        << " qualified=1"
        << " token_result_hr="
        << identity.token_result_hr
        << " process_id="
        << identity.process_id
        << " process_creation="
        << identity.process_creation
        << " session_id="
        << identity.session_id
        << " integrity_rid="
        << identity.integrity_rid
        << " elevated="
        << static_cast<unsigned>(identity.elevated)
        << " app_container="
        << static_cast<unsigned>(identity.app_container)
        << " sid_code_units="
        << identity.user_sid.size()
        << '\n'
        << "reserved_section_view"
        << " state=0x" << std::hex
        << before.State
        << " protect=0x" << before.Protect
        << " allocation_protect=0x"
        << before.AllocationProtect
        << " type=0x" << before.Type
        << " region_size=" << before.RegionSize
        << std::dec << '\n';
    if (before.State != MEM_RESERVE ||
        before.Type != MEM_MAPPED ||
        before.RegionSize < required) {
        std::cerr
            << "NOT_COVERED "
               "stage=reserved-mapping-observation\n";
        return kNotCovered;
    }
    std::cout
        << "reserved_section_sut_entry=producer\n"
        << std::flush;

    bool accepted = false;
    HRESULT result_hr = E_UNEXPECTED;
    {
        AnalysisProducer producer;
        accepted = producer.ensure();
        result_hr = producer.last_hr();
    }

    MEMORY_BASIC_INFORMATION after{};
    if (VirtualQuery(
            view.value,
            &after,
            sizeof(after)) !=
        sizeof(after)) {
        fail_win32(
            "reserved-mapping-virtual-query-after",
            GetLastError());
        return 1;
    }
    std::cout
        << "reserved_section_result"
        << " accepted="
        << static_cast<unsigned>(accepted)
        << " hr=0x" << std::hex
        << static_cast<std::uint32_t>(result_hr)
        << " state=0x" << after.State
        << " protect=0x" << after.Protect
        << " type=0x" << after.Type
        << " region_size=" << after.RegionSize
        << std::dec << '\n';
    bool ok = true;
    if (accepted) {
        fail_stage(
            "reserved-mapping-producer-accepted");
        ok = false;
    }
    if (result_hr !=
        HRESULT_FROM_WIN32(ERROR_BAD_FORMAT)) {
        fail_hresult(
            "reserved-mapping-producer-result",
            result_hr);
        ok = false;
    }
    if (after.State != MEM_RESERVE ||
        after.Type != MEM_MAPPED ||
        after.RegionSize < required) {
        fail_stage(
            "reserved-mapping-view-committed",
            "reserved extent changed");
        ok = false;
    }
    if (!accepted &&
        result_hr ==
            HRESULT_FROM_WIN32(ERROR_BAD_FORMAT) &&
        after.State == MEM_RESERVE &&
        after.Type == MEM_MAPPED &&
        after.RegionSize >= required) {
        std::cout
            << "reserved_section_av_hypothesis="
               "NOT_REPRODUCED\n";
    }
    SetLastError(ERROR_SUCCESS);
    HANDLE still_present = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL,
        FALSE,
        name.c_str());
    const DWORD still_present_error = GetLastError();
    HandleGuard still_present_guard(still_present);
    if (!still_present) {
        fail_win32(
            "reserved-mapping-still-present",
            still_present_error);
        ok = false;
    }
    return ok ? 0 : 1;
}

static int existing_identity_unchanged() {
    OwnedMapping owned;
    if (const int setup = prepare_owned_mapping(&owned)) {
        return setup;
    }
    if (const int native =
            observe_native_existing_create(owned)) {
        return native;
    }

    bool second_ok = false;
    HRESULT second_hr = E_UNEXPECTED;
    IdentitySnapshot after_ensure;
    bool after_ensure_read = false;
    PublisherSnapshot during_second{};
    std::uint32_t first_index = 0;
    std::uint64_t first_word = 0;
    const bool first_publisher_known =
        sole_owned_publisher(
            owned.publisher_baseline,
            &first_index,
            &first_word);
    std::uint32_t second_index =
        kInvalidAnalysisPublisherSlot;
    std::uint64_t second_word = 0;
    {
        AnalysisProducer second;
        second_ok = second.ensure();
        second_hr = second.last_hr();
        after_ensure_read = read_identity_snapshot(
            owned.storage, &after_ensure);
        if (second_ok) {
            during_second =
                publisher_snapshot(owned.storage);
            std::size_t added = 0;
            for (std::size_t index = 0;
                    index < kAnalysisPublisherCapacity;
                    ++index) {
                if (boshiamy::analysis::
                        analysis_transport_detail::
                            publisher_state(
                                owned.publisher_baseline[index]) ==
                        AnalysisPublisherState::Free &&
                    boshiamy::analysis::
                        analysis_publisher_owner_state(
                            boshiamy::analysis::
                                analysis_transport_detail::
                                    publisher_state(
                                        during_second[index]))) {
                    ++added;
                    second_index =
                        static_cast<std::uint32_t>(index);
                    second_word = during_second[index];
                }
            }
            if (added != 1) {
                second_index =
                    kInvalidAnalysisPublisherSlot;
            }
        }
    }

    bool ok = true;
    if (!second_ok) {
        fail_hresult("second-producer-ensure", second_hr);
        ok = false;
    }
    if (!after_ensure_read) {
        fail_stage("identity-after-second-ensure");
        ok = false;
    } else if (!same_identity_snapshot(
            owned.baseline, after_ensure)) {
        fail_stage(
            "identity-after-second-ensure",
            "generation-or-fields-changed");
        ok = false;
    }
    std::vector<unsigned char> header_after;
    std::vector<unsigned char> security_after;
    if (!bytes_snapshot(
            &owned.storage->control,
            sizeof(owned.storage->control),
            &header_after) ||
        header_after != owned.header_baseline) {
        fail_stage(
            "header-after-second-ensure",
            "shared-control-changed");
        ok = false;
    }
    if (!security_snapshot(
            owned.observer.value,
            &security_after) ||
        security_after != owned.security_baseline) {
        fail_stage(
            "security-after-second-ensure",
            "descriptor-changed");
        ok = false;
    }
    if (!first_publisher_known ||
        second_index >= kAnalysisPublisherCapacity ||
        second_index == first_index ||
        during_second[first_index] != first_word ||
        during_second[second_index] != second_word) {
        fail_stage("second-publisher-slot-distinct");
        ok = false;
    }

    IdentitySnapshot after_destroy;
    if (!read_identity_snapshot(
            owned.storage, &after_destroy)) {
        fail_stage("identity-after-second-destroy");
        ok = false;
    } else if (!same_identity_snapshot(
            owned.baseline, after_destroy)) {
        fail_stage(
            "identity-after-second-destroy",
            "generation-or-fields-changed");
        ok = false;
    }
    const auto publisher_after_destroy =
        publisher_snapshot(owned.storage);
    if (!first_publisher_known ||
        second_index >= kAnalysisPublisherCapacity ||
        publisher_after_destroy[first_index] !=
            first_word ||
        boshiamy::analysis::analysis_transport_detail::
                publisher_state(
                    publisher_after_destroy[
                        second_index]) !=
            AnalysisPublisherState::Free) {
        fail_stage(
            "publisher-after-second-destroy",
            "first-or-second-slot-ownership-changed");
        ok = false;
    }
    if (!AnalysisQueue(owned.storage).identity_valid(
            owned.identity.process_id,
            owned.identity.process_creation,
            owned.identity.user_sid)) {
        fail_stage("mapping-after-second-destroy");
        ok = false;
    }
    if (!verify_reopened_mapping(
            owned,
            owned.baseline,
            owned.identity.process_creation)) {
        ok = false;
    }
    if (!owned.first.qualified() ||
        !owned.first.ensure()) {
        fail_stage("first-producer-live-after-second");
        ok = false;
    }
    return ok ? 0 : 1;
}

struct WrongIdentityState {
    std::uint64_t wrong_creation = 0;
    IdentitySnapshot baseline;
    std::vector<unsigned char> header;
    std::vector<unsigned char> security;
    PublisherSnapshot publishers{};
};

static int prepare_wrong_identity_state(
    OwnedMapping* owned,
    WrongIdentityState* state) {
    if (!owned || !state) return 1;
    if (const int setup = prepare_owned_mapping(owned)) {
        return setup;
    }
    if (const int native =
            observe_native_existing_create(*owned)) {
        return native;
    }
    if (owned->identity.process_creation ==
        (std::numeric_limits<std::uint64_t>::max)()) {
        std::cerr
            << "NOT_COVERED stage=wrong-creation-overflow\n";
        return kNotCovered;
    }

    state->wrong_creation =
        owned->identity.process_creation + 1;
    AnalysisQueue queue(owned->storage);
    if (!queue.publish_identity(
            owned->identity.process_id,
            state->wrong_creation,
            owned->identity.user_sid)) {
        fail_stage("publish-wrong-identity");
        return 1;
    }
    if (!read_identity_snapshot(
            owned->storage, &state->baseline)) {
        fail_stage("wrong-identity-snapshot");
        return 1;
    }
    if (state->baseline.generation ==
            owned->baseline.generation ||
        state->baseline.process_id !=
            owned->identity.process_id ||
        state->baseline.process_creation !=
            state->wrong_creation ||
        state->baseline.user_sid !=
            owned->identity.user_sid ||
        queue.identity_valid(
            owned->identity.process_id,
            owned->identity.process_creation,
            owned->identity.user_sid) ||
        !queue.identity_valid(
            owned->identity.process_id,
            state->wrong_creation,
            owned->identity.user_sid)) {
        fail_stage("wrong-identity-setup");
        return 1;
    }
    if (!bytes_snapshot(
            &owned->storage->control,
            sizeof(owned->storage->control),
            &state->header) ||
        !security_snapshot(
            owned->observer.value,
            &state->security)) {
        fail_stage("wrong-identity-baseline");
        return 1;
    }
    state->publishers =
        publisher_snapshot(owned->storage);
    return 0;
}

static int existing_wrong_identity() {
    OwnedMapping owned;
    WrongIdentityState wrong;
    if (const int setup =
            prepare_wrong_identity_state(
                &owned, &wrong)) {
        return setup;
    }
    AnalysisQueue queue(owned.storage);

    bool second_ok = false;
    HRESULT second_hr = E_UNEXPECTED;
    IdentitySnapshot after_ensure;
    bool after_ensure_read = false;
    {
        AnalysisProducer second;
        second_ok = second.ensure();
        second_hr = second.last_hr();
        after_ensure_read = read_identity_snapshot(
            owned.storage, &after_ensure);
    }

    bool ok = true;
    if (second_ok) {
        fail_hresult(
            "second-producer-wrong-identity-accepted",
            second_hr);
        ok = false;
    }
    if (second_hr !=
        HRESULT_FROM_WIN32(ERROR_BAD_FORMAT)) {
        fail_hresult(
            "second-producer-wrong-identity-result",
            second_hr);
        ok = false;
    }
    if (!after_ensure_read) {
        fail_stage("wrong-identity-after-second-ensure");
        ok = false;
    } else if (!same_identity_snapshot(
            wrong.baseline, after_ensure)) {
        fail_stage(
            "wrong-identity-after-second-ensure",
            "generation-or-fields-changed");
        ok = false;
    }
    std::vector<unsigned char> header_after_wrong;
    std::vector<unsigned char> security_after_wrong;
    if (!bytes_snapshot(
            &owned.storage->control,
            sizeof(owned.storage->control),
            &header_after_wrong) ||
        header_after_wrong != wrong.header) {
        fail_stage(
            "wrong-identity-header-changed",
            "second ensure wrote shared control");
        ok = false;
    }
    if (!security_snapshot(
            owned.observer.value,
            &security_after_wrong) ||
        security_after_wrong != wrong.security) {
        fail_stage(
            "wrong-identity-security-changed",
            "second ensure changed descriptor");
        ok = false;
    }
    if (publisher_snapshot(owned.storage) !=
        wrong.publishers) {
        fail_stage(
            "wrong-identity-slot-claimed",
            "second ensure claimed publisher slot");
        ok = false;
    }

    IdentitySnapshot after_destroy;
    if (!read_identity_snapshot(
            owned.storage, &after_destroy)) {
        fail_stage("wrong-identity-after-second-destroy");
        ok = false;
    } else if (!same_identity_snapshot(
            wrong.baseline, after_destroy)) {
        fail_stage(
            "wrong-identity-after-second-destroy",
            "generation-or-fields-changed");
        ok = false;
    }
    if (queue.identity_valid(
            owned.identity.process_id,
            owned.identity.process_creation,
            owned.identity.user_sid) ||
        !queue.identity_valid(
            owned.identity.process_id,
            wrong.wrong_creation,
            owned.identity.user_sid)) {
        fail_stage("wrong-identity-after-second-destroy");
        ok = false;
    }
    if (!verify_reopened_mapping(
            owned,
            wrong.baseline,
            wrong.wrong_creation)) {
        ok = false;
    }
    return ok ? 0 : 1;
}

static int collector_wrong_identity_last_hr() {
    OwnedMapping owned;
    WrongIdentityState wrong;
    if (const int setup =
            prepare_wrong_identity_state(
                &owned, &wrong)) {
        return setup;
    }

    AnalysisCollectorView collector(
        owned.identity.process_id,
        owned.identity.process_creation);
    const bool opened = collector.open();
    const HRESULT open_hr = collector.last_hr();
    std::cout
        << "collector_wrong_identity_result"
        << " opened="
        << static_cast<unsigned>(opened)
        << " hr=0x" << std::hex
        << static_cast<std::uint32_t>(open_hr)
        << std::dec << '\n';

    bool ok = true;
    if (opened) {
        fail_hresult(
            "collector-wrong-identity-opened",
            open_hr);
        ok = false;
    }
    if (open_hr !=
        HRESULT_FROM_WIN32(ERROR_BAD_FORMAT)) {
        fail_hresult(
            "collector-wrong-identity-last-hr",
            open_hr);
        ok = false;
    }

    IdentitySnapshot identity_after;
    if (!read_identity_snapshot(
            owned.storage, &identity_after)) {
        fail_stage(
            "collector-wrong-identity-snapshot");
        ok = false;
    } else if (!same_identity_snapshot(
            wrong.baseline, identity_after)) {
        fail_stage(
            "collector-wrong-identity-changed",
            "identity-generation-or-fields-changed");
        ok = false;
    }
    std::vector<unsigned char> header_after;
    std::vector<unsigned char> security_after;
    if (!bytes_snapshot(
            &owned.storage->control,
            sizeof(owned.storage->control),
            &header_after) ||
        header_after != wrong.header) {
        fail_stage(
            "collector-wrong-identity-header-changed");
        ok = false;
    }
    if (!security_snapshot(
            owned.observer.value,
            &security_after) ||
        security_after != wrong.security) {
        fail_stage(
            "collector-wrong-identity-security-changed");
        ok = false;
    }
    if (publisher_snapshot(owned.storage) !=
        wrong.publishers) {
        fail_stage(
            "collector-wrong-identity-slot-claimed");
        ok = false;
    }
    AnalysisQueue queue(owned.storage);
    if (queue.identity_valid(
            owned.identity.process_id,
            owned.identity.process_creation,
            owned.identity.user_sid) ||
        !queue.identity_valid(
            owned.identity.process_id,
            wrong.wrong_creation,
            owned.identity.user_sid)) {
        fail_stage(
            "collector-wrong-identity-after-open");
        ok = false;
    }
    if (!verify_reopened_mapping(
            owned,
            wrong.baseline,
            wrong.wrong_creation)) {
        ok = false;
    }
    return ok ? 0 : 1;
}

struct TestCase {
    const char* name;
    int (*run)();
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && (std::string(argv[1]) == "--os-proof" ||
                     std::string(argv[1]) == "--os-launch")) {
        return analysis_os_test::run(argc, argv);
    }
    constexpr TestCase tests[] = {
        {"pre-ensure-known-state",
            pre_ensure_known_state},
        {"producer-security-before-header",
            producer_security_before_header},
        {"collector-security-before-header",
            collector_security_before_header},
        {"existing-identity-unchanged",
            existing_identity_unchanged},
        {"existing-wrong-identity",
            existing_wrong_identity},
        {"reserved-section-producer-rejected",
            reserved_section_producer_rejected},
        {"collector-wrong-identity-last-hr",
            collector_wrong_identity_last_hr},
    };
    if (argc != 2) {
        std::cerr
            << "Usage: analysis_producer_mapping_tests "
               "<case>\n";
        return 2;
    }
    const std::string selected(argv[1]);
    for (const auto& test : tests) {
        if (selected != test.name) continue;
        const int result = test.run();
        if (result == 0) {
            std::cout
                << "analysis_producer_mapping_tests["
                << test.name << "]=passed\n";
        }
        return result;
    }
    std::cerr << "Unknown analysis producer mapping case: "
              << selected << '\n';
    return 2;
}
