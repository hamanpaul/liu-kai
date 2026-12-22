#ifndef LIUKAI_INSTALLER_COMMAND_LINE_HPP
#define LIUKAI_INSTALLER_COMMAND_LINE_HPP
#include "deployment_coordinator.hpp"
#include "durable_cli_session.hpp"
#include "dev_host_package_migration.hpp"
#include "deployment_access_preflight.hpp"
#include "package_uninstall.hpp"
#include <algorithm>
#include <stdexcept>

namespace boshiamy::installer {

enum class InstallerAction {
    status, install, repair, uninstall, deploy_package, uninstall_x64, plan_display, repair_display,
    migrate_dev_host, rollback_dev_host_migration, inspect_dev_host_migration, check_deployment_access,
    plan_uninstall_package, uninstall_package_registration
};
struct InstallerCommand {
    InstallerAction action;
    InstallRequest request;
    files::DeploymentRequest deployment;
    std::string expected_display_sha256;
    std::string expected_branding_sha256;
    std::string expected_old_dll_sha256;
    std::filesystem::path rollback_ledger_dir;
    std::string rollback_token;
    std::string expected_forward_journal_sha256;
    std::string expected_original_snapshot_sha256;
    std::wstring expected_user_sid;
    bool diagnostic_trace = false;
};
struct ActionSyntax {
    const wchar_t* name;
    size_t arguments; // 含動作本身，不含結尾旗標。
    InstallerAction action;
    bool machine_com, trace;
};
inline constexpr ActionSyntax kActionSyntax[] = {
    {L"--status", 1, InstallerAction::status, true, false},
    {L"--install", 6, InstallerAction::install, false, true},
    {L"--repair", 6, InstallerAction::repair, false, true},
    {L"--uninstall", 6, InstallerAction::uninstall, false, true},
    {L"--deploy-package", 6, InstallerAction::deploy_package, true, true},
    {L"--uninstall-x64", 2, InstallerAction::uninstall_x64, true, true},
    {L"--plan-display", 2, InstallerAction::plan_display, false, false},
    {L"--repair-display", 4, InstallerAction::repair_display, false, false},
    {L"--migrate-dev-host", 5, InstallerAction::migrate_dev_host, false, true},
    {L"--rollback-dev-host-migration", 6, InstallerAction::rollback_dev_host_migration, false, false},
    {L"--inspect-dev-host-migration", 6, InstallerAction::inspect_dev_host_migration, false, false},
    {L"--check-deployment-access", 2, InstallerAction::check_deployment_access, false, false},
    {L"--plan-uninstall-package", 2, InstallerAction::plan_uninstall_package, false, false},
    {L"--uninstall-package-registration", 2, InstallerAction::uninstall_package_registration, false, true},
};

inline constexpr char kMalformedDisplay[] = "Display repair requires full snapshot and branding SHA-256 tokens";
inline constexpr char kMalformedRollback[] = "Rollback token or pinned SHA-256 is malformed";
inline constexpr char kMalformedUpgrade[] = "Expected-old version/hash token is malformed";

/** 不是純 ASCII 可見字元時傳回空字串，之後的格式檢查自然會拒絕。 */
inline std::string ascii_token(const std::wstring& value) {
    const bool printable = std::all_of(value.begin(), value.end(), [](wchar_t c) { return c >= 0x20 && c <= 0x7e; });
    return printable ? std::string(value.begin(), value.end()) : std::string();
}
inline bool canonical_rollback_path(const std::wstring& value) {
    if (!detail::absolute_path(value) || value.find(L'\0') != std::wstring::npos) return false;
    const std::filesystem::path path(value);
    return !path.filename().empty() && path == path.lexically_normal() &&
        std::none_of(path.begin(), path.end(), [](const auto& part) { return part == L"." || part == L".."; });
}
inline int lifecycle_exit_code(HRESULT operation, HRESULT cleanup, HRESULT observed) {
    return operation == S_OK && cleanup == S_OK && observed == S_OK ? 0 : 1;
}

inline InstallerCommand parse_installer_command(std::vector<std::wstring> args) {
    const auto require = [](bool valid, const char* message) {
        if (!valid) throw std::invalid_argument(message);
    };
    const auto pinned_hash = [&](size_t index, const char* message) {
        std::string hash = ascii_token(args[index]);
        require(files::detail::valid_hash(hash), message);
        return hash;
    };
    const auto syntax = std::find_if(std::begin(kActionSyntax), std::end(kActionSyntax),
        [&](const ActionSyntax& row) { return !args.empty() && args[0] == row.name; });
    const bool named = syntax != std::end(kActionSyntax);
    InstallerCommand command{};
    auto& request = command.request;
    auto& deployment = command.deployment;
    request.owner = L"LiuKai-TSF-v1";
    deployment.owner = "LiuKai-TSF-v1";
    const auto machine_flag = std::find(args.begin(), args.end(), L"--machine-com-x64");
    if (machine_flag != args.end()) {
        require(named && syntax->machine_com && machine_flag == args.end() - 1,
            "--machine-com-x64 must be the final argument on deploy-package/status/uninstall-x64");
        args.pop_back();
        request.include_machine_com_x64 = deployment.include_machine_com_x64 = true;
        request.include_x86 = false;
    }
    const auto trace_flag = std::find(args.begin(), args.end(), L"--diagnostic-trace");
    if (trace_flag != args.end()) {
        require(trace_flag == args.end() - 1, "--diagnostic-trace must be the final argument");
        require(named && syntax->trace, "--diagnostic-trace is supported only for TSF registration actions");
        args.pop_back();
        command.diagnostic_trace = true;
    }
    if (!named || args.size() != syntax->arguments) {
        require(args.size() == 6, "Expected action and five absolute path arguments");
        require(false, "Unknown installer action");
    }
    command.action = syntax->action;
    switch (command.action) {
    case InstallerAction::status:
        break;
    case InstallerAction::check_deployment_access:
        require(deployment_access::canonical_sid(args[1]), "Expected user SID must be a canonical SID");
        command.expected_user_sid = args[1];
        break;
    case InstallerAction::plan_uninstall_package:
    case InstallerAction::uninstall_package_registration:
        require(canonical_rollback_path(args[1]), "Package uninstall requires a canonical absolute root");
        deployment.install_root = args[1];
        request.include_machine_com_x64 = deployment.include_machine_com_x64 = true;
        request.include_x86 = false;
        break;
    case InstallerAction::migrate_dev_host:
        require(std::all_of(args.begin() + 1, args.begin() + 4, profile_display_plan::detail::valid_stable_module),
            "Migration package/root/old DLL paths must be absolute");
        command.expected_old_dll_sha256 = pinned_hash(4, "Migration requires expected old DLL SHA-256");
        deployment.package_root = args[1];
        deployment.install_root = args[2];
        request.expected_x64_path = args[3];
        request.include_x86 = false;
        break;
    case InstallerAction::rollback_dev_host_migration:
    case InstallerAction::inspect_dev_host_migration:
        require(canonical_rollback_path(args[1]) && canonical_rollback_path(args[2]),
            "Rollback managed root and ledger must be absolute paths");
        command.rollback_token = ascii_token(args[3]);
        require(command.rollback_token.size() == 32 &&
            command.rollback_token.find_first_not_of("0123456789abcdef") == std::string::npos, kMalformedRollback);
        command.expected_forward_journal_sha256 = pinned_hash(4, kMalformedRollback);
        command.expected_original_snapshot_sha256 = pinned_hash(5, kMalformedRollback);
        deployment.install_root = args[1];
        command.rollback_ledger_dir = args[2];
        require(command.rollback_ledger_dir.filename() == args[3], "Rollback ledger basename must match token");
        break;
    case InstallerAction::plan_display:
    case InstallerAction::repair_display:
        require(detail::absolute_path(args[1]) && args[1].find(L'\0') == std::wstring::npos,
            "Installed package root must be absolute");
        deployment.install_root = args[1];
        if (command.action == InstallerAction::plan_display) break;
        command.expected_display_sha256 = pinned_hash(2, kMalformedDisplay);
        command.expected_branding_sha256 = pinned_hash(3, kMalformedDisplay);
        break;
    case InstallerAction::uninstall_x64: {
        require(detail::absolute_path(args[1]), "Expected x64 DLL path must be absolute");
        request.include_x86 = false;
        request.x64_binary_path = request.expected_x64_path = args[1];
        if (!request.include_machine_com_x64) break;
        require(canonical_rollback_path(args[1]), "Machine uninstall requires a canonical installed DLL path");
        const std::filesystem::path dll(args[1]), architecture = dll.parent_path();
        const std::filesystem::path version = architecture.parent_path();
        const auto named_as = [](const std::filesystem::path& path, const wchar_t* name) {
            return _wcsicmp(path.filename().c_str(), name) == 0;
        };
        require(named_as(dll, L"BoshiamyTsf.dll") && named_as(architecture, L"x64") &&
            named_as(version.parent_path(), L"versions") && !version.filename().empty(),
            "Machine uninstall requires a managed version x64 DLL path");
        deployment.install_root = version.parent_path().parent_path();
        break;
    }
    case InstallerAction::deploy_package: {
        require(detail::absolute_path(args[1]) && detail::absolute_path(args[2]),
            "Package and install roots must be absolute");
        deployment.package_root = args[1];
        deployment.install_root = args[2];
        const auto absent = std::count(args.begin() + 3, args.end(), L"-");
        if (absent == 3) break;
        require(!absent, "Expected-old version and hashes must be all '-' or all explicit");
        deployment.expected_old_version = ascii_token(args[3]);
        require(files::detail::safe_label(deployment.expected_old_version), kMalformedUpgrade);
        deployment.expected_old_cli_sha256 = pinned_hash(4, kMalformedUpgrade);
        deployment.expected_old_branding_sha256 = pinned_hash(5, kMalformedUpgrade);
        break;
    }
    case InstallerAction::install:
    case InstallerAction::repair:
    case InstallerAction::uninstall:
        require(std::all_of(args.begin() + 1, args.begin() + 4, detail::absolute_path),
            "Package paths must be absolute");
        require(std::all_of(args.begin() + 4, args.end(),
            [](const std::wstring& path) { return path.empty() || path == L"-" || detail::absolute_path(path); }),
            "Expected old paths must be absolute or '-' for absence");
        request.x64_binary_path = args[1];
        request.x86_binary_path = args[2];
        request.icon_path = args[3];
        request.expected_x64_path = args[4] == L"-" ? L"" : args[4];
        request.expected_x86_path = args[5] == L"-" ? L"" : args[5];
        require(command.action != InstallerAction::uninstall ||
            (!request.expected_x64_path.empty() && !request.expected_x86_path.empty()),
            "Uninstall requires both expected installed DLL paths");
        break;
    }
    return command;
}

/** 只讀取、不需要獨占登錄的動作。 */
inline bool read_only(InstallerAction action) {
    return action == InstallerAction::status || action == InstallerAction::check_deployment_access ||
        action == InstallerAction::plan_display || action == InstallerAction::inspect_dev_host_migration ||
        action == InstallerAction::plan_uninstall_package;
}

// '-' permits only a truly absent COM view on a fresh package deployment. It
// never silently adopts an existing registration when no old deployment tokens
// were supplied.
inline HRESULT validate_package_absence(Backend& backend, bool include_x86 = true) {
    for (const Resource resource : {Resource::com_x64, Resource::com_x86}) {
        if (resource == Resource::com_x86 && !include_x86) break;
        ResourceState state;
        const HRESULT status = backend.read(resource, &state);
        if (status != S_OK) return status;
        if (state.present) return HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
    }
    return S_OK;
}

/** 每次讀 COM 登錄都重新比對命令列給的舊路徑，其餘照轉。 */
class ExpectedBackend final : public Backend {
    Backend& inner_;
    const InstallerCommand& command_;
public:
    ExpectedBackend(Backend& inner, const InstallerCommand& command) : inner_(inner), command_(command) {}
    // '-' allows absence or an idempotent retry at this exact product-owned target.
    // It never authorizes replacing a different existing DLL path.
    HRESULT read(Resource resource, ResourceState* state) override {
        const HRESULT result = inner_.read(resource, state);
        const bool x86 = resource == Resource::com_x86;
        if (result != S_OK || !state->present || (!x86 && resource != Resource::com_x64) ||
            (x86 && command_.action == InstallerAction::uninstall_x64)) return result;
        const auto& request = command_.request;
        const auto& expected = x86 ? request.expected_x86_path : request.expected_x64_path;
        const auto& desired = x86 ? request.x86_binary_path : request.x64_binary_path;
        const bool ours = state->owner == request.owner && detail::same_path(state->path, desired);
        return expected.empty() && !ours ? HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH) : result;
    }
    HRESULT apply(Resource resource, const ResourceState& state) override { return inner_.apply(resource, state); }
    HRESULT restore(Resource resource, const ResourceState& state) override { return inner_.restore(resource, state); }
    HRESULT validate_install(const InstallRequest& request) override { return inner_.validate_install(request); }
    HRESULT prepare_apply_targets(TransactionOperation operation, const InstallRequest& request,
                                  const ResourceStates& before, ResourceStates* desired) override {
        return inner_.prepare_apply_targets(operation, request, before, desired);
    }
    HRESULT verify_applied(Resource resource, const ResourceState& desired,
                           const ResourceState& observed) const override {
        return inner_.verify_applied(resource, desired, observed);
    }
    HRESULT project_apply_state(Resource resource, const ResourceState& state, ResourceState* out) const override {
        return inner_.project_apply_state(resource, state, out);
    }
    HRESULT verify_install_health() override { return inner_.verify_install_health(); }
    bool failure_may_have_mutated(Resource resource, HRESULT status) const override {
        return inner_.failure_may_have_mutated(resource, status);
    }
};

inline LifecycleResult uninstall_paired_com(Backend& backend, const InstallerCommand& command) {
    std::unique_ptr<TransactionObserver> observer;
    HRESULT status = durable_cli::Session::create_uninstall(command.request, command.deployment.install_root, &observer,
        [&](Resource resource, const ResourceState& state, ResourceState* projected) {
            return backend.project_apply_state(resource, state, projected);
        });
    auto* session = dynamic_cast<durable_cli::Session*>(observer.get());
    if (status != S_OK || !session) return {status != S_OK ? status : E_UNEXPECTED, S_OK};
    LifecycleResult result = uninstall(backend, command.request, session);
    ResourceStates after{};
    status = detail::read_all(backend, after);
    if (status != S_OK && result.operation == S_OK) result.operation = status;
    if (status == S_OK) status = session->complete_uninstall(result, after);
    if (result.cleanup == S_OK) result.cleanup = status;
    return result;
}

inline LifecycleResult execute_installer_command(Backend& backend, const InstallerCommand& command,
        package_uninstall::Report* removal_report = nullptr, package_categories::Store* categories = nullptr) {
    dev_host_migration_history::Lock lifecycle_lock;
    if (!read_only(command.action)) {
        const HRESULT acquired = lifecycle_lock.acquire();
        if (acquired != S_OK) return {acquired, S_OK};
    }
    switch (command.action) {
    case InstallerAction::plan_uninstall_package:
    case InstallerAction::uninstall_package_registration: {
        package_uninstall::Report ignored;
        return package_uninstall::run(backend, command.deployment.install_root,
            command.action == InstallerAction::uninstall_package_registration,
            removal_report ? removal_report : &ignored, categories);
    }
    case InstallerAction::migrate_dev_host:
        return dev_host_package_migration::execute(backend,
            {command.deployment, command.request.expected_x64_path, command.expected_old_dll_sha256});
    // These explicit commands require the fixed-HKLM-key Windows composition,
    // never the generic install/repair or package publication transaction.
    case InstallerAction::plan_display:
    case InstallerAction::repair_display:
    case InstallerAction::check_deployment_access:
        return {E_NOTIMPL, S_OK};
    case InstallerAction::status: {
        ResourceStates states{};
        return {detail::read_all(backend, states), S_OK};
    }
    case InstallerAction::deploy_package: {
        files::detail::Package package;
        if (!files::detail::parse_package(command.deployment.package_root, &package))
            return {HRESULT_FROM_WIN32(ERROR_INVALID_DATA), S_OK};
        if (command.deployment.expected_old_version.empty()) {
            const HRESULT absent = validate_package_absence(backend, package.has_x86);
            if (absent != S_OK) return {absent, S_OK};
        }
        return deploy_and_register(backend, command.deployment, nullptr,
            [&backend](const files::DeploymentRequest& request, const files::DeploymentPaths& paths,
                       std::unique_ptr<TransactionObserver>* output) {
                return durable_cli::create_observer(request, paths, output,
                    [&backend](Resource resource, const ResourceState& state, ResourceState* projected) {
                        return backend.project_apply_state(resource, state, projected);
                    });
            });
    }
    case InstallerAction::install:
    case InstallerAction::repair:
    case InstallerAction::uninstall:
    case InstallerAction::uninstall_x64:
        break;
    default:
        return {E_INVALIDARG, S_OK};
    }
    ExpectedBackend guarded(backend, command);
    const bool x64_only = command.action == InstallerAction::uninstall_x64;
    for (const Resource resource : {Resource::com_x64, Resource::com_x86}) {
        if (resource == Resource::com_x86 && x64_only) break;
        ResourceState current;
        const HRESULT expected = guarded.read(resource, &current);
        if (expected != S_OK) return {expected, S_OK};
    }
    if (x64_only && command.request.include_machine_com_x64) return uninstall_paired_com(guarded, command);
    return x64_only || command.action == InstallerAction::uninstall ? uninstall(guarded, command.request)
                                                                    : install_or_repair(guarded, command.request);
}

} // namespace boshiamy::installer
#endif
