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

class Observer final : public TransactionObserver {
public:
    Observer(journal::Store& journal_store, snapshot::Store& snapshot_store, journal::Identity identity,
             ApplyProjection apply_projection = {})
        : journal_(journal_store), snapshot_(snapshot_store), identity_(std::move(identity)),
          apply_projection_(std::move(apply_projection)) {}

    HRESULT begin(TransactionOperation operation, const ResourceStates& pre_state) override {
        if (started_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        ResourceStates verified{};
        std::string fingerprint;
        HRESULT status = snapshot_.create(pre_state);
        if (SUCCEEDED(status)) status = snapshot_.read(identity_, &verified, &fingerprint);
        if (FAILED(status)) return status;
        if (verified != pre_state) return storage::conflict;
        journal::Document document;
        status = journal_.create();
        if (SUCCEEDED(status)) status = journal_.read(identity_, &document);
        if (FAILED(status)) return status;
        if (!document.events.empty()) return storage::conflict;
        const char* action = operation == TransactionOperation::uninstall ? "capture-uninstall" :
            operation == TransactionOperation::migrate_x64_dev_host ? "capture-x64-dev-host-migration" :
            operation == TransactionOperation::repair_profile_display ? "capture-profile-display-repair" :
            "capture-install-or-repair";
        status = journal_.append_intent("prestate", action, std::string(64, '0'), fingerprint, &sequence_);
        if (FAILED(status)) return status;
        pending_ = true;
        status = journal_.append_observation(sequence_, S_OK, fingerprint, false);
        if (FAILED(status)) return status;
        pending_ = false;
        initial_state_ = pre_state;
        latest_state_ = pre_state;
        started_ = true;
        return S_OK;
    }

    HRESULT before(Resource resource, TransactionMutation mutation, const ResourceState& expected,
                   const ResourceState& desired) override {
        if (!started_ || pending_) return storage::uncertain;
        const char* name = detail::resource_name(resource);
        if (!name) return E_INVALIDARG;
        // 只有機器範圍的 COM 在改動前就以投影記錄；其他資源記錄完整或已清掉登錄樹的現況。
        const bool projected = resource == Resource::machine_com_x64 && mutation == TransactionMutation::apply;
        std::string before_fingerprint;
        HRESULT status = fingerprint(resource, mutation, expected, projected, &before_fingerprint);
        if (status == S_OK) status = fingerprint(resource, mutation, desired, true, &desired_fingerprint_);
        if (status != S_OK) return status;
        const char* action = mutation == TransactionMutation::apply ? "apply" : "restore";
        status = journal_.append_intent(name, action, before_fingerprint, desired_fingerprint_, &sequence_);
        if (FAILED(status)) return status;
        pending_ = true;
        pending_resource_ = resource;
        pending_mutation_ = mutation;
        return S_OK;
    }

    HRESULT after(Resource resource, TransactionMutation mutation, HRESULT operation_status, HRESULT readback_status,
                  const ResourceState* observed, bool mutation_may_have_occurred) override {
        if (!pending_ || resource != pending_resource_ || mutation != pending_mutation_) return storage::uncertain;
        HRESULT recorded = installer::detail::first_failure({operation_status, readback_status});
        std::string observed_fingerprint = detail::unknown_fingerprint();
        if (readback_status == S_OK && observed) {
            const HRESULT status = fingerprint(resource, mutation, *observed, true, &observed_fingerprint);
            if (status != S_OK) return status;
            if (recorded == S_OK && observed_fingerprint != desired_fingerprint_) recorded = storage::conflict;
        } else if (readback_status == S_OK) {
            recorded = E_UNEXPECTED;
        }
        // 讀回失敗本身不代表發生過寫入，由呼叫端明確告知；附加失敗時維持未結案，呼叫端不得再改動。
        const HRESULT status = journal_.append_observation(sequence_, recorded, observed_fingerprint,
                                                           mutation_may_have_occurred);
        if (FAILED(status)) return status;
        if (readback_status == S_OK && observed) latest_state_[static_cast<size_t>(resource)] = *observed;
        pending_ = false;
        return S_OK;
    }

    HRESULT commit(const ResourceStates& final_state) override {
        if (!started_ || pending_ || committed_) return storage::uncertain;
        if (final_state != latest_state_) return storage::conflict;
        ResourceStates captured{};
        HRESULT status = snapshot_.read(identity_, &captured);
        if (FAILED(status)) return status;
        if (captured != initial_state_) return storage::conflict;
        std::string fingerprint;
        if (!snapshot::detail::full_state_fingerprint(identity_, final_state, &fingerprint))
            return storage::invalid_data;
        journal::Document verified;
        status = journal_.append_commit(fingerprint);
        if (SUCCEEDED(status)) status = journal_.read(identity_, &verified);
        if (FAILED(status)) return status;
        committed_ = verified.committed && verified.events.back().commit_fingerprint == fingerprint;
        return committed_ ? S_OK : storage::conflict;
    }

    bool pending() const { return pending_; }
    bool started() const { return started_; }
    bool committed() const { return committed_; }

private:
    HRESULT fingerprint(Resource resource, TransactionMutation mutation, const ResourceState& state, bool project,
                        std::string* output) const {
        ResourceState projected = state;
        if (project && mutation == TransactionMutation::apply && apply_projection_) {
            const HRESULT status = apply_projection_(resource, state, &projected);
            if (status != S_OK) return status;
        }
        const bool exact = mutation == TransactionMutation::restore;
        return detail::fingerprint_state(identity_, resource, projected, output, exact) ? S_OK : storage::invalid_data;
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
