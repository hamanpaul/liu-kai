#pragma once

#include "durable_cli_session.hpp"

namespace boshiamy::installer::dev_host_migration_history {
namespace fs = std::filesystem;
using Lock = durable_cli::detail::MachineScopeLock;

inline fs::path ledger_base(const fs::path& root) {
    return durable_journal::detail::ledger_base(root, false, "LiuKai-TSF-v1");
}
/** 附屬檔案是否存在；查詢失敗或是連結時以 otherwise 中止。 */
inline bool sidecar_present(const fs::path& path, HRESULT otherwise) {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    const bool present = fs::exists(status);
    demand_that((!error || error == std::errc::no_such_file_or_directory) && !fs::is_symlink(status) &&
                    !(present && storage::reparse(path)),
                otherwise);
    return present;
}
/** 日誌標頭的身分屬於使用者範圍的本程式，而且綁定這個 ledger 目錄。 */
inline bool read_identity(const std::string& image, const fs::path& ledger, durable_journal::Identity* identity) {
    return durable_cli::detail::read_identity(image, ledger, 2, "LiuKai-TSF-v1", identity);
}

// 每個 ledger 都必須是完整提交的安裝或遷移，或帶有終結證明的失敗部署。安裝目錄可能已回復，
// 但外部日誌仍保有不明的 COM 復原狀態；不能只憑安裝目錄不存在就認定沒有紀錄。
inline HRESULT inspect(const fs::path& root) {
    return durable_cli::detail::each_ledger(ledger_base(root), [&](const fs::path& ledger) {
        // 已反轉或進行中的遷移不能被之後的部署默默沿用；它的補償只由遷移復原檢查分類。
        for (const char* name : {"rollback.journal", "rollback.snapshot"})
            demand_that(!sidecar_present(ledger / name, kUncertain), kUncertain);
        const bool terminal = sidecar_present(ledger / "terminal-compensation.journal", kUncertain);
        std::string image;
        durable_journal::Identity identity;
        durable_journal::Document document;
        demand_that(durable_journal::detail::read_file(ledger / "transaction.journal", &image) &&
                        read_identity(image, ledger, &identity) &&
                        durable_snapshot::read_journal(identity, &document) == S_OK && document.committed == !terminal,
                    kUncertain);
        if (terminal) {
            demand_that(storage::same_path(identity.install_root, root) &&
                            durable_compensation_marker::inspect(identity, root) == S_OK,
                        kUncertain);
            return;
        }
        for (const durable_journal::Event& event : document.events)
            demand_that(event.kind != durable_journal::Event::Kind::observation ||
                            event.observation.operation_status == S_OK,
                        kUncertain);
        ResourceStates original{};
        std::string prestate;
        const auto captured = [&](const char* action) {
            return durable_compensation_marker::prestate_captured(document, action, prestate);
        };
        demand_that(durable_snapshot::read_snapshot(identity, &original, &prestate) == S_OK &&
                        (captured("capture-x64-dev-host-migration") || captured("capture-install-or-repair")),
                    kUncertain);
    });
}
} // namespace boshiamy::installer::dev_host_migration_history
