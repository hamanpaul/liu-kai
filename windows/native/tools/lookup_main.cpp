#include "lookup_window.hpp"
#include "../engine_loader.hpp"
#include <filesystem>
#include <fstream>
#include <shellapi.h>
#include <stdexcept>
using namespace boshiamy;

static int fail(const std::wstring& message, int result, const wchar_t* title = L"嘸蝦米查碼") {
    MessageBoxW(nullptr, message.c_str(), title, MB_OK | MB_ICONERROR);
    return result;
}

static std::filesystem::path installed_dictionary(HINSTANCE instance) {
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(instance, executable.data(), executable.size());
    if (!length || length >= executable.size()) throw std::runtime_error("could not locate executable directory");
    return std::filesystem::path(executable.c_str()).replace_filename(L"dictionary.a2");
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    const win32::Local<LPWSTR> argv(CommandLineToArgvW(GetCommandLineW(), &argc));
    if (!argv) return fail(L"無法解析命令列參數。", 2);
    try {
        const std::filesystem::path path = argc > 1 ? argv.get()[1] : installed_dictionary(instance);
        std::ifstream input(path, std::ios::binary);
        if (!input) return fail(L"找不到字表：\n" + path.wstring(), 2);
        const Dictionary dictionary = argc == 1 ? load_product_dictionary(path.parent_path(), source_of(input))
            : path.extension() == L".a2"
            ? load_indexed_dictionary(source_of(input)) : load_dictionary(input);
        if (!dictionary.entries) throw std::runtime_error("dictionary contains no entries");

        RecommendedCodes recommended;
        std::ifstream metadata(path.parent_path() / L"recommended-codes.tsv", std::ios::binary);
        try {
            if (metadata) recommended = RecommendedCodes::parse(metadata);
        } catch (...) {
            // 推薦碼缺少或損壞時只是不標示，不影響查碼。
        }

        LookupWindow window(instance, dictionary, std::move(recommended));
        if (!window.create()) return fail(L"查碼視窗建立失敗。", 3);
        window.show();
        return run_message_loop();
    } catch (const std::exception& error) {
        return fail(win32::to_wide(error.what()), 2, L"嘸蝦米查碼：字表錯誤");
    }
}
