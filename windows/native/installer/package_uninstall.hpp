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
    if (!report) return E_POINTER;
    const std::string owner = "LiuKai-TSF-v1";
    report->root = root;
    report->inventory.clear();
    report->inventory_fingerprint.clear();
    if (!root.is_absolute() || root != root.lexically_normal() || root.filename().empty() ||
        !files::detail::absolute_no_reparse(root, true))
        return E_INVALIDARG;
    const HRESULT status = files::FileDeployment::inspect(root, owner, &report->installed);
    if (status != S_OK) return status;
    if (report->installed.has_x86) return kUnsupported;
    return attempt(E_ACCESSDENIED, [&] {
        demand_that(files::detail::known_installation(root, owner, report->installed.version), E_ACCESSDENIED);
        for (const auto& entry : fs::recursive_directory_iterator(root)) {
            demand_that(!files::detail::reparse(entry.path()), E_ACCESSDENIED);
            if (entry.is_directory()) continue;
            const std::string name = entry.path().lexically_relative(root).generic_string();
            const File file{name, storage::sha256_file(entry.path()), fs::file_size(entry.path())};
            demand_that(entry.is_regular_file() && files::detail::safe_relative(name) && !file.sha256.empty(),
                        E_ACCESSDENIED);
            report->inventory.push_back(file);
        }
        std::sort(report->inventory.begin(), report->inventory.end(),
                  [](const File& left, const File& right) { return left.relative_path < right.relative_path; });
        std::string material = "liukai-uninstall-inventory-v1\n";
        for (const File& file : report->inventory) material += file.relative_path + "\t" + file.sha256 + "\n";
        report->inventory_fingerprint = storage::sha256_bytes(material);
        demand_that(!report->inventory_fingerprint.empty(), E_FAIL);
    });
}

/** 每一項登錄都不存在，或屬於這個安裝。 */
inline void demand_owned_registration(const ResourceStates& state, const files::DeploymentSnapshot& installed) {
    for (size_t i = 0; i < state.size(); ++i) {
        const Resource resource = static_cast<Resource>(i);
        const ResourceState& current = state[i];
        const bool com = resource == Resource::com_x64 || resource == Resource::machine_com_x64;
        const fs::path& module = com ? installed.x64_dll : installed.branding_dll;
        if (!current.present) {
            demand_that(current == ResourceState{}, kConflict);
            continue;
        }
        demand_that(resource != Resource::com_x86, kUnsupported);
        demand_that(current.created_by_lifecycle && current.owner == L"LiuKai-TSF-v1", kForeignOwner);
        demand_that((!com && resource != Resource::profile) || detail::same_path(current.path, module.wstring()),
                    kConflict);
        demand_that(!com || current.threading_model == L"Apartment", kConflict);
    }
}
inline void demand_owned_categories(const ResourceStates& state, const package_categories::Categories& categories) {
    const auto present = [&](Resource resource) { return state[detail::index(resource)].present; };
    for (const auto& [resource, category] : {std::pair(Resource::keyboard_category, GUID_TFCAT_TIP_KEYBOARD),
                                             std::pair(Resource::system_tray_category, package_categories::tray),
                                             std::pair(Resource::ui_element_category, package_categories::ui)})
        demand_that(present(resource) == package_categories::contains(categories, category), kConflict);
    // 新式宿主的類別沒有自己的擁有者標記，必須以相符且屬於本程式的 profile 與兩個 x64 登錄作為來源依據。
    const bool provenance = present(Resource::com_x64) && present(Resource::machine_com_x64) &&
        present(Resource::profile);
    demand_that(provenance || !package_categories::has_extras(categories), kForeignOwner);
}

// 只移除登錄。刪除程式檔案前，呼叫端必須另外確認登錄已不存在，並核對這份完整清單。
inline LifecycleResult run(Backend& backend, const fs::path& root, bool execute, Report* report,
                           package_categories::Store* categories) {
    if (!report) return {E_POINTER};
    *report = {};
    report->executed = execute;
    // 中止時 failure_stage 留在當時的階段；全部完成才清空。
    return lifecycle([&]() -> LifecycleResult {
        report->failure_stage = "inventory";
        demand(inventory(root, report));
        report->failure_stage = "registration-ownership";
        ResourceStates before{};
        demand(detail::read_all(backend, before));
        demand_owned_registration(before, report->installed);
        report->failure_stage = "category-ownership";
        demand_that(categories, E_NOTIMPL);
        package_categories::Categories registered;
        demand(package_categories::capture(*categories, &registered));
        demand_owned_categories(before, registered);
        const auto demand_settled_history = [&] {
            demand(durable_cli::detail::inspect_machine_history(root, "LiuKai-TSF-v1",
                                                                durable_observer::projection_of(backend)));
        };
        report->failure_stage = "durable-history";
        demand_settled_history();
        if (!execute) {
            report->failure_stage.clear();
            return {};
        }
        durable_cli::detail::MachineScopeLock machine_lock;
        demand(machine_lock.acquire());
        demand_settled_history();

        report->failure_stage = "pre-mutation-revalidation";
        package_categories::Categories remaining;
        const auto demand_same_inventory = [&] {
            Report checked;
            demand(inventory(root, &checked));
            demand_that(checked.inventory_fingerprint == report->inventory_fingerprint, kConflict);
        };
        demand_same_inventory();
        demand(detail::verify_unchanged(backend, before));
        demand(package_categories::capture(*categories, &remaining));
        demand_that(package_categories::same(remaining, registered), kConflict);

        // 新式類別沒有擁有者標記，也刻意不在七項資源的快照內；之後失敗時保留檔案並回報部分進度，不能宣稱已還原。
        report->failure_stage = "modern-host-category-removal";
        report->modern_category_cleanup_started = package_categories::has_extras(registered);
        demand(package_categories::remove_extras(*categories, registered));
        report->failure_stage = "registration-removal";
        InstallRequest request;
        request.owner = L"LiuKai-TSF-v1";
        request.include_x86 = false;
        request.include_machine_com_x64 = true;
        request.x64_binary_path = report->installed.x64_dll.wstring();
        request.expected_x64_path = request.x64_binary_path;
        request.icon_path = report->installed.branding_dll.wstring();
        // 移除新式類別期間還不能建立交易目錄：在那時中斷必須能憑完整的來源依據重試。
        const LifecycleResult removed =
            durable_cli::uninstall_recorded(backend, request, root, &report->registrations_absent);
        if (removed.operation != S_OK || removed.cleanup != S_OK) return removed;

        report->failure_stage = "all-category-readback";
        report->registrations_absent = false;
        demand(package_categories::capture(*categories, &remaining));
        demand_that(remaining.empty(), kConflict);
        report->registrations_absent = true;
        report->failure_stage = "post-removal-inventory";
        demand_same_inventory();
        report->failure_stage.clear();
        return {};
    });
}
} // namespace boshiamy::installer::package_uninstall
#endif
