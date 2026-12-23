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

/** 目前狀態必須仍是 ledger 記錄的改動前狀態。 */
inline void demand_prestate(const ResourceStates& recorded, ResourceStates current) {
    const ResourceState& expected = recorded[installer::detail::index(Resource::profile)];
    ResourceState& profile = current[installer::detail::index(Resource::profile)];
    const auto private_data = std::exchange(profile.private_data, expected.private_data);
    demand_that(profile == expected, kConflict);
    // 舊套件的 ledger 只有共用 profile 的舊格式內容；DisplayBackend 會把同一段內容與目前的顯示設定包在一起。
    profile_display_payload::Payload original;
    profile_display_payload::Payload observed;
    demand(profile_display_payload::decode(expected.private_data, &original));
    demand(profile_display_payload::decode(private_data, &observed));
    if (original.has_display || original.legacy != observed.legacy) profile.private_data = private_data;
    demand_that(current == recorded, kConflict);
}

inline void read_terminal(const fs::path& ledger, const fs::path& root, const ResourceStates& current,
                          TerminalLedgerRecord* record) {
    const fs::path forward = ledger / "transaction.journal";
    const fs::path snapshot = ledger / "transaction.snapshot";
    const fs::path terminal = ledger / "terminal-compensation.journal";
    for (const fs::path& path : {forward, snapshot, terminal})
        demand_that(files::detail::absolute_no_reparse(path, true), E_ACCESSDENIED);
    std::string image;
    demand_api(durable_journal::detail::read_file(forward, &image));
    durable_journal::Identity& identity = record->identity;
    demand_that(dev_host_migration_history::read_identity(image, ledger, &identity) &&
                    ledger.filename() == identity.token && storage::same_path(identity.install_root, root),
                kConflict);
    record->forward_journal_sha256 = storage::sha256_bytes(image);
    record->original_snapshot_sha256 = storage::sha256_file(snapshot);
    record->terminal_marker_sha256 = storage::sha256_file(terminal);
    durable_compensation_marker::Facts facts;
    // collect() 與 inspect() 一起證明了終結紀錄綁定原來的部署指紋與目前的安裝目錄。
    demand_that(!record->forward_journal_sha256.empty() && !record->original_snapshot_sha256.empty() &&
                    !record->terminal_marker_sha256.empty() &&
                    durable_compensation_marker::collect(identity, root, &facts) == S_OK &&
                    durable_compensation_marker::inspect(identity, root) == S_OK,
                kConflict);
    demand_prestate(facts.prestate, current);
    record->prestate_exact = true;
    record->file_rollback_exact = true;
}
inline bool terminal_pins_match(const TerminalLedgerRecord& record) {
    const fs::path ledger = record.identity.storage_root;
    const fs::path terminal = ledger / "terminal-compensation.journal";
    const dev_host_migration_rollback::ExpectedInputPins pins{record.forward_journal_sha256,
                                                              record.original_snapshot_sha256};
    return pins.match(ledger) && files::detail::absolute_no_reparse(terminal, true) &&
        storage::sha256_file(terminal) == record.terminal_marker_sha256;
}

inline void inspect(const InstallerCommand& command, Backend& backend, Result* result) {
    using dev_host_migration_recovery::Disposition;
    dev_host_migration_history::Lock lock;
    demand(lock.acquire());
    const durable_journal::Identity& identity = result->identity;
    demand(dev_host_migration_rollback_command::load_identity(command, &result->identity,
                                                              InstallerAction::inspect_dev_host_migration));
    const auto demand_pins = [&] {
        demand_that(dev_host_migration_rollback_command::input_pins(command).match(identity.storage_root), kConflict);
    };
    result->verification = dev_host_migration_recovery::inspect(identity, backend);
    if (result->verification.disposition == Disposition::reversed) return demand_pins();
    demand(result->verification.status);
    result->history_checked = true;
    result->history_status = dev_host_migration_history::inspect(identity.install_root);
    demand(result->history_status);
    ResourceStates current{};
    demand(installer::detail::read_all(backend, current));
    std::vector<TerminalLedgerRecord>& terminal = result->terminal_ledgers;
    demand(durable_cli::detail::each_ledger(
        dev_host_migration_history::ledger_base(identity.install_root), [&](const fs::path& ledger) {
            if (dev_host_migration_history::sidecar_present(ledger / "terminal-compensation.journal", kUncertain))
                read_terminal(ledger, identity.install_root, current, &terminal.emplace_back());
        }));
    // 回報前再次確認呼叫端指定的雜湊，並重做完整的登錄與檔案檢查。
    demand_pins();
    demand_that(std::all_of(terminal.begin(), terminal.end(), terminal_pins_match), kConflict);
    demand(installer::detail::verify_unchanged(backend, current));
    demand_that(dev_host_migration_recovery::inspect(identity, backend).disposition == Disposition::active, kConflict);
}
inline Result execute(const InstallerCommand& command, Backend& backend) {
    Result result;
    result.status = attempt(kUncertain, [&] { inspect(command, backend, &result); });
    if (result.status != S_OK) result.terminal_ledgers.clear();
    return result;
}
} // namespace boshiamy::installer::dev_host_migration_inspection_command
