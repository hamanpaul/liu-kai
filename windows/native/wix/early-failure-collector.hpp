#pragma once
#include "failure-collector.hpp"
#include <msi.h>
#include <msiquery.h>

namespace liukai::wix_diagnostics {
/** 暫存目錄與指令碼；結束時先放開鎖定再一併刪除。 */
struct TempCollector {
    fs::path directory, script = directory / L"collect-install-diagnostics.ps1";
    win32::Handle lock;
    ~TempCollector() {
        lock.reset();
        DeleteFileW(script.c_str());
        RemoveDirectoryW(directory.c_str());
    }
};
/**
 * 正式環境由呼叫端提供可信的 Program Files 目錄。只把釘選雜湊的收集指令碼取出到新目錄，子程序結束後移除；
 * 不產生批次檔或 shell 命令。
 */
inline DWORD run_binary(MSIHANDLE database, const fs::path& staging_parent, const fs::path& root,
                        const fs::path& output, const std::wstring& log, const std::string& expected_hash,
                        const std::wstring& stage = L"", const std::wstring& hresult = L"") {
    if (!database || !absolute_no_reparse(staging_parent, true)) return ERROR_ACCESS_DENIED;
    std::string token;
    if (!make_token(&token)) return ERROR_GEN_FAILURE;
    const auto directory = staging_parent / (L".LiuKai-diag-" + widen_ascii(token));
    if (!CreateDirectoryW(directory.c_str(), nullptr)) return GetLastError();
    TempCollector temp{directory};
    if (!absolute_no_reparse(directory, true)) return ERROR_ACCESS_DENIED;
    PMSIHANDLE view, record;
    const auto query = L"SELECT `Data` FROM `Binary` WHERE `Name`='FailureDiagnostics'";
    UINT status = MsiDatabaseOpenViewW(database, query, &view);
    if (status == ERROR_SUCCESS) status = MsiViewExecute(view, 0);
    if (status == ERROR_SUCCESS) status = MsiViewFetch(view, &record);
    std::string script;
    for (DWORD size = 1; status == ERROR_SUCCESS && size;) {
        char bytes[8192];
        size = sizeof(bytes);
        status = MsiRecordReadStream(record, 1, bytes, &size);
        if (status == ERROR_SUCCESS) script.append(bytes, size);
        if (script.size() > 1024 * 1024) status = ERROR_FILE_TOO_LARGE;
    }
    if (status != ERROR_SUCCESS || script.empty()) return status != ERROR_SUCCESS ? status : ERROR_INVALID_DATA;
    auto out = win32::open_file(temp.script, GENERIC_WRITE, 0, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY);
    if (!out) return GetLastError();
    status = win32::write_all(out.get(), script);
    if (status == ERROR_SUCCESS && !FlushFileBuffers(out.get())) status = GetLastError();
    out.reset();
    if (status != ERROR_SUCCESS) return status;
    temp.lock = win32::open_file(temp.script, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    if (!temp.lock) return GetLastError();
    return run_script(root, temp.script, output, log, expected_hash, stage, hresult);
}
}
