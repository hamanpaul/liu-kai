#pragma once

#include "dev_host_migration.hpp"
#include "dev_host_migration_history.hpp"
#include "profile_display_payload.hpp"
#include "profile_display_plan.hpp"

namespace boshiamy::installer::dev_host_package_migration {
namespace fs = std::filesystem;
struct Request {
    files::DeploymentRequest deployment;
    std::wstring expected_old_path;
    std::string expected_old_sha256;
};

/** profile 必須帶有本程式的顯示設定；內容不符時回傳 mismatch。 */
inline HRESULT managed_profile(const ResourceState& profile, HRESULT mismatch) {
    profile_display_payload::Payload payload;
    const HRESULT status = profile_display_payload::decode(profile.private_data, &payload);
    if (status != S_OK) return status;
    const bool valid = profile.present && payload.has_display &&
        profile_display_plan::detail::exact_identity(payload.display);
    return valid ? S_OK : mismatch;
}
/** 本程式擁有、指向這個 DLL 的 COM64 登錄。 */
inline bool owned_com(const ResourceState& com, const std::wstring& module) {
    return com.present && com.created_by_lifecycle && com.owner == L"LiuKai-TSF-v1" &&
        com.threading_model == L"Apartment" && profile_display::resource_name::exact_path_equal(com.path, module);
}

inline LifecycleResult execute(Backend& backend, const Request& request) {
    const files::DeploymentRequest& deployment = request.deployment;
    const fs::path& root = deployment.install_root;
    const fs::path source = request.expected_old_path;
    if (deployment.include_machine_com_x64 || deployment.owner != "LiuKai-TSF-v1" || !root.is_absolute() ||
        !deployment.package_root.is_absolute() || !deployment.expected_old_version.empty() ||
        !deployment.expected_old_cli_sha256.empty() || !deployment.expected_old_branding_sha256.empty() ||
        !profile_display_plan::detail::valid_stable_module(request.expected_old_path) ||
        !storage::valid_hash(request.expected_old_sha256) || !files::detail::absolute_no_reparse(source, true) ||
        files::detail::is_within(root, source) || files::detail::is_within(root, deployment.package_root))
        return {E_INVALIDARG};
    std::error_code error;
    if (fs::exists(root, error) || error) return {HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)};
    files::detail::Package package;
    if (!files::detail::parse_package(deployment.package_root, &package) || package.has_x86 ||
        package.files.at(files::detail::version_prefix(package.version, "x64") + "BoshiamyTsf.dll").hash !=
            request.expected_old_sha256)
        return {storage::invalid_data};
    // 遷移期間擋住來源 DLL 被改寫或刪除。
    const auto source_lock = win32::open_file(source, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING,
                                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT);
    if (!source_lock) return {win32::last_hresult()};
    const auto source_valid = [&] {
        return files::detail::absolute_no_reparse(source, true) && files::detail::architecture(source, true, true) &&
            storage::sha256_file(source) == request.expected_old_sha256 ? S_OK : storage::conflict;
    };
    HRESULT status = source_valid();
    if (status != S_OK) return {status};
    dev_host_migration_history::Lock transaction_lock;
    ResourceStates before{};
    status = transaction_lock.acquire();
    if (status == S_OK) status = dev_host_migration_history::inspect(root);
    if (status == S_OK) status = installer::detail::read_all(backend, before);
    if (status != S_OK) return {status};
    const ResourceState& profile = before[installer::detail::index(Resource::profile)];
    if (!owned_com(before[0], request.expected_old_path) || !profile.present) return {storage::conflict};
    status = managed_profile(profile, storage::invalid_data);
    if (status != S_OK) return {status};
    const auto unchanged = [&](Backend& target) {
        ResourceStates current{};
        const HRESULT read = installer::detail::read_all(target, current);
        return read == S_OK && current != before ? storage::conflict : read;
    };
    const DeploymentObserverFactory factory = [&](const files::DeploymentRequest& input,
                                                  const files::DeploymentPaths& paths,
                                                  std::unique_ptr<TransactionObserver>* output) {
        HRESULT checked = source_valid();
        if (checked == S_OK) checked = unchanged(backend);
        if (checked != S_OK) return checked;
        const auto projection = [&](Resource resource, const ResourceState& value, ResourceState* projected) {
            return backend.project_apply_state(resource, value, projected);
        };
        return durable_cli::create_observer(input, paths, output, projection,
                                            TransactionOperation::migrate_x64_dev_host);
    };
    const RegistrationExecutor executor = [&](Backend& target, const InstallRequest& registration,
                                              TransactionObserver* observer) -> LifecycleResult {
        HRESULT checked = unchanged(target);
        if (checked == S_OK) checked = source_valid();
        if (checked != S_OK) return {checked, E_ACCESSDENIED};
        InstallRequest migration = registration;
        migration.expected_x64_path = request.expected_old_path;
        return dev_host_migration::execute(target, migration, before, observer);
    };
    return deploy_and_register(backend, deployment, nullptr, factory, executor);
}
} // namespace boshiamy::installer::dev_host_package_migration
