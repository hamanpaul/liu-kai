#pragma once
#include "../installer/dual_architecture_transaction.hpp"
#include "../installer/durable_transaction_observer.hpp"
#include "journal-checks.hpp"
#include <cstring>

namespace boshiamy::installer::msi_registration {
namespace fs = std::filesystem;
namespace snapshot = durable_snapshot;
using namespace msi_journal;

inline const ResourceStates kAbsent{};
using ResourceOrder = std::array<Resource, 6>;
inline constexpr ResourceOrder kInstallOrder{
    Resource::com_x64, Resource::machine_com_x64, Resource::profile,
    Resource::keyboard_category, Resource::system_tray_category, Resource::ui_element_category};
inline constexpr ResourceOrder kRemovalOrder{
    Resource::com_x64, Resource::machine_com_x64, Resource::ui_element_category,
    Resource::keyboard_category, Resource::system_tray_category, Resource::profile};

inline std::wstring tsf_path(const Identity& identity) {
    const fs::path versions = fs::path(identity.install_root) / L"versions";
    return (versions / fs::path(identity.package_version) / L"x64" / L"BoshiamyTsf.dll").wstring();
}
inline std::wstring branding_path(const Identity& identity) {
    return (fs::path(identity.install_root) / L"shared" / L"branding.dll").wstring();
}
inline durable_observer::ApplyProjection projection(Backend& backend) {
    return [&backend](Resource resource, const ResourceState& state, ResourceState* out) {
        return backend.project_apply_state(resource, state, out);
    };
}
inline bool machine_request(const InstallRequest& request) {
    return request.owner == L"LiuKai-TSF-v1" && !request.include_x86 && request.include_machine_com_x64;
}
inline bool valid_installation(const Identity& identity) {
    return identity.schema_version == 3 && identity.owner == "LiuKai-TSF-v1" &&
        durable_journal::detail::valid_identity(identity);
}
/** 兩份帳本描述同一次安裝，但各有自己的權杖。 */
inline bool same_installation(const Identity& left, const Identity& right) {
    return valid_installation(left) && valid_installation(right) && left.package_version == right.package_version &&
        left.package_manifest_sha256 == right.package_manifest_sha256 &&
        durable_journal::detail::same_path(left.install_root, right.install_root) && left.token != right.token;
}

/** 呼叫端須持有生命週期鎖，並先建立受保護的帳本目錄；兩種儲存都拒絕非預期路徑，也不覆寫既有檔案。 */
struct Ledger {
    fs::path root;
    Store log;
    snapshot::Store initial, final;
    explicit Ledger(const Identity& identity)
        : root(identity.storage_root), log(root / L"transaction.journal", identity, root),
          initial(root / L"transaction.snapshot", identity, root),
          final(root / L"transaction.final.snapshot", identity, root) {}
};

/** 交易看到的操作與初始狀態必須正好符合預期，才讓 inner 開始記錄；提交一律直接交給 inner。 */
class ExactStartObserver final : public TransactionObserver {
    TransactionObserver& inner_;
    TransactionOperation operation_;
    const ResourceStates& expected_;
    HRESULT mismatch_;
public:
    ExactStartObserver(TransactionObserver& inner, TransactionOperation operation, const ResourceStates& expected,
                       HRESULT mismatch)
        : inner_(inner), operation_(operation), expected_(expected), mismatch_(mismatch) {}
    HRESULT begin(TransactionOperation operation, const ResourceStates& state) override {
        return operation == operation_ && state == expected_ ? inner_.begin(operation, state) : mismatch_;
    }
    HRESULT before(Resource resource, TransactionMutation mutation, const ResourceState& expected,
                   const ResourceState& desired) override {
        return inner_.before(resource, mutation, expected, desired);
    }
    HRESULT after(Resource resource, TransactionMutation mutation, HRESULT operation, HRESULT readback,
                  const ResourceState* observed, bool mutated) override {
        return inner_.after(resource, mutation, operation, readback, observed, mutated);
    }
};
/** 首次安裝連看似自己的既有狀態都拒絕：不是 MSI 建立的，復原時就無法保證還原。 */
inline ExactStartObserver fresh_start(TransactionObserver& inner) {
    return {inner, TransactionOperation::install_or_repair, kAbsent, HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)};
}

/** 交易成功後讀回實際狀態；符合 expected（若有）才寫最終快照並提交。 */
inline LifecycleResult commit_readback(Backend& backend, const LifecycleResult& result, TransactionObserver& observer,
                                       const ResourceStates* expected, snapshot::Store* final = nullptr) {
    if (result.operation != S_OK || result.cleanup != S_OK) return result;
    ResourceStates after{};
    HRESULT status = detail::read_all(backend, after);
    if (status == S_OK && expected && after != *expected) status = kMismatch;
    if (status == S_OK && final) status = final->create(after);
    if (status == S_OK) status = observer.commit(after);
    return {status, status};
}

/** observer 必須可耐久保存；這裡不實作 MSI 復原。 */
inline LifecycleResult install_fresh(Backend& backend, const InstallRequest& request, TransactionObserver& observer,
                                     snapshot::Store* final = nullptr) {
    if (!machine_request(request) || !request.expected_x64_path.empty() || !request.expected_x86_path.empty())
        return {E_INVALIDARG, S_OK};
    auto guard = fresh_start(observer);
    return commit_readback(backend, install_or_repair(backend, request, &guard), observer, nullptr, final);
}
inline LifecycleResult install_fresh_durable(Backend& backend, const InstallRequest& request,
                                             const Identity& identity) {
    if (!valid_installation(identity) || !detail::same_path(tsf_path(identity), request.x64_binary_path) ||
        !detail::same_path(branding_path(identity), request.icon_path)) return {E_INVALIDARG, S_OK};
    Ledger ledger(identity);
    durable_observer::Observer observer(ledger.log, ledger.initial, identity, projection(backend));
    return install_fresh(backend, request, observer, &ledger.final);
}

/** 完整的交易：初始狀態擷取、六個都成功的步驟與提交，且每步的指紋正是 before、after 套用投影後的結果。 */
inline HRESULT verify_steps(const Backend& backend, const Identity& identity, const Document& document,
                            const ResourceOrder& order, const ResourceStates& before, const ResourceStates& after) {
    namespace observer = durable_observer::detail;
    const Event* event = document.events.data();
    for (const Resource resource : order) {
        event += 2;
        if (!succeeded(event, observer::resource_name(resource), "apply")) return kInvalidData;
        const auto& old = before[detail::index(resource)];
        ResourceState prior = old, projected;
        std::string prior_hash, projected_hash;
        // 只有機器層級 COM 的初始狀態也經過投影。
        if ((resource == Resource::machine_com_x64 && backend.project_apply_state(resource, old, &prior) != S_OK) ||
            backend.project_apply_state(resource, after[detail::index(resource)], &projected) != S_OK ||
            !observer::fingerprint_state(identity, resource, prior, &prior_hash, false) ||
            !observer::fingerprint_state(identity, resource, projected, &projected_hash, false) ||
            prior_hash != event->intent.expected_before_fingerprint ||
            projected_hash != event->intent.desired_fingerprint) return kMismatch;
    }
    return S_OK;
}
inline bool captured(const Document& document, const char* action, const std::string& hash) {
    return succeeded(document.events.data(), "prestate", action) &&
        document.events[0].intent.desired_fingerprint == hash;
}
inline HRESULT verify_commit(const Identity& identity, const Document& document, const ResourceStates& state) {
    std::string image;
    snapshot::detail::encode(identity, state, &image);
    return storage::sha256_bytes(image) == document.events.back().commit_fingerprint ? S_OK : kMismatch;
}

/** 使用者可自行開關設定檔，比對前先清掉尾端 LSU1 標記後的兩個 0/1 旗標。 */
inline ResourceStates without_user_state(ResourceStates states) {
    auto& profile = states[detail::index(Resource::profile)];
    auto& data = profile.private_data;
    if (!profile.present || data.size() < 6) return states;
    auto* tail = &data[data.size() - 6];
    if (std::memcmp(tail, "LSU1", 4) == 0 && tail[4] <= 1 && tail[5] <= 1) tail[4] = tail[5] = 0;
    return states;
}

/** 以快照、日誌與登記現況驗證已完成的首次安裝；observed 可用移除前的快照代替現況。不寫入任何東西。 */
inline HRESULT inspect_committed_fresh(Backend& backend, const Identity& identity, ResourceStates* verified = nullptr,
                                       const ResourceStates* observed = nullptr) {
    if (!valid_installation(identity)) return E_INVALIDARG;
    const Ledger ledger(identity);
    Document document;
    ResourceStates before{}, current{}, recorded{};
    std::string hash;
    if (!read_completed(ledger.log, identity, 15, &document) || ledger.initial.read(identity, &before, &hash) != S_OK ||
        ledger.final.read(identity, &recorded) != S_OK) return kInvalidData;
    if (before != kAbsent) return kMismatch;
    if (!captured(document, "capture-install-or-repair", hash)) return kInvalidData;
    HRESULT status = observed ? S_OK : detail::read_all(backend, current);
    if (observed) current = *observed;
    if (status == S_OK && (current[detail::index(Resource::com_x86)] != ResourceState{} ||
                           without_user_state(current) != without_user_state(recorded))) status = kMismatch;
    if (status == S_OK) status = verify_steps(backend, identity, document, kInstallOrder, before, current);
    if (status == S_OK) status = verify_commit(identity, document, recorded);
    if (status == S_OK && verified) *verified = current;
    return status;
}

/** rollback 是另一個受保護的空帳本；狀態不完整或已變更時一律失敗。 */
inline LifecycleResult rollback_committed_fresh(Backend& backend, const InstallRequest& request,
                                                const Identity& installed, const Identity& rollback) {
    if (!same_installation(installed, rollback) || !machine_request(request) ||
        !detail::same_path(request.expected_x64_path, tsf_path(installed))) return {E_INVALIDARG, S_OK};
    ResourceStates verified{};
    const HRESULT status = inspect_committed_fresh(backend, installed, &verified);
    if (status != S_OK) return {status, S_OK};
    Ledger ledger(rollback);
    durable_observer::Observer durable(ledger.log, ledger.initial, rollback, projection(backend));
    ExactStartObserver observer(durable, TransactionOperation::uninstall, verified, kMismatch);
    return commit_readback(backend, uninstall(backend, request, &observer), durable, &kAbsent);
}

/** 以後端會比對現況的還原路徑，寫回當初擷取的完整狀態。 */
class ExactRestoreBackend final : public Backend {
    Backend& platform_;
public:
    explicit ExactRestoreBackend(Backend& platform) : platform_(platform) {}
    HRESULT read(Resource resource, ResourceState* out) override { return platform_.read(resource, out); }
    HRESULT apply(Resource resource, const ResourceState& target) override { return restore(resource, target); }
    HRESULT restore(Resource resource, const ResourceState& target) override {
        return platform_.restore(resource, target);
    }
    HRESULT verify_install_health() override { return platform_.verify_install_health(); }
    bool failure_may_have_mutated(Resource resource, HRESULT status) const override {
        return platform_.failure_may_have_mutated(resource, status);
    }
};

inline HRESULT inspect_committed_removal(Backend& backend, const Identity& installed, const Identity& removed,
                                         ResourceStates* original) {
    if (!original || !same_installation(installed, removed)) return E_INVALIDARG;
    const Ledger ledger(removed);
    Document document;
    ResourceStates initial{}, current{};
    std::string hash;
    if (!read_completed(ledger.log, removed, 15, &document) || ledger.initial.read(removed, &initial, &hash) != S_OK)
        return kInvalidData;
    HRESULT status = inspect_committed_fresh(backend, installed, nullptr, &initial);
    if (status == S_OK && !captured(document, "capture-uninstall", hash)) status = kInvalidData;
    if (status == S_OK) status = verify_steps(backend, removed, document, kRemovalOrder, initial, kAbsent);
    if (status == S_OK) status = detail::read_all(backend, current);
    if (status == S_OK && current != kAbsent) status = kMismatch;
    if (status == S_OK) status = verify_commit(removed, document, current);
    if (status == S_OK) *original = std::move(initial);
    return status;
}

/** 只還原驗證過的移除前快照；restoration 是另一個受保護的新帳本。 */
inline LifecycleResult restore_committed_removal(Backend& backend, const Identity& installed, const Identity& removed,
                                                 const Identity& restoration) {
    if (!same_installation(installed, restoration) || restoration.token == removed.token) return {E_INVALIDARG, S_OK};
    ResourceStates original{}, current{};
    HRESULT status = inspect_committed_removal(backend, installed, removed, &original);
    if (status == S_OK) status = detail::read_all(backend, current);
    if (status != S_OK) return {status, S_OK};
    Ledger ledger(restoration);
    durable_observer::Observer durable(ledger.log, ledger.initial, restoration);
    auto observer = fresh_start(durable);
    ExactRestoreBackend restore(backend);
    const std::vector<Resource> order(kInstallOrder.begin(), kInstallOrder.end());
    const auto result = detail::apply_transaction(restore, current, original, order, &observer);
    return commit_readback(backend, result, durable, &original);
}
}
