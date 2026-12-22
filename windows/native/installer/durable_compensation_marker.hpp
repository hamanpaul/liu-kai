#pragma once

#include "durable_transaction_observer.hpp"
#include "file_deployment.hpp"

namespace boshiamy::installer::durable_compensation_marker {
namespace fs = std::filesystem;
namespace journal = durable_journal;
namespace snapshot = durable_snapshot;
using ApplyProjection = durable_observer::ApplyProjection;

/** 檔案階段的指紋；獨立於 Session，讓歷史檢查不必引入 CLI 就能驗證終結紀錄。 */
inline bool file_fingerprint(const journal::Identity& identity, bool present, const files::DeploymentSnapshot* observed,
                             const files::DeploymentPaths* desired, std::string* output) {
    const files::DeploymentSnapshot* files = observed ? observed : desired;
    if (present && (!files || (observed && desired) || files->has_x86 != !files->x86_dll.empty())) return false;
    journal::detail::Writer io;
    io.out = "LiuKai-FilePhase-v1";
    io.number(present);
    for (const auto* text : {&identity.owner, &identity.token, &identity.package_version,
                             &identity.package_manifest_sha256})
        io.text(*text);
    io.path(identity.install_root);
    io.path(identity.storage_root);
    if (present) {
        for (const auto* text : {&files->version, &files->manifest_sha256, &files->installer_cli_sha256,
                                 &files->branding_sha256})
            io.text(*text);
        for (const auto* path : {&files->x64_dll, &files->x86_dll, &files->branding_dll, &files->installer_cli})
            io.path(path->lexically_normal().wstring());
    }
    *output = storage::sha256_bytes(io.out);
    return io.ok && !output->empty();
}

struct Facts {
    ResourceStates prestate{};
    std::string prestate_fingerprint;
    std::string forward_hash;
    std::string snapshot_hash;
    std::string old_file_fingerprint;
    uint64_t rollback_sequence = 0;
};

inline bool prestate_captured(const journal::Document& document, const char* action, const std::string& fingerprint) {
    return journal::detail::closed_step(document, 0, {0, "prestate", action, std::string(64, '0'), fingerprint});
}
/** 開頭是 prestate 擷取與成功的檔案發布。 */
inline bool files_published(const journal::Document& document, const std::string& prestate_fingerprint) {
    return prestate_captured(document, "capture-install-or-repair", prestate_fingerprint) &&
        journal::detail::closed_step(document, 2, "file-publication", "apply");
}

/** 每次 apply 都有結案的讀回，而且每項改變過的資源都有精確的還原，才算完成補償。 */
inline bool resource_compensation_valid(const journal::Identity& identity, const journal::Document& document,
                                        const ResourceStates& prestate, size_t begin, size_t end,
                                        const ApplyProjection& projection) {
    struct Track {
        bool applied = false;
        bool restored = false;
        bool changed = false;
        bool projected = false;
        std::string readback;
    };
    if (begin > end || (end - begin) % 2) return false;
    std::array<Track, snapshot::resource_count> tracks{};
    bool restoring = false;
    bool failed = false;
    for (size_t at = begin; at < end; at += 2) {
        const journal::Intent& intent = document.events[at].intent;
        const journal::Observation& observation = document.events[at + 1].observation;
        const std::string& observed = observation.observed_fingerprint;
        const Resource resource = durable_observer::detail::resource_named(identity, intent.resource);
        if (document.events[at].kind != journal::Event::Kind::intent ||
            document.events[at + 1].kind != journal::Event::Kind::observation || !intent.sequence ||
            observation.sequence != intent.sequence || observed == durable_observer::detail::unknown_fingerprint() ||
            resource == Resource::count ||
            (resource == Resource::com_x86 && journal::detail::machine_com_scope(identity)))
            return false;
        const ResourceState& original = prestate[static_cast<size_t>(resource)];
        Track& track = tracks[static_cast<size_t>(resource)];
        const auto fingerprint = [&](const ResourceState& state, bool exact) {
            std::string value;
            const bool known = durable_observer::detail::fingerprint_state(identity, resource, state, &value, exact);
            return known ? value : std::string{};
        };
        if (intent.action == "apply") {
            if (restoring || failed || track.applied) return false;
            ResourceState projected = original;
            if (projection ? projection(resource, original, &projected) != S_OK :
                resource == Resource::machine_com_x64 && original.present)
                return false;
            // 所有 apply 的讀回都使用投影（不存在的 TSF 資源也帶有版本標記），
            // 但改動前的指紋只有機器範圍的 COM 使用投影。
            const std::string unchanged = fingerprint(projected, false);
            const std::string before = resource == Resource::machine_com_x64 ? unchanged : fingerprint(original, false);
            if (unchanged.empty() || before.empty() || intent.expected_before_fingerprint != before ||
                !storage::valid_hash(intent.desired_fingerprint))
                return false;
            failed = observation.operation_status != S_OK;
            track = {true, false, observed != unchanged, installer::detail::shared(resource) && projected != original,
                     observed};
            if (failed ? track.changed && !observation.mutation_may_have_occurred :
                observed != intent.desired_fingerprint)
                return false;
            continue;
        }
        if (intent.action != "restore" || !track.applied || track.restored) return false;
        restoring = true;
        track.restored = true;
        // COM 與投影過的共用資源，apply 的讀回只描述本程式擁有的語意，還原則保留完整的登錄樹、標記與使用者狀態，
        // 兩者不能互相比對。執行期的回復仍會比對確切的現況；終結證明則要求精確的還原目標與讀回。
        const bool comparable = installer::detail::shared(resource) && !track.projected;
        const std::string target = fingerprint(original, true);
        if ((comparable ? intent.expected_before_fingerprint != track.readback :
             !storage::valid_hash(intent.expected_before_fingerprint)) ||
            target.empty() || intent.desired_fingerprint != target || observation.operation_status != S_OK ||
            observed != target)
            return false;
    }
    return std::none_of(tracks.begin(), tracks.end(), [](const Track& t) { return t.changed && !t.restored; });
}

/** 讀取未提交的交易紀錄與快照；身分、路徑或內容有任何疑問都失敗。 */
inline bool read_failed_transaction(const journal::Identity& identity, const fs::path& root,
                                    journal::Document* document, Facts* facts) {
    const fs::path ledger = identity.storage_root;
    const fs::path forward = ledger / "transaction.journal";
    const fs::path saved = ledger / "transaction.snapshot";
    if (identity.schema_version < 2 || identity.owner != "LiuKai-TSF-v1" ||
        !journal::detail::valid_identity(identity) || !storage::same_path(identity.install_root, root) ||
        !files::detail::absolute_no_reparse(forward, true) || !files::detail::absolute_no_reparse(saved, true) ||
        snapshot::read_journal(identity, document) != S_OK || document->committed ||
        snapshot::read_snapshot(identity, &facts->prestate, &facts->prestate_fingerprint) != S_OK)
        return false;
    facts->forward_hash = storage::sha256_file(forward);
    facts->snapshot_hash = storage::sha256_file(saved);
    return !facts->forward_hash.empty() && !facts->snapshot_hash.empty();
}

inline HRESULT collect(const journal::Identity& identity, const fs::path& requested_root, Facts* out,
                       const ApplyProjection& projection = {}, bool require_current_files = true) {
    if (!out) return E_POINTER;
    *out = {};
    try {
        journal::Document document;
        if (!read_failed_transaction(identity, requested_root, &document, out) || document.events.size() < 6 ||
            !files_published(document, out->prestate_fingerprint))
            return storage::conflict;
        const size_t last = document.events.size() - 2;
        const journal::Intent& apply = document.events[2].intent;
        if (!journal::detail::closed_step(document, last, {0, "file-publication", "rollback", apply.desired_fingerprint,
                                                           apply.expected_before_fingerprint}) ||
            !resource_compensation_valid(identity, document, out->prestate, 4, last, projection))
            return storage::conflict;
        out->old_file_fingerprint = apply.expected_before_fingerprint;
        out->rollback_sequence = document.events[last].intent.sequence;
        if (!require_current_files) return S_OK;
        // 產生終結紀錄時一定要驗證目前已復原的檔案。schema 3 的歷史檢查只驗證凍結的證明，
        // 因為之後成功的升級可以合法地更新安裝檔案。
        std::error_code error;
        const bool present = fs::exists(requested_root, error);
        files::DeploymentSnapshot current;
        std::string observed;
        if (error || (present && files::FileDeployment::inspect(requested_root, identity.owner, &current) != S_OK) ||
            !file_fingerprint(identity, present, present ? &current : nullptr, nullptr, &observed) ||
            observed != out->old_file_fingerprint)
            return storage::conflict;
        return S_OK;
    } catch (...) {
        return storage::conflict;
    }
}
/** 只解除登錄時不會更動套件檔案，因此它的證明與檔案回復分開，兩者不能互換。 */
inline HRESULT collect_registration(const journal::Identity& identity, const fs::path& root, Facts* facts,
                                    const ApplyProjection& projection = {}) {
    if (!facts) return E_POINTER;
    *facts = {};
    try {
        journal::Document document;
        const bool valid = journal::detail::machine_com_scope(identity) &&
            read_failed_transaction(identity, root, &document, facts) &&
            prestate_captured(document, "capture-uninstall", facts->prestate_fingerprint) &&
            resource_compensation_valid(identity, document, facts->prestate, 2, document.events.size(), projection);
        return valid ? S_OK : storage::conflict;
    } catch (...) {
        return storage::conflict;
    }
}

/** 終結紀錄：兩個沒有改動任何東西的步驟，再以 prestate 指紋提交。 */
struct Marker {
    journal::Store store;
    std::array<journal::Intent, 2> steps;
    std::string commit;

    Marker(const journal::Identity& identity, const Facts& facts, bool registration)
        : store(fs::path(identity.storage_root) /
                    (registration ? "terminal-registration-compensation.journal" : "terminal-compensation.journal"),
                identity),
          commit(facts.prestate_fingerprint) {
        steps[0] = {1, registration ? "failed-registration" : "failed-deployment", "terminal-compensation",
                    facts.forward_hash, commit};
        steps[1] = {2, "file-rollback", "observation-" + std::to_string(facts.rollback_sequence), facts.snapshot_hash,
                    facts.old_file_fingerprint};
        if (registration) steps[1] = {2, "snapshot", "exact-restoration", facts.snapshot_hash, commit};
    }
    HRESULT verify(const journal::Identity& identity) const {
        journal::Document document;
        if (store.read(identity, &document) != S_OK || !document.committed || document.events.size() != 5 ||
            document.events[4].commit_fingerprint != commit)
            return storage::conflict;
        for (size_t i = 0; i < steps.size(); ++i)
            if (!journal::detail::closed_step(document, i * 2, steps[i]) ||
                document.events[i * 2 + 1].observation.mutation_may_have_occurred)
                return storage::conflict;
        return S_OK;
    }
    HRESULT write() {
        HRESULT status = store.create();
        for (const journal::Intent& step : steps) {
            uint64_t sequence = 0;
            if (status == S_OK)
                status = store.append_intent(step.resource, step.action, step.expected_before_fingerprint,
                                             step.desired_fingerprint, &sequence);
            if (status == S_OK) status = store.append_observation(sequence, S_OK, step.desired_fingerprint, false);
        }
        return status == S_OK ? store.append_commit(commit) : status;
    }
};

inline HRESULT inspect(const journal::Identity& identity, const fs::path& requested_root,
                       const ApplyProjection& projection = {}) {
    Facts facts;
    const bool current_files = !journal::detail::machine_com_scope(identity);
    if (collect(identity, requested_root, &facts, projection, current_files) != S_OK) return storage::conflict;
    return Marker(identity, facts, false).verify(identity);
}
inline HRESULT inspect_registration(const journal::Identity& identity, const fs::path& root,
                                    const ApplyProjection& projection = {}) {
    Facts facts;
    if (collect_registration(identity, root, &facts, projection) != S_OK) return storage::conflict;
    return Marker(identity, facts, true).verify(identity);
}
inline HRESULT record(const journal::Identity& identity, const ResourceStates& restored,
                      const std::string& expected_old_file_fingerprint, const ApplyProjection& projection = {}) {
    Facts facts;
    if (collect(identity, identity.install_root, &facts, projection) != S_OK || restored != facts.prestate ||
        expected_old_file_fingerprint != facts.old_file_fingerprint)
        return storage::conflict;
    const HRESULT status = Marker(identity, facts, false).write();
    return status == S_OK ? inspect(identity, identity.install_root, projection) : status;
}
inline HRESULT record_registration(const journal::Identity& identity, const ResourceStates& restored,
                                   const ApplyProjection& projection = {}) {
    Facts facts;
    if (collect_registration(identity, identity.install_root, &facts, projection) != S_OK ||
        restored != facts.prestate)
        return storage::conflict;
    const HRESULT status = Marker(identity, facts, true).write();
    return status == S_OK ? inspect_registration(identity, identity.install_root, projection) : status;
}
} // namespace boshiamy::installer::durable_compensation_marker
