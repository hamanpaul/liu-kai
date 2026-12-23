#pragma once

#include "dual_architecture_transaction.hpp"

namespace boshiamy::installer::dev_host_migration {
namespace detail {
using installer::detail::first_failure;
using installer::detail::Mutation;
inline bool others_equal(const ResourceStates& current, const ResourceStates& expected) {
    return std::equal(current.begin() + 1, current.end(), expected.begin() + 1);
}

/** 一次受觀察的 COM64 改動；改動前後都讀取全部資源到 after，確認沒有動到其他項目。 */
inline Mutation change(Backend& backend, TransactionObserver* observer, TransactionMutation kind,
                       const ResourceStates& expected, const ResourceState& target, ResourceStates* after) {
    const auto others_unchanged = [&] { return others_equal(*after, expected) ? S_OK : kConflict; };
    return installer::detail::mutate(
        backend, observer, {Resource::com_x64, kind, expected[0], target}, [&](Resource) { return others_unchanged(); },
        [&](ResourceState* state) {
            const HRESULT status = installer::detail::read_all(backend, *after);
            *state = (*after)[0];
            return status;
        },
        [&](const ResourceState& observed) {
            if (others_unchanged() != S_OK) return kConflict;
            if (kind == TransactionMutation::restore) return observed == target ? S_OK : kConflict;
            return backend.verify_applied(Resource::com_x64, target, observed);
        });
}

// 補償需要已驗證的完整目標，以及全部資源的最新比對。狀態不明或不屬於本程式時保留現況供明確的復原使用，絕不動其他資源。
inline LifecycleResult restore_verified(Backend& backend, const ResourceStates& before, const ResourceStates& written,
                                        TransactionObserver* observer, HRESULT operation) {
    ResourceStates after{};
    const Mutation step = change(backend, observer, TransactionMutation::restore, written, before[0], &after);
    return {operation, first_failure({step.logged, step.result()})};
}
} // namespace detail

// 只改 COM64 登錄。套件的發布與驗證、完整的改動前狀態，以及最後的提交都由呼叫端負責；
// 不會改動共用資源、profile 或 COM32，也不接手 profile 或檢查系統匣。
inline LifecycleResult execute(Backend& backend, const InstallRequest& request, const ResourceStates& expected_before,
                               TransactionObserver* observer = nullptr) {
    using namespace installer::detail;
    return lifecycle([&]() -> LifecycleResult {
        demand_that(!request.include_machine_com_x64 && !request.include_x86 && request.x86_binary_path.empty() &&
                        request.expected_x86_path.empty() && !request.owner.empty() &&
                        absolute_path(request.expected_x64_path) && absolute_path(request.x64_binary_path) &&
                        !same_path(request.expected_x64_path, request.x64_binary_path),
                    E_INVALIDARG);
        demand_that(!expected_before[index(Resource::machine_com_x64)].present, kUnsupported);
        const ResourceState& original = expected_before[0];
        demand_that(original.present && original.created_by_lifecycle && original.owner == request.owner &&
                        original.threading_model == L"Apartment" &&
                        same_path(original.path, request.expected_x64_path) &&
                        expected_before[index(Resource::profile)].present,
                    kConflict);
        HRESULT status = verify_unchanged(backend, expected_before);
        if (status != S_OK) return {status, status};
        ResourceState target = original;
        target.path = request.x64_binary_path;
        if (observer) demand(observer->begin(TransactionOperation::migrate_x64_dev_host, expected_before));
        ResourceStates after{};
        const Mutation step =
            detail::change(backend, observer, TransactionMutation::apply, expected_before, target, &after);
        const HRESULT result = step.result();
        if (!step.announced) return {result};
        if (!step.attempted) return {result, first_failure({step.logged, result})};
        // 讀回結果沒有記錄成功時 intent 可能仍未結案，不得再寫入。
        if (step.logged != S_OK) return {first_failure({result, step.logged}), step.logged};
        if (step.read != S_OK) return {result, step.read};
        if (!detail::others_equal(after, expected_before)) return {result, kConflict};
        if (result != S_OK) {
            if (after[0] == original) return {result};
            // API 失敗不代表留下的部分內容屬於本程式；只有確定寫入的就是目標內容才還原。
            const HRESULT verified = step.may_mutate ? backend.verify_applied(Resource::com_x64, target, after[0]) :
                kConflict;
            if (verified != S_OK) return {result, verified};
            return detail::restore_verified(backend, expected_before, after, observer, result);
        }
        // 提交由 coordinator 負責，但離開這個階段前仍要確認整體狀態。
        status = verify_unchanged(backend, after);
        if (status == S_OK) status = backend.verify_applied(Resource::com_x64, target, after[0]);
        return {status, status};
    });
}
} // namespace boshiamy::installer::dev_host_migration
