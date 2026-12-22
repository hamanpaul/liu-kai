#pragma once
#ifdef _WIN32
#include "durable_cli_session.hpp"
#include "package_categories.hpp"

namespace boshiamy::installer::package_uninstall {
namespace fs = std::filesystem;
struct File {
    std::string relative_path;
    std::string sha256;
    uint64_t bytes = 0;
};
struct Report {
    bool executed = false;
    bool registrations_absent = false;
    bool modern_category_cleanup_started = false;
    std::string failure_stage;
    fs::path root;
    files::DeploymentSnapshot installed;
    std::vector<File> inventory;
    std::string inventory_fingerprint;
};

// 列出完整且已知的套件目錄；交易暫存目錄與不明檔案一律拒絕，不當作可移除的內容。
inline HRESULT inventory(const fs::path& root, Report* report) {
    using files::detail::contains_exactly;
    const std::string owner = "LiuKai-TSF-v1";
    report->root = root;
    report->inventory.clear();
    report->inventory_fingerprint.clear();
    if (!root.is_absolute() || root != root.lexically_normal() || root.filename().empty() ||
        !files::detail::absolute_no_reparse(root, true))
        return E_INVALIDARG;
    const HRESULT status = files::FileDeployment::inspect(root, owner, &report->installed);
    if (status != S_OK) return status;
    if (report->installed.has_x86) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    try {
        if (!contains_exactly(root, {".liukai-owner", ".liukai-install-state", "LiuKaiInstaller.exe", "shared",
                                     "versions"}) ||
            !contains_exactly(root / "shared", {"branding.dll"}))
            return E_ACCESSDENIED;
        bool current_seen = false;
        for (const auto& entry : fs::directory_iterator(root / "versions")) {
            const std::string version = entry.path().filename().string();
            if (!files::detail::validate_installed_version(entry.path(), owner, version)) return E_ACCESSDENIED;
            current_seen = current_seen || version == report->installed.version;
        }
        if (!current_seen) return E_ACCESSDENIED;
        for (const auto& entry : fs::recursive_directory_iterator(root)) {
            if (files::detail::reparse(entry.path())) return E_ACCESSDENIED;
            if (entry.is_directory()) continue;
            const std::string name = entry.path().lexically_relative(root).generic_string();
            const File file{name, storage::sha256_file(entry.path()), fs::file_size(entry.path())};
            if (!entry.is_regular_file() || !files::detail::safe_relative(name) || file.sha256.empty())
                return E_ACCESSDENIED;
            report->inventory.push_back(file);
        }
        std::sort(report->inventory.begin(), report->inventory.end(),
                  [](const File& left, const File& right) { return left.relative_path < right.relative_path; });
        std::string material = "liukai-uninstall-inventory-v1\n";
        for (const File& file : report->inventory) material += file.relative_path + "\t" + file.sha256 + "\n";
        report->inventory_fingerprint = storage::sha256_bytes(material);
        return report->inventory_fingerprint.empty() ? E_FAIL : S_OK;
    } catch (...) {
        return E_ACCESSDENIED;
    }
}

/** 每一項登錄都不存在，或屬於這個安裝。 */
inline HRESULT owned_registration_prestate(const ResourceStates& state, const files::DeploymentSnapshot& installed) {
    for (size_t i = 0; i < state.size(); ++i) {
        const Resource resource = static_cast<Resource>(i);
        const ResourceState& current = state[i];
        const bool com = resource == Resource::com_x64 || resource == Resource::machine_com_x64;
        const fs::path& module = com ? installed.x64_dll : installed.branding_dll;
        if (!current.present) {
            if (current != ResourceState{}) return storage::conflict;
            continue;
        }
        if (resource == Resource::com_x86) return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        if (!current.created_by_lifecycle || current.owner != L"LiuKai-TSF-v1") return detail::already_exists;
        if ((com || resource == Resource::profile) && !detail::same_path(current.path, module.wstring()))
            return storage::conflict;
        if (com && current.threading_model != L"Apartment") return storage::conflict;
    }
    return S_OK;
}
inline HRESULT owned_category_prestate(const ResourceStates& state, const package_categories::Categories& categories) {
    const auto present = [&](Resource resource) { return state[detail::index(resource)].present; };
    for (const auto& [resource, category] : {std::pair(Resource::keyboard_category, GUID_TFCAT_TIP_KEYBOARD),
                                             std::pair(Resource::system_tray_category, package_categories::tray),
                                             std::pair(Resource::ui_element_category, package_categories::ui)})
        if (present(resource) != package_categories::contains(categories, category)) return storage::conflict;
    // 新式宿主的類別沒有自己的擁有者標記，必須以相符且屬於本程式的 profile 與兩個 x64 登錄作為來源依據。
    const bool provenance = present(Resource::com_x64) && present(Resource::machine_com_x64) &&
        present(Resource::profile);
    return provenance || !package_categories::has_extras(categories) ? S_OK : detail::already_exists;
}

// 只移除登錄。刪除程式檔案前，呼叫端必須另外確認登錄已不存在，並核對這份完整清單。
inline LifecycleResult run(Backend& backend, const fs::path& root, bool execute, Report* report,
                           package_categories::Store* categories) {
    if (!report) return {E_POINTER};
    *report = {};
    report->executed = execute;
    report->failure_stage = "inventory";
    HRESULT status = inventory(root, report);
    if (status != S_OK) return {status};
    report->failure_stage = "registration-ownership";
    ResourceStates before{};
    status = detail::read_all(backend, before);
    if (status == S_OK) status = owned_registration_prestate(before, report->installed);
    if (status != S_OK) return {status};
    report->failure_stage = "category-ownership";
    if (!categories) return {E_NOTIMPL};
    package_categories::Categories registered;
    status = package_categories::capture(*categories, &registered);
    if (status == S_OK) status = owned_category_prestate(before, registered);
    if (status != S_OK) return {status};
    const auto projection = [&backend](Resource resource, const ResourceState& state, ResourceState* out) {
        return backend.project_apply_state(resource, state, out);
    };
    const auto inspect_history = [&] {
        return durable_cli::detail::inspect_machine_history(root, "LiuKai-TSF-v1", projection);
    };
    report->failure_stage = "durable-history";
    status = inspect_history();
    if (status != S_OK) return {status};
    if (!execute) {
        report->failure_stage.clear();
        return {};
    }
    durable_cli::detail::MachineScopeLock machine_lock;
    status = machine_lock.acquire();
    if (status == S_OK) status = inspect_history();
    if (status != S_OK) return {status};

    report->failure_stage = "pre-mutation-revalidation";
    Report checked;
    ResourceStates current{};
    package_categories::Categories remaining;
    const auto recheck_inventory = [&] {
        const HRESULT read = inventory(root, &checked);
        const bool same = checked.inventory_fingerprint == report->inventory_fingerprint;
        return read == S_OK && !same ? storage::conflict : read;
    };
    status = recheck_inventory();
    if (status == S_OK) status = detail::read_all(backend, current);
    if (status == S_OK && current != before) status = storage::conflict;
    if (status == S_OK) status = package_categories::capture(*categories, &remaining);
    if (status == S_OK && !package_categories::same(remaining, registered)) status = storage::conflict;
    if (status != S_OK) return {status};

    // 新式類別沒有擁有者標記，也刻意不在七項資源的快照內；之後失敗時保留檔案並回報部分進度，不能宣稱已還原。
    report->failure_stage = "modern-host-category-removal";
    report->modern_category_cleanup_started = package_categories::has_extras(registered);
    status = package_categories::remove_extras(*categories, registered);
    if (status != S_OK) return {status};
    report->failure_stage = "registration-removal";
    InstallRequest request;
    request.owner = L"LiuKai-TSF-v1";
    request.include_x86 = false;
    request.include_machine_com_x64 = true;
    request.x64_binary_path = report->installed.x64_dll.wstring();
    request.expected_x64_path = request.x64_binary_path;
    request.icon_path = report->installed.branding_dll.wstring();
    // 移除新式類別期間還不能建立交易目錄：在那時中斷必須能憑完整的來源依據重試。
    std::unique_ptr<TransactionObserver> observer;
    status = durable_cli::Session::create_uninstall(request, root, &observer, projection);
    if (status != S_OK) return {status};
    auto* const session = dynamic_cast<durable_cli::Session*>(observer.get());
    if (!session) return {E_UNEXPECTED};
    LifecycleResult result = uninstall(backend, request, observer.get());
    status = detail::read_all(backend, current);
    if (status != S_OK)
        return {detail::first_failure({result.operation, status}), detail::first_failure({result.cleanup, status})};
    report->registrations_absent = current == ResourceStates{};
    if (result.cleanup == S_OK && !report->registrations_absent)
        result.operation = detail::first_failure({result.operation, storage::conflict});
    result.cleanup = detail::first_failure({result.cleanup, session->complete_uninstall(result, current)});
    if (result.operation != S_OK || result.cleanup != S_OK) return result;

    report->failure_stage = "all-category-readback";
    report->registrations_absent = false;
    status = package_categories::capture(*categories, &remaining);
    if (status == S_OK && !remaining.empty()) status = storage::conflict;
    if (status != S_OK) return {status};
    report->registrations_absent = true;
    report->failure_stage = "post-removal-inventory";
    status = recheck_inventory();
    if (status == S_OK) report->failure_stage.clear();
    return {status};
}
} // namespace boshiamy::installer::package_uninstall
#endif
