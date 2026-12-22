#pragma once

#include "dual_architecture_transaction.hpp"
#include "file_deployment.hpp"

namespace boshiamy::installer {

using DeploymentObserverFactory = std::function<HRESULT(const files::DeploymentRequest&, const files::DeploymentPaths&,
                                                        std::unique_ptr<TransactionObserver>*)>;
using RegistrationExecutor = std::function<LifecycleResult(Backend&, const InstallRequest&, TransactionObserver*)>;

// 持久化的 observer 可另外實作這個介面，讓檔案發布與後續的 TSF 改動使用同一個交易身分。
class FileDeploymentObserver {
public:
    virtual ~FileDeploymentObserver() = default;
    virtual std::string file_transaction_token() const = 0;
    virtual HRESULT before_file_publication(const ResourceStates& pre_state,
                                            const files::DeploymentSnapshot* old_files,
                                            const files::DeploymentPaths& desired_files) = 0;
    virtual HRESULT after_file_publication(HRESULT operation_status,
                                           const files::DeploymentSnapshot* observed_files) = 0;
    virtual HRESULT before_file_rollback() = 0;
    virtual HRESULT after_file_rollback(HRESULT operation_status, const files::DeploymentSnapshot* observed_files) = 0;
    virtual HRESULT complete_failed_compensation(const ResourceStates&, const files::DeploymentSnapshot*) {
        return S_OK;
    }
};

namespace detail {
/** 發布失敗後是否留有交易暫存目錄或意外的版本目錄；查不清楚也視為有。 */
inline bool publication_left_behind(const std::filesystem::path& root, const std::filesystem::path& version_root,
                                    bool version_preexisted) {
    std::error_code error;
    bool found = !version_preexisted && std::filesystem::exists(version_root, error);
    if (error || !std::filesystem::exists(root, error)) return found || error;
    for (std::filesystem::directory_iterator it(root, error), end; !error && it != end; it.increment(error))
        found = found || !it->path().filename().wstring().rfind(L".txn-", 0);
    return found || error;
}
} // namespace detail

// 把離線的檔案交易接到 COM／TSF 交易。這一層不直接呼叫登錄或 TSF API；
// 版本化的 DLL 保留到登錄完成提交，登錄沒有完整復原時也繼續保留。
inline LifecycleResult deploy_and_register(Backend& backend, const files::DeploymentRequest& file_request,
                                           TransactionObserver* observer = nullptr,
                                           const DeploymentObserverFactory& observer_factory = {},
                                           const RegistrationExecutor& registration_executor = {}) {
    namespace fs = std::filesystem;
    const fs::path& root = file_request.install_root;
    // 例外代表目前階段的狀態不明；進入每個階段前先記下此時應回報的結果。
    LifecycleResult interrupted{E_FAIL, S_OK};
    try {
        std::error_code error;
        files::DeploymentSnapshot old_files;
        const bool installed = fs::exists(root, error);
        if (error) return {HRESULT_FROM_WIN32(static_cast<DWORD>(error.value()))};
        HRESULT status = installed ? files::FileDeployment::inspect(root, file_request.owner, &old_files) : S_OK;
        if (FAILED(status)) return {status};
        if (old_files.version != file_request.expected_old_version ||
            old_files.installer_cli_sha256 != file_request.expected_old_cli_sha256 ||
            old_files.branding_sha256 != file_request.expected_old_branding_sha256)
            return {storage::conflict};
        std::unique_ptr<files::PreparedDeployment> transaction;
        status = files::FileDeployment::prepare(file_request, &transaction);
        if (FAILED(status) || !transaction) return {FAILED(status) ? status : E_UNEXPECTED};
        const files::DeploymentPaths paths = transaction->paths();
        InstallRequest registration;
        registration.owner = storage::widen_ascii(file_request.owner);
        registration.x64_binary_path = paths.x64_dll.wstring();
        registration.x86_binary_path = paths.x86_dll.wstring();
        registration.include_x86 = paths.has_x86;
        registration.include_machine_com_x64 = file_request.include_machine_com_x64;
        registration.icon_path = paths.branding_dll.wstring();
        registration.expected_x64_path = old_files.x64_dll.wstring();
        registration.expected_x86_path = old_files.x86_dll.wstring();

        // 發布檔案前就拒絕不相容或不屬於本程式的 HKLM／HKCU 登錄；安裝時寫入登錄前會再讀一次。
        ResourceStates states{};
        status = detail::validate_machine_com_policy(registration);
        if (status == S_OK && registration.include_machine_com_x64) {
            status = detail::read_all(backend, states);
            if (status == S_OK) status = detail::validate_machine_com_prestate(registration, states);
            for (size_t i = 0; status == S_OK && i < states.size(); ++i)
                if (detail::shared(static_cast<Resource>(i)) && states[i].present &&
                    states[i].owner != registration.owner)
                    status = detail::already_exists;
        }
        if (status != S_OK) return {status};
        if (observer && observer_factory) return {E_INVALIDARG};
        std::unique_ptr<TransactionObserver> owned_observer;
        if (observer_factory) {
            status = observer_factory(file_request, paths, &owned_observer);
            if (status != S_OK || !owned_observer) return {status != S_OK ? status : E_UNEXPECTED};
            observer = owned_observer.get();
        }
        auto* const file_observer = dynamic_cast<FileDeploymentObserver*>(observer);
        if (file_observer) {
            status = transaction->bind_transaction_token(file_observer->file_transaction_token());
            if (status == S_OK) status = detail::read_all(backend, states);
            if (status == S_OK)
                status = file_observer->before_file_publication(states, installed ? &old_files : nullptr, paths);
            if (status != S_OK) return {status};
        }
        const bool version_preexisted = fs::exists(paths.version_root, error);
        if (error) return {HRESULT_FROM_WIN32(static_cast<DWORD>(error.value()))};

        files::DeploymentSnapshot observed;
        const files::DeploymentSnapshot* found = nullptr;
        const auto observe = [&] {
            const bool exists = fs::exists(root, error);
            found = exists ? &observed : nullptr;
            return exists ? files::FileDeployment::inspect(root, file_request.owner, &observed) : S_OK;
        };
        interrupted.cleanup = E_ACCESSDENIED;
        status = transaction->apply();
        if (FAILED(status)) {
            if (file_observer &&
                (FAILED(observe()) || FAILED(file_observer->after_file_publication(status, found))))
                return {status, E_ACCESSDENIED};
            // apply() 只回報失敗原因；留有暫存目錄或版本目錄時，呼叫端必須對帳，不能假設已清理完成。
            const bool pending = detail::publication_left_behind(root, paths.version_root, version_preexisted);
            return {status, pending ? E_ACCESSDENIED : S_OK};
        }
        if (file_observer) {
            status = files::FileDeployment::inspect(root, file_request.owner, &observed);
            if (status != S_OK) return {status, E_ACCESSDENIED};
            status = file_observer->after_file_publication(S_OK, &observed);
            if (FAILED(status)) return {status, E_ACCESSDENIED};
        }

        // 後端丟出例外時改動狀態不明：保留已發布的版本與交易日誌，避免仍有效的 COM 登錄指向被移除的檔案。
        interrupted = {E_UNEXPECTED, E_UNEXPECTED};
        const LifecycleResult registered = registration_executor ?
            registration_executor(backend, registration, observer) :
            install_or_repair(backend, registration, observer);
        // TSF 復原失敗代表登錄可能仍參照新的 DLL，保留檔案與日誌供明確的復原使用。
        if (registered.cleanup != S_OK) return registered;
        if (registered.operation != S_OK) {
            interrupted = {registered.operation, E_UNEXPECTED};
            const LifecycleResult uncertain{registered.operation, E_ACCESSDENIED};
            if (file_observer && file_observer->before_file_rollback() != S_OK) return uncertain;
            HRESULT cleanup = transaction->rollback();
            if (file_observer) {
                if (FAILED(observe()) || file_observer->after_file_rollback(cleanup, found) != S_OK) return uncertain;
                if (cleanup == S_OK) cleanup = detail::read_all(backend, states);
                if (cleanup == S_OK) cleanup = file_observer->complete_failed_compensation(states, found);
            }
            return {registered.operation, cleanup};
        }

        if (observer) {
            interrupted = {E_UNEXPECTED, E_ACCESSDENIED};
            status = detail::read_all(backend, states);
            if (status == S_OK) status = observer->commit(states);
            // 沒有提交的日誌仍是復原依據，檔案必須保留。
            if (status != S_OK) return {status, E_ACCESSDENIED};
        }
        // 檔案與 TSF 都已提交，finalize 失敗只影響清理；部署日誌會留著供復原。
        interrupted = {S_OK, E_UNEXPECTED};
        return {S_OK, transaction->finalize()};
    } catch (...) {
        return interrupted;
    }
}
} // namespace boshiamy::installer
