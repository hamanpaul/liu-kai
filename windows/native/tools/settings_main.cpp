#include "settings_window.hpp"
#include "../doctor_poc.hpp"
#include "../doctor_host.hpp"
#include "../build_info.hpp"
#include "../doctor_paths.hpp"
#include "../portable/paths.hpp"
#include <shellapi.h>
using namespace boshiamy;
namespace host = doctor::doctor_host;
using Maintenance = doctor::DoctorHostMaintenanceAction;

/** 不開設定視窗、由安裝程式或 TSF 以命令列啟動的工作；都不接受其他參數。 */
static const struct {
    std::wstring_view option;
    int (*run)();
} kCommands[] = {
    {L"--doctor-collector", [] { return host::run_collector(); }},
    {L"--doctor-once", [] { return host::run_once(); }},
    {doctor::kDoctorMaintenanceStopUpgradeArgument, [] { return host::run_maintenance(Maintenance::StopForUpgrade); }},
    {doctor::kDoctorMaintenanceStopRemovalArgument, [] { return host::run_maintenance(Maintenance::StopForRemoval); }},
    {doctor::kDoctorMaintenanceResumeArgument, [] { return host::run_maintenance(Maintenance::ResumeAfterUpgrade); }},
};

static int fail(const wchar_t* message, const wchar_t* title = L"嘸蝦米輸入法 設定") {
    MessageBoxW(nullptr, message, title, MB_ICONERROR);
    return 1;
}

static int open_doctor_folder() {
    try {
        const std::wstring folder = doctor::doctor_directory();
        const auto opened = std::filesystem::is_directory(folder)
            ? ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)
            : nullptr;
        if (reinterpret_cast<INT_PTR>(opened) > 32) return 0;
    } catch (...) {
    }
    return fail(L"無法開啟 Doctor 資料夾。", L"嘸．改 Doctor");
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int show) {
    int argc = 0;
    const win32::Local<LPWSTR> argv(CommandLineToArgvW(GetCommandLineW(), &argc));
    if (!argv) return fail(L"無法解析命令列參數。");
    const std::wstring option = argc > 1 ? argv.get()[1] : L"";
    for (const auto& command : kCommands)
        if (option == command.option) return argc == 2 ? command.run() : 1;
    if (doctor::poc::is_doctor_argument(option)) return doctor::poc::run(argc, argv.get());
    if (argc == 2 && option == L"--doctor-folder") return open_doctor_folder();

    SettingsWindowOptions options;
    if (argc == 2 && option == L"--doctor-settings") options.initial_page = SettingsWindowPage::Doctor;
    if (argc == 2 && option == L"--analysis-settings") options.initial_page = SettingsWindowPage::Analysis;
    options.portable = argc == 2 && option == portable::kSettingsArgument;
    std::filesystem::path path = option;
    try {
        if (options.portable) path = portable::settings_path();
        else if (argc == 1 || options.initial_page != SettingsWindowPage::General) path = settings_file_path();
    } catch (...) {
        return fail(L"找不到本機設定資料夾。");
    }
    SettingsWindow window(instance, path, [] { PostQuitMessage(0); }, std::move(options));
    if (!window.create()) return fail(L"無法開啟設定視窗。");
    window.show(show);
    return run_message_loop(&window);
}
