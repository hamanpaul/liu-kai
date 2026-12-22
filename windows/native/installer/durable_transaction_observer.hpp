#pragma once

#include "durable_transaction_snapshot.hpp"

namespace boshiamy::installer::durable_observer {
namespace journal = boshiamy::installer::durable_journal;
namespace snapshot = boshiamy::installer::durable_snapshot;

namespace detail {
inline const char* resource_name(Resource resource) {
    constexpr const char* names[] = {"com-x64", "com-x86", "profile", "keyboard-category", "system-tray-category",
                                     "ui-element-category", "com-machine-x64"};
    return resource < Resource::count ? names[static_cast<size_t>(resource)] : nullptr;
}
/** 日誌中的資源名稱；這個身分不管理或不認得時是 Resource::count。 */
inline Resource resource_named(const journal::Identity& identity, const std::string& name) {
    for (size_t i = 0; i < snapshot::count_for(identity); ++i)
        if (name == resource_name(static_cast<Resource>(i))) return static_cast<Resource>(i);
    return Resource::count;
}
inline bool fingerprint_state(const journal::Identity& identity, Resource resource, const ResourceState& state,
                              std::string* output, bool exact_com_tree = true) {
    const char* name = resource_name(resource);
    const bool machine_scope = journal::detail::machine_com_scope(identity);
    if (!name || (resource == Resource::machine_com_x64 && !machine_scope)) return false;
    ResourceStates states{};
    ResourceState& projected = states[static_cast<size_t>(resource)];
    projected = state;
    // COM 的 private_data 是回復用的完整登錄樹；apply 的 intent／observation 只描述本程式擁有的 COM 語意，
    // 完整內容由 WindowsInstallerBackend 另外驗證並保留給比對與還原。機器範圍的投影仍以 private_data
    // 保留 SID 與安裝目錄的綁定，因此只清掉兩個使用者範圍的原始登錄樹。
    if (!exact_com_tree && (resource == Resource::com_x64 || resource == Resource::com_x86))
        projected.private_data.clear();
    std::string image;
    if (!snapshot::detail::encode(identity, states, &image)) return false;
    // 不存在的資源狀態位元組相同，必須以名稱區隔。
    if (machine_scope) image.append("LiuKai-MachineScope-Resource-v1:").append(name);
    *output = storage::sha256_bytes(image);
    return !output->empty();
}
/** 讀不回狀態時記錄的固定指紋。 */
inline std::string unknown_fingerprint() {
    const std::string value = storage::sha256_bytes("LiuKai-TSF:readback-unavailable:v1");
    return value.empty() ? std::string(64, '0') : value;
}
}

using ApplyProjection = std::function<HRESULT(Resource, const ResourceState&, ResourceState*)>;
/** 後端寫入時採用的投影；日誌以它描述 apply 前後的狀態。 */
inline ApplyProjection projection_of(const Backend& backend) {
    return [&backend](Resource resource, const ResourceState& state, ResourceState* out) {
        return backend.project_apply_state(resource, state, out);
    };
}

class Observer final : public TransactionObserver {
public:
    Observer(journal::Store& journal_store, snapshot::Store& snapshot_store, journal::Identity identity,
             ApplyProjection apply_projection = {})
        : journal_(journal_store), snapshot_(snapshot_store), identity_(std::move(identity)),
          apply_projection_(std::move(apply_projection)) {}

    HRESULT begin(TransactionOperation operation, const ResourceStates& pre_state) override {
        if (started_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        return attempt([&] {
            ResourceStates verified{};
            std::string fingerprint;
            demand(snapshot_.create(pre_state));
            demand(snapshot_.read(identity_, &verified, &fingerprint));
            demand_that(verified == pre_state, kConflict);
            journal::Document document;
            demand(journal_.create());
            demand(journal_.read(identity_, &document));
            demand_that(document.events.empty(), kConflict);
            const char* action = operation == TransactionOperation::uninstall ? "capture-uninstall" :
                operation == TransactionOperation::migrate_x64_dev_host ? "capture-x64-dev-host-migration" :
                operation == TransactionOperation::repair_profile_display ? "capture-profile-display-repair" :
                "capture-install-or-repair";
            demand(journal_.append_intent("prestate", action, std::string(64, '0'), fingerprint, &sequence_));
            pending_ = true;
            demand(journal_.append_observation(sequence_, S_OK, fingerprint, false));
            pending_ = false;
            initial_state_ = pre_state;
            latest_state_ = pre_state;
            started_ = true;
        });
    }
    /** 日誌已由呼叫端開始；這裡只接著記錄之後的改動，不負責提交。 */
    void resume() { started_ = true; }

    HRESULT before(Resource resource, TransactionMutation mutation, const ResourceState& expected,
                   const ResourceState& desired) override {
        if (!started_ || pending_) return kUncertain;
        return attempt([&] {
            const char* name = detail::resource_name(resource);
            demand_that(name, E_INVALIDARG);
            const bool apply = mutation == TransactionMutation::apply;
            // 只有機器範圍的 COM 在改動前就以投影記錄；其他資源記錄完整或已清掉登錄樹的現況。
            const std::string prior =
                fingerprint(resource, mutation, expected, apply && resource == Resource::machine_com_x64);
            desired_fingerprint_ = fingerprint(resource, mutation, desired, apply);
            demand(journal_.append_intent(name, apply ? "apply" : "restore", prior, desired_fingerprint_, &sequence_));
            pending_ = true;
            pending_resource_ = resource;
            pending_mutation_ = mutation;
        });
    }

    HRESULT after(Resource resource, TransactionMutation mutation, HRESULT operation_status, HRESULT readback_status,
                  const ResourceState* observed, bool mutation_may_have_occurred) override {
        if (!pending_ || resource != pending_resource_ || mutation != pending_mutation_) return kUncertain;
        return attempt([&] {
            HRESULT recorded = installer::detail::first_failure({operation_status, readback_status});
            std::string found = detail::unknown_fingerprint();
            const bool known = readback_status == S_OK && observed;
            if (known) {
                found = fingerprint(resource, mutation, *observed, mutation == TransactionMutation::apply);
                if (recorded == S_OK && found != desired_fingerprint_) recorded = kConflict;
            } else if (readback_status == S_OK) {
                recorded = E_UNEXPECTED;
            }
            // 讀回失敗本身不代表發生過寫入，由呼叫端明確告知；附加失敗時維持未結案，呼叫端不得再改動。
            demand(journal_.append_observation(sequence_, recorded, found, mutation_may_have_occurred));
            if (known) latest_state_[static_cast<size_t>(resource)] = *observed;
            pending_ = false;
        });
    }

    HRESULT commit(const ResourceStates& final_state) override {
        if (!started_ || pending_ || committed_) return kUncertain;
        return attempt([&] {
            demand_that(final_state == latest_state_, kConflict);
            ResourceStates captured{};
            demand(snapshot_.read(identity_, &captured));
            demand_that(captured == initial_state_, kConflict);
            std::string fingerprint;
            demand_that(snapshot::detail::full_state_fingerprint(identity_, final_state, &fingerprint), kInvalidData);
            journal::Document verified;
            demand(journal_.append_commit(fingerprint));
            demand(journal_.read(identity_, &verified));
            committed_ = verified.committed && verified.events.back().commit_fingerprint == fingerprint;
            demand_that(committed_, kConflict);
        });
    }

    bool pending() const { return pending_; }
    bool started() const { return started_; }
    bool committed() const { return committed_; }

private:
    std::string fingerprint(Resource resource, TransactionMutation mutation, const ResourceState& state,
                            bool project) const {
        ResourceState projected = state;
        if (project && apply_projection_) demand(apply_projection_(resource, state, &projected));
        std::string value;
        const bool exact = mutation == TransactionMutation::restore;
        demand_that(detail::fingerprint_state(identity_, resource, projected, &value, exact), kInvalidData);
        return value;
    }
    journal::Store& journal_;
    snapshot::Store& snapshot_;
    journal::Identity identity_;
    ApplyProjection apply_projection_;
    bool started_ = false;
    bool pending_ = false;
    bool committed_ = false;
    uint64_t sequence_ = 0;
    Resource pending_resource_ = Resource::count;
    TransactionMutation pending_mutation_ = TransactionMutation::apply;
    std::string desired_fingerprint_;
    ResourceStates initial_state_{};
    ResourceStates latest_state_{};
};
} // namespace boshiamy::installer::durable_observer
