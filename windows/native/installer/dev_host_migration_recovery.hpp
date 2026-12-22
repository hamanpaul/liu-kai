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

/** 這一筆已提交的遷移仍有效，或已完整反轉；有任何疑問就中止。 */
inline Disposition classify(const durable_journal::Identity& identity, Backend& backend) {
    using durable_journal::detail::closed_step;
    using namespace dev_host_package_migration;
    using dev_host_migration_history::sidecar_present;
    constexpr Resource com64 = Resource::com_x64;
    demand_that(identity.schema_version == 2 && identity.owner == "LiuKai-TSF-v1" &&
                    durable_journal::detail::valid_identity(identity),
                E_INVALIDARG);
    const fs::path ledger = identity.storage_root;
    const fs::path root = identity.install_root;
    durable_journal::Document document;
    ResourceStates before{};
    std::string prestate;
    demand(durable_snapshot::read_journal(identity, &document));
    demand(durable_snapshot::read_snapshot(identity, &before, &prestate));
    demand_that(document.committed && document.events.size() == 7 &&
                    durable_compensation_marker::prestate_captured(document, "capture-x64-dev-host-migration",
                                                                   prestate) &&
                    closed_step(document, 2, "file-publication", "apply") &&
                    closed_step(document, 4, "com-x64", "apply"),
                kConflict);
    files::DeploymentSnapshot installed;
    demand(files::FileDeployment::inspect(root, identity.owner, &installed));
    demand_that(durable_cli::detail::x64_package_of(identity, installed) &&
                    closed_step(document, 2, {0, "file-publication", "apply",
                                              durable_cli::detail::file_fingerprint(identity, nullptr),
                                              durable_cli::detail::file_fingerprint(identity, &installed)}),
                kConflict);
    ResourceStates current{};
    demand(installer::detail::read_all(backend, current));
    // 補償是另一個連結到原交易的紀錄；只要存在就必須完整提交，單純還原過的 COM 絕不當作已持久化的反轉。
    const bool reversed = sidecar_present(ledger / "rollback.journal", kConflict);
    demand_that(reversed == sidecar_present(ledger / "rollback.snapshot", kConflict), kConflict);
    ResourceStates migrated = current;
    if (reversed) demand(durable_snapshot::read_snapshot(identity, &migrated, nullptr, "rollback.snapshot"));
    const ResourceState& com = migrated[0];
    const ResourceState& original = before[0];
    demand_that(owned_com(com, installed.x64_dll.wstring()) && owned_com(original, original.path) &&
                    !exact_path_equal(original.path, com.path) &&
                    dev_host_migration::detail::others_equal(migrated, before),
                kConflict);
    demand_managed_profile(before[installer::detail::index(Resource::profile)], kConflict);
    ResourceState projected;
    demand(backend.project_apply_state(com64, com, &projected));
    const auto fingerprint = [&](const ResourceState& state, bool exact) {
        std::string hash;
        demand_that(durable_observer::detail::fingerprint_state(identity, com64, state, &hash, exact), kConflict);
        return hash;
    };
    const auto fingerprint_all = [&](const ResourceStates& states) {
        std::string hash;
        demand_that(durable_snapshot::detail::full_state_fingerprint(identity, states, &hash), kConflict);
        return hash;
    };
    const std::string& committed = document.events[6].commit_fingerprint;
    demand_that(closed_step(document, 4, {0, "com-x64", "apply", fingerprint(original, false),
                                          fingerprint(projected, false)}) &&
                    fingerprint_all(migrated) == committed &&
                    // 原來的 DLL 必須完整保留，它是反向遷移的獨立輸入。
                    files::detail::absolute_no_reparse(original.path, true) &&
                    storage::sha256_file(original.path) == storage::sha256_file(installed.x64_dll),
                kConflict);
    const std::set<fs::path> allowed = {".liukai-owner", ".liukai-install-state", "LiuKaiInstaller.exe", "shared",
                                        "versions"};
    for (const auto& entry : fs::directory_iterator(root))
        demand_that(allowed.count(entry.path().filename()) && !storage::reparse(entry.path()), kConflict);
    if (!reversed) return Disposition::active;
    durable_journal::Document rollback;
    demand_that(current == before && durable_snapshot::read_journal(identity, &rollback, "rollback.journal") == S_OK &&
                    rollback.committed && rollback.events.size() == 5 &&
                    closed_step(rollback, 0, {0, "forward-link", "bind",
                                              storage::sha256_file(ledger / "transaction.journal"), committed}) &&
                    !rollback.events[1].observation.mutation_may_have_occurred &&
                    closed_step(rollback, 2, {0, "com-x64", "restore", fingerprint(com, true),
                                              fingerprint(original, true)}) &&
                    rollback.events[3].observation.mutation_may_have_occurred &&
                    rollback.events[4].commit_fingerprint == fingerprint_all(before),
                kConflict);
    return Disposition::reversed;
}
// 只讀分類這一筆已完成的遷移；不還原、不清理、不檢查系統匣，也不推論保留下來的共用狀態屬於誰。
inline Report inspect(const durable_journal::Identity& identity, Backend& backend) {
    Report report;
    report.status = attempt(kUncertain, [&] { report.disposition = classify(identity, backend); });
    if (report.disposition == Disposition::reversed) report.status = S_FALSE;
    report.coherent = report.disposition == Disposition::active;
    return report;
}
} // namespace boshiamy::installer::dev_host_migration_recovery
