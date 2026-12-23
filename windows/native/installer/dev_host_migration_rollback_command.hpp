#pragma once

#include "command_line.hpp"
#include "dev_host_migration_rollback.hpp"

namespace boshiamy::installer::dev_host_migration_rollback_command {
namespace fs = std::filesystem;

struct Result {
    LifecycleResult transaction{E_NOTIMPL, S_OK};
    dev_host_migration_recovery::Report verification{};
    durable_journal::Identity identity{};
};

inline dev_host_migration_rollback::ExpectedInputPins input_pins(const InstallerCommand& command) {
    return {command.expected_forward_journal_sha256, command.expected_original_snapshot_sha256};
}
/** 驗證命令列指定的 ledger 與雜湊，並讀出其中的交易身分。 */
inline HRESULT load_identity(const InstallerCommand& command, durable_journal::Identity* output,
                             InstallerAction allowed_action = InstallerAction::rollback_dev_host_migration) {
    if (!output) return E_POINTER;
    *output = {};
    return attempt(kUncertain, [&] {
        const fs::path root = command.deployment.install_root;
        const fs::path ledger = command.rollback_ledger_dir;
        const fs::path forward = ledger / "transaction.journal";
        const fs::path original = ledger / "transaction.snapshot";
        const std::string& token = command.rollback_token;
        const auto pins = input_pins(command);
        demand_that(command.action == allowed_action && command.deployment.owner == "LiuKai-TSF-v1" &&
                        root.is_absolute() && ledger.is_absolute() && storage::lowercase_hex(token, 32) &&
                        pins.valid() && ledger.filename() == token &&
                        storage::same_path(ledger, dev_host_migration_history::ledger_base(root) / token),
                    E_INVALIDARG);
        for (const fs::path& path : {root, ledger, forward, original})
            demand_that(files::detail::absolute_no_reparse(path, true), E_ACCESSDENIED);
        std::string image;
        durable_journal::Identity identity;
        demand_api(durable_journal::detail::read_file(forward, &image));
        demand_that(storage::sha256_bytes(image) == pins.forward_journal_sha256 &&
                        storage::sha256_file(original) == pins.original_snapshot_sha256 &&
                        dev_host_migration_history::read_identity(image, ledger, &identity) &&
                        identity.token == token && storage::same_path(identity.install_root, root),
                    kConflict);
        *output = std::move(identity);
    });
}

inline Result execute(const InstallerCommand& command, Backend& backend) {
    Result result;
    result.transaction = {load_identity(command, &result.identity)};
    if (result.transaction.operation != S_OK) return result;
    const auto pins = input_pins(command);
    result.transaction = dev_host_migration_rollback::execute(result.identity, backend, &pins);
    result.verification = dev_host_migration_recovery::inspect(result.identity, backend);
    return result;
}

inline int exit_code(const Result& result, HRESULT observed) {
    const bool completed = result.transaction.operation == S_OK || result.transaction.operation == S_FALSE;
    return completed && result.transaction.cleanup == S_OK && observed == S_OK &&
        result.verification.disposition == dev_host_migration_recovery::Disposition::reversed ? 0 : 1;
}
} // namespace boshiamy::installer::dev_host_migration_rollback_command
