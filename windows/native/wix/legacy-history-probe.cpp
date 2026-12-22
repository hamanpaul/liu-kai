#include "fresh-registration.hpp"
#include "registration-backend.hpp"
#include "../installer/durable_cli_session.hpp"
#include "../installer/dev_host_migration_history.hpp"
#include <iostream>
using namespace boshiamy::installer;

/** 唯讀檢查機器與使用者的安裝歷史，把兩個 HRESULT 印成 JSON 交給舊版復原指令碼。 */
int main() {
    wchar_t directory[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"ProgramFiles", directory, 32768);
    if (!length || length >= 32768) return 2;
    const Apartment apartment;
    if (FAILED(apartment.status)) return 2;
    const auto root = (std::filesystem::path(directory) / L"LiuKai").wstring();
    const msi_registration::RegistrationBackend registration(root, KEY_READ);
    HRESULT machine = registration.status, user = E_FAIL;
    if (machine == S_OK) {
        const auto projection = msi_registration::projection(*registration.backend);
        machine = durable_cli::detail::inspect_machine_history(root, "LiuKai-TSF-v1", projection);
        user = dev_host_migration_history::inspect(root);
    }
    std::cout << "{\"kind\":\"liukai-history-preflight-v1\",\"machine_history\":" << static_cast<uint32_t>(machine)
              << ",\"legacy_history\":" << static_cast<uint32_t>(user) << "}\n";
    return machine == S_OK && user == S_OK ? 0 : 1;
}
