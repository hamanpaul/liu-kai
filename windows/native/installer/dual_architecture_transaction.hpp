#ifndef LIUKAI_INSTALLER_DUAL_ARCHITECTURE_TRANSACTION_HPP
#define LIUKAI_INSTALLER_DUAL_ARCHITECTURE_TRANSACTION_HPP

#include "storage.hpp"
#include <algorithm>
#include <functional>
#include <initializer_list>
#include <optional>

namespace boshiamy::installer {

// x86 與 x64 的 TSF 用戶端共用 profile 與各項類別；COM 登錄則分屬不同的登錄檢視，必須分開處理。
enum class Resource : size_t {
    com_x64 = 0,
    com_x86 = 1,
    profile = 2,
    keyboard_category = 3,
    system_tray_category = 4,
    ui_element_category = 5,
    machine_com_x64 = 6,
    count = 7
};

struct ResourceState {
    bool present = false;
    bool created_by_lifecycle = false;
    std::wstring owner;
    std::wstring path;
    std::wstring threading_model;
    // 各後端自己的內容，讓快照與還原保留自訂的中繼資料。
    std::vector<unsigned char> private_data;
    bool operator==(const ResourceState& other) const {
        return present == other.present && created_by_lifecycle == other.created_by_lifecycle &&
            owner == other.owner && path == other.path && threading_model == other.threading_model &&
            private_data == other.private_data;
    }
    bool operator!=(const ResourceState& other) const { return !(*this == other); }
};
using ResourceStates = std::array<ResourceState, static_cast<size_t>(Resource::count)>;

struct InstallRequest {
    std::wstring owner;
    std::wstring x64_binary_path;
    std::wstring x86_binary_path;
    std::wstring icon_path;
    std::wstring expected_x86_path;
    std::wstring expected_x64_path;
    bool include_x86 = true;
    // 明確指定才同時管理 HKCU64 與 HKLM64，且只限 x64。
    bool include_machine_com_x64 = false;
    // 空的 expected 路徑代表 COM 登錄必須還不存在；沒有設定時接受同一個擁有者的任何舊路徑。
    bool refuse_unexpected_com = false;
};

struct LifecycleResult {
    HRESULT operation = S_OK;
    HRESULT cleanup = S_OK;
};
/** 執行 body；demand 中止時還沒有改動任何東西，因此 cleanup 是 S_OK。 */
template <class Body> LifecycleResult lifecycle(Body&& body) {
    try {
        return body();
    } catch (const Refusal& refusal) {
        return {refusal.status};
    }
}

enum class TransactionOperation { install_or_repair, uninstall, repair_profile_display, migrate_x64_dev_host };
enum class TransactionMutation { apply, restore };

class Backend {
public:
    virtual ~Backend() = default;
    // 三者都必須操作指定的那一個架構或共用資源。apply 必須保留 ResourceState 沒有涵蓋的中繼資料；
    // restore 必須還原完整快照，包括「不存在」與不透明內容。
    virtual HRESULT read(Resource resource, ResourceState* state) = 0;
    virtual HRESULT apply(Resource resource, const ResourceState& desired) = 0;
    virtual HRESULT restore(Resource resource, const ResourceState& snapshot) = 0;
    // 預設只比對後端擁有的欄位。帶有不透明回復資料的後端可以改為驗證寫入後的投影，但還原與比對仍用原始內容。
    virtual HRESULT verify_applied(Resource, const ResourceState& desired, const ResourceState& observed) const {
        return desired == observed ? S_OK : kConflict;
    }
    // 寫進日誌的 apply 投影；完整快照、比對與還原仍使用原始內容。
    virtual HRESULT project_apply_state(Resource, const ResourceState& state, ResourceState* out) const {
        if (!out) return E_POINTER;
        *out = state;
        return S_OK;
    }
    // 只讀檢查可還原快照沒有涵蓋的平台狀態，例如 TSF profile 的能力。
    virtual HRESULT verify_install_health() { return S_OK; }
    virtual HRESULT validate_install(const InstallRequest&) { return S_OK; }
    virtual HRESULT prepare_apply_targets(TransactionOperation, const InstallRequest&, const ResourceStates&,
                                          ResourceStates* desired) {
        return desired ? S_OK : E_POINTER;
    }
    virtual bool failure_may_have_mutated(Resource, HRESULT) const { return true; }
};

// 每次改動前 before() 必須成功；after() 收到獨立讀回的結果。還有未結案的 intent 時必須拒絕後續改動。
class TransactionObserver {
public:
    virtual ~TransactionObserver() = default;
    virtual HRESULT begin(TransactionOperation operation, const ResourceStates& pre_state) = 0;
    virtual HRESULT before(Resource resource, TransactionMutation mutation, const ResourceState& expected,
                           const ResourceState& desired) = 0;
    virtual HRESULT after(Resource resource, TransactionMutation mutation, HRESULT operation_status,
                          HRESULT readback_status, const ResourceState* observed,
                          bool mutation_may_have_occurred) = 0;
    // 只由 coordinator 在最後讀回之後呼叫，讓持久化的 observer 寫入提交紀錄。
    virtual HRESULT commit(const ResourceStates&) { return S_OK; }
};

namespace detail {
using MutationGuard = std::function<HRESULT(Resource)>;
constexpr size_t index(Resource resource) { return static_cast<size_t>(resource); }
constexpr bool shared(Resource resource) {
    return resource >= Resource::profile && resource <= Resource::ui_element_category;
}

inline HRESULT first_failure(std::initializer_list<HRESULT> results) {
    const auto found = std::find_if(results.begin(), results.end(), [](HRESULT result) { return result != S_OK; });
    return found == results.end() ? S_OK : *found;
}
inline bool same_path(const std::wstring& left, const std::wstring& right) {
    return left.size() == right.size() && _wcsicmp(left.c_str(), right.c_str()) == 0;
}
inline bool absolute_path(const std::wstring& path) {
    return path.find(L'\0') == path.npos && std::filesystem::path(path).is_absolute();
}
inline HRESULT read_all(Backend& backend, ResourceStates& states) {
    for (size_t i = 0; i < states.size(); ++i) {
        states[i] = {};
        const HRESULT status = backend.read(static_cast<Resource>(i), &states[i]);
        if (status != S_OK) return status;
    }
    return S_OK;
}
/** 全部資源仍與 expected 完全相同。 */
inline HRESULT verify_unchanged(Backend& backend, const ResourceStates& expected) {
    ResourceStates current{};
    const HRESULT status = read_all(backend, current);
    return status == S_OK && current != expected ? kConflict : status;
}

inline void demand_ownership(const ResourceState& state, const std::wstring& owner, const std::wstring& expected_path,
                             const std::wstring& desired_path) {
    const bool known_path = expected_path.empty() || same_path(state.path, expected_path) ||
        same_path(state.path, desired_path);
    const bool owned = state.owner == owner && known_path && state.threading_model == L"Apartment";
    demand_that(!state.present || owned, kForeignOwner);
}
/** 沒有指定舊路徑時，只接受不存在，或重試時已經指向同一個目標的登錄；絕不換掉另一個既有的 DLL。 */
inline void demand_expected_com(const InstallRequest& request, Resource resource, const ResourceState& current) {
    const bool x86 = resource == Resource::com_x86;
    const std::wstring& expected = x86 ? request.expected_x86_path : request.expected_x64_path;
    const std::wstring& desired = x86 ? request.x86_binary_path : request.x64_binary_path;
    const bool ours = current.owner == request.owner && same_path(current.path, desired);
    demand_that(!current.present || !expected.empty() || ours, kConflict);
}
inline void demand_machine_com_policy(const InstallRequest& request) {
    const bool valid = !request.include_x86 &&
        (request.expected_x64_path.empty() || absolute_path(request.expected_x64_path));
    demand_that(!request.include_machine_com_x64 || valid, E_INVALIDARG);
}
// 機器範圍不會只憑擁有者名稱就接手既有的 COM 登錄；平台後端還會驗證帳號與安裝目錄的綁定。
inline void demand_machine_com_prestate(const InstallRequest& request, const ResourceStates& before) {
    if (!request.include_machine_com_x64) {
        demand_that(!before[index(Resource::machine_com_x64)].present, kUnsupported);
        return;
    }
    const std::wstring& binary = request.x64_binary_path;
    const std::wstring& expected = request.expected_x64_path.empty() ? binary : request.expected_x64_path;
    for (const Resource resource : {Resource::com_x64, Resource::machine_com_x64}) {
        const ResourceState& current = before[index(resource)];
        demand_that(!current.present || current.created_by_lifecycle, kForeignOwner);
        demand_ownership(current, request.owner, expected, binary);
    }
}

/** 一次受觀察的改動。logged 不是 S_OK 時 intent 仍未結案，之後不得再改動任何資源，包括回復。 */
struct Mutation {
    HRESULT status = S_OK;
    HRESULT read = S_OK;
    HRESULT verified = S_OK;
    HRESULT logged = S_OK;
    bool announced = false;
    bool attempted = false;
    bool may_mutate = false;
    std::optional<ResourceState> observed;

    HRESULT result() const { return first_failure({status, read, verified}); }
};
struct Change {
    Resource resource;
    TransactionMutation kind;
    const ResourceState& expected;
    const ResourceState& target;
};
/** read 讀回目前狀態；guard 在改動前一刻、verify 在寫入成功並讀回之後，各做額外的確認。 */
template <typename Read, typename Verify>
Mutation mutate(Backend& backend, TransactionObserver* observer, const Change& change, const MutationGuard& guard,
                const Read& read, const Verify& verify) {
    const auto& [resource, kind, expected, target] = change;
    Mutation result;
    const auto read_back = [&] {
        ResourceState state;
        result.read = read(&state);
        result.observed.reset();
        if (result.read == S_OK) result.observed = std::move(state);
    };
    if (observer) result.status = observer->before(resource, kind, expected, target);
    if (result.status != S_OK) return result;
    result.announced = true;
    // 在 before() 之後才比對現況，observer 的回呼無法繞過。
    read_back();
    if (!result.observed) result.status = result.read;
    else if (*result.observed != expected) result.status = kConflict;
    else if (guard) result.status = guard(resource);
    if (result.status == S_OK) {
        result.attempted = true;
        result.status = kind == TransactionMutation::apply ? backend.apply(resource, target) :
            backend.restore(resource, target);
        read_back();
        result.may_mutate = SUCCEEDED(result.status) || backend.failure_may_have_mutated(resource, result.status);
        if (result.status == S_OK && result.observed) result.verified = verify(*result.observed);
    }
    if (observer)
        result.logged = observer->after(resource, kind, result.result(), result.read,
                                        result.observed ? &*result.observed : nullptr, result.may_mutate);
    return result;
}
/** 只讀取並改動一項資源。 */
inline Mutation mutate(Backend& backend, TransactionObserver* observer, const Change& change,
                       const MutationGuard& guard = {}) {
    return mutate(
        backend, observer, change, guard, [&](ResourceState* state) { return backend.read(change.resource, state); },
        [&](const ResourceState& observed) {
            return change.kind == TransactionMutation::restore ? S_OK :
                backend.verify_applied(change.resource, change.target, observed);
        });
}

inline HRESULT rollback(Backend& backend, const ResourceStates& before, const std::vector<Resource>& touched,
                        TransactionObserver* observer, const ResourceStates& current) {
    HRESULT cleanup = S_OK;
    for (auto it = touched.rbegin(); it != touched.rend(); ++it) {
        const ResourceState& target = before[index(*it)];
        if (!observer) {
            cleanup = first_failure({cleanup, backend.restore(*it, target)});
            continue;
        }
        const ResourceState& expected = current[index(*it)];
        if (expected == target) continue;
        const Mutation result = mutate(backend, observer, {*it, TransactionMutation::restore, expected, target});
        cleanup = first_failure({cleanup, result.logged, result.read});
        if (!result.attempted) cleanup = first_failure({cleanup, result.status});
        // API 可能在完成還原後仍回報失敗；讀回內容正確就足以證明已復原。
        else if (result.observed && *result.observed != target)
            cleanup = first_failure({cleanup, result.status, kConflict});
        else if (SUCCEEDED(result.status)) cleanup = first_failure({cleanup, result.status});
        if (result.logged != S_OK || !result.announced || (result.attempted && !result.observed)) break;
    }
    return cleanup;
}

inline LifecycleResult apply_transaction(Backend& backend, const ResourceStates& before,
                                         const ResourceStates& desired, const std::vector<Resource>& order,
                                         TransactionObserver* observer = nullptr,
                                         TransactionOperation operation = TransactionOperation::install_or_repair,
                                         const MutationGuard& guard = {}) {
    HRESULT status = observer ? observer->begin(operation, before) : S_OK;
    if (status != S_OK) return {status, S_OK};
    std::vector<Resource> touched;
    ResourceStates current = before;
    HRESULT cleanup = S_OK;
    for (const Resource resource : order) {
        const ResourceState expected = current[index(resource)];
        const ResourceState& target = desired[index(resource)];
        if (expected == target) continue;
        if (!observer) {
            status = guard ? guard(resource) : S_OK;
            if (status != S_OK) break;
            status = backend.apply(resource, target);
            // 平台後端可能在回報錯誤前已寫入一部分，因此失敗的資源也要一併回復。
            if (status == S_OK || backend.failure_may_have_mutated(resource, status)) touched.push_back(resource);
            if (status != S_OK) break;
            continue;
        }
        const Mutation result =
            mutate(backend, observer, {resource, TransactionMutation::apply, expected, target}, guard);
        if (result.logged != S_OK) return {first_failure({result.status, result.logged}), result.logged};
        if (result.observed) current[index(resource)] = *result.observed;
        if (result.status == S_OK && result.observed && SUCCEEDED(result.verified)) {
            touched.push_back(resource);
            continue;
        }
        status = result.result();
        // 狀態不明，或與要求寫入的內容不符時，保留現況而不回復這項資源。
        cleanup = first_failure({result.read, result.verified});
        if (result.attempted && result.status != S_OK && result.observed && *result.observed != expected) {
            if (result.may_mutate) touched.push_back(resource);
            else cleanup = kConflict;
        }
        break;
    }
    if (status == S_OK && (operation == TransactionOperation::install_or_repair ||
                           operation == TransactionOperation::repair_profile_display))
        status = backend.verify_install_health();
    if (status == S_OK) return {};
    const HRESULT restored = rollback(backend, before, touched, observer, current);
    return {status, first_failure({cleanup, restored})};
}

inline std::vector<Resource> transaction_order(const InstallRequest& request, std::vector<Resource> shared) {
    if (request.include_x86) shared.insert(shared.begin(), Resource::com_x86);
    if (request.include_machine_com_x64) shared.insert(shared.begin(), Resource::machine_com_x64);
    shared.insert(shared.begin(), Resource::com_x64);
    return shared;
}
} // namespace detail

inline LifecycleResult install_or_repair(Backend& backend, const InstallRequest& request,
                                         TransactionObserver* observer = nullptr) {
    using namespace detail;
    return lifecycle([&] {
        demand_that(!request.owner.empty() && absolute_path(request.x64_binary_path) &&
                        absolute_path(request.icon_path) &&
                        (!request.include_x86 || absolute_path(request.x86_binary_path)),
                    E_INVALIDARG);
        demand_machine_com_policy(request);
        demand_success(backend.validate_install(request));
        ResourceStates before{};
        demand(read_all(backend, before));
        for (const Resource resource : {Resource::com_x64, Resource::com_x86})
            if (request.refuse_unexpected_com) demand_expected_com(request, resource, before[index(resource)]);
        demand_machine_com_prestate(request, before);
        demand_ownership(before[index(Resource::com_x64)], request.owner, request.expected_x64_path,
                         request.x64_binary_path);
        if (request.include_x86)
            demand_ownership(before[index(Resource::com_x86)], request.owner, request.expected_x86_path,
                             request.x86_binary_path);
        ResourceStates desired = before;
        const auto order = transaction_order(request, {Resource::profile, Resource::keyboard_category,
                                                       Resource::system_tray_category, Resource::ui_element_category});
        for (const Resource resource : order) {
            ResourceState& target = desired[index(resource)];
            demand_that(!shared(resource) || !target.present || target.owner == request.owner, kForeignOwner);
            target.created_by_lifecycle = target.created_by_lifecycle || !target.present;
            target.present = true;
            target.owner = request.owner;
            if (!shared(resource)) {
                target.path = resource == Resource::com_x86 ? request.x86_binary_path : request.x64_binary_path;
                target.threading_model = L"Apartment";
            } else if (resource == Resource::profile && target.created_by_lifecycle) {
                // 只有本安裝程式建立並追蹤的 profile 可以安全更新；借用的舊 profile 可能有後端無法列舉的設定。
                target.path = request.icon_path;
            }
        }
        demand(backend.prepare_apply_targets(TransactionOperation::install_or_repair, request, before, &desired));
        return apply_transaction(backend, before, desired, order, observer);
    });
}

inline LifecycleResult uninstall(Backend& backend, const InstallRequest& request,
                                 TransactionObserver* observer = nullptr) {
    using namespace detail;
    return lifecycle([&] {
        demand_that(!request.owner.empty() && absolute_path(request.expected_x64_path) &&
                        (request.include_x86 ? absolute_path(request.expected_x86_path) :
                                               request.expected_x86_path.empty()),
                    E_INVALIDARG);
        demand_machine_com_policy(request);
        ResourceStates before{};
        demand(read_all(backend, before));
        // 解除安裝只看已記錄的安裝路徑，不看安裝目標。
        InstallRequest installed = request;
        installed.x64_binary_path = request.expected_x64_path;
        const ResourceState& x86 = before[index(Resource::com_x86)];
        demand_machine_com_prestate(installed, before);
        demand_ownership(before[index(Resource::com_x64)], request.owner, request.expected_x64_path,
                         request.expected_x64_path);
        if (request.include_x86)
            demand_ownership(x86, request.owner, request.expected_x86_path, request.expected_x86_path);
        ResourceStates desired = before;
        // 共用的 TSF 狀態要等兩個架構的 COM 都移除後才移除；借用的共用狀態維持不變。
        const bool still_shared = !request.include_x86 && x86.present;
        const auto order = transaction_order(request, {Resource::ui_element_category, Resource::keyboard_category,
                                                       Resource::system_tray_category, Resource::profile});
        for (const Resource resource : order) {
            const ResourceState& current = before[index(resource)];
            const bool foreign = current.present && current.owner != request.owner;
            demand_that(!shared(resource) || !foreign || !request.include_x86, kForeignOwner);
            if (!shared(resource) || (current.created_by_lifecycle && !foreign && !still_shared))
                desired[index(resource)].present = false;
        }
        if (request.include_machine_com_x64)
            for (size_t i = 0; i < desired.size(); ++i)
                if (before[i].present && !desired[i].present) desired[i] = {};
        demand(backend.prepare_apply_targets(TransactionOperation::uninstall, request, before, &desired));
        // 只解除 x64 時，移除共用資源前再確認 x86 沒有在期間登錄。
        const MutationGuard x86_unchanged = [&](Resource resource) -> HRESULT {
            ResourceState current;
            if (request.include_x86 || still_shared || !shared(resource)) return S_OK;
            const HRESULT read = backend.read(Resource::com_x86, &current);
            return read != S_OK || current == x86 ? read : kConflict;
        };
        return apply_transaction(backend, before, desired, order, observer, TransactionOperation::uninstall,
                                 x86_unchanged);
    });
}

inline LifecycleResult install_or_repair(Backend& backend, const InstallRequest& request,
                                         TransactionObserver& observer) {
    return install_or_repair(backend, request, &observer);
}
inline LifecycleResult uninstall(Backend& backend, const InstallRequest& request, TransactionObserver& observer) {
    return uninstall(backend, request, &observer);
}
} // namespace boshiamy::installer
#endif
