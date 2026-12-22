#pragma once
#include "retired-files.hpp"
namespace boshiamy::installer::msi_registration {
inline std::filesystem::path normalized_root(const std::wstring& value) {
    if (value.find(L'\0') != std::wstring::npos) return {};
    auto result = std::filesystem::path(value).lexically_normal();
    while (result.has_relative_path() && result.filename().empty()) result = result.parent_path();
    return result;
}
/**
 * 首次安裝不可接收既有的目錄、檔案或 reparse point。RemoveDirectoryW 只會移除空的一般目錄，絕不遞迴。
 * 這是事前檢查，不能防止其他程式同時寫入。
 */
inline HRESULT require_absent_root(const std::filesystem::path& root) {
    if (!root.is_absolute() || root != root.lexically_normal() || root.filename().empty()) return E_INVALIDARG;
    const HRESULT found = liukai::retired_files::existing(root);
    if (found != S_OK) return liukai::retired_files::not_found(found) ? S_OK : found;
    const bool removable = !(GetFileAttributesW(root.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT);
    return removable && RemoveDirectoryW(root.c_str()) ? S_OK : HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
}
}
