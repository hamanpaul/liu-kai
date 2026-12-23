#pragma once
#include <windows.h>
#include <filesystem>
#include <string>
#include "../installer/file_deployment.hpp"

/**
 * 呼叫端須以正規的 Program Files 根目錄與無法猜測的交易權杖組出路徑。
 * 退役名稱永遠不再當成安裝路徑，已要求重新開機後也一樣。
 */
namespace liukai::retired_files {
namespace fs = std::filesystem;
using boshiamy::installer::files::detail::absolute_no_reparse;
using boshiamy::installer::files::detail::sha256_file;

/** 找得到（任何種類）為 S_OK，否則為查詢錯誤。 */
inline HRESULT existing(const fs::path& path) {
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES ? HRESULT_FROM_WIN32(GetLastError()) : S_OK;
}
inline bool not_found(HRESULT status) {
    return status == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || status == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
}
inline bool absent(const fs::path& path) { return not_found(existing(path)); }
inline bool verified(const fs::path& path, const std::string& hash) {
    return absolute_no_reparse(path, true) && sha256_file(path) == hash;
}
/** 只移動內容已驗證的檔案；target 為 nullptr 時排定重新開機後刪除。 */
inline HRESULT move_verified(const fs::path& source, const wchar_t* target, const std::string& hash) {
    if (!verified(source, hash) || (target && !absent(target))) return HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
    const DWORD flags = target ? 0 : MOVEFILE_DELAY_UNTIL_REBOOT;
    return MoveFileExW(source.c_str(), target, flags) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}
inline HRESULT retire(const fs::path& original, const fs::path& retired, const std::string& hash) {
    return move_verified(original, retired.c_str(), hash);
}
inline HRESULT restore(const fs::path& original, const fs::path& retired, const std::string& hash) {
    if (absent(retired) && verified(original, hash)) return S_OK;
    return move_verified(retired, original.c_str(), hash);
}
/** 只在 MSI 安裝指令碼成功後呼叫；排定的名稱專屬這次交易，不會是日後安裝的檔案。 */
inline HRESULT schedule_retired(const fs::path& retired, const std::string& hash) {
    return move_verified(retired, nullptr, hash);
}
}
