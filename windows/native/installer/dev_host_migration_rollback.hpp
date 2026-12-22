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
inline LifecycleResult execute(const durable_journal::Identity& identity, Backend& backend,
                               const ExpectedInputPins* expected = nullptr) {
    using dev_host_migration_recovery::Disposition;
    const auto compensate = [&]() -> LifecycleResult {
        // valid_identity 也確認了 ledger 就是這個安裝目錄與 token 的固定位置。
        demand_that(identity.schema_version == 2 && identity.owner == "LiuKai-TSF-v1" &&
                        durable_journal::detail::valid_identity(identity) && (!expected || expected->valid()),
                    E_INVALIDARG);
        const fs::path ledger = identity.storage_root;
        const fs::path root = identity.install_root;
        const fs::path forward_path = ledger / "transaction.journal";
        const auto demand_pins = [&] { demand_that(!expected || expected->match(ledger), kConflict); };
        dev_host_migration_history::Lock lock;
        demand(lock.acquire());
        demand_pins();
        const auto report = dev_host_migration_recovery::inspect(identity, backend);
        if (report.disposition == Disposition::reversed) demand_pins();
        if (report.disposition != Disposition::active) return {report.status};
        // 同一個上層目錄還有未解決的升級時，目標狀態不明；建立補償紀錄前先檢查。
        demand(dev_host_migration_history::inspect(root));
        ResourceStates original{};
        ResourceStates migrated{};
        demand(durable_snapshot::read_snapshot(identity, &original));
        demand(installer::detail::read_all(backend, migrated));
        demand_that(migrated != original, kConflict);
        std::string forward_image;
        durable_journal::Document forward;
        std::string fingerprint;
        demand_api(durable_journal::detail::read_file(forward_path, &forward_image));
        demand(durable_snapshot::read_journal(identity, &forward));
        demand_that(forward.events.size() == 7 && forward.committed &&
                        durable_snapshot::detail::full_state_fingerprint(identity, migrated, &fingerprint) &&
                        fingerprint == forward.events[6].commit_fingerprint,
                    kConflict);
        const auto demand_file_inputs = [&] {
            std::string image;
            files::DeploymentSnapshot installed;
            demand_that(durable_journal::detail::read_file(forward_path, &image) && image == forward_image, kConflict);
            demand_pins();
            demand_that(files::detail::absolute_no_reparse(original[0].path, true) &&
                            files::FileDeployment::inspect(root, identity.owner, &installed) == S_OK &&
                            durable_cli::detail::x64_package_of(identity, installed) &&
                            exact_path_equal(migrated[0].path, installed.x64_dll.wstring()),
                        kConflict);
            const std::string source_hash = storage::sha256_file(original[0].path);
            demand_that(!source_hash.empty() && source_hash == storage::sha256_file(installed.x64_dll), kConflict);
        };
        demand_file_inputs();
        // 檔案與日誌驗證後、寫入任何補償檔案前再完整比對一次；還原時還會再比對。
        demand(installer::detail::verify_unchanged(backend, migrated));
        demand_pins();
        durable_snapshot::Store saved(ledger / "rollback.snapshot", identity);
        durable_journal::Store rollback(ledger / "rollback.journal", identity);
        uint64_t sequence = 0;
        demand(saved.create(migrated));
        demand(rollback.create());
        demand(rollback.append_intent("forward-link", "bind", storage::sha256_bytes(forward_image), fingerprint,
                                      &sequence));
        demand(rollback.append_observation(sequence, S_OK, fingerprint, false));
        demand_file_inputs();
        durable_observer::Observer observer(rollback, saved, identity);
        observer.resume();
        const LifecycleResult restored =
            dev_host_migration::detail::restore_verified(backend, original, migrated, &observer, S_OK);
        if (restored.cleanup != S_OK || observer.pending()) return restored;
        HRESULT status = installer::detail::verify_unchanged(backend, original);
        if (status != S_OK) return {kConflict, status};
        if (!durable_snapshot::detail::full_state_fingerprint(identity, original, &fingerprint))
            return {E_FAIL, E_FAIL};
        status = rollback.append_commit(fingerprint);
        if (status != S_OK) return {S_OK, status};
        const auto verified = dev_host_migration_recovery::inspect(identity, backend);
        return {S_OK, verified.disposition == Disposition::reversed ? S_OK : kConflict};
    };
    try {
        return lifecycle(compensate);
    } catch (...) {
        return {kUncertain};
    }
}
} // namespace boshiamy::installer::dev_host_migration_rollback
