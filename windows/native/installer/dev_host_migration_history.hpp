#pragma once

#include "durable_cli_session.hpp"

namespace boshiamy::installer::dev_host_migration_history {
namespace fs = std::filesystem;
using Lock = durable_cli::detail::MachineScopeLock;

inline fs::path ledger_base(const fs::path& root) {
    return root.lexically_normal().parent_path() / durable_cli::ledger_namespace(false) / "LiuKai-TSF-v1";
}
/** 附屬檔案是否存在；查詢失敗或是連結時回傳 false。 */
inline bool sidecar_presence(const fs::path& path, bool* present) {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    *present = fs::exists(status);
    return (!error || error == std::errc::no_such_file_or_directory) && !fs::is_symlink(status) &&
        !(*present && files::detail::reparse(path));
}
/** 日誌標頭的身分屬於使用者範圍的本程式，而且綁定這個 ledger 目錄。 */
inline bool read_identity(const std::string& image, const fs::path& ledger, durable_journal::Identity* identity) {
    durable_journal::detail::Digest chain{};
    size_t at = 0;
    return durable_journal::detail::parse_header(image, &at, identity, &chain) && identity->schema_version == 2 &&
        identity->owner == "LiuKai-TSF-v1" && storage::same_path(identity->storage_root, ledger);
}
/** 對每個 ledger 目錄呼叫 visit，直到它回傳失敗；目錄本身有疑問時回傳 uncertain。 */
template <typename Visit> HRESULT each_ledger(const fs::path& root, const Visit& visit) {
    const fs::path base = ledger_base(root);
    std::error_code error;
    if (!fs::exists(base, error)) return error ? storage::uncertain : S_OK;
    if (!files::detail::absolute_no_reparse(base, true) || !fs::is_directory(base)) return storage::uncertain;
    size_t count = 0;
    for (const auto& entry : fs::directory_iterator(base)) {
        if (++count > 1024 || !files::detail::absolute_no_reparse(entry.path(), true) || !entry.is_directory())
            return storage::uncertain;
        const HRESULT status = visit(entry.path());
        if (status != S_OK) return status;
    }
    return S_OK;
}

/** ledger 是完整提交的安裝或遷移，或帶有終結證明的失敗部署。 */
inline bool settled(const fs::path& ledger, const fs::path& root) {
    bool journal = false;
    bool snapshot = false;
    bool terminal = false;
    // 已反轉或進行中的遷移不能被之後的部署默默沿用；它的補償只由遷移復原檢查分類。
    if (!sidecar_presence(ledger / "rollback.journal", &journal) || journal ||
        !sidecar_presence(ledger / "rollback.snapshot", &snapshot) || snapshot ||
        !sidecar_presence(ledger / "terminal-compensation.journal", &terminal))
        return false;
    std::string image;
    durable_journal::Identity identity;
    durable_journal::Document document;
    if (!durable_journal::detail::read_file(ledger / "transaction.journal", &image) ||
        !read_identity(image, ledger, &identity) ||
        durable_snapshot::read_journal(identity, &document) != S_OK)
        return false;
    if (terminal)
        return storage::same_path(identity.install_root, root) && !document.committed &&
            durable_compensation_marker::inspect(identity, root) == S_OK;
    ResourceStates original{};
    std::string prestate;
    const auto captured = [&](const char* action) {
        return durable_compensation_marker::prestate_captured(document, action, prestate);
    };
    const auto failed = [](const durable_journal::Event& event) {
        return event.kind == durable_journal::Event::Kind::observation && event.observation.operation_status != S_OK;
    };
    return document.committed && std::none_of(document.events.begin(), document.events.end(), failed) &&
        durable_snapshot::read_snapshot(identity, &original, &prestate) == S_OK &&
        (captured("capture-x64-dev-host-migration") || captured("capture-install-or-repair"));
}
// 安裝目錄可能已回復，但外部日誌仍保有不明的 COM 復原狀態；不能只憑安裝目錄不存在就認定沒有紀錄。
inline HRESULT inspect(const fs::path& root) {
    try {
        return each_ledger(root, [&](const fs::path& ledger) {
            return settled(ledger, root) ? S_OK : storage::uncertain;
        });
    } catch (...) {
        return storage::uncertain;
    }
}
} // namespace boshiamy::installer::dev_host_migration_history
