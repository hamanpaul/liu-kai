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

/** profile 必須帶有本程式的顯示設定；內容不符時以 mismatch 中止。 */
inline void demand_managed_profile(const ResourceState& profile, HRESULT mismatch) {
    profile_display_payload::Payload payload;
    demand(profile_display_payload::decode(profile.private_data, &payload));
    demand_that(profile.present && payload.has_display && profile_display_plan::detail::exact_identity(payload.display),
                mismatch);
}
/** 本程式擁有、指向這個 DLL 的 COM64 登錄。 */
inline bool owned_com(const ResourceState& com, const std::wstring& module) {
    return com.present && com.created_by_lifecycle && com.owner == L"LiuKai-TSF-v1" &&
        com.threading_model == L"Apartment" && exact_path_equal(com.path, module);
}

inline LifecycleResult execute(Backend& backend, const Request& request) {
    return lifecycle([&] {
        using files::detail::absolute_no_reparse;
        const files::DeploymentRequest& deployment = request.deployment;
        const fs::path& root = deployment.install_root;
        const fs::path source = request.expected_old_path;
        demand_that(!deployment.include_machine_com_x64 && deployment.owner == "LiuKai-TSF-v1" && root.is_absolute() &&
                        deployment.package_root.is_absolute() &&
                        files::detail::InstallState{}.expected_by(deployment) &&
                        profile_display_plan::detail::valid_stable_module(request.expected_old_path) &&
                        storage::valid_hash(request.expected_old_sha256) && absolute_no_reparse(source, true) &&
                        !files::detail::is_within(root, source) &&
                        !files::detail::is_within(root, deployment.package_root),
                    E_INVALIDARG);
        std::error_code error;
        demand_that(!fs::exists(root, error) && !error, HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
        files::detail::Package package;
        demand_that(files::detail::parse_package(deployment.package_root, &package) && !package.has_x86 &&
                        package.files.at(files::detail::version_prefix(package.version, "x64") + "BoshiamyTsf.dll")
                                .hash == request.expected_old_sha256,
                    kInvalidData);
        // 遷移期間擋住來源 DLL 被改寫或刪除。
        const auto source_lock = win32::open_file(source, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING,
                                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT);
        demand_api(source_lock != nullptr);
        const auto source_valid = [&] {
            return absolute_no_reparse(source, true) && files::detail::architecture(source, true, true) &&
                storage::sha256_file(source) == request.expected_old_sha256 ? S_OK : kConflict;
        };
        demand(source_valid());
        dev_host_migration_history::Lock transaction_lock;
        ResourceStates before{};
        demand(transaction_lock.acquire());
        demand(dev_host_migration_history::inspect(root));
        demand(installer::detail::read_all(backend, before));
        const ResourceState& profile = before[installer::detail::index(Resource::profile)];
        demand_that(owned_com(before[0], request.expected_old_path) && profile.present, kConflict);
        demand_managed_profile(profile, kInvalidData);
        const DeploymentObserverFactory factory = [&](const files::DeploymentRequest& input,
                                                      const files::DeploymentPaths& paths,
                                                      std::unique_ptr<TransactionObserver>* output) {
            return attempt([&] {
                demand(source_valid());
                demand(installer::detail::verify_unchanged(backend, before));
                demand(durable_cli::create_observer(input, paths, output, durable_observer::projection_of(backend),
                                                    TransactionOperation::migrate_x64_dev_host));
            });
        };
        const RegistrationExecutor executor = [&](Backend& target, const InstallRequest& registration,
                                                  TransactionObserver* observer) -> LifecycleResult {
            HRESULT checked = installer::detail::verify_unchanged(target, before);
            if (checked == S_OK) checked = source_valid();
            if (checked != S_OK) return {checked, E_ACCESSDENIED};
            InstallRequest migration = registration;
            migration.expected_x64_path = request.expected_old_path;
            return dev_host_migration::execute(target, migration, before, observer);
        };
        return deploy_and_register(backend, deployment, nullptr, factory, executor);
    });
}
} // namespace boshiamy::installer::dev_host_package_migration
