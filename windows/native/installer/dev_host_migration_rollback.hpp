#pragma once

#include "dev_host_migration_recovery.hpp"

namespace boshiamy::installer::dev_host_migration_rollback {
namespace fs = std::filesystem;
/** 呼叫端指定的原交易內容；ledger 必須仍完全相同。 */
struct ExpectedInputPins {
    std::string forward_journal_sha256;
    std::string original_snapshot_sha256;

    bool valid() const {
        return storage::valid_hash(forward_journal_sha256) && storage::valid_hash(original_snapshot_sha256);
    }
    bool match(const fs::path& ledger) const {
        const fs::path journal = ledger / "transaction.journal";
        const fs::path snapshot = ledger / "transaction.snapshot";
        return files::detail::absolute_no_reparse(journal, true) &&
            files::detail::absolute_no_reparse(snapshot, true) &&
            storage::sha256_file(journal) == forward_journal_sha256 &&
            storage::sha256_file(snapshot) == original_snapshot_sha256;
    }
};

// 已提交的遷移紀錄不可更動；補償使用同一個外部 ledger 內另外的快照與日誌。
class RestoreObserver final : public TransactionObserver {
public:
    RestoreObserver(durable_journal::Store& journal, const durable_journal::Identity& identity)
        : journal_(journal), identity_(identity) {}
    HRESULT begin(TransactionOperation, const ResourceStates&) override { return E_NOTIMPL; }
    HRESULT before(Resource resource, TransactionMutation mutation, const ResourceState& expected,
                   const ResourceState& desired) override {
        if (pending_ || resource != Resource::com_x64 || mutation != TransactionMutation::restore)
            return storage::uncertain;
        std::string before_hash;
        if (!durable_observer::detail::fingerprint_state(identity_, resource, expected, &before_hash) ||
            !durable_observer::detail::fingerprint_state(identity_, resource, desired, &desired_hash_))
            return storage::invalid_data;
        const HRESULT status = journal_.append_intent("com-x64", "restore", before_hash, desired_hash_, &sequence_);
        pending_ = status == S_OK;
        return status;
    }
    HRESULT after(Resource resource, TransactionMutation mutation, HRESULT operation, HRESULT readback,
                  const ResourceState* observed, bool may_mutate) override {
        if (!pending_ || resource != Resource::com_x64 || mutation != TransactionMutation::restore)
            return storage::uncertain;
        std::string fingerprint = durable_observer::detail::unknown_fingerprint();
        if (readback == S_OK && observed &&
            !durable_observer::detail::fingerprint_state(identity_, resource, *observed, &fingerprint))
            return storage::invalid_data;
        const HRESULT recorded = installer::detail::first_failure(
            {operation, readback, fingerprint == desired_hash_ ? S_OK : storage::conflict});
        const HRESULT status = journal_.append_observation(sequence_, recorded, fingerprint, may_mutate);
        pending_ = status != S_OK;
        return status;
    }
    bool pending() const { return pending_; }

private:
    durable_journal::Store& journal_;
    durable_journal::Identity identity_;
    uint64_t sequence_ = 0;
    std::string desired_hash_;
    bool pending_ = false;
};

inline LifecycleResult execute(const durable_journal::Identity& identity, Backend& backend,
                               const ExpectedInputPins* expected = nullptr) {
    using dev_host_migration_recovery::Disposition;
    try {
        if (identity.schema_version != 2 || identity.owner != "LiuKai-TSF-v1" ||
            !durable_journal::detail::valid_identity(identity) || (expected && !expected->valid()))
            return {E_INVALIDARG};
        const fs::path ledger = identity.storage_root;
        const fs::path root = identity.install_root;
        const fs::path forward_path = ledger / "transaction.journal";
        if (!storage::same_path(ledger, dev_host_migration_history::ledger_base(root) / identity.token))
            return {E_INVALIDARG};
        const auto pins_match = [&] { return !expected || expected->match(ledger); };
        dev_host_migration_history::Lock lock;
        HRESULT status = lock.acquire();
        if (status != S_OK) return {status};
        if (!pins_match()) return {storage::conflict};
        const auto report = dev_host_migration_recovery::inspect(identity, backend);
        if (report.disposition == Disposition::reversed) return {pins_match() ? S_FALSE : storage::conflict};
        if (report.disposition != Disposition::active) return {report.status};
        // 同一個上層目錄還有未解決的升級時，目標狀態不明；建立補償紀錄前先檢查。
        status = dev_host_migration_history::inspect(root);
        if (status != S_OK) return {status};
        ResourceStates original{};
        ResourceStates migrated{};
        status = durable_snapshot::read_snapshot(identity, &original);
        if (status == S_OK) status = installer::detail::read_all(backend, migrated);
        if (status != S_OK) return {status};
        if (migrated == original) return {storage::conflict};
        std::string forward_image;
        durable_journal::Document forward;
        std::string fingerprint;
        if (!durable_journal::detail::read_file(forward_path, &forward_image)) return {win32::last_hresult()};
        status = durable_snapshot::read_journal(identity, &forward);
        if (status != S_OK) return {status};
        if (forward.events.size() != 7 || !forward.committed ||
            !durable_snapshot::detail::full_state_fingerprint(identity, migrated, &fingerprint) ||
            fingerprint != forward.events[6].commit_fingerprint)
            return {storage::conflict};
        const auto file_inputs_match = [&] {
            std::string image;
            files::DeploymentSnapshot installed;
            if (!durable_journal::detail::read_file(forward_path, &image) || image != forward_image || !pins_match() ||
                !files::detail::absolute_no_reparse(original[0].path, true) ||
                files::FileDeployment::inspect(root, identity.owner, &installed) != S_OK ||
                !durable_cli::detail::x64_package_of(identity, installed) ||
                !profile_display::resource_name::exact_path_equal(migrated[0].path, installed.x64_dll.wstring()))
                return false;
            const std::string source_hash = storage::sha256_file(original[0].path);
            return !source_hash.empty() && source_hash == storage::sha256_file(installed.x64_dll);
        };
        if (!file_inputs_match()) return {storage::conflict};
        // 檔案與日誌驗證後、寫入任何補償檔案前再完整比對一次；還原時還會再比對。
        ResourceStates current{};
        status = installer::detail::read_all(backend, current);
        if (status != S_OK) return {status};
        if (current != migrated || !pins_match()) return {storage::conflict};
        status = durable_snapshot::Store(ledger / "rollback.snapshot", identity).create(migrated);
        durable_journal::Store rollback(ledger / "rollback.journal", identity);
        if (status == S_OK) status = rollback.create();
        uint64_t sequence = 0;
        if (status == S_OK)
            status = rollback.append_intent("forward-link", "bind", storage::sha256_bytes(forward_image), fingerprint,
                                            &sequence);
        if (status == S_OK) status = rollback.append_observation(sequence, S_OK, fingerprint, false);
        if (status != S_OK) return {status};
        if (!file_inputs_match()) return {storage::conflict};
        RestoreObserver observer(rollback, identity);
        const LifecycleResult restored =
            dev_host_migration::detail::restore_verified(backend, original, migrated, &observer, S_OK);
        if (restored.cleanup != S_OK || observer.pending()) return restored;
        status = installer::detail::read_all(backend, current);
        if (status == S_OK && current != original) status = storage::conflict;
        if (status != S_OK) return {storage::conflict, status};
        if (!durable_snapshot::detail::full_state_fingerprint(identity, original, &fingerprint))
            return {E_FAIL, E_FAIL};
        status = rollback.append_commit(fingerprint);
        if (status != S_OK) return {S_OK, status};
        const auto verified = dev_host_migration_recovery::inspect(identity, backend);
        return {S_OK, verified.disposition == Disposition::reversed ? S_OK : storage::conflict};
    } catch (...) {
        return {storage::uncertain};
    }
}
} // namespace boshiamy::installer::dev_host_migration_rollback
