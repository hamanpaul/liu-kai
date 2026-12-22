#pragma once

#include "dev_host_migration_rollback_command.hpp"

namespace boshiamy::installer::dev_host_migration_inspection_command {
namespace fs = std::filesystem;

struct TerminalLedgerRecord {
    durable_journal::Identity identity;
    std::string forward_journal_sha256;
    std::string original_snapshot_sha256;
    std::string terminal_marker_sha256;
    bool prestate_exact = false;
    bool file_rollback_exact = false;
};
struct Result {
    HRESULT status = E_UNEXPECTED;
    durable_journal::Identity identity;
    dev_host_migration_recovery::Report verification{};
    bool history_checked = false;
    HRESULT history_status = E_NOTIMPL;
    std::vector<TerminalLedgerRecord> terminal_ledgers;
};

/** 舊套件的 ledger 只有共用 profile 的舊格式內容；DisplayBackend 會把同一段內容與目前的顯示設定包在一起。 */
inline HRESULT comparable_profile(const ResourceState& recorded, ResourceState* actual) {
    profile_display_payload::Payload expected;
    profile_display_payload::Payload observed;
    HRESULT status = profile_display_payload::decode(recorded.private_data, &expected);
    if (status == S_OK) status = profile_display_payload::decode(actual->private_data, &observed);
    if (status == S_OK && !expected.has_display && expected.legacy == observed.legacy)
        actual->private_data = recorded.private_data;
    return status;
}
/** 目前狀態是否仍是 ledger 記錄的改動前狀態；不同時回傳 conflict。 */
inline HRESULT matches_prestate(const ResourceStates& recorded, ResourceStates current) {
    const ResourceState& expected = recorded[installer::detail::index(Resource::profile)];
    ResourceState& profile = current[installer::detail::index(Resource::profile)];
    ResourceState comparable = profile;
    comparable.private_data = expected.private_data;
    if (comparable != expected) return storage::conflict;
    const HRESULT status = comparable_profile(expected, &profile);
    return status == S_OK && current != recorded ? storage::conflict : status;
}

inline HRESULT read_terminal(const fs::path& ledger, const fs::path& root, const ResourceStates& current,
                             TerminalLedgerRecord* record) {
    const fs::path forward = ledger / "transaction.journal";
    const fs::path snapshot = ledger / "transaction.snapshot";
    const fs::path terminal = ledger / "terminal-compensation.journal";
    for (const fs::path& path : {forward, snapshot, terminal})
        if (!files::detail::absolute_no_reparse(path, true)) return E_ACCESSDENIED;
    std::string image;
    if (!durable_journal::detail::read_file(forward, &image)) return win32::last_hresult();
    durable_journal::Identity& identity = record->identity;
    durable_compensation_marker::Facts facts;
    if (!dev_host_migration_history::read_identity(image, ledger, &identity) || ledger.filename() != identity.token ||
        !storage::same_path(identity.install_root, root))
        return storage::conflict;
    record->forward_journal_sha256 = storage::sha256_bytes(image);
    record->original_snapshot_sha256 = storage::sha256_file(snapshot);
    record->terminal_marker_sha256 = storage::sha256_file(terminal);
    if (record->forward_journal_sha256.empty() || record->original_snapshot_sha256.empty() ||
        record->terminal_marker_sha256.empty() ||
        durable_compensation_marker::collect(identity, root, &facts) != S_OK ||
        durable_compensation_marker::inspect(identity, root) != S_OK)
        return storage::conflict;
    const HRESULT status = matches_prestate(facts.prestate, current);
    // collect() 與 inspect() 一起證明了終結紀錄綁定原來的部署指紋與目前的安裝目錄。
    record->prestate_exact = status == S_OK;
    record->file_rollback_exact = status == S_OK;
    return status;
}
inline HRESULT collect_terminal_ledgers(const fs::path& root, const ResourceStates& current,
                                        std::vector<TerminalLedgerRecord>* output) {
    std::vector<TerminalLedgerRecord> validated;
    const HRESULT status = dev_host_migration_history::each_ledger(root, [&](const fs::path& ledger) {
        bool present = false;
        if (!dev_host_migration_history::sidecar_presence(ledger / "terminal-compensation.journal", &present))
            return storage::uncertain;
        return present ? read_terminal(ledger, root, current, &validated.emplace_back()) : S_OK;
    });
    if (status == S_OK) *output = std::move(validated);
    return status;
}
inline bool terminal_pins_match(const std::vector<TerminalLedgerRecord>& records) {
    return std::all_of(records.begin(), records.end(), [](const TerminalLedgerRecord& record) {
        const fs::path ledger = record.identity.storage_root;
        const fs::path terminal = ledger / "terminal-compensation.journal";
        const dev_host_migration_rollback::ExpectedInputPins pins{record.forward_journal_sha256,
                                                                  record.original_snapshot_sha256};
        return pins.match(ledger) && files::detail::absolute_no_reparse(terminal, true) &&
            storage::sha256_file(terminal) == record.terminal_marker_sha256;
    });
}

inline HRESULT inspect(const InstallerCommand& command, Backend& backend, Result* result) {
    using dev_host_migration_recovery::Disposition;
    dev_host_migration_history::Lock lock;
    HRESULT status = lock.acquire();
    if (status == S_OK)
        status = dev_host_migration_rollback_command::load_identity(command, &result->identity,
                                                                    InstallerAction::inspect_dev_host_migration);
    if (status != S_OK) return status;
    const auto pins_match = [&] {
        return dev_host_migration_rollback_command::input_pins(command).match(result->identity.storage_root);
    };
    result->verification = dev_host_migration_recovery::inspect(result->identity, backend);
    if (result->verification.disposition == Disposition::reversed) return pins_match() ? S_OK : storage::conflict;
    if (result->verification.disposition != Disposition::active) return result->verification.status;
    result->history_checked = true;
    result->history_status = dev_host_migration_history::inspect(result->identity.install_root);
    if (result->history_status != S_OK) return result->history_status;
    ResourceStates current{};
    status = installer::detail::read_all(backend, current);
    if (status == S_OK)
        status = collect_terminal_ledgers(result->identity.install_root, current, &result->terminal_ledgers);
    if (status != S_OK) return status;
    // 回報前再次確認呼叫端指定的雜湊，並重做完整的登錄與檔案檢查。
    if (!pins_match() || !terminal_pins_match(result->terminal_ledgers)) return storage::conflict;
    ResourceStates final_state{};
    status = installer::detail::read_all(backend, final_state);
    if (status != S_OK) return status;
    const bool stable = final_state == current &&
        dev_host_migration_recovery::inspect(result->identity, backend).disposition == Disposition::active;
    return stable ? S_OK : storage::conflict;
}
inline Result execute(const InstallerCommand& command, Backend& backend) {
    Result result;
    try {
        result.status = inspect(command, backend, &result);
    } catch (...) {
        result.status = storage::uncertain;
    }
    if (result.status != S_OK) result.terminal_ledgers.clear();
    return result;
}
} // namespace boshiamy::installer::dev_host_migration_inspection_command
