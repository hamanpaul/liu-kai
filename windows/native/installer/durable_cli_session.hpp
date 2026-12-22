#pragma once

#include "deployment_coordinator.hpp"
#include "durable_compensation_marker.hpp"
#include <new>

namespace boshiamy::installer::durable_cli {
namespace fs = std::filesystem;
namespace journal = boshiamy::installer::durable_journal;
namespace snapshot = boshiamy::installer::durable_snapshot;
namespace observer_ns = boshiamy::installer::durable_observer;
using journal::detail::ledger_namespace;

namespace detail {
using durable_compensation_marker::file_fingerprint;
using storage::same_path;
inline bool ensure_directory_chain(const fs::path& path) {
    return storage::plain_directory_chain(path, storage::MissingDirectory::create);
}
/** 安裝的是這個交易發布的 x64 套件。 */
inline bool x64_package_of(const journal::Identity& identity, const files::DeploymentSnapshot& installed) {
    return !installed.has_x86 && installed.version == identity.package_version &&
        installed.manifest_sha256 == identity.package_manifest_sha256;
}
inline bool make_token(std::string* token) {
    std::array<uint8_t, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        return false;
    *token = storage::hex(storage::bytes_of(bytes));
    return true;
}

/** 同一台電腦上只允許一個安裝、修復或顯示名稱維護作業；前一個持有者異常結束時狀態不明，不得繼續。 */
class MachineScopeLock {
public:
    HRESULT acquire() {
        return lock_.emplace(L"Global\\LiuKai-7254A21F-ProfileDisplayMetadata", 0, ERROR_BUSY, storage::uncertain)
            .status();
    }

private:
    std::optional<storage::NamedLock> lock_;
};

/** 已提交的交易只包含這個範圍允許的步驟，而且全部成功。 */
inline bool committed_events_valid(const journal::Document& document, const std::string& prestate_fingerprint) {
    if (!document.committed) return false;
    const std::string& capture = document.events[0].intent.action;
    if ((capture != "capture-install-or-repair" && capture != "capture-uninstall" &&
         capture != "capture-x64-dev-host-migration") ||
        !durable_compensation_marker::prestate_captured(document, capture.c_str(), prestate_fingerprint))
        return false;
    for (size_t at = 2; at < document.events.size(); ++at) {
        const journal::Event& event = document.events[at];
        const journal::Intent& intent = event.intent;
        if (event.kind == journal::Event::Kind::observation && event.observation.operation_status != S_OK) return false;
        if (event.kind != journal::Event::Kind::intent) continue;
        const bool files = intent.resource == "file-publication";
        const Resource resource = observer_ns::detail::resource_named(document.identity, intent.resource);
        const bool known = files ? capture != "capture-uninstall" :
            resource != Resource::count && resource != Resource::com_x86;
        if (!known || (intent.action != "apply" && intent.action != (files ? "rollback" : "restore"))) return false;
    }
    return true;
}
/** 一個 ledger 目錄是否為完整提交，或帶有終結證明的失敗交易。 */
inline bool machine_ledger_settled(const fs::path& ledger, const fs::path& root, const std::string& owner,
                                   const observer_ns::ApplyProjection& projection) {
    std::set<fs::path> names;
    for (const auto& item : fs::directory_iterator(ledger)) {
        if (!item.is_regular_file() || !files::detail::absolute_no_reparse(item.path(), true)) return false;
        names.insert(item.path().filename());
    }
    const bool terminal = names.erase("terminal-compensation.journal");
    const bool registration = names.erase("terminal-registration-compensation.journal");
    const bool final_snapshot = names.erase("transaction.final.snapshot");
    std::string image;
    journal::Identity identity;
    journal::Document document;
    journal::detail::Digest chain{};
    size_t at = 0;
    if (names != std::set<fs::path>{"transaction.journal", "transaction.snapshot"} ||
        !journal::detail::read_file(ledger / "transaction.journal", &image) ||
        !journal::detail::parse_header(image, &at, &identity, &chain) ||
        !journal::detail::machine_com_scope(identity) || identity.owner != owner ||
        !same_path(identity.storage_root, ledger) || !same_path(identity.install_root, root) ||
        snapshot::read_journal(identity, &document) != S_OK)
        return false;
    if (terminal || registration) {
        if (terminal == registration || document.committed) return false;
        const auto inspect = terminal ? durable_compensation_marker::inspect :
            durable_compensation_marker::inspect_registration;
        return inspect(identity, root, projection) == S_OK;
    }
    ResourceStates state{};
    std::string hash;
    if (snapshot::read_snapshot(identity, &state, &hash) != S_OK || !committed_events_valid(document, hash))
        return false;
    return !final_snapshot ||
        (document.events[0].intent.action == "capture-install-or-repair" &&
         snapshot::read_snapshot(identity, &state, nullptr, "transaction.final.snapshot") == S_OK &&
         snapshot::detail::full_state_fingerprint(identity, state, &hash) &&
         hash == document.events.back().commit_fingerprint);
}
/** 只讀機器範圍的 ledger：舊的使用者範圍紀錄不能授權或阻擋機器範圍的重播，也絕不改寫。 */
inline HRESULT inspect_machine_history(const fs::path& root, const std::string& owner,
                                       observer_ns::ApplyProjection projection = {}) {
    try {
        const fs::path base = root.lexically_normal().parent_path() / ledger_namespace(true) / owner;
        std::error_code error;
        if (!fs::exists(base, error)) return error ? storage::uncertain : S_OK;
        if (!files::detail::absolute_no_reparse(base, true) || !fs::is_directory(base)) return storage::uncertain;
        size_t count = 0;
        for (const auto& entry : fs::directory_iterator(base))
            if (++count > 1024 || !entry.is_directory() || !files::detail::absolute_no_reparse(entry.path(), true) ||
                !machine_ledger_settled(entry.path(), root, owner, projection))
                return storage::uncertain;
        return S_OK;
    } catch (...) {
        return storage::uncertain;
    }
}
}

/** 一次部署的日誌與快照；以 TransactionObserver 的身分交給 coordinator 保管。 */
class Session final : public TransactionObserver, public FileDeploymentObserver {
public:
    static HRESULT create(const files::DeploymentRequest& request, const files::DeploymentPaths& paths,
                          std::unique_ptr<TransactionObserver>* output,
                          observer_ns::ApplyProjection apply_projection = {},
                          TransactionOperation operation = TransactionOperation::install_or_repair) {
        if (!output) return E_POINTER;
        output->reset();
        const bool migrating = operation == TransactionOperation::migrate_x64_dev_host;
        if ((!migrating && operation != TransactionOperation::install_or_repair) ||
            !files::detail::safe_label(request.owner) || !request.install_root.is_absolute() ||
            !request.package_root.is_absolute())
            return E_INVALIDARG;
        try {
            files::detail::Package package;
            if (!files::detail::parse_package(request.package_root, &package) || package.version != paths.version ||
                package.manifest_sha256 != paths.manifest_sha256 || package.has_x86 != paths.has_x86)
                return storage::conflict;
            if ((migrating || request.include_machine_com_x64) && package.has_x86) return E_INVALIDARG;
            files::DeploymentSnapshot expected;
            files::detail::locate(request.install_root, package.version, package.has_x86, &expected);
            if (!detail::same_path(paths.version_root, request.install_root / "versions" / package.version) ||
                !detail::same_path(paths.x64_dll, expected.x64_dll) ||
                !detail::same_path(paths.x86_dll, expected.x86_dll) ||
                !detail::same_path(paths.branding_dll, expected.branding_dll) ||
                !detail::same_path(paths.installer_cli, expected.installer_cli) ||
                storage::sha256_file(request.package_root / "manifest.json") != paths.manifest_sha256)
                return storage::conflict;
            journal::Identity identity;
            identity.schema_version = request.include_machine_com_x64 ? 3 : 2;
            identity.owner = request.owner;
            identity.install_root = request.install_root.lexically_normal().wstring();
            identity.package_version = package.version;
            identity.package_manifest_sha256 = package.manifest_sha256;
            return open(std::move(identity), output, std::move(apply_projection), operation);
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }

    // 解除登錄只綁定既有的安裝資料，不檢查檔案是否健全也不載入 DLL，讓損壞的安裝仍能移除。
    static HRESULT create_uninstall(const InstallRequest& request, const fs::path& root,
                                    std::unique_ptr<TransactionObserver>* output,
                                    observer_ns::ApplyProjection projection = {}) {
        if (!output) return E_POINTER;
        output->reset();
        try {
            const fs::path owner = root / ".liukai-owner";
            const fs::path state_file = root / ".liukai-install-state";
            journal::Identity identity;
            identity.schema_version = 3;
            identity.owner = "LiuKai-TSF-v1";
            identity.install_root = root.lexically_normal().wstring();
            if (!request.include_machine_com_x64 || request.include_x86 || request.owner != L"LiuKai-TSF-v1" ||
                !files::detail::absolute_no_reparse(root, true))
                return E_INVALIDARG;
            if (!files::detail::absolute_no_reparse(owner, true) ||
                !files::detail::absolute_no_reparse(state_file, true) ||
                files::detail::read_text(owner) != files::detail::owner_contents(identity.owner))
                return E_ACCESSDENIED;
            files::detail::InstallState state;
            if (!files::detail::parse_state(files::detail::read_text(state_file), identity.owner, &state))
                return storage::invalid_data;
            const fs::path version_root = root / "versions" / state.version;
            const fs::path manifest = version_root / "package-manifest.json";
            if (!detail::same_path(request.expected_x64_path, version_root / "x64" / "BoshiamyTsf.dll") ||
                !files::detail::absolute_no_reparse(manifest, true))
                return storage::conflict;
            identity.package_version = state.version;
            identity.package_manifest_sha256 = storage::sha256_file(manifest);
            if (identity.package_manifest_sha256.empty()) return storage::invalid_data;
            return open(std::move(identity), output, std::move(projection), TransactionOperation::uninstall);
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }

    HRESULT complete_uninstall(const LifecycleResult& result, const ResourceStates& after) {
        if (operation_ != TransactionOperation::uninstall || observer_.pending()) return storage::uncertain;
        if (!registration_started_)
            return result.operation != S_OK && result.cleanup == S_OK ? S_OK : storage::uncertain;
        if (result.operation == S_OK && result.cleanup == S_OK) return observer_.commit(after);
        if (result.cleanup != S_OK || after != pre_state_) return storage::conflict;
        return durable_compensation_marker::record_registration(identity_, after, apply_projection_);
    }

    ~Session() override {
        if (!observer_.started() && storage::missing(journal_path_) && storage::missing(snapshot_path_))
            RemoveDirectoryW(identity_.storage_root.c_str());
    }

    HRESULT begin(TransactionOperation operation, const ResourceStates& state) override {
        if (deployment_prestarted_)
            return file_phase_observed_ && operation == operation_ && state == pre_state_ ? S_OK : storage::conflict;
        if (operation != operation_) return E_INVALIDARG;
        const HRESULT status = observer_.begin(operation, state);
        if (status == S_OK) {
            pre_state_ = state;
            registration_started_ = true;
        }
        return status;
    }
    HRESULT before(Resource resource, TransactionMutation mutation, const ResourceState& expected,
                   const ResourceState& desired) override {
        return observer_.before(resource, mutation, expected, desired);
    }
    HRESULT after(Resource resource, TransactionMutation mutation, HRESULT operation_status, HRESULT readback_status,
                  const ResourceState* observed, bool mutation_may_have_occurred) override {
        return observer_.after(resource, mutation, operation_status, readback_status, observed,
                               mutation_may_have_occurred);
    }
    HRESULT commit(const ResourceStates& state) override { return observer_.commit(state); }

    std::string file_transaction_token() const override { return identity_.token; }

    HRESULT before_file_publication(const ResourceStates& pre_state, const files::DeploymentSnapshot* old_files,
                                    const files::DeploymentPaths& desired_files) override {
        if (operation_ == TransactionOperation::migrate_x64_dev_host && old_files) return E_INVALIDARG;
        if (deployment_prestarted_ || desired_files.version != identity_.package_version ||
            desired_files.manifest_sha256 != identity_.package_manifest_sha256)
            return storage::uncertain;
        const HRESULT status = observer_.begin(operation_, pre_state);
        if (FAILED(status)) return status;
        pre_state_ = pre_state;
        deployment_prestarted_ = true;
        if (!detail::file_fingerprint(identity_, old_files, old_files, nullptr, &old_files_) ||
            !detail::file_fingerprint(identity_, true, nullptr, &desired_files, &desired_files_))
            return storage::invalid_data;
        return announce_files("apply", old_files_, desired_files_);
    }
    HRESULT after_file_publication(HRESULT operation_status,
                                   const files::DeploymentSnapshot* observed_files) override {
        if (!file_pending_ || file_phase_observed_) return storage::uncertain;
        const HRESULT status = record_files(operation_status, observed_files, desired_files_);
        file_phase_observed_ = !file_pending_;
        return status;
    }
    HRESULT before_file_rollback() override {
        if (!file_phase_observed_ || file_pending_) return storage::uncertain;
        return announce_files("rollback", desired_files_, old_files_);
    }
    HRESULT after_file_rollback(HRESULT operation_status, const files::DeploymentSnapshot* observed_files) override {
        if (!file_pending_ || !file_phase_observed_) return storage::uncertain;
        const HRESULT status = record_files(operation_status, observed_files, old_files_);
        if (!file_pending_) file_rollback_observed_ = SUCCEEDED(operation_status) && status == S_OK;
        return status;
    }

    HRESULT complete_failed_compensation(const ResourceStates& restored,
                                         const files::DeploymentSnapshot* observed_files) override {
        std::string observed;
        if (file_pending_ || !file_rollback_observed_ || restored != pre_state_ ||
            !detail::file_fingerprint(identity_, observed_files, observed_files, nullptr, &observed) ||
            observed != old_files_)
            return storage::conflict;
        // 開發機遷移失敗時沒有先前提交的遷移可以補償，維持既有的「歷史不明」處置。
        if (operation_ != TransactionOperation::install_or_repair) return S_OK;
        return durable_compensation_marker::record(identity_, restored, old_files_, apply_projection_);
    }

    const journal::Identity& identity() const { return identity_; }

private:
    HRESULT announce_files(const char* action, const std::string& before, const std::string& desired) {
        const HRESULT status = journal_.append_intent("file-publication", action, before, desired, &file_sequence_);
        file_pending_ = SUCCEEDED(status);
        return status;
    }
    /** 附加失敗時 intent 維持未結案。操作本身的失敗由呼叫端處理，這裡只回報紀錄是否成功。 */
    HRESULT record_files(HRESULT operation_status, const files::DeploymentSnapshot* files,
                         const std::string& expected) {
        std::string observed;
        if (!detail::file_fingerprint(identity_, files, files, nullptr, &observed)) return storage::invalid_data;
        const HRESULT recorded = SUCCEEDED(operation_status) && observed != expected ? storage::conflict :
            operation_status;
        const HRESULT status = journal_.append_observation(file_sequence_, recorded, observed,
                                                           files || FAILED(operation_status));
        if (FAILED(status)) return status;
        file_pending_ = false;
        return FAILED(operation_status) ? S_OK : recorded;
    }

    static HRESULT open(journal::Identity identity, std::unique_ptr<TransactionObserver>* output,
                        observer_ns::ApplyProjection projection, TransactionOperation operation) {
        auto scope_lock = std::make_unique<detail::MachineScopeLock>();
        if (journal::detail::machine_com_scope(identity)) {
            HRESULT status = scope_lock->acquire();
            if (status == S_OK)
                status = detail::inspect_machine_history(identity.install_root, identity.owner, projection);
            if (status != S_OK) return status;
        }
        const fs::path base = fs::path(identity.install_root).parent_path() / ledger_namespace(identity) /
            identity.owner;
        if (!detail::ensure_directory_chain(base)) return E_ACCESSDENIED;
        bool created = false;
        for (unsigned attempt = 0; attempt < 8 && !created; ++attempt) {
            if (!detail::make_token(&identity.token)) return E_FAIL;
            identity.storage_root = (base / identity.token).wstring();
            created = CreateDirectoryW(identity.storage_root.c_str(), nullptr);
            if (!created && GetLastError() != ERROR_ALREADY_EXISTS) return E_ACCESSDENIED;
        }
        if (!created) return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        const std::wstring directory = identity.storage_root;
        if (!journal::detail::valid_identity(identity)) {
            RemoveDirectoryW(directory.c_str());
            return E_INVALIDARG;
        }
        try {
            output->reset(new Session(std::move(identity), std::move(projection), operation, std::move(scope_lock)));
        } catch (...) {
            RemoveDirectoryW(directory.c_str());
            throw;
        }
        return S_OK;
    }
    Session(journal::Identity identity, observer_ns::ApplyProjection apply_projection, TransactionOperation operation,
            std::unique_ptr<detail::MachineScopeLock> scope_lock)
        : machine_scope_lock_(std::move(scope_lock)), operation_(operation), identity_(std::move(identity)),
          journal_path_(fs::path(identity_.storage_root) / "transaction.journal"),
          snapshot_path_(fs::path(identity_.storage_root) / "transaction.snapshot"),
          journal_(journal_path_, identity_), snapshot_(snapshot_path_, identity_),
          apply_projection_(std::move(apply_projection)),
          observer_(journal_, snapshot_, identity_, apply_projection_) {}

    std::unique_ptr<detail::MachineScopeLock> machine_scope_lock_;
    const TransactionOperation operation_;
    journal::Identity identity_;
    fs::path journal_path_;
    fs::path snapshot_path_;
    journal::Store journal_;
    snapshot::Store snapshot_;
    observer_ns::ApplyProjection apply_projection_;
    // 參照上面的日誌與快照，必須宣告在它們之後。
    observer_ns::Observer observer_;
    ResourceStates pre_state_{};
    bool registration_started_ = false;
    bool deployment_prestarted_ = false;
    bool file_pending_ = false;
    bool file_phase_observed_ = false;
    bool file_rollback_observed_ = false;
    uint64_t file_sequence_ = 0;
    std::string old_files_;
    std::string desired_files_;
};

inline HRESULT create_observer(const files::DeploymentRequest& request, const files::DeploymentPaths& paths,
                               std::unique_ptr<TransactionObserver>* output,
                               observer_ns::ApplyProjection apply_projection = {},
                               TransactionOperation operation = TransactionOperation::install_or_repair) {
    return Session::create(request, paths, output, std::move(apply_projection), operation);
}
} // namespace boshiamy::installer::durable_cli
