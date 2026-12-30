#include <windows.h>
#include <shlobj.h>
#include <set>
#include <wix-binding.hpp>
#include "fresh-registration.hpp"
#include "registration-backend.hpp"
#include "registration-error.hpp"
#include "fresh-root.hpp"
#include "retired-files.hpp"
#include "upgrade-table.hpp"
#include "modern-categories.hpp"
#include "failure-collector.hpp"
#include "early-failure-collector.hpp"
#include "legacy-recovery-runner.hpp"
#include "doctor_lifecycle.hpp"
#include "../installer/dev_host_migration_history.hpp"

bool elevated_process_user(std::wstring& sid);
bool property(MSIHANDLE install, const wchar_t* name, std::wstring& value);
using namespace boshiamy::installer;
using namespace liukai::wix_diagnostics;
namespace doctor = boshiamy::doctor::installer;
namespace retired_files = liukai::retired_files;
namespace legacy = liukai::wix_legacy_recovery;
namespace modern = msi_modern_categories;
namespace setup = boshiamy::setup;
using liukai::retired_files::existing;
using liukai::retired_files::not_found;
using msi_registration::Identity;

static const std::wstring kRuntimeVersion = widen_ascii(kWixRuntimeVersion);

/** 使用者給的安裝位置只能是 Program Files 裡的固定目錄。 */
static bool is_product_root(const fs::path& canonical, const std::wstring& requested) {
    return detail::same_path(canonical.wstring(), msi_registration::normalized_root(requested).wstring());
}
/** 已正規化的系統資料夾；失敗時為空路徑。 */
static fs::path known_folder(REFKNOWNFOLDERID id, HRESULT* status = nullptr) {
    PWSTR raw = nullptr;
    const HRESULT result = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw);
    if (status) *status = result;
    fs::path path;
    if (result == S_OK) path = fs::path(raw).lexically_normal();
    CoTaskMemFree(raw);
    return path;
}
static HRESULT make_directory(const fs::path& path) {
    return CreateDirectoryW(path.c_str(), nullptr) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

static void log_message(MSIHANDLE install, INSTALLMESSAGE kind, const std::wstring& message) {
    PMSIHANDLE record = MsiCreateRecord(1);
    if (record && MsiRecordSetStringW(record, 0, message.c_str()) == ERROR_SUCCESS)
        MsiProcessMessage(install, kind, record);
}
static void trace_stage(MSIHANDLE install, const std::wstring& stage) {
    log_message(install, INSTALLMESSAGE_INFO, L"LiuKai registration stage: " + stage);
}
/** 供診斷收集參考的 MSI 記錄檔；取不到時為空。 */
static std::wstring msi_log(MSIHANDLE install) {
    std::wstring log;
    return property(install, L"MsiLogFileLocation", log) ? log : L"";
}

/**
 * 立即動作在 InstallFiles 之前就失敗，復原階段的收集器讀不到已安裝的指令碼。
 * 只能用釘選雜湊的 MSI Binary 串流、全新的 Program Files 暫存目錄與已驗證的互動帳號，且絕不改變或隱藏原本的 MSI 錯誤。
 */
static void collect_early_failure(MSIHANDLE install, const std::wstring& stage, HRESULT failure) {
    for (const auto mode : {MSIRUNMODE_SCHEDULED, MSIRUNMODE_ROLLBACK, MSIRUNMODE_COMMIT})
        if (MsiGetMode(install, mode)) return;
    std::wstring sid;
    if (!elevated_process_user(sid)) return;
    const auto programs = known_folder(FOLDERID_ProgramFiles), local = known_folder(FOLDERID_LocalAppData);
    PMSIHANDLE database = MsiGetActiveDatabase(install);
    if (programs.empty() || local.empty() || !database) return;
    DWORD result = ERROR_GEN_FAILURE;
    try {
        result = run_binary(database, programs, programs / L"LiuKai", local / L"LiuKai" / L"diagnostics",
                            msi_log(install), kWixDiagnosticsSha256, stage,
                            std::to_wstring(static_cast<unsigned long>(failure)));
    } catch (...) {
    }
    log_message(install, INSTALLMESSAGE_INFO, L"LiuKai early diagnostics exit=" + std::to_wstring(result));
}
static UINT failed(MSIHANDLE install, const std::wstring& stage, HRESULT result, bool machine_profile = false) {
    log_message(install, INSTALLMESSAGE_ERROR,
                liukai::wix_registration::failure_message(stage, result, machine_profile, HKEY_LOCAL_MACHINE));
    try {
        collect_early_failure(install, stage, result);
    } catch (...) {
    }
    return ERROR_INSTALL_FAILURE;
}

/** 失敗已寫進記錄；只用來離開動作，讓各物件照建立的相反順序釋放。 */
struct Reported {};

/** 一個自訂動作的記錄與失敗處理；階段名稱一律加上 prefix。 */
struct Action {
    MSIHANDLE install;
    std::wstring prefix;

    void trace(const std::wstring& stage) const { trace_stage(install, prefix + stage); }
    /** 必須在釋放任何物件之前就寫出失敗，所以先記錄再丟出 Reported。 */
    void require(bool accepted, const wchar_t* stage, HRESULT error, bool machine_profile = false) const {
        if (accepted) return;
        failed(install, prefix + stage, error, machine_profile);
        throw Reported{};
    }
    void check(HRESULT status, const wchar_t* stage) const { require(status == S_OK, stage, status); }
    void check(const LifecycleResult& result, const wchar_t* stage) const {
        check(result.operation != S_OK ? result.operation : result.cleanup, stage);
    }
    template <typename Body> UINT run(Body body, const wchar_t* exception = L"exception") const {
        try {
            body();
            return ERROR_SUCCESS;
        } catch (const Reported&) {
            return ERROR_INSTALL_FAILURE;
        } catch (...) {
            return failed(install, prefix + exception, E_FAIL);
        }
    }
};

/**
 * 延後動作的 CustomActionData：SID|根目錄|版本|安裝權杖|移除權杖[|還原權杖]。
 * status 不是 S_OK 時，stage 是沒通過的檢查。
 */
struct Context {
    std::wstring sid;
    std::vector<std::wstring> fields;
    fs::path root;
    const wchar_t* stage = L"context";
    HRESULT status = E_ACCESSDENIED;

    Context(MSIHANDLE install, size_t count, const wchar_t* arguments = L"arguments",
            const wchar_t* location = L"root") {
        std::wstring data;
        if (!property(install, L"CustomActionData", data) || !elevated_process_user(sid)) return;
        fields = split_fields(data);
        stage = L"identity";
        if (fields.size() != count || fields[0] != sid) return;
        stage = arguments;
        status = E_INVALIDARG;
        const std::set<std::wstring> tokens(fields.begin() + 3, fields.end());
        const bool valid = std::all_of(tokens.begin(), tokens.end(), [](const std::wstring& token) {
            return token.size() == 32 && token.find_first_not_of(L"0123456789abcdef") == token.npos;
        });
        if (fields[2] != kRuntimeVersion || !valid || tokens.size() != count - 3) return;
        stage = L"program-files";
        const auto programs = known_folder(FOLDERID_ProgramFiles, &status);
        if (status != S_OK) return;
        root = programs / L"LiuKai";
        stage = location;
        if (!is_product_root(root, fields[1])) status = E_INVALIDARG;
    }

    /** 第 field 個欄位的權杖所屬的登記帳本。 */
    Identity ledger(size_t field) const {
        Identity identity;
        identity.schema_version = 3;
        identity.owner = "LiuKai-TSF-v1";
        identity.token = std::string(fields[field].begin(), fields[field].end());
        identity.package_version = kWixRuntimeVersion;
        identity.package_manifest_sha256 = kWixManifestSha256;
        identity.install_root = root.wstring();
        const auto base = root.parent_path() / durable_journal::detail::ledger_namespace(identity) / L"LiuKai-TSF-v1";
        identity.storage_root = (base / fields[field]).wstring();
        return identity;
    }
    std::wstring modern_journal(const wchar_t* verb, size_t field) const { return verb + fields[field] + L".journal"; }
    InstallRequest request() const {
        InstallRequest request;
        request.owner = L"LiuKai-TSF-v1";
        request.include_x86 = false;
        request.include_machine_com_x64 = true;
        request.x64_binary_path = msi_registration::tsf_path(ledger(3));
        request.icon_path = msi_registration::branding_path(ledger(3));
        return request;
    }
};

static std::wstring verified_helper(const Action& action, const fs::path& root) {
    const auto helper = root / L"LiuKaiInstaller.exe";
    action.require(absolute_no_reparse(helper, true) && sha256_file(helper) == kWixHelperSha256, L"helper-integrity",
                   HRESULT_FROM_WIN32(ERROR_CRC));
    return helper.wstring();
}
/** COM 的進出只在首次登記（沒有前綴）記錄，用來辨認卡在哪一個 TSF 階段。 */
struct TracedApartment {
    const Action& action;
    explicit TracedApartment(const Action& owner) : action(owner) {
        trace(L"before-com-initialize");
        const HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        action.require(SUCCEEDED(status), L"com", status);
    }
    ~TracedApartment() {
        trace(L"tsf-objects-released");
        CoUninitialize();
        trace(L"com-uninitialized");
    }
    void trace(const wchar_t* stage) const {
        if (action.prefix.empty()) action.trace(stage);
    }
};
/** 驗證過的協助程式、COM 與登記後端；釋放順序與宣告相反。 */
struct Session {
    independent_categories::ScopedHelperExecutable helper;
    TracedApartment apartment;
    msi_registration::RegistrationBackend registration;
    Session(const Action& action, const fs::path& root)
        : helper(verified_helper(action, root)), apartment(action), registration(root.wstring()) {
        action.check(registration.api.ready(), L"tsf");
        action.check(registration.status, L"backend");
    }
};

static Identity modern_ledger(const Context& context) {
    auto identity = context.ledger(3);
    const auto base = context.root.parent_path() / L".liukai-msi-modern" / L"LiuKai-TSF-v1";
    identity.schema_version = 1;
    identity.storage_root.clear();
    identity.install_root = (base / context.fields[3]).wstring();
    return identity;
}
static HRESULT enable_modern_categories(const Context& context) {
    const auto identity = modern_ledger(context);
    const fs::path directory(identity.install_root);
    if (!ensure_directory_chain(directory.parent_path())) return E_ACCESSDENIED;
    package_categories::WindowsStore categories;
    package_categories::Categories initial;
    HRESULT hr = make_directory(directory);
    if (hr == S_OK) hr = package_categories::capture(categories, &initial);
    if (hr != S_OK) return hr;
    durable_journal::Store journal(directory / L"add.journal", identity);
    modern::DurableObserver observer(journal, identity);
    return modern::transition(categories, initial, true, observer);
}
/** 反轉 forward 日誌記錄的類別異動。allow_missing 時，沒開始的不必處理，沒提交的只復原已確定的步驟。 */
static HRESULT reverse_modern_categories(const Context& context, const std::wstring& forward_name,
                                         const std::wstring& reverse_name, bool was_add, bool allow_missing) {
    const auto identity = modern_ledger(context);
    const fs::path directory(identity.install_root);
    HRESULT hr = existing(directory);
    if (was_add && hr != S_OK) return allow_missing && not_found(hr) ? S_OK : hr;
    if (!absolute_no_reparse(directory, true)) return E_ACCESSDENIED;
    hr = existing(directory / forward_name);
    if (hr != S_OK) return allow_missing && not_found(hr) ? S_OK : hr;
    package_categories::WindowsStore categories;
    durable_journal::Store forward(directory / forward_name, identity), reverse(directory / reverse_name, identity);
    modern::DurableObserver observer(reverse, identity);
    durable_journal::Document document;
    hr = forward.read(identity, &document);
    if (hr == S_OK && !document.committed)
        return allow_missing ? modern::recover_partial(categories, forward, identity, was_add, observer)
                             : HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
    if (hr == S_OK) hr = modern::inspect_committed(categories, forward, identity, was_add);
    return hr == S_OK ? modern::transition(categories, modern::category_set(was_add), !was_add, observer) : hr;
}

static bool set_properties(MSIHANDLE install, std::initializer_list<const wchar_t*> names, const std::wstring& value) {
    return std::all_of(names.begin(), names.end(), [&](const wchar_t* name) {
        return MsiSetPropertyW(install, name, value.c_str()) == ERROR_SUCCESS;
    });
}
static bool prepare_failure_collection(MSIHANDLE install, const wchar_t* name, const std::wstring& sid,
                                       const std::wstring& root) {
    const auto data = sid + L"|" + root + L"|" + msi_log(install);
    return split_fields(data).size() == 3 && set_properties(install, {name}, data);
}
extern "C" __declspec(dllexport) UINT __stdcall CollectFailure(MSIHANDLE install) {
    try {
        std::wstring data, sid, expected, root, log;
        const auto programs = known_folder(FOLDERID_ProgramFiles), local = known_folder(FOLDERID_LocalAppData);
        const auto canonical = programs / L"LiuKai";
        if (!property(install, L"CustomActionData", data) || !parse_data(data, expected, root, log) ||
            !elevated_process_user(sid) || sid != expected) {
            trace_stage(install, L"diagnostic-context-rejected");
        } else if (programs.empty()) {
            return ERROR_SUCCESS;
        } else if (!is_product_root(canonical, root)) {
            trace_stage(install, L"diagnostic-root-rejected");
        } else if (!local.empty()) {
            const DWORD code = run(canonical, local / L"LiuKai" / L"diagnostics", log, kWixDiagnosticsSha256);
            trace_stage(install, L"diagnostic-exit-" + std::to_wstring(code));
        }
    } catch (...) {
        trace_stage(install, L"diagnostic-exception");
    }
    return ERROR_SUCCESS;
}

static UINT run_doctor_lifecycle(MSIHANDLE install, doctor::DoctorLifecycleAction action, const std::wstring& stage) {
    doctor::DoctorLifecycleResult result;
    result.result = E_ACCESSDENIED;
    const Context context(install, 5);
    if (context.status == S_OK) {
        const auto settings = context.root / L"versions" / kRuntimeVersion / L"x64" / L"LiuKaiSettings.exe";
        try {
            result = doctor::launch_as_same_user_medium(
                {context.root, settings, kWixSettingsSha256, context.sid, 15'000}, action);
        } catch (...) {
            result.result = E_FAIL;
        }
        trace_stage(install, stage + L"-token-source-linked=" + (result.used_linked_token ? L"1" : L"0") + L"-shell=" +
                                 (result.used_shell_token ? L"1" : L"0"));
    }
    const bool stopped_already = result.ok() && result.disposition == doctor::DoctorLifecycleDisposition::StopNotNeeded;
    if (!result.ok())
        // 恢復執行只是盡力而為，失敗時不擋下已完成的升級，所以只發警告。
        log_message(install,
                    action == doctor::DoctorLifecycleAction::ResumeAfterUpgrade ? INSTALLMESSAGE_WARNING
                                                                                : INSTALLMESSAGE_ERROR,
                    L"LiuKai Doctor lifecycle: " + stage + L" HRESULT=" +
                        std::to_wstring(static_cast<unsigned long>(result.result)) + L" helper_exit=" +
                        std::to_wstring(result.helper_exit_code));
    trace_stage(install, stopped_already ? stage + L"-not-needed-no-writer-no-run" : stage);
    return result.ok() ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}
extern "C" __declspec(dllexport) UINT __stdcall StopDoctorForUpgrade(MSIHANDLE install) {
    return run_doctor_lifecycle(install, doctor::DoctorLifecycleAction::StopForUpgrade, L"doctor-stop-upgrade");
}
extern "C" __declspec(dllexport) UINT __stdcall StopDoctorForRemoval(MSIHANDLE install) {
    return run_doctor_lifecycle(install, doctor::DoctorLifecycleAction::StopForRemoval, L"doctor-stop-removal");
}
extern "C" __declspec(dllexport) UINT __stdcall ResumeDoctorAfterUpgrade(MSIHANDLE install) {
    return run_doctor_lifecycle(install, doctor::DoctorLifecycleAction::ResumeAfterUpgrade, L"doctor-resume-upgrade");
}

static HRESULT open_installed_metadata(setup::RegistryKey* key) {
    return setup::from_win32(setup::open_key(HKEY_LOCAL_MACHINE,
        L"Software\\LiuKai\\MSI\\{7E8341DC-CE5A-4A3A-A6BC-2C5E70FEFC39}", KEY_READ | KEY_WOW64_64KEY, key));
}
extern "C" __declspec(dllexport) UINT __stdcall PrepareRemoval(MSIHANDLE install) {
    const Action action{install, L"remove-"};
    return action.run([&] {
        std::wstring root, sid, token;
        action.require(property(install, L"INSTALLROOT", root) && property(install, L"LIUKAIINSTALLTOKEN", token) &&
                           elevated_process_user(sid) && root.find(L'|') == root.npos, L"context", E_ACCESSDENIED);
        setup::RegistryKey key;
        action.check(open_installed_metadata(&key), L"metadata");
        const std::pair<const wchar_t*, std::wstring> expected[] = {
            {L"Owner", L"LiuKai-TSF-v1"}, {L"Sid", sid}, {L"Token", token}, {L"Version", kRuntimeVersion},
            {L"ManifestSha256", widen_ascii(kWixManifestSha256)}};
        for (const auto& [name, value] : expected) {
            std::wstring recorded;
            action.require(setup::read_string(key.get(), name, &recorded) == S_OK && recorded == value, L"identity",
                           HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH));
        }
        std::string undo, restore;
        action.require(make_token(&undo) && make_token(&restore) && undo != restore, L"token", E_FAIL);
        const UINT reboot = MsiSetMode(install, MSIRUNMODE_REBOOTATEND, TRUE);
        action.check(HRESULT_FROM_WIN32(reboot), L"reboot-mode");
        const auto data = sid + L"|" + root + L"|" + kRuntimeVersion + L"|" + token + L"|" + widen_ascii(undo);
        if (!prepare_failure_collection(install, L"CollectRemovalFailure", sid, root) ||
            !set_properties(install, {L"StopDoctorForUpgrade", L"StopDoctorForRemoval", L"UndoDoctorStopForUpgrade",
                                      L"UndoDoctorStopForRemoval", L"RemoveRegistration", L"RetireFiles",
                                      L"UndoRetireFiles", L"CommitRetireFiles"}, data) ||
            !set_properties(install, {L"UndoRemoval"}, data + L"|" + widen_ascii(restore))) throw Reported{};
    }, L"prepare-exception");
}

extern "C" __declspec(dllexport) UINT __stdcall PrepareFreshRegistration(MSIHANDLE install) {
    setup::RegistryKey existing_product;
    HRESULT hr = open_installed_metadata(&existing_product);
    if (hr == S_OK) hr = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    if (!not_found(hr)) return failed(install, L"existing-msi-metadata", hr);
    std::wstring root, version, sid;
    std::string token, undo;
    if (!property(install, L"INSTALLROOT", root) || !property(install, L"LIUKAIRUNTIMEVERSION", version) ||
        !elevated_process_user(sid) || (root + version).find(L'|') != root.npos || !make_token(&token) ||
        !make_token(&undo) || token == undo) return failed(install, L"prepare", E_INVALIDARG);
    const auto canonical = known_folder(FOLDERID_ProgramFiles, &hr) / L"LiuKai";
    if (hr != S_OK) return failed(install, L"prepare-program-files", hr);
    if (!is_product_root(canonical, root)) return failed(install, L"prepare-root", E_INVALIDARG);
    hr = msi_registration::require_absent_root(canonical);
    if (hr != S_OK) return failed(install, L"prepare-existing-root", hr);
    root = canonical.wstring();
    const auto data = sid + L"|" + root + L"|" + version + L"|" + widen_ascii(token) + L"|" + widen_ascii(undo);
    if (!set_properties(install, {L"ResumeDoctorAfterUpgrade"}, data))
        trace_stage(install, L"doctor-resume-data-unavailable");
    return prepare_failure_collection(install, L"CollectInstallFailure", sid, root) &&
        set_properties(install, {L"RecoverLegacyOrphan", L"RegisterFresh", L"RollbackFresh",
                                 L"CreateUpgradeView", L"UndoUpgradeView", L"CommitUpgradeView"}, data) &&
        set_properties(install, {L"LIUKAIINSTALLTOKEN"}, widen_ascii(token)) &&
        set_properties(install, {L"LIUKAIINSTALLSID"}, sid) ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}

extern "C" __declspec(dllexport) UINT __stdcall RecoverLegacyOrphan(MSIHANDLE install) {
    const Action action{install, L"legacy-recovery-"};
    return action.run([&] {
        const Context context(install, 5, L"version");
        action.check(context.status, context.stage);
        bool orphan = false;
        action.check(legacy::orphan_present(HKEY_CURRENT_USER, orphan), L"probe");
        if (!orphan) return action.trace(L"not-needed");
        legacy::LockedFiles locks;
        action.require(legacy::verify_helpers(context.root, kWixRuntimeVersion, kWixManifestSha256, kWixHelperSha256,
                                              kWixRecoveryProof, locks), L"integrity", HRESULT_FROM_WIN32(ERROR_CRC));
        action.trace(L"verified");
        const auto local = known_folder(FOLDERID_LocalAppData);
        action.require(!local.empty(), L"log-location", E_FAIL);
        std::wstring report;
        const DWORD code = legacy::run_script(context.root, context.sid, kRuntimeVersion, kWixManifestSha256,
                                              kWixHelperSha256, kWixHistorySha256, kWixRecoveryProof,
                                              local / L"LiuKai" / L"installer-logs", &report);
        if (!report.empty()) action.trace(L"log=" + report);
        action.check(HRESULT_FROM_WIN32(code), L"script");
        action.trace(L"complete");
    });
}

// Only an upgrade from a text deployment needs this view. Never take paths
// or file contents from the previous installation or from MSI search results.
enum class UpgradeView { create, undo, commit };
static UINT upgrade_view(MSIHANDLE install, UpgradeView phase) {
    const Action action{install, L"upgrade-view-"};
    return action.run([&] {
        // A build reusing an old release number must never queue removal of
        // that version's permanent table. MSI still removes it on uninstall.
        if (phase == UpgradeView::commit && std::string_view(kWixTransientTable) != "yes") return;
        const Context context(install, 5);
        action.check(context.status, context.stage);
        const auto directory = fs::path(context.request().x64_binary_path).parent_path();
        const auto target = directory / L"dictionary.tsv";
        if (phase == UpgradeView::undo && retired_files::absent(target)) return;
        const auto image = directory / L"dictionary.a2";
        std::string bytes;
        action.require(absolute_no_reparse(image, true) &&
                       boshiamy::win32::read_file(image, 3u << 20, &bytes) == ERROR_SUCCESS &&
                       storage::sha256_bytes(bytes) == kWixDictionarySha256, L"image", HRESULT_FROM_WIN32(ERROR_CRC));
        const auto text = liukai::upgrade::legacy_table(std::make_shared<const liukai::Image>(std::move(bytes)));
        const auto hash = storage::sha256_bytes(text);
        if (phase == UpgradeView::undo) {
            action.require(retired_files::verified(target, hash) && DeleteFileW(target.c_str()),
                           L"rollback", E_ACCESSDENIED);
            action.trace(L"removed");
            return;
        }
        if (phase == UpgradeView::commit) {
            // Windows cannot roll back a pending reboot deletion.
            action.check(retired_files::move_verified(target, nullptr, hash), L"schedule");
            action.trace(L"scheduled");
            return;
        }
        // Old TSF hosts can follow InprocServer32 as soon as RegisterFresh runs.
        bool written = false;
        {
            auto file = storage::create_new(target);
            if (!file) action.check(HRESULT_FROM_WIN32(GetLastError()), L"create");
            written = boshiamy::win32::write_all(file.get(), text) == ERROR_SUCCESS && FlushFileBuffers(file.get());
        }
        if (!written) DeleteFileW(target.c_str());
        action.require(written, L"write", HRESULT_FROM_WIN32(ERROR_WRITE_FAULT));
        action.trace(L"ready");
    });
}
extern "C" __declspec(dllexport) UINT __stdcall CreateUpgradeView(MSIHANDLE install) {
    return upgrade_view(install, UpgradeView::create);
}
extern "C" __declspec(dllexport) UINT __stdcall UndoUpgradeView(MSIHANDLE install) {
    return upgrade_view(install, UpgradeView::undo);
}
extern "C" __declspec(dllexport) UINT __stdcall CommitUpgradeView(MSIHANDLE install) {
    return upgrade_view(install, UpgradeView::commit);
}

extern "C" __declspec(dllexport) UINT __stdcall RegisterFresh(MSIHANDLE install) {
    const Action action{install, L""};
    return action.run([&] {
        const Context context(install, 5, L"arguments", L"install-root");
        action.check(context.status, context.stage);
        const auto manifest = context.root / L"versions" / kRuntimeVersion / L"package-manifest.json";
        action.require(absolute_no_reparse(manifest, true), L"manifest-path", E_ACCESSDENIED);
        action.require(sha256_file(manifest) == kWixManifestSha256, L"manifest-hash", HRESULT_FROM_WIN32(ERROR_CRC));
        dev_host_migration_history::Lock lock;
        action.check(lock.acquire(), L"lock");
        action.check(dev_host_migration_history::inspect(context.root), L"legacy-history");
        Session session(action, context.root);
        auto& backend = *session.registration.backend;
        const auto projection = msi_registration::projection(backend);
        action.check(durable_cli::detail::inspect_machine_history(context.root, "LiuKai-TSF-v1", projection),
                     L"machine-history");
        profile_uninstall::WindowsStore profiles(boshiamy::profile_display::windows_detail::profile_key_path());
        profile_uninstall::UserState user;
        bool machine = false;
        action.check(profiles.machine_present(&machine), L"profile-state");
        action.check(profiles.read_user(&user), L"profile-state");
        action.require(!machine && !user.present, L"legacy-profile", HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS), machine);
        const auto identity = context.ledger(3);
        const fs::path ledger(identity.storage_root);
        action.require(ensure_directory_chain(ledger.parent_path()), L"ledger-parent", E_ACCESSDENIED);
        action.check(make_directory(ledger), L"ledger-create");
        action.check(msi_registration::install_fresh_durable(backend, context.request(), identity), L"registration");
        action.trace(L"base-registration-committed");
        action.check(enable_modern_categories(context), L"modern-categories");
        action.trace(L"modern-categories-committed");
    });
}

/** allow_missing 用於安裝失敗的復原：登記可能根本還沒開始。 */
static UINT remove_owned_registration(MSIHANDLE install, bool allow_missing) {
    const Action action{install, L"rollback-"};
    return action.run([&] {
        const Context context(install, 5);
        action.check(context.status, context.stage);
        dev_host_migration_history::Lock lock;
        action.check(lock.acquire(), L"lock");
        const auto installed = context.ledger(3), compensation = context.ledger(4);
        const fs::path ledger(installed.storage_root);
        const HRESULT found = existing(ledger);
        if (allow_missing && not_found(found)) return;
        action.check(found, L"ledger");
        action.require(absolute_no_reparse(ledger, true), L"ledger-path", E_ACCESSDENIED);
        const auto exists = [&](const wchar_t* name, const wchar_t* stage) {
            std::error_code error;
            const bool present = fs::exists(ledger / name, error);
            action.require(!error, stage, E_FAIL);
            return present;
        };
        const bool journal = exists(L"transaction.journal", L"journal");
        const bool snapshot = exists(L"transaction.snapshot", L"snapshot");
        if (allow_missing && !journal && !snapshot) return; // 觀察者還沒開始，不可能有任何修改。
        action.require(journal && snapshot, L"incomplete", HRESULT_FROM_WIN32(ERROR_INVALID_STATE));
        Session session(action, context.root);
        auto& backend = *session.registration.backend;
        action.check(msi_registration::inspect_committed_fresh(backend, installed), L"verification");
        action.check(reverse_modern_categories(context, L"add.journal", context.modern_journal(L"remove-", 4), true,
                                               allow_missing), L"modern-categories");
        action.check(make_directory(compensation.storage_root), L"create");
        auto request = context.request();
        request.expected_x64_path = request.x64_binary_path;
        action.check(msi_registration::rollback_committed_fresh(backend, request, installed, compensation),
                     L"registration");
    });
}
extern "C" __declspec(dllexport) UINT __stdcall RollbackFresh(MSIHANDLE install) {
    return remove_owned_registration(install, true);
}
extern "C" __declspec(dllexport) UINT __stdcall RemoveRegistration(MSIHANDLE install) {
    return remove_owned_registration(install, false);
}

extern "C" __declspec(dllexport) UINT __stdcall UndoRemoval(MSIHANDLE install) {
    const Action action{install, L"undo-"};
    return action.run([&] {
        const Context context(install, 6);
        action.check(context.status, context.stage);
        dev_host_migration_history::Lock lock;
        action.check(lock.acquire(), L"lock");
        const auto installed = context.ledger(3), removed = context.ledger(4), restoration = context.ledger(5);
        const HRESULT found = existing(removed.storage_root);
        action.require(found == S_OK || not_found(found), L"ledger", found);
        action.require(found != S_OK || absolute_no_reparse(removed.storage_root, true), L"ledger-path",
                       E_ACCESSDENIED);
        Session session(action, context.root);
        auto& backend = *session.registration.backend;
        durable_journal::Document document;
        const msi_registration::Ledger removal(removed);
        if (found == S_OK && removal.log.read(removed, &document) == S_OK && document.committed) {
            ResourceStates checked{};
            action.check(msi_registration::inspect_committed_removal(backend, installed, removed, &checked),
                         L"verification");
            action.check(make_directory(restoration.storage_root), L"create");
            action.check(msi_registration::restore_committed_removal(backend, installed, removed, restoration),
                         L"restore");
        } else {
            action.require(msi_registration::inspect_committed_fresh(backend, installed) == S_OK, L"incomplete-removal",
                           HRESULT_FROM_WIN32(ERROR_INVALID_STATE));
        }
        action.check(reverse_modern_categories(context, context.modern_journal(L"remove-", 4),
                                               context.modern_journal(L"restore-", 5), false, true),
                     L"modern-categories");
    });
}

/** 可能仍被其他程式載入的 DLL：解除安裝時先改名移開，成功後排定重新開機刪除，失敗則改回原名。 */
struct RetiredFile {
    const wchar_t* stage;
    fs::path original, retired;
    std::string hash;
};
template <typename Body> static UINT with_retired_files(MSIHANDLE install, const wchar_t* prefix, Body body) {
    const Action action{install, prefix};
    return action.run([&] {
        const Context context(install, 5);
        action.require(context.status == S_OK, L"context", E_ACCESSDENIED);
        const auto stem = (context.root.parent_path() / L".liukai-retired-").wstring() + context.fields[4];
        const auto installed = context.request();
        body(action, RetiredFile{L"tsf", installed.x64_binary_path, stem + L"-tsf.dll", kWixTsfSha256},
             RetiredFile{L"branding", installed.icon_path, stem + L"-branding.dll", kWixBrandingSha256});
    });
}
extern "C" __declspec(dllexport) UINT __stdcall RetireFiles(MSIHANDLE install) {
    return with_retired_files(install, L"retire-", [](const Action& action, const auto&... files) {
        (action.check(retired_files::retire(files.original, files.retired, files.hash), files.stage), ...);
    });
}
/** 兩個檔案都要嘗試，只回報先處理的那個錯誤。 */
static void check_both(MSIHANDLE install, const wchar_t* stage, HRESULT first, HRESULT second) {
    Action{install, L"retire-"}.check(first != S_OK ? first : second, stage);
}
extern "C" __declspec(dllexport) UINT __stdcall UndoRetireFiles(MSIHANDLE install) {
    return with_retired_files(install, L"retire-undo-", [&](const Action&, const auto& tsf, const auto& branding) {
        const HRESULT first = retired_files::restore(branding.original, branding.retired, branding.hash);
        check_both(install, L"undo", first, retired_files::restore(tsf.original, tsf.retired, tsf.hash));
    });
}
extern "C" __declspec(dllexport) UINT __stdcall CommitRetireFiles(MSIHANDLE install) {
    return with_retired_files(install, L"retire-commit-", [&](const Action&, const auto& tsf, const auto& branding) {
        const HRESULT first = retired_files::schedule_retired(tsf.retired, tsf.hash);
        check_both(install, L"commit-cleanup", first, retired_files::schedule_retired(branding.retired, branding.hash));
    });
}
