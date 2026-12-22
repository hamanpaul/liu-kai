#pragma once

#include "dev_host_package_migration.hpp"

namespace boshiamy::installer::dev_host_migration_recovery {
namespace fs = std::filesystem;
enum class Disposition { uncertain, active, reversed };
struct Report {
    HRESULT status = E_NOTIMPL;
    bool coherent = false;
    Disposition disposition = Disposition::uncertain;
};

inline HRESULT classify(const durable_journal::Identity& identity, Backend& backend, Disposition* disposition) {
    using durable_journal::detail::closed_step;
    using durable_observer::detail::fingerprint_state;
    constexpr Resource com64 = Resource::com_x64;
    if (identity.schema_version != 2 || identity.owner != "LiuKai-TSF-v1" ||
        !durable_journal::detail::valid_identity(identity))
        return E_INVALIDARG;
    const fs::path ledger = identity.storage_root;
    const fs::path root = identity.install_root;
    durable_journal::Document document;
    HRESULT status = durable_snapshot::read_journal(identity, &document);
    if (status != S_OK) return status;
    ResourceStates before{};
    std::string prestate;
    status = durable_snapshot::read_snapshot(identity, &before, &prestate);
    if (status != S_OK) return status;
    if (!document.committed || document.events.size() != 7 ||
        !durable_compensation_marker::prestate_captured(document, "capture-x64-dev-host-migration", prestate) ||
        !closed_step(document, 2, "file-publication", "apply") || !closed_step(document, 4, "com-x64", "apply"))
        return storage::conflict;
    files::DeploymentSnapshot installed;
    status = files::FileDeployment::inspect(root, identity.owner, &installed);
    if (status != S_OK) return status;
    std::string old_hash;
    std::string new_hash;
    if (!durable_cli::detail::x64_package_of(identity, installed) ||
        !durable_cli::detail::file_fingerprint(identity, false, nullptr, nullptr, &old_hash) ||
        !durable_cli::detail::file_fingerprint(identity, true, &installed, nullptr, &new_hash) ||
        !closed_step(document, 2, {0, "file-publication", "apply", old_hash, new_hash}))
        return storage::conflict;
    ResourceStates current{};
    status = installer::detail::read_all(backend, current);
    if (status != S_OK) return status;
    // 補償是另一個連結到原交易的紀錄；只要存在就必須完整提交，單純還原過的 COM 絕不當作已持久化的反轉。
    bool reversed = false;
    bool snapshot_present = false;
    if (!dev_host_migration_history::sidecar_presence(ledger / "rollback.journal", &reversed) ||
        !dev_host_migration_history::sidecar_presence(ledger / "rollback.snapshot", &snapshot_present) ||
        reversed != snapshot_present)
        return storage::conflict;
    ResourceStates migrated = current;
    if (reversed) status = durable_snapshot::read_snapshot(identity, &migrated, nullptr, "rollback.snapshot");
    if (status != S_OK) return status;
    const ResourceState& com = migrated[0];
    const ResourceState& original = before[0];
    if (!dev_host_package_migration::owned_com(com, installed.x64_dll.wstring()) ||
        !dev_host_package_migration::owned_com(original, original.path) ||
        profile_display::resource_name::exact_path_equal(original.path, com.path) ||
        !dev_host_migration::detail::others_equal(migrated, before))
        return storage::conflict;
    ResourceState projected;
    status = dev_host_package_migration::managed_profile(before[installer::detail::index(Resource::profile)],
                                                         storage::conflict);
    if (status == S_OK) status = backend.project_apply_state(com64, com, &projected);
    if (status != S_OK) return status;
    const std::string& committed = document.events[6].commit_fingerprint;
    std::string final_hash;
    if (!fingerprint_state(identity, com64, original, &old_hash, false) ||
        !fingerprint_state(identity, com64, projected, &new_hash, false) ||
        !closed_step(document, 4, {0, "com-x64", "apply", old_hash, new_hash}) ||
        !durable_snapshot::detail::full_state_fingerprint(identity, migrated, &final_hash) || final_hash != committed ||
        // 原來的 DLL 必須完整保留，它是反向遷移的獨立輸入。
        !files::detail::absolute_no_reparse(original.path, true) ||
        storage::sha256_file(original.path) != storage::sha256_file(installed.x64_dll))
        return storage::conflict;
    const std::set<fs::path> allowed = {".liukai-owner", ".liukai-install-state", "LiuKaiInstaller.exe", "shared",
                                        "versions"};
    for (const auto& entry : fs::directory_iterator(root))
        if (!allowed.count(entry.path().filename()) || files::detail::reparse(entry.path())) return storage::conflict;
    if (!reversed) {
        *disposition = Disposition::active;
        return S_OK;
    }
    durable_journal::Document rollback;
    if (current != before || !fingerprint_state(identity, com64, com, &new_hash) ||
        !fingerprint_state(identity, com64, original, &old_hash) ||
        !durable_snapshot::detail::full_state_fingerprint(identity, before, &final_hash) ||
        durable_snapshot::read_journal(identity, &rollback, "rollback.journal") != S_OK || !rollback.committed ||
        rollback.events.size() != 5 ||
        !closed_step(rollback, 0, {0, "forward-link", "bind", storage::sha256_file(ledger / "transaction.journal"),
                                   committed}) ||
        rollback.events[1].observation.mutation_may_have_occurred ||
        !closed_step(rollback, 2, {0, "com-x64", "restore", new_hash, old_hash}) ||
        !rollback.events[3].observation.mutation_may_have_occurred ||
        rollback.events[4].commit_fingerprint != final_hash)
        return storage::conflict;
    *disposition = Disposition::reversed;
    return S_FALSE;
}
// 只讀分類這一筆已完成的遷移；不還原、不清理、不檢查系統匣，也不推論保留下來的共用狀態屬於誰。
inline Report inspect(const durable_journal::Identity& identity, Backend& backend) {
    Report report;
    try {
        report.status = classify(identity, backend, &report.disposition);
    } catch (...) {
        report.status = storage::uncertain;
    }
    report.coherent = report.disposition == Disposition::active;
    return report;
}
} // namespace boshiamy::installer::dev_host_migration_recovery
