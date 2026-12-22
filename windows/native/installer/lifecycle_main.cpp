#include "command_line.hpp"
#include "dev_host_migration_rollback_command.hpp"
#include "dev_host_migration_inspection_command.hpp"
#include "tsf_shared_store.hpp"
#include "tray_status.hpp"
#include "windows_profile_display_repair.hpp"
#include <iomanip>
#include <iostream>
#include <memory>
#include <vector>
namespace {
using namespace boshiamy::installer;

struct Apartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() {
        if (SUCCEEDED(status)) CoUninitialize();
    }
};

void json_string(const std::wstring& value) {
    std::cout << '"';
    for (wchar_t unit : value) {
        if (unit == L'"' || unit == L'\\') std::cout << '\\' << static_cast<char>(unit);
        else if (unit >= 32 && unit < 127) std::cout << static_cast<char>(unit);
        else std::cout << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                       << static_cast<unsigned>(static_cast<uint16_t>(unit)) << std::dec;
    }
    std::cout << '"';
}
/** HRESULT 以無號十進位輸出；沒有值的 optional 是 null；函式會自己寫出它的內容。 */
template <class Value> void json(const Value& value) {
    if constexpr (std::is_same_v<Value, bool>) std::cout << (value ? "true" : "false");
    else if constexpr (std::is_integral_v<Value>) std::cout << static_cast<std::make_unsigned_t<Value>>(value);
    else if constexpr (std::is_invocable_v<Value>) value();
    else if constexpr (std::is_convertible_v<Value, std::wstring>) json_string(value);
    else if constexpr (std::is_convertible_v<Value, std::string>) json_string(files::detail::widen_ascii(value));
    else if (value) json(*value);
    else std::cout << "null";
}
/** 依序寫出成對的欄位名與值；separator 是 '{' 時開始新物件，是 ',' 時接續前面的欄位。 */
template <class Value, class... Rest>
void members(char separator, const char* name, const Value& value, const Rest&... rest) {
    std::cout << separator << '"' << name << "\":";
    json(value);
    if constexpr (sizeof...(rest) > 0) members(',', rest...);
}
/** write(i) 寫出第 i 個物件的開頭與欄位，結尾的大括號由這裡補上。 */
template <class Write> void json_objects(size_t count, Write write) {
    std::cout << '[';
    for (size_t i = 0; i < count; ++i) {
        if (i) std::cout << ',';
        write(i);
        std::cout << '}';
    }
    std::cout << ']';
}
template <class Value> std::optional<Value> when(bool known, const Value& value) {
    return known ? std::optional<Value>(value) : std::nullopt;
}

int display_command(const InstallerCommand& command) {
    const auto report = profile_display_repair_windows::execute(command);
    members('{', "kind", "profile-display-repair",
        "operation", report.result.operation,
        "cleanup", report.result.cleanup,
        "read_only", report.read_only,
        "ready", report.ready,
        "write_access_opened", report.write_access_opened,
        "repair_started", report.repair_started,
        "before_sha256", report.before_sha256,
        "target_sha256", report.target_sha256,
        "branding_sha256", report.branding_sha256,
        "module", report.module,
        "ledger", report.ledger);
    std::cout << "}\n";
    return lifecycle_exit_code(report.result.operation, report.result.cleanup, S_OK);
}
int deployment_access_command(const InstallerCommand& command) {
    deployment_access::WindowsApi api;
    const auto result = deployment_access::check(command.expected_user_sid, api);
    members('{', "kind", "deployment-access-preflight",
        "read_only", true,
        "expected_user_sid", result.expected_sid,
        "actual_user_sid", result.actual_sid,
        "token_status", result.token_status,
        "identity_match", result.identity_match,
        "requested_access", deployment_access::kRequestedAccess,
        "category_parent", deployment_access::kCategoryParent,
        "category_checked", result.category_checked,
        "category_probed_path", result.category_probed_path,
        "category_open_status", when(result.category_checked, result.category_open_status),
        "item_parent", deployment_access::kItemParent,
        "item_checked", result.item_checked,
        "item_probed_path", result.item_probed_path,
        "item_open_status", when(result.item_checked, result.item_open_status),
        "access_ready", result.passed());
    std::cout << "}\n";
    return result.passed() ? 0 : 1;
}

// 以下三張表依列舉值的順序排列。
constexpr const char* kResourceNames[] = {
    "com_x64", "com_x86", "profile", "keyboard_category", "system_tray_category", "ui_element_category", "com-machine-x64",
};
constexpr const char* kTracePhaseNames[] = {
    "read", "apply", "apply_compensation", "restore", "restore_compensation", "health",
};
constexpr const char* kTraceStageNames[] = {
    "state_revalidation", "category_readback", "marker_read", "register_category", "category_readback_after_register",
    "profile_capabilities", "unregister_category", "unregister_category_compensation",
    "category_readback_after_compensation", "marker_write", "marker_remove", "final_readback", "final_verification",
    "profile_readback", "register_profile", "unregister_profile", "profile_icon_readback",
    "profile_user_state_restore", "profile_user_state_readback", "profile_user_state_verification",
    "final_user_state_verification", "final_marker_verification", "post_apply_verification",
};
static_assert(std::size(kResourceNames) == detail::index(Resource::count));
static_assert(std::size(kTraceStageNames) == static_cast<size_t>(SharedStoreTraceStage::PostApplyVerification) + 1);

void diagnostic_trace_json(const SharedStoreTrace& trace) {
    std::cout << ",\"diagnostic_trace\":{\"events\":";
    json_objects(trace.size(), [&](size_t i) {
        const SharedStoreTraceEvent& event = trace.data()[i];
        members('{', "stage", kTraceStageNames[static_cast<size_t>(event.stage)],
            "phase", kTracePhaseNames[static_cast<size_t>(event.phase)],
            "resource", kResourceNames[detail::index(event.resource)],
            "hr", event.status,
            "present_known", event.present_known,
            "capabilities_known", event.capabilities_known,
            "user_state_known", event.user_state_known);
        if (event.present_known) members(',', "present", event.present);
        if (event.capabilities_known) members(',', "capabilities", event.capabilities);
        if (event.required_capability) members(',', "required_capability", event.required_capability);
        if (event.user_state_known) members(',', "enabled", event.enabled, "is_default", event.is_default);
    });
    members(',', "dropped_count", trace.dropped_count());
    std::cout << '}';
}
void package_uninstall_json(const package_uninstall::Report& report, bool verified_absent) {
    std::wstring sid;
    deployment_access::WindowsApi().process_user_sid(&sid);
    std::cout << ",\"package_uninstall\":";
    members('{', "schema_version", 1,
        "executed", report.executed,
        "registrations_absent", verified_absent,
        "install_root", report.root.wstring(),
        "user_sid", sid,
        "version", report.installed.version,
        "manifest_sha256", report.installed.manifest_sha256,
        "inventory_fingerprint", report.inventory_fingerprint,
        "failure_stage", report.failure_stage,
        "modern_category_cleanup_started", report.modern_category_cleanup_started,
        "files", [&] {
            json_objects(report.inventory.size(), [&](size_t i) {
                const auto& file = report.inventory[i];
                members('{', "relative_path", file.relative_path, "sha256", file.sha256, "bytes", file.bytes);
            });
        });
    std::cout << '}';
}
// An API enumeration that omits a malformed profile cannot authorize
// file deletion while either exact registry leaf remains.
HRESULT profile_registry_absence() {
    profile_uninstall::WindowsStore raw(boshiamy::profile_display::windows_detail::profile_key_path());
    profile_uninstall::UserState user;
    bool machine = false;
    HRESULT status = raw.machine_present(&machine);
    if (status == S_OK) status = raw.read_user(&user);
    return status == S_OK && (machine || user.present) ? HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH) : status;
}
HRESULT status_report(Backend& backend, TsfSharedApi& api, HRESULT operation, HRESULT cleanup,
                      const SharedStoreTrace* trace, bool machine_policy = false,
                      const package_uninstall::Report* removal = nullptr,
                      package_categories::Store* categories = nullptr) {
    const SystemTrayObservation tray = observe_system_tray(api);
    HRESULT read_result = S_OK;
    /** 結束碼回報第一個不完整的觀察。 */
    const auto observe = [&](HRESULT status) {
        if (read_result == S_OK) read_result = status;
        return status == S_OK;
    };
    members('{', "kind", "windows-installer-lifecycle",
        "operation", operation,
        "cleanup", cleanup,
        "scope", machine_policy ? "user-and-machine-com-x64" : "current-user");
    std::cout << ",\"resources\":";
    bool all_absent = true;
    json_objects(std::size(kResourceNames), [&](size_t i) {
        const auto resource = static_cast<Resource>(i);
        const bool machine = resource == Resource::machine_com_x64;
        ResourceState state{};
        const HRESULT observed = backend.read(resource, &state);
        all_absent = observe(observed) && state == ResourceState{} && all_absent;
        members('{', "name", kResourceNames[i],
            "read_result", observed,
            "present", state.present,
            "lifecycle_owned", state.created_by_lifecycle);
        if (resource == Resource::com_x64 || resource == Resource::com_x86 || machine)
            members(',', "scope", machine ? "machine" : "current-user",
                "hive", machine ? "HKLM" : "HKCU",
                "registry_view", resource == Resource::com_x86 ? 32 : 64,
                "path", state.path,
                "owner", state.owner);
    });
    bool enabled = false, is_default = false;
    HRESULT user_result = tray.profile_status;
    if (user_result == S_OK) user_result = tray.profile_present ? api.profile_user_state(&enabled, &is_default) : S_FALSE;
    // S_FALSE is expected only for skipped reads of a known absent profile.
    // An incomplete read of an existing/unknown profile must not become a
    // successful status exit or falsely report disabled/default=false.
    const bool profile_known = tray.profile_status == S_OK, category_known = tray.category_status == S_OK;
    const bool profile_absent = profile_known && !tray.profile_present;
    if (!profile_absent) {
        observe(user_result);
        if (profile_known) observe(tray.profile_caps_status);
    }
    observe(tray.category_status);
    const bool user_known = profile_absent || user_result == S_OK;
    members(',', "user_enabled_result", user_result,
        "user_enabled", when(user_known, enabled),
        "is_default_profile", when(user_known, is_default),
        "profile_present_result", tray.profile_status,
        "profile_present", when(profile_known, tray.profile_present),
        "profile_caps_result", tray.profile_caps_status,
        "profile_caps", when(tray.profile_caps_status == S_OK, tray.profile_caps),
        "system_tray_category_result", tray.category_status,
        "system_tray_category_present", when(category_known, tray.category_present),
        "system_tray_supported", [&] { std::cout << support_state_json(tray.support); });
    if (categories) {
        package_categories::Categories present_categories;
        const HRESULT category_result = categories->read(&present_categories);
        all_absent = observe(category_result) && present_categories.empty() && all_absent;
        members(',', "all_categories_result", category_result,
            "all_categories_count", when(category_result == S_OK, present_categories.size()));
        if (profile_absent) {
            const HRESULT raw_result = profile_registry_absence();
            all_absent = observe(raw_result) && all_absent;
            members(',', "profile_registry_absence_result", raw_result);
        }
    }
    if (removal && removal->registrations_absent && !all_absent) observe(HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH));
    members(',', "readback", read_result);
    if (trace) diagnostic_trace_json(*trace);
    if (removal) package_uninstall_json(*removal, removal->registrations_absent && all_absent &&
        lifecycle_exit_code(operation, cleanup, read_result) == 0);
    std::cout << "}\n";
    return read_result;
}

/** 移轉紀錄的身分；檢視的本體與每一份已終止的紀錄共用。 */
void ledger_members(char separator, const durable_journal::Identity& identity, bool with_storage_root,
                    const std::string& forward_journal, const std::string& original_snapshot) {
    members(separator, "schema_version", identity.schema_version,
        "owner", identity.owner,
        "install_root", identity.install_root);
    if (with_storage_root) members(',', "storage_root", identity.storage_root);
    members(',', "ledger_dir", identity.storage_root,
        "token", identity.token,
        "package_version", identity.package_version,
        "package_manifest_sha256", identity.package_manifest_sha256,
        "forward_journal_sha256", forward_journal,
        "original_snapshot_sha256", original_snapshot);
}
const char* disposition_name(const dev_host_migration_recovery::Report& verification) {
    using dev_host_migration_recovery::Disposition;
    if (verification.disposition == Disposition::active) return "active";
    return verification.disposition == Disposition::reversed ? "reversed" : "uncertain";
}
int inspect_migration(const InstallerCommand& command, Backend& backend) {
    const auto result = dev_host_migration_inspection_command::execute(command, backend);
    members('{', "kind", "x64-dev-host-migration-inspection",
        "read_only", true,
        "status", result.status,
        "verification", result.verification.status,
        "disposition", disposition_name(result.verification),
        "history_checked", result.history_checked,
        "history_status", when(result.history_checked, result.history_status));
    ledger_members(',', result.identity, true, command.expected_forward_journal_sha256,
        command.expected_original_snapshot_sha256);
    members(',', "verified_resource_count", result.status == S_OK ? 6 : 0);
    std::cout << ",\"terminal_compensated_ledgers\":";
    json_objects(result.terminal_ledgers.size(), [&](size_t i) {
        const auto& record = result.terminal_ledgers[i];
        ledger_members('{', record.identity, false, record.forward_journal_sha256, record.original_snapshot_sha256);
        members(',', "terminal_marker_sha256", record.terminal_marker_sha256,
            "prestate_exact", record.prestate_exact,
            "file_rollback_exact", record.file_rollback_exact);
    });
    std::cout << "}\n";
    return result.status == S_OK ? 0 : 1;
}
int migration_command(const InstallerCommand& command, WindowsInstallerBackend& backend, const SharedStoreTrace& trace) {
    boshiamy::profile_display::WindowsProfileDisplayBackend profiles;
    if (profiles.ready() != S_OK) {
        std::cerr << "Profile reader unavailable\n";
        return 1;
    }
    profile_display_windows::WindowsDisplayAccess access(profiles);
    if (access.open(KEY_QUERY_VALUE) != S_OK) {
        std::cerr << "Profile query unavailable\n";
        return 1;
    }
    profile_display_backend::DisplayBackend captured(backend, access,
        profile_display_backend::Mode::existing_profile_metadata);
    if (command.action == InstallerAction::inspect_dev_host_migration) return inspect_migration(command, captured);

    const bool rollback = command.action == InstallerAction::rollback_dev_host_migration;
    dev_host_migration_rollback_command::Result rolled;
    if (rollback) rolled = dev_host_migration_rollback_command::execute(command, captured);
    else rolled.transaction = execute_installer_command(captured, command);
    ResourceStates state{};
    const HRESULT observed = detail::read_all(captured, state);
    const auto& [operation, cleanup] = rolled.transaction;
    members('{', "kind", rollback ? "x64-dev-host-migration-rollback" : "x64-dev-host-migration",
        "operation", operation,
        "cleanup", cleanup,
        "readback", observed);
    if (rollback) members(',', "verification", rolled.verification.status, "disposition", disposition_name(rolled.verification));
    members(',', "current_x64_path", state[0].path);
    if (command.diagnostic_trace) diagnostic_trace_json(trace);
    std::cout << "}\n";
    return rollback ? dev_host_migration_rollback_command::exit_code(rolled, observed)
                    : lifecycle_exit_code(operation, cleanup, observed);
}
int lifecycle_command(const InstallerCommand& command) {
    const auto action = command.action;
    const std::wstring& owner = command.request.owner;
    WindowsTsfSharedApi api;
    if (FAILED(api.ready())) {
        std::cerr << "TSF managers unavailable\n";
        return 1;
    }
    SharedStoreTrace trace;
    SharedStoreTrace* requested_trace = command.diagnostic_trace ? &trace : nullptr;
    RegistryOwnerMarkerStore markers(HKEY_CURRENT_USER, kMarkerRoot, kInstallerTsfClsid, owner);
    WindowsTsfSharedStore shared(api, markers, owner, requested_trace, action == InstallerAction::deploy_package ?
        ProfileRelocationPolicy::package_borrowed_metadata : ProfileRelocationPolicy::owned_only);
    const bool machine_policy = command.request.include_machine_com_x64;
    std::filesystem::path managed_root;
    if (machine_policy) managed_root = command.deployment.install_root;
    if (action == InstallerAction::deploy_package) managed_root = managed_root.lexically_normal();
    dev_host_migration_history::Lock entry_lock;
    if (!read_only(action) && entry_lock.acquire() != S_OK) {
        std::cerr << "Another lifecycle operation owns the shared registration lock\n";
        return 1;
    }
    std::unique_ptr<WindowsInstallerBackend> backend;
    const HRESULT opened = WindowsInstallerBackend::open_scope(kInstallerTsfClsid, owner, shared, &backend,
        machine_policy, managed_root.wstring(), read_only(action) ? KEY_READ : KEY_READ | KEY_WRITE);
    if (FAILED(opened)) {
        std::cerr << "Cannot open explicit COM scope (HRESULT=" << static_cast<uint32_t>(opened) << ")\n";
        return 1;
    }
    if (action == InstallerAction::migrate_dev_host || action == InstallerAction::rollback_dev_host_migration) {
        // Legacy migration/recovery commands have no machine-scope ledger. They
        // must not change one half of a tracked paired registration.
        ResourceState machine;
        if (backend->read(Resource::machine_com_x64, &machine) != S_OK || machine.present) {
            std::cerr << "Tracked machine COM requires the scoped lifecycle command\n";
            return 1;
        }
    }
    if (action == InstallerAction::migrate_dev_host || action == InstallerAction::rollback_dev_host_migration ||
        action == InstallerAction::inspect_dev_host_migration) return migration_command(command, *backend, trace);

    package_uninstall::Report removal;
    const bool removing = action == InstallerAction::uninstall_package_registration;
    package_uninstall::Report* reported_removal =
        removing || action == InstallerAction::plan_uninstall_package ? &removal : nullptr;
    package_categories::WindowsStore categories;
    LifecycleResult transaction = execute_installer_command(*backend, command, reported_removal, &categories);
    const auto report = [&](Backend& observed_backend, TsfSharedApi& observed_api, package_categories::Store& observed_categories) {
        const HRESULT observed = status_report(observed_backend, observed_api, transaction.operation, transaction.cleanup,
            requested_trace, machine_policy, reported_removal, &observed_categories);
        return lifecycle_exit_code(transaction.operation, transaction.cleanup, observed);
    };
    if (removing) {
        // Reopen both TSF managers and registry adapters. The package wrapper
        // additionally checks --status in a separate process before deletion.
        WindowsTsfSharedApi verified_api;
        WindowsTsfSharedStore verified_shared(verified_api, markers, owner);
        std::unique_ptr<WindowsInstallerBackend> verified_backend;
        HRESULT verified = verified_api.ready();
        if (verified == S_OK) verified = WindowsInstallerBackend::open_scope(kInstallerTsfClsid, owner, verified_shared,
            &verified_backend, true, managed_root.wstring(), KEY_READ);
        if (verified == S_OK) {
            package_categories::WindowsStore verified_categories;
            return report(*verified_backend, verified_api, verified_categories);
        }
        if (transaction.operation == S_OK) transaction.operation = verified;
        removal.failure_stage = "independent-registration-readback";
    }
    return report(*backend, api, categories);
}
}

int wmain(int argc, wchar_t** argv) {
    const std::vector<std::wstring> args(argv + std::min(argc, 1), argv + argc);
    if (args.size() == 1) {
        if (args[0] == independent_categories::child_argument) return independent_categories::child_main();
        if (args[0] == independent_categories::caps_argument) return independent_categories::caps_child_main();
        if (args[0] == independent_categories::profile_argument) return independent_categories::profile_child_main();
    }
    try {
        const auto command = parse_installer_command(args);
        if (command.action == InstallerAction::check_deployment_access) return deployment_access_command(command);
        Apartment apartment;
        if (FAILED(apartment.status)) {
            std::cerr << "COM initialization failed\n";
            return 1;
        }
        if (command.action == InstallerAction::plan_display || command.action == InstallerAction::repair_display)
            return display_command(command);
        return lifecycle_command(command);
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\nUsage: LiuKaiInstaller --status [--machine-com-x64] OR "
            "--install|--repair|--uninstall <x64 DLL> <x86 DLL> <stable icon DLL> <expected old x64 DLL|-> <expected old x86 DLL|-> OR "
            "--uninstall-x64 <expected old x64 DLL> [--machine-com-x64] OR "
            "--plan-uninstall-package <managed root> OR --uninstall-package-registration <managed root> [--diagnostic-trace] OR "
            "--migrate-dev-host <x64 package root> <new managed root> <expected old x64 DLL> <expected old DLL SHA-256> OR "
            "--rollback-dev-host-migration <managed root> <ledger dir> <expected token> <forward journal SHA-256> <original snapshot SHA-256> OR "
            "--inspect-dev-host-migration <managed root> <ledger dir> <expected token> <forward journal SHA-256> <original snapshot SHA-256> OR "
            "--check-deployment-access <expected-user-SID> OR "
            "--plan-display <installed root> OR --repair-display <installed root> <expected full PDS1 SHA-256> <expected branding SHA-256> OR "
            "--deploy-package <package root> <install root> <expected old version|-> <expected old CLI SHA-256|-> <expected old branding SHA-256|-> [--machine-com-x64]\n";
        return 2;
    }
}
