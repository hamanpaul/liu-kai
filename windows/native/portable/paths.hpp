#ifndef BOSHIAMY_PORTABLE_PATHS_HPP
#define BOSHIAMY_PORTABLE_PATHS_HPP
#include <windows.h>

#include <filesystem>
#include <stdexcept>
#include <string>

/** 免安裝版的所有檔案都在執行檔旁邊；不讀寫使用者資料夾與登錄。 */
namespace boshiamy::portable {
inline constexpr const wchar_t* kSettingsArgument = L"--portable";

inline std::filesystem::path directory() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("executable path unavailable");
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}
inline std::filesystem::path settings_path() { return directory() / L"settings.conf"; }
} // namespace boshiamy::portable
#endif
