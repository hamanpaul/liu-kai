#pragma once

// 只讀分類：判斷持久化紀錄與目前狀態是否一致，不做任何復原、清理或重試。
#include "durable_cli_session.hpp"

namespace boshiamy::installer::durable_recovery {
namespace fs = std::filesystem;
namespace journal = boshiamy::installer::durable_journal;
namespace snapshot = boshiamy::installer::durable_snapshot;
namespace marker = boshiamy::installer::durable_compensation_marker;

enum class Classification {
    file_published_tsf_unchanged,
    committed_x64_singleton_coherent,
    incomplete_or_ambiguous,
    unreadable
};
struct Report {
    Classification classification = Classification::unreadable;
    HRESULT status = E_FAIL;
    bool automatic_action = false;
    bool filesystem_mutated = false;
    bool backend_mutated = false;
    std::vector<std::string> evidence;
    ResourceStates pre_state{};
    files::DeploymentSnapshot current_files;

    Report& conclude(Classification value, HRESULT result, std::initializer_list<const char*> reasons) {
        classification = value;
        status = result;
        evidence.insert(evidence.end(), reasons.begin(), reasons.end());
        return *this;
    }
    Report& ambiguous(HRESULT result, const char* reason) {
        return conclude(Classification::incomplete_or_ambiguous, result, {reason});
    }
    Report& unknown(HRESULT result, const char* reason) {
        return conclude(Classification::unreadable, result, {reason});
    }
};

namespace detail {
using snapshot::detail::full_state_fingerprint;

/** 安裝目錄中的交易暫存目錄必須屬於這個身分，而且只有已知的內容。 */
inline bool transaction_directory_valid(const journal::Identity& identity, bool required) {
    const fs::path root = identity.install_root;
    const std::string name = ".txn-" + identity.token;
    size_t count = 0;
    std::error_code error;
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        const fs::path path = it->path();
        if (path.filename().wstring().rfind(L".txn-", 0)) continue;
        const bool known = ++count == 1 && path.filename() == name && path.parent_path() == root &&
            !files::detail::reparse(path) && fs::is_directory(path, error) &&
            files::detail::safe_label(identity.token) &&
            files::detail::read_text(path / ".txn-owner") == identity.owner + "\n" + identity.token + "\n" &&
            files::detail::known_transaction_inventory(path, true);
        if (!known) return false;
    }
    return !error && (count || !required);
}

inline bool committed_singleton_state_contract(const journal::Identity& identity,
                                               const files::DeploymentSnapshot& published,
                                               const ResourceStates& prestate, const ResourceStates& current) {
    using installer::detail::index;
    const std::wstring owner = storage::widen_ascii(identity.owner);
    const auto owned = [&](Resource resource) {
        return current[index(resource)].present && current[index(resource)].owner == owner;
    };
    const auto registered = [&](Resource resource) {
        return owned(resource) && current[index(resource)].threading_model == L"Apartment" &&
            installer::detail::same_path(current[index(resource)].path, published.x64_dll.wstring());
    };
    const ResourceState& com64 = current[index(Resource::com_x64)];
    const ResourceState& machine = current[index(Resource::machine_com_x64)];
    const ResourceState& profile = current[index(Resource::profile)];
    const bool machine_valid = !journal::detail::machine_com_scope(identity) ? machine == ResourceState{} :
        com64.created_by_lifecycle && registered(Resource::machine_com_x64) && machine.created_by_lifecycle &&
            !machine.private_data.empty();
    return machine_valid && registered(Resource::com_x64) &&
        current[index(Resource::com_x86)] == prestate[index(Resource::com_x86)] && owned(Resource::profile) &&
        owned(Resource::keyboard_category) && owned(Resource::system_tray_category) &&
        owned(Resource::ui_element_category) &&
        (!profile.created_by_lifecycle ||
         installer::detail::same_path(profile.path, published.branding_dll.wstring()));
}

/** 完整且成功的 x64 安裝或修復：擷取、發布檔案、逐項套用，最後提交。 */
inline bool committed_singleton_events_valid(const journal::Document& document,
                                             const std::string& prestate_fingerprint, bool machine_scope = false) {
    const std::vector<journal::Event>& events = document.events;
    if (!document.committed || !document.all_operations_succeeded || events.size() < 5 || events.size() % 2 == 0 ||
        events.back().kind != journal::Event::Kind::commit || events.back().commit_fingerprint.size() != 64 ||
        !marker::files_published(document, prestate_fingerprint))
        return false;
    journal::Identity scope;
    scope.schema_version = machine_scope ? 3 : 2;
    for (size_t at = 4; at + 1 < events.size(); at += 2) {
        const std::string& name = events[at].intent.resource;
        const Resource resource = durable_observer::detail::resource_named(scope, name);
        if (resource == Resource::count || resource == Resource::com_x86 ||
            !journal::detail::closed_step(document, at, name, "apply"))
            return false;
    }
    return true;
}
/** Schema 3 另以獨立投影的前後狀態核對每一項 intent；只有最終雜湊無法解釋不明或遺漏的機器範圍改動。 */
inline bool committed_machine_resources_valid(const journal::Identity& identity, const journal::Document& document,
                                              const ResourceStates& before, const ResourceStates& current,
                                              Backend& backend) {
    std::array<bool, snapshot::resource_count> seen{};
    for (size_t at = 4; at + 1 < document.events.size(); at += 2) {
        const journal::Intent& intent = document.events[at].intent;
        const Resource resource = durable_observer::detail::resource_named(identity, intent.resource);
        const size_t index = static_cast<size_t>(resource);
        if (resource == Resource::count || seen[index]) return false;
        seen[index] = true;
        const auto matches = [&](const ResourceState& state, bool project, const std::string& expected) {
            ResourceState projected = state;
            std::string hash;
            return (!project || backend.project_apply_state(resource, state, &projected) == S_OK) &&
                durable_observer::detail::fingerprint_state(identity, resource, projected, &hash, false) &&
                hash == expected;
        };
        // 改動前的狀態只有機器範圍的 COM 會先經過投影才記錄。
        if (!matches(before[index], resource == Resource::machine_com_x64, intent.expected_before_fingerprint) ||
            !matches(current[index], true, intent.desired_fingerprint))
            return false;
    }
    for (size_t i = 0; i < seen.size(); ++i)
        if (!seen[i] && before[i] != current[i]) return false;
    return true;
}
} // namespace detail

inline Report inspect_file_published_before_tsf(const journal::Identity& identity, Backend& backend) {
    Report report;
    try {
        if (!journal::detail::valid_identity(identity) || identity.schema_version < 2)
            return report.unknown(E_INVALIDARG, "durable transaction identity is invalid");
        journal::Document document;
        HRESULT status = snapshot::read_journal(identity, &document);
        if (FAILED(status)) return report.ambiguous(status, "journal cannot be reopened with the supplied identity");
        std::string prestate;
        status = snapshot::read_snapshot(identity, &report.pre_state, &prestate);
        if (FAILED(status)) return report.ambiguous(status, "exact resource pre-state snapshot is unavailable");
        if (document.events.size() != 4 || !marker::files_published(document, prestate))
            return report.ambiguous(storage::conflict,
                                    "journal is not exactly at the successful file-published, pre-TSF boundary");
        ResourceStates current{};
        status = installer::detail::read_all(backend, current);
        if (status != S_OK) return report.unknown(status, "one or more COM/TSF resources could not be read");
        if (current != report.pre_state)
            return report.ambiguous(storage::conflict, "live COM/TSF state differs from the exact pre-file snapshot");
        const files::DeploymentSnapshot& files = report.current_files;
        status = files::FileDeployment::inspect(identity.install_root, identity.owner, &report.current_files);
        if (FAILED(status)) return report.ambiguous(status, "published package files fail owner or hash validation");
        if ((journal::detail::machine_com_scope(identity) && files.has_x86) ||
            files.version != identity.package_version || files.manifest_sha256 != identity.package_manifest_sha256)
            return report.ambiguous(storage::conflict,
                                    "published package version or manifest differs from the transaction identity");
        std::string published;
        if (!marker::file_fingerprint(identity, true, &files, nullptr, &published) ||
            published != document.events[3].observation.observed_fingerprint)
            return report.ambiguous(storage::conflict,
                                    "published file snapshot differs from the durable file observation");
        if (!detail::transaction_directory_valid(identity, true))
            return report.ambiguous(storage::conflict,
                                    "file transaction journal does not match the durable owner/token identity");
        return report.conclude(
            Classification::file_published_tsf_unchanged, S_OK,
            {"file publication is observed and live COM/TSF still matches the exact pre-state",
             "classification only; no automatic resume, rollback, or cleanup was performed"});
    } catch (...) {
        return report.unknown(E_FAIL, "unexpected read-only durable recovery inspection failure");
    }
}

// 已完整提交的 x64 套件。只有目前的 COM32 與快照完全相同才接受，絕不推論它屬於本套件。
inline Report inspect_committed_x64_singleton(const journal::Identity& identity, Backend& backend) {
    Report report;
    try {
        if (!journal::detail::valid_identity(identity) || identity.schema_version < 2)
            return report.unknown(E_INVALIDARG, "durable transaction identity is invalid");
        const bool machine_scope = journal::detail::machine_com_scope(identity);
        journal::Document document;
        HRESULT status = snapshot::read_journal(identity, &document);
        if (status != S_OK)
            return report.ambiguous(status,
                                    "journal cannot be reopened with the supplied identity and exact S_OK status");
        std::string prestate;
        status = snapshot::read_snapshot(identity, &report.pre_state, &prestate);
        if (status != S_OK)
            return report.ambiguous(status, "exact resource pre-state snapshot is unavailable with exact S_OK status");
        if (!detail::committed_singleton_events_valid(document, prestate, machine_scope))
            return report.ambiguous(storage::conflict,
                                    "journal is not a complete successful x64-only install/repair commit");
        const files::DeploymentSnapshot& files = report.current_files;
        status = files::FileDeployment::inspect(identity.install_root, identity.owner, &report.current_files);
        if (status != S_OK)
            return report.ambiguous(status,
                                    "published package files fail owner or hash validation or exact S_OK status");
        if (!durable_cli::detail::x64_package_of(identity, files))
            return report.ambiguous(storage::conflict,
                                    "installed package is not the exact x64-only manifest bound to the transaction");
        std::string fingerprint;
        if (!marker::file_fingerprint(identity, true, &files, nullptr, &fingerprint) ||
            fingerprint != document.events[3].observation.observed_fingerprint)
            return report.ambiguous(storage::conflict,
                                    "installed file state differs from the durable publication observation");
        if (!detail::transaction_directory_valid(identity, false))
            return report.ambiguous(
                storage::conflict,
                "file transaction artifacts are duplicated or do not match the durable owner/token");
        ResourceStates current{};
        status = installer::detail::read_all(backend, current);
        if (status != S_OK) return report.unknown(status, "one or more COM/TSF resources did not return exact S_OK");
        if (!detail::committed_singleton_state_contract(identity, files, report.pre_state, current))
            return report.ambiguous(
                storage::conflict,
                "live COM64/shared state violates the package contract or COM32 differs from prestate");
        if (machine_scope &&
            !detail::committed_machine_resources_valid(identity, document, report.pre_state, current, backend))
            return report.ambiguous(storage::conflict, "machine resource apply fingerprints or untouched resource "
                                                       "states differ from the durable contract");
        if (!detail::full_state_fingerprint(identity, current, &fingerprint) ||
            fingerprint != document.events.back().commit_fingerprint)
            return report.ambiguous(storage::conflict,
                                    "live COM/TSF state differs from the exact durable commit fingerprint");
        status = backend.verify_install_health();
        if (status != S_OK) return report.ambiguous(status, "read-only install health did not return exact S_OK");
        return report.conclude(
            Classification::committed_x64_singleton_coherent, S_OK,
            {"x64-only package, token-bound journal, exact prestate, and live commit fingerprint agree",
             "COM32 is byte-for-byte unchanged from prestate; classification only, no automatic action"});
    } catch (...) {
        return report.unknown(E_FAIL, "unexpected read-only committed singleton inspection failure");
    }
}
} // namespace boshiamy::installer::durable_recovery
