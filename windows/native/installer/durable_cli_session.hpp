#pragma once

#include "deployment_coordinator.hpp"
#include "durable_compensation_marker.hpp"

namespace boshiamy::installer::durable_cli {
namespace fs = std::filesystem;
namespace journal = boshiamy::installer::durable_journal;
namespace snapshot = boshiamy::installer::durable_snapshot;
using durable_observer::ApplyProjection;
using journal::detail::ledger_namespace;

namespace detail {
using durable_compensation_marker::file_fingerprint;
using storage::same_path;
/** 同一台電腦上只允許一個安裝、修復或顯示名稱維護作業；前一個持有者異常結束時狀態不明，不得繼續。 */
using MachineScopeLock = RegistrationLifecycleLock;

inline bool file_fingerprint(const journal::Identity& identity, bool present, const files::DeploymentSnapshot* observed,
                             const files::DeploymentPaths* desired, std::string* output) {
    const files::DeploymentSnapshot* files = observed ? observed : desired;
    if (present && (!files || (observed && desired))) return false;
    *output = file_fingerprint(identity, present ? files : nullptr);
    return !output->empty();
}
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

/** 日誌標頭的身分屬於這個範圍與擁有者，而且綁定這個 ledger 目錄。 */
inline bool read_identity(const std::string& image, const fs::path& ledger, uint32_t schema, const std::string& owner,
                          journal::Identity* identity) {
    journal::detail::Digest chain{};
    size_t at = 0;
    return journal::detail::parse_header(image, &at, identity, &chain) && identity->schema_version == schema &&
        identity->owner == owner && same_path(identity->storage_root, ledger);
}
/** 對每個 ledger 目錄呼叫 visit，由它中止；目錄本身有疑問時是 kUncertain。 */
template <typename Visit> HRESULT each_ledger(const fs::path& base, const Visit& visit) {
    return attempt(kUncertain, [&] {
        std::error_code error;
        const bool exists = fs::exists(base, error);
        demand_that(!error, kUncertain);
        if (!exists) return;
        demand_that(files::detail::absolute_no_reparse(base, true) && fs::is_directory(base), kUncertain);
        size_t count = 0;
        for (const auto& entry : fs::directory_iterator(base)) {
            demand_that(++count <= 1024 && entry.is_directory() &&
                            files::detail::absolute_no_reparse(entry.path(), true),
                        kUncertain);
            visit(entry.path());
        }
    });
}

/** 已提交的交易只包含這個範圍允許的步驟，而且全部成功。 */
inline bool committed_events_valid(const journal::Document& document, const std::string& prestate_fingerprint) {
    if (!document.committed) return false;
    const std::string& capture = document.events[0].intent.action;
    if ((capture != "capture-install-or-repair" && capture != "capture-uninstall" &&
         capture != "capture-x64-dev-host-migration") ||
        !durable_compensation_marker::prestate_captured(document, capture.c_str(), prestate_fingerprint))
        return false;
    for (size_t at = 2; at + 1 < document.events.size(); at += 2) {
        const journal::Intent& intent = document.events[at].intent;
        const bool files = intent.resource == "file-publication";
        const Resource resource = durable_observer::detail::resource_named(document.identity, intent.resource);
        const bool known = files ? capture != "capture-uninstall" :
            resource != Resource::count && resource != Resource::com_x86;
        if (!known || (intent.action != "apply" && intent.action != (files ? "rollback" : "restore")) ||
            document.events[at + 1].observation.operation_status != S_OK)
            return false;
    }
    return true;
}
/** 一個 ledger 目錄是否為完整提交，或帶有終結證明的失敗交易。 */
inline bool machine_ledger_settled(const fs::path& ledger, const fs::path& root, const std::string& owner,
                                   const ApplyProjection& projection) {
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
    if (names != std::set<fs::path>{"transaction.journal", "transaction.snapshot"} ||
        !journal::detail::read_file(ledger / "transaction.journal", &image) ||
        !read_identity(image, ledger, 3, owner, &identity) || !same_path(identity.install_root, root) ||
        snapshot::read_journal(identity, &document) != S_OK)
        return false;
    if (terminal || registration)
        return terminal != registration && !document.committed &&
            durable_compensation_marker::inspect(identity, root, projection, registration) == S_OK;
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
                                       const ApplyProjection& projection = {}) {
    return each_ledger(journal::detail::ledger_base(root, true, owner), [&](const fs::path& ledger) {
        demand_that(machine_ledger_settled(ledger, root, owner, projection), kUncertain);
    });
}
} // namespace detail

/** 一次部署的日誌與快照；以 TransactionObserver 的身分交給 coordinator 保管。 */
class Session final : public TransactionObserver, public FileDeploymentObserver {
public:
    static HRESULT create(const files::DeploymentRequest& request, const files::DeploymentPaths& paths,
                          std::unique_ptr<TransactionObserver>* output, ApplyProjection apply_projection = {},
                          TransactionOperation operation = TransactionOperation::install_or_repair) {
        if (!output) return E_POINTER;
        output->reset();
        return contained_outcome(E_FAIL, [&] {
            const bool migrating = operation == TransactionOperation::migrate_x64_dev_host;
            demand_that((migrating || operation == TransactionOperation::install_or_repair) &&
                            files::detail::safe_label(request.owner) && request.install_root.is_absolute() &&
                            request.package_root.is_absolute(),
                        E_INVALIDARG);
            files::detail::Package package;
            demand_that(files::detail::parse_package(request.package_root, &package) &&
                            package.version == paths.version && package.manifest_sha256 == paths.manifest_sha256 &&
                            package.has_x86 == paths.has_x86,
                        kConflict);
            demand_that(!package.has_x86 || (!migrating && !request.include_machine_com_x64), E_INVALIDARG);
            files::DeploymentPaths expected;
            files::detail::locate(request.install_root, package.version, package.has_x86, &expected);
            for (const auto path : {&files::DeploymentPaths::x64_dll, &files::DeploymentPaths::x86_dll,
                                    &files::DeploymentPaths::branding_dll, &files::DeploymentPaths::installer_cli})
                demand_that(detail::same_path(paths.*path, expected.*path), kConflict);
            demand_that(detail::same_path(paths.version_root, request.install_root / "versions" / package.version) &&
                            storage::sha256_file(request.package_root / "manifest.json") == paths.manifest_sha256,
                        kConflict);
            journal::Identity identity;
            identity.schema_version = request.include_machine_com_x64 ? 3 : 2;
            identity.owner = request.owner;
            identity.install_root = request.install_root.lexically_normal().wstring();
            identity.package_version = package.version;
            identity.package_manifest_sha256 = package.manifest_sha256;
            open(std::move(identity), output, std::move(apply_projection), operation);
        });
    }

    // 解除登錄只綁定既有的安裝資料，不檢查檔案是否健全也不載入 DLL，讓損壞的安裝仍能移除。
    static HRESULT create_uninstall(const InstallRequest& request, const fs::path& root,
                                    std::unique_ptr<TransactionObserver>* output, ApplyProjection projection = {}) {
        using files::detail::absolute_no_reparse;
        if (!output) return E_POINTER;
        output->reset();
        return contained_outcome(E_FAIL, [&] {
            journal::Identity identity;
            identity.schema_version = 3;
            identity.owner = "LiuKai-TSF-v1";
            identity.install_root = root.lexically_normal().wstring();
            demand_that(request.include_machine_com_x64 && !request.include_x86 && request.owner == L"LiuKai-TSF-v1" &&
                            absolute_no_reparse(root, true),
                        E_INVALIDARG);
            demand_that(absolute_no_reparse(root / ".liukai-owner", true) &&
                            absolute_no_reparse(root / ".liukai-install-state", true) &&
                            files::detail::owned(root, identity.owner),
                        E_ACCESSDENIED);
            files::detail::InstallState state;
            demand_that(files::detail::read_state(root, identity.owner, &state), kInvalidData);
            const fs::path version_root = root / "versions" / state.version;
            const fs::path manifest = version_root / "package-manifest.json";
            demand_that(detail::same_path(request.expected_x64_path, version_root / "x64" / "BoshiamyTsf.dll") &&
                            absolute_no_reparse(manifest, true),
                        kConflict);
            identity.package_version = state.version;
            identity.package_manifest_sha256 = storage::sha256_file(manifest);
            demand_that(!identity.package_manifest_sha256.empty(), kInvalidData);
            open(std::move(identity), output, std::move(projection), TransactionOperation::uninstall);
        });
    }

    HRESULT complete_uninstall(const LifecycleResult& result, const ResourceStates& after) {
        if (operation_ != TransactionOperation::uninstall || observer_.pending()) return kUncertain;
        if (!registration_started_) return result.operation != S_OK && result.cleanup == S_OK ? S_OK : kUncertain;
        if (result.operation == S_OK && result.cleanup == S_OK) return observer_.commit(after);
        if (result.cleanup != S_OK || after != pre_state_) return kConflict;
        return durable_compensation_marker::record_registration(identity_, after, apply_projection_);
    }

    ~Session() override {
        if (!observer_.started() && storage::missing(journal_path_) && storage::missing(snapshot_path_))
            RemoveDirectoryW(identity_.storage_root.c_str());
    }

    HRESULT begin(TransactionOperation operation, const ResourceStates& state) override {
        if (files_ != Files::untouched)
            return files_ >= Files::published && operation == operation_ && state == pre_state_ ? S_OK : kConflict;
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
        return attempt([&] {
            demand_that(operation_ != TransactionOperation::migrate_x64_dev_host || !old_files, E_INVALIDARG);
            demand_that(files_ == Files::untouched && desired_files.version == identity_.package_version &&
                            desired_files.manifest_sha256 == identity_.package_manifest_sha256,
                        kUncertain);
            demand(observer_.begin(operation_, pre_state));
            pre_state_ = pre_state;
            files_ = Files::captured;
            old_files_ = fingerprint(old_files);
            desired_files_ = fingerprint(&desired_files);
            demand(journal_.append_intent("file-publication", "apply", old_files_, desired_files_, &file_sequence_));
            files_ = Files::publishing;
        });
    }
    HRESULT after_file_publication(HRESULT operation_status, const files::DeploymentSnapshot* observed_files) override {
        if (files_ != Files::publishing) return kUncertain;
        return record_files(operation_status, observed_files, desired_files_, Files::published);
    }
    HRESULT before_file_rollback() override {
        if (files_ != Files::published) return kUncertain;
        const HRESULT status =
            journal_.append_intent("file-publication", "rollback", desired_files_, old_files_, &file_sequence_);
        if (status == S_OK) files_ = Files::rolling_back;
        return status;
    }
    HRESULT after_file_rollback(HRESULT operation_status, const files::DeploymentSnapshot* observed_files) override {
        if (files_ != Files::rolling_back) return kUncertain;
        const HRESULT status = record_files(operation_status, observed_files, old_files_, Files::rolled_back);
        if (files_ == Files::rolled_back && (FAILED(operation_status) || status != S_OK)) files_ = Files::published;
        return status;
    }

    HRESULT complete_failed_compensation(const ResourceStates& restored,
                                         const files::DeploymentSnapshot* observed_files) override {
        if (files_ != Files::rolled_back || restored != pre_state_ ||
            detail::file_fingerprint(identity_, observed_files) != old_files_)
            return kConflict;
        // 開發機遷移失敗時沒有先前提交的遷移可以補償，維持既有的「歷史不明」處置。
        if (operation_ != TransactionOperation::install_or_repair) return S_OK;
        return durable_compensation_marker::record(identity_, restored, old_files_, apply_projection_);
    }

    const journal::Identity& identity() const { return identity_; }

private:
    /** 檔案階段。publishing 與 rolling_back 代表 intent 還沒有結案；published 之後才能改動登錄。 */
    enum class Files { untouched, captured, publishing, published, rolling_back, rolled_back };

    std::string fingerprint(const files::DeploymentSnapshot* files) const {
        const std::string value = detail::file_fingerprint(identity_, files);
        demand_that(!value.empty(), kInvalidData);
        return value;
    }
    /** 附加失敗時 intent 維持未結案。操作本身的失敗由呼叫端處理，這裡只回報紀錄是否成功。 */
    HRESULT record_files(HRESULT operation_status, const files::DeploymentSnapshot* files,
                         const std::string& expected, Files closed) {
        return attempt([&] {
            const std::string observed = fingerprint(files);
            const HRESULT recorded = SUCCEEDED(operation_status) && observed != expected ? kConflict :
                operation_status;
            demand(journal_.append_observation(file_sequence_, recorded, observed,
                                               files || FAILED(operation_status)));
            files_ = closed;
            if (SUCCEEDED(operation_status)) demand(recorded);
        });
    }

    static void open(journal::Identity identity, std::unique_ptr<TransactionObserver>* output,
                     ApplyProjection projection, TransactionOperation operation) {
        auto scope_lock = std::make_unique<detail::MachineScopeLock>();
        const bool machine = journal::detail::machine_com_scope(identity);
        if (machine) {
            demand(scope_lock->acquire());
            demand(detail::inspect_machine_history(identity.install_root, identity.owner, projection));
        }
        const fs::path base = journal::detail::ledger_base(identity.install_root, machine, identity.owner);
        demand_that(detail::ensure_directory_chain(base), E_ACCESSDENIED);
        bool created = false;
        for (unsigned tries = 0; tries < 8 && !created; ++tries) {
            demand_that(detail::make_token(&identity.token), E_FAIL);
            identity.storage_root = (base / identity.token).wstring();
            created = CreateDirectoryW(identity.storage_root.c_str(), nullptr);
            demand_that(created || GetLastError() == ERROR_ALREADY_EXISTS, E_ACCESSDENIED);
        }
        demand_that(created, HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
        const std::wstring directory = identity.storage_root;
        try {
            demand_that(journal::detail::valid_identity(identity), E_INVALIDARG);
            output->reset(new Session(std::move(identity), std::move(projection), operation, std::move(scope_lock)));
        } catch (...) {
            RemoveDirectoryW(directory.c_str());
            throw;
        }
    }
    Session(journal::Identity identity, ApplyProjection apply_projection, TransactionOperation operation,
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
    ApplyProjection apply_projection_;
    // 參照上面的日誌與快照，必須宣告在它們之後。
    durable_observer::Observer observer_;
    ResourceStates pre_state_{};
    bool registration_started_ = false;
    Files files_ = Files::untouched;
    uint64_t file_sequence_ = 0;
    std::string old_files_;
    std::string desired_files_;
};

inline HRESULT create_observer(const files::DeploymentRequest& request, const files::DeploymentPaths& paths,
                               std::unique_ptr<TransactionObserver>* output, ApplyProjection apply_projection = {},
                               TransactionOperation operation = TransactionOperation::install_or_repair) {
    return Session::create(request, paths, output, std::move(apply_projection), operation);
}
/** 解除登錄並寫下日誌，最後讀回全部資源。all_absent 不是 nullptr 時，任何一項還存在就算失敗。 */
inline LifecycleResult uninstall_recorded(Backend& backend, const InstallRequest& request, const fs::path& root,
                                          bool* all_absent = nullptr) {
    using installer::detail::first_failure;
    std::unique_ptr<TransactionObserver> observer;
    demand(Session::create_uninstall(request, root, &observer, durable_observer::projection_of(backend)));
    auto* const session = dynamic_cast<Session*>(observer.get());
    demand_that(session, E_UNEXPECTED);
    LifecycleResult result = uninstall(backend, request, session);
    ResourceStates after{};
    HRESULT status = installer::detail::read_all(backend, after);
    if (status != S_OK) return {first_failure({result.operation, status}), first_failure({result.cleanup, status})};
    if (all_absent) {
        *all_absent = after == ResourceStates{};
        if (result.cleanup == S_OK && !*all_absent) result.operation = first_failure({result.operation, kConflict});
    }
    status = session->complete_uninstall(result, after);
    return {result.operation, first_failure({result.cleanup, status})};
}
} // namespace boshiamy::installer::durable_cli
