#pragma once

#include "dual_architecture_transaction.hpp"

namespace boshiamy::installer::dev_host_migration {
namespace detail {
using installer::detail::first_failure;
inline bool others_equal(const ResourceStates& current, const ResourceStates& expected) {
    return std::equal(current.begin() + 1, current.end(), expected.begin() + 1);
}

/** 一次受觀察的 COM64 改動；改動前後都讀取全部資源，確認沒有動到其他項目。 */
struct Step {
    HRESULT result = S_OK;
    HRESULT read = S_OK;
    HRESULT logged = S_OK;
    bool announced = false;
    bool attempted = false;
    bool may_mutate = false;
    ResourceStates after{};
};
template <typename Verify>
Step change(Backend& backend, TransactionObserver* observer, TransactionMutation kind, const ResourceStates& expected,
            const ResourceState& target, const Verify& verify) {
    Step step;
    if (observer) step.logged = observer->before(Resource::com_x64, kind, expected[0], target);
    if (step.logged != S_OK) return step;
    step.announced = true;
    // 在 before() 之後才做完整比對，observer 的回呼無法繞過。
    step.read = installer::detail::read_all(backend, step.after);
    step.result = first_failure({step.read, step.after == expected ? S_OK : storage::conflict});
    if (step.result == S_OK) {
        step.attempted = true;
        const HRESULT status = kind == TransactionMutation::apply ? backend.apply(Resource::com_x64, target) :
            backend.restore(Resource::com_x64, target);
        step.may_mutate = SUCCEEDED(status) || backend.failure_may_have_mutated(Resource::com_x64, status);
        step.read = installer::detail::read_all(backend, step.after);
        step.result = first_failure({status, step.read, step.read == S_OK ? verify(step.after) : S_OK});
    }
    if (observer)
        step.logged = observer->after(Resource::com_x64, kind, step.result, step.read,
                                      step.read == S_OK ? &step.after[0] : nullptr, step.may_mutate);
    return step;
}

// 補償需要已驗證的完整目標，以及全部資源的最新比對。狀態不明或不屬於本程式時保留現況供明確的復原使用，絕不動其他資源。
inline LifecycleResult restore_verified(Backend& backend, const ResourceStates& before, const ResourceStates& written,
                                        TransactionObserver* observer, HRESULT operation) {
    const Step step = change(backend, observer, TransactionMutation::restore, written, before[0],
                             [&](const ResourceStates& after) { return after == before ? S_OK : storage::conflict; });
    return {operation, first_failure({step.logged, step.result})};
}
} // namespace detail

// 只改 COM64 登錄。套件的發布與驗證、完整的改動前狀態，以及最後的提交都由呼叫端負責；
// 不會改動共用資源、profile 或 COM32，也不接手 profile 或檢查系統匣。
inline LifecycleResult execute(Backend& backend, const InstallRequest& request, const ResourceStates& expected_before,
                               TransactionObserver* observer = nullptr) {
    using installer::detail::absolute_path;
    using installer::detail::same_path;
    if (request.include_machine_com_x64 || request.include_x86 || !request.x86_binary_path.empty() ||
        !request.expected_x86_path.empty() || request.owner.empty() || !absolute_path(request.expected_x64_path) ||
        !absolute_path(request.x64_binary_path) || same_path(request.expected_x64_path, request.x64_binary_path))
        return {E_INVALIDARG};
    if (expected_before[installer::detail::index(Resource::machine_com_x64)].present)
        return {HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)};
    const ResourceState& original = expected_before[0];
    if (!original.present || !original.created_by_lifecycle || original.owner != request.owner ||
        original.threading_model != L"Apartment" || !same_path(original.path, request.expected_x64_path) ||
        !expected_before[installer::detail::index(Resource::profile)].present)
        return {storage::conflict};
    ResourceStates current{};
    HRESULT status = installer::detail::read_all(backend, current);
    if (status == S_OK && current != expected_before) status = storage::conflict;
    if (status != S_OK) return {status, status};
    ResourceState target = original;
    target.path = request.x64_binary_path;
    if (observer) status = observer->begin(TransactionOperation::migrate_x64_dev_host, expected_before);
    if (status != S_OK) return {status};
    const detail::Step step = detail::change(
        backend, observer, TransactionMutation::apply, expected_before, target, [&](const ResourceStates& after) {
            return detail::others_equal(after, expected_before) ?
                backend.verify_applied(Resource::com_x64, target, after[0]) : storage::conflict;
        });
    if (!step.announced) return {step.logged};
    if (!step.attempted) return {step.result, detail::first_failure({step.logged, step.result})};
    // 讀回結果沒有記錄成功時 intent 可能仍未結案，不得再寫入。
    if (step.logged != S_OK) return {detail::first_failure({step.result, step.logged}), step.logged};
    if (step.read != S_OK) return {step.result, step.read};
    if (!detail::others_equal(step.after, expected_before)) return {step.result, storage::conflict};
    if (step.result != S_OK) {
        if (step.after[0] == original) return {step.result};
        // API 失敗不代表留下的部分內容屬於本程式；只有確定寫入的就是目標內容才還原。
        const HRESULT verified = step.may_mutate ?
            backend.verify_applied(Resource::com_x64, target, step.after[0]) : storage::conflict;
        if (verified != S_OK) return {step.result, verified};
        return detail::restore_verified(backend, expected_before, step.after, observer, step.result);
    }
    // 提交由 coordinator 負責，但離開這個階段前仍要確認整體狀態。
    status = installer::detail::read_all(backend, current);
    if (status == S_OK && current != step.after) status = storage::conflict;
    if (status == S_OK) status = backend.verify_applied(Resource::com_x64, target, current[0]);
    return {status, status};
}
} // namespace boshiamy::installer::dev_host_migration
