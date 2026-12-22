#pragma once
#include "command_line.hpp"
#include "durable_transaction_observer.hpp"
#include "profile_display_health.hpp"
#include "tsf_shared_store.hpp"
#include "windows_profile_display_access.hpp"

/** 只修復已安裝設定檔顯示名稱的命令；不重新部署，也不動 COM 或類別。 */
namespace boshiamy::installer::profile_display_repair_windows {
using namespace setup;
namespace fs = std::filesystem;
using profile_display_state::DisplaySnapshot;

struct Report {
    LifecycleResult result{S_OK, S_OK};
    bool read_only = true, ready = false, write_access_opened = false, repair_started = false;
    std::wstring module, ledger;
    std::string before_sha256, target_sha256, branding_sha256;
};

inline constexpr char kLedgerOwner[] = "LiuKai-Display-v1";
inline fs::path ledger_base(const fs::path& root) {
    return root.lexically_normal().parent_path() / L".liukai-installer-ledger" / files::detail::widen_ascii(kLedgerOwner);
}

/** 先前每次修復都必須完整提交；讀不懂或沒做完的紀錄一律視為狀態不明，不再寫入。 */
inline HRESULT inspect_prior_repairs(const fs::path& root) {
    return contained_outcome(kUncertain, [&] {
        const auto trust = [](bool holds) { demand_that(holds, kUncertain); };
        const auto base = ledger_base(root);
        std::error_code error;
        const bool exists = fs::exists(base, error);
        trust(!error);
        if (!exists) return;
        trust(files::detail::absolute_no_reparse(base, true) && fs::is_directory(base));
        size_t count = 0;
        for (const auto& entry : fs::directory_iterator(base)) {
            const auto& directory = entry.path();
            trust(++count <= 1024 && files::detail::absolute_no_reparse(directory, true) && entry.is_directory());
            const auto journal_path = directory / L"transaction.journal";
            std::string image;
            size_t at = 0;
            durable_journal::Identity identity;
            durable_journal::detail::Digest chain{};
            trust(durable_journal::detail::read_file(journal_path, &image) &&
                durable_journal::detail::parse_header(image, &at, &identity, &chain) &&
                identity.schema_version == 2 && identity.owner == kLedgerOwner &&
                durable_journal::detail::same_path(identity.storage_root, directory.wstring()));
            durable_journal::Store journal(journal_path, identity, directory);
            durable_journal::Document document;
            trust(journal.read(identity, &document) == S_OK && document.committed &&
                document.all_operations_succeeded &&
                document.events.size() >= 3);
            using Kind = durable_journal::Event::Kind;
            const auto& capture = document.events.front();
            trust(capture.kind == Kind::intent && capture.intent.resource == "prestate" &&
                capture.intent.action == "capture-profile-display-repair" &&
                capture.intent.expected_before_fingerprint == std::string(64, '0'));
            for (const auto& event : document.events)
                trust(event.kind != Kind::observation || event.observation.operation_status == S_OK);
            durable_snapshot::Store snapshot(directory / L"prestate.snapshot", identity, directory);
            ResourceStates original{};
            std::string fingerprint;
            trust(snapshot.read(identity, &original, &fingerprint) == S_OK &&
                capture.intent.desired_fingerprint == fingerprint);
            for (size_t i = 2; i + 1 < document.events.size(); i += 2) {
                const auto& [resource, action] =
                    std::tie(document.events[i].intent.resource, document.events[i].intent.action);
                trust(document.events[i].kind == Kind::intent && resource == "profile" &&
                    (action == "apply" || action == "restore"));
            }
        }
    });
}

inline auto package_identity(const files::DeploymentSnapshot& package) {
    return std::tie(package.version, package.manifest_sha256, package.installer_cli_sha256, package.branding_sha256,
        package.x64_dll, package.x86_dll, package.has_x86, package.branding_dll, package.installer_cli);
}
inline bool owned_registration(const ResourceState& com, const std::wstring& dll) {
    return com.present && com.created_by_lifecycle && com.owner == kLifecycleOwner &&
        com.threading_model == L"Apartment" && exact_path_equal(com.path, dll);
}
inline HRESULT fingerprint(const DisplaySnapshot& value, std::string* out) {
    return outcome([&] {
        std::vector<BYTE> image;
        demand(profile_display_state::encode(value, &image));
        *out = files::detail::sha256_bytes(std::string(image.begin(), image.end()));
        demand_that(files::detail::valid_hash(*out), E_FAIL);
    });
}

// An explicit metadata-only repair never writes COM registration/categories or
// uses their wider install health as the definition of a successful name repair.
// DisplayBackend supplies the metadata-specific target health above this view.
class RegistrationView final : public Backend {
    Backend& inner_;
public:
    explicit RegistrationView(Backend& inner) : inner_(inner) {}
    HRESULT read(Resource resource, ResourceState* value) override { return inner_.read(resource, value); }
    HRESULT apply(Resource, const ResourceState&) override { return E_ACCESSDENIED; }
    HRESULT restore(Resource, const ResourceState&) override { return E_ACCESSDENIED; }
    HRESULT project_apply_state(Resource resource, const ResourceState& value, ResourceState* out) const override {
        return inner_.project_apply_state(resource, value, out);
    }
};

// Caller must supply a display decorator bound to exact-key authority and a
// validated installed package. expected_sha256 is the complete PDS1
// fingerprint from a separately inspectable plan, not a visible-name comparison.
inline LifecycleResult run_transaction(profile_display_backend::DisplayBackend& backend, const InstallRequest& request,
                                       const std::string& expected_sha256, TransactionObserver& observer) {
    constexpr auto profile = static_cast<size_t>(Resource::profile);
    ResourceStates before{}, desired{}, committed{};
    const auto only_profile_changed = [&](const ResourceStates& after) {
        for (size_t i = 0; i < before.size(); ++i)
            if (i != profile && before[i] != after[i]) return false;
        return true;
    };
    HRESULT status = outcome([&] {
        demand(installer::detail::read_all(backend, before));
        demand_that(owned_registration(before[static_cast<size_t>(Resource::com_x64)], request.x64_binary_path) &&
            before[profile].present, kConflict);
        ResourceState base;
        DisplaySnapshot display;
        std::string actual;
        profile_display_backend::unpack(before[profile], &base, &display);
        demand(fingerprint(display, &actual));
        demand_that(actual == expected_sha256, kConflict);
        desired = before;
        demand(backend.prepare_apply_targets(TransactionOperation::repair_profile_display, request, before, &desired));
        // Even a faulty target hook cannot enlarge this operation's mutation set.
        demand_that(only_profile_changed(desired), E_ACCESSDENIED);
    });
    if (status != S_OK) return {status, S_OK};
    const auto others_unchanged = [&](Resource) {
        return outcome([&] {
            for (size_t i = 0; i < before.size(); ++i) {
                if (i == profile) continue;
                ResourceState current;
                demand(backend.read(static_cast<Resource>(i), &current));
                demand_that(current == before[i], kConflict);
            }
        });
    };
    const auto result = installer::detail::apply_transaction(backend, before, desired, {Resource::profile}, &observer,
        TransactionOperation::repair_profile_display, others_unchanged);
    if (result.operation != S_OK || result.cleanup != S_OK) return result;
    status = outcome([&] {
        demand(installer::detail::read_all(backend, committed));
        demand_that(only_profile_changed(committed), kConflict);
        demand(observer.commit(committed));
    });
    return {status, status == S_OK ? S_OK : E_ACCESSDENIED};
}

// This is the only product-key writer for this command. Set access is
// requested only for the fixed HKLM product profile; it never elevates, creates
// a profile/owner marker, publishes files, or falls back to another hive.
inline Report execute(const InstallerCommand& command) {
    Report report;
    const HRESULT status = outcome([&] {
        const bool applying = command.action == InstallerAction::repair_display;
        report.read_only = !applying;
        const auto& root = command.deployment.install_root;
        demand_that(root.is_absolute() && (!applying || (files::detail::valid_hash(command.expected_display_sha256) &&
            files::detail::valid_hash(command.expected_branding_sha256))), E_INVALIDARG);
        files::DeploymentSnapshot installed;
        demand(files::FileDeployment::inspect(root, "LiuKai-TSF-v1", &installed));
        demand_that(!installed.has_x86 && installed.branding_dll == root / L"shared" / L"branding.dll", E_INVALIDARG);
        report.module = installed.branding_dll.wstring();
        report.branding_sha256 = installed.branding_sha256;
        demand_that(!applying || command.expected_branding_sha256 == installed.branding_sha256, kConflict);

        WindowsTsfSharedApi api;
        demand(api.ready());
        RegistryOwnerMarkerStore markers(HKEY_CURRENT_USER, kMarkerRoot, kServiceClsid, kLifecycleOwner);
        WindowsTsfSharedStore shared(api, markers, kLifecycleOwner);
        std::unique_ptr<WindowsInstallerBackend> registration;
        demand(WindowsInstallerBackend::open_current_user(kServiceClsid, kLifecycleOwner, shared, &registration,
            L"Software\\Classes", {}, KEY_READ));
        ResourceStates original{};
        demand(installer::detail::read_all(*registration, original));
        const std::wstring dll = installed.x64_dll.wstring();
        demand_that(owned_registration(original[static_cast<size_t>(Resource::com_x64)], dll), kConflict);

        profile_display::WindowsProfileDisplayBackend profiles;
        demand(profiles.ready());
        profile_display_windows::WindowsDisplayAccess query(profiles);
        demand(query.open(KEY_QUERY_VALUE));
        DisplaySnapshot before, target, rechecked;
        demand(query.capture(&before));
        demand(profile_display_plan::make_target(before, report.module, &target));
        demand(fingerprint(before, &report.before_sha256));
        demand(fingerprint(target, &report.target_sha256));
        const auto health = [&](const DisplaySnapshot& wanted) {
            return profile_display_health::verify(wanted, report.module, installed.branding_sha256);
        };
        demand(health(target));
        const auto unchanged = [&] {
            return outcome([&] {
                files::DeploymentSnapshot package;
                demand(files::FileDeployment::inspect(root, "LiuKai-TSF-v1", &package));
                demand_that(package_identity(package) == package_identity(installed), kConflict);
                ResourceStates states{};
                demand(installer::detail::read_all(*registration, states));
                demand_that(states == original, kConflict);
            });
        };
        demand(unchanged());
        demand(query.capture(&rechecked));
        demand_that(before == rechecked, kConflict);
        report.ready = true;
        if (!applying) return;

        demand_that(command.expected_display_sha256 == report.before_sha256, kConflict);
        // Hold the same reentrant Windows mutex across inventory, durable intent,
        // all per-value exchanges and commit. A second command cannot create a
        // competing repair while an earlier intent is incomplete.
        RegistrationLifecycleLock repair_lock;
        demand(repair_lock.acquire());
        demand(inspect_prior_repairs(root));
        const auto authority = [&](const DisplaySnapshot& expected, const DisplaySnapshot& wanted) {
            return attributable(expected, before, target) && attributable(wanted, before, target)
                ? unchanged() : E_ACCESSDENIED;
        };
        profile_display_windows::WindowsDisplayAccess access(profiles, authority, health);
        demand(access.open(KEY_QUERY_VALUE | KEY_SET_VALUE));
        report.write_access_opened = true;
        RegistrationView view(*registration);
        profile_display_backend::DisplayBackend backend(view, access,
            profile_display_backend::Mode::existing_profile_metadata, report.module);

        // A dedicated durable token and capture action distinguish this repair from
        // deployment. Original complete states remain available for cold recovery.
        durable_journal::Identity identity;
        identity.schema_version = 2;
        identity.owner = kLedgerOwner;
        identity.install_root = root.lexically_normal().wstring();
        identity.package_version = installed.version;
        identity.package_manifest_sha256 = installed.manifest_sha256;
        demand_that(durable_cli::detail::make_token(&identity.token), E_FAIL);
        const auto ledger = ledger_base(root) / files::detail::widen_ascii(identity.token);
        demand_that(durable_cli::detail::ensure_directory_chain(ledger.parent_path()) &&
            CreateDirectoryW(ledger.c_str(), nullptr), E_ACCESSDENIED);
        identity.storage_root = report.ledger = ledger.wstring();
        demand_that(durable_journal::detail::valid_identity(identity), E_INVALIDARG);
        durable_journal::Store journal(ledger / L"transaction.journal", identity, ledger);
        durable_snapshot::Store snapshot(ledger / L"prestate.snapshot", identity, ledger);
        durable_observer::Observer observer(journal, snapshot, identity,
            [&](Resource resource, const ResourceState& value, ResourceState* projected) {
                return backend.project_apply_state(resource, value, projected);
            });
        InstallRequest request;
        request.owner = kLifecycleOwner;
        request.include_x86 = false;
        request.x64_binary_path = request.expected_x64_path = dll;
        request.icon_path = report.module;
        report.repair_started = true;
        report.result = run_transaction(backend, request, command.expected_display_sha256, observer);
    });
    if (status != S_OK) report.result = {status, S_OK};
    return report;
}

} // namespace boshiamy::installer::profile_display_repair_windows
