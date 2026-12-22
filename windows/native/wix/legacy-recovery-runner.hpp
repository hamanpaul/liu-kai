#pragma once
#include "failure-collector.hpp"
#include <map>
#include <sstream>

namespace liukai::wix_legacy_recovery {
namespace files = boshiamy::installer::files::detail;
using namespace wix_diagnostics;

/** 驗證雜湊後持續以唯讀共用開啟，防止檔案在執行期間被換掉。 */
struct LockedFiles {
    std::vector<win32::Handle> handles;
    bool lock_verified(const fs::path& file, const std::string& hash) {
        if (!absolute_no_reparse(file, true)) return false;
        handles.push_back(win32::open_file(file, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING));
        return handles.back() && sha256_file(file) == hash;
    }
};

/** 解析「相對路徑=雜湊;…」；必須正好是下列檔案。 */
inline bool decode_proof(const std::string& proof, std::map<std::string, std::string>& out) {
    static const char* const required[] = {
        "LiuKaiRegister.exe", "support/recover-legacy-profile.ps1", "support/legacy-prepared-root.ps1",
        "support/legacy-recovery-policy.ps1", "support/legacy-recovery-observe.ps1",
        "support/legacy-recovery-transaction.ps1", "support/legacy-recovery-adapter.ps1",
        "support/legacy-recovery-backup.ps1", "support/legacy-recovery-registry.ps1",
        "support/legacy-owner-marker.ps1", "support/legacy-history-probe.exe",
        "support/collect-install-diagnostics.ps1"};
    out.clear();
    std::istringstream rows(proof);
    for (std::string row; std::getline(rows, row, ';');) {
        const auto equals = row.find('=');
        if (equals == row.npos) return false;
        const auto path = row.substr(0, equals), hash = row.substr(equals + 1);
        if (!files::safe_relative(path) || !files::valid_hash(hash) || !out.emplace(path, hash).second) return false;
    }
    return out.size() == std::size(required) &&
        std::all_of(std::begin(required), std::end(required), [&](const char* name) { return out.count(name) != 0; });
}

inline bool verify_helpers(const fs::path& root, const std::string& version, const std::string& manifest_hash,
                           const std::string& helper_hash, const std::string& proof, LockedFiles& locks) {
    std::map<std::string, std::string> hashes;
    if (!files::safe_label(version) || !files::valid_hash(manifest_hash) || !files::valid_hash(helper_hash) ||
        !absolute_no_reparse(root, true) || !decode_proof(proof, hashes)) return false;
    hashes["versions/" + version + "/package-manifest.json"] = manifest_hash;
    hashes["LiuKaiInstaller.exe"] = helper_hash;
    return std::all_of(hashes.begin(), hashes.end(), [&](const auto& file) {
        return locks.lock_verified(root / fs::path(file.first), file.second);
    });
}

/** 使用者的語言設定檔與安裝標記同時存在才是舊版殘留；只有其中一個表示狀態不明。 */
inline HRESULT orphan_present(HKEY hive, bool& found) {
    bool present[2]{};
    const wchar_t* const paths[] = {
        L"Software\\Microsoft\\CTF\\TIP\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\LanguageProfile\\0x00000404\\"
        L"{7254A21F-6EB1-4217-A42C-C27301175D90}",
        L"Software\\LiuKai\\Installer\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\Profile"};
    for (size_t i = 0; i < 2; ++i) {
        HKEY raw = nullptr;
        const LSTATUS status = RegOpenKeyExW(hive, paths[i], 0, KEY_READ | KEY_WOW64_64KEY, &raw);
        const win32::Key key(raw);
        present[i] = status == ERROR_SUCCESS;
        if (!present[i] && status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND)
            return HRESULT_FROM_WIN32(status);
    }
    found = present[0];
    return present[0] == present[1] ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
}

inline DWORD run_script(const fs::path& root, const std::wstring& sid, const std::wstring& version,
                        const std::string& manifest_hash, const std::string& helper_hash,
                        const std::string& history_hash, const std::string& proof, const fs::path& log_dir,
                        std::wstring* report_path) {
    const auto shell = system_powershell();
    if (shell.empty()) return ERROR_PATH_NOT_FOUND;
    if (!ensure_directory_chain(log_dir)) return ERROR_ACCESS_DENIED;
    std::string token;
    if (!make_token(&token)) return ERROR_GEN_FAILURE;
    const auto log = log_dir / (L"wix-recovery-" + widen_ascii(token) + L".log");
    SECURITY_ATTRIBUTES inherited{sizeof(inherited), nullptr, TRUE};
    const auto output = win32::own(CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherited, CREATE_NEW,
                                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!output) return GetLastError();
    const auto input = win32::own(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited,
                                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!input) return GetLastError();
    *report_path = log.wstring();
    const auto support = root / L"support";
    // 絕不中斷可能正在寫登錄的程序：它的耐久備份在中斷後雖然有用，但不該由逾時造成中斷。
    return run_powershell(shell, support / L"recover-legacy-profile.ps1", {
        {L"-Cli", (root / L"LiuKaiInstaller.exe").wstring()},
        {L"-CliSha256", widen_ascii(helper_hash)},
        {L"-HistoryProbe", (support / L"legacy-history-probe.exe").wstring()},
        {L"-HistorySha256", widen_ascii(history_hash)},
        {L"-ExpectedUserSid", sid},
        {L"-Execute -PreparedVersion", version},
        {L"-PreparedManifestSha256", widen_ascii(manifest_hash)},
        {L"-PreparedExtraHashes", widen_ascii(proof)}}, INFINITE, input.get(), output.get());
}
}
