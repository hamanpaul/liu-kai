#ifndef BOSHIAMY_SETTINGS_HPP
#define BOSHIAMY_SETTINGS_HPP
#include "engine.hpp"
#include "win32.hpp"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>

namespace boshiamy {
/** 使用者設定；檔案每行一個「鍵=值」，鍵必須剛好是 kKeys 這幾個。 */
struct Settings {
    bool default_english = true;
    Mode default_language = Mode::Traditional;
    bool inherit_system = true;
    bool shift_toggle = true;
    bool show_extensions = true;
    bool shift_uppercase = false;
    bool shift_lower_symbols = false;
    ReverseMode reverse_mode = ReverseMode::Recommended;
    bool speed_hint_only = false;
    bool related_enter_space = false;

private:
    // 除 version 外，順序與 fields() 相同，也就是檔案內的順序。
    static constexpr const char* kKeys[] = {
        "version", "default_english", "default_language", "inherit_system", "shift_toggle", "show_extensions",
        "shift_uppercase", "shift_lower_symbols", "reverse_mode", "speed_hint_only", "related_enter_space",
    };
    template <class Self> static auto fields(Self& self) {
        return std::tie(self.default_english, self.default_language, self.inherit_system, self.shift_toggle,
                        self.show_extensions, self.shift_uppercase, self.shift_lower_symbols, self.reverse_mode,
                        self.speed_hint_only, self.related_enter_space);
    }

    /** 各型別在檔案中的文字，以數值為索引。 */
    struct Names { const char *error, *values[4]; };
    static constexpr Names names(bool) { return {"Invalid boolean", {"0", "1"}}; }
    static constexpr Names names(Mode) {
        return {"Invalid language", {"Traditional", "Simplified", "TradToSimplified", "Japanese"}};
    }
    static constexpr Names names(ReverseMode) {
        return {"Invalid reverse mode", {"Recommended", "Shortest", "All", "Associated"}};
    }
    template <class Value> static const char* name(Value value) {
        const auto index = static_cast<std::size_t>(value);
        if (index >= std::size(Names{}.values)) throw std::runtime_error(names(value).error);
        return names(value).values[index];
    }
    template <class Value> static void parse(const std::string& text, Value& value) {
        int index = 0;
        for (const char* known : names(value).values) {
            if (known && text == known) {
                value = static_cast<Value>(index);
                return;
            }
            ++index;
        }
        throw std::runtime_error(names(value).error);
    }

public:
    bool operator==(const Settings& other) const { return fields(*this) == fields(other); }
    bool operator!=(const Settings& other) const { return !(*this == other); }

    static Settings load(const std::filesystem::path& path) {
        Settings settings;
        std::ifstream file(path, std::ios::binary);
        if (!file && !std::filesystem::exists(path)) return settings;
        std::map<std::string, std::string> values;
        for (std::string line; std::getline(file, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto equals = line.find('=');
            if (equals == line.npos || equals == 0 || equals + 1 == line.size() ||
                !values.emplace(line.substr(0, equals), line.substr(equals + 1)).second)
                throw std::runtime_error("Invalid settings file");
        }
        if (!file.is_open() || file.bad()) throw std::runtime_error("Cannot read settings file");
        if (values.size() != std::size(kKeys)) throw std::runtime_error("Invalid settings keys");
        for (const char* key : kKeys)
            if (!values.count(key)) throw std::runtime_error("Missing settings key");
        if (values["version"] != "1") throw std::runtime_error("Unsupported version");
        const char* const* key = kKeys;
        std::apply([&](auto&... field) { (parse(values[*++key], field), ...); }, fields(settings));
        return settings;
    }

    /** 先寫完同目錄的暫存檔再換名，讀取端只會看到舊檔或完整的新檔。 */
    void save(const std::filesystem::path& path) const {
        std::string bytes = "version=1\n";
        const char* const* key = kKeys;
        std::apply(
            [&](const auto&... field) { (bytes.append(*++key).append("=").append(name(field)).append("\n"), ...); },
            fields(*this));
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());

        static std::atomic<unsigned long long> sequence{0};
        std::filesystem::path temporary;
        win32::Handle file;
        for (int attempt = 0; !file; ++attempt) {
            if (attempt == 128) throw std::runtime_error("Cannot reserve temporary settings file");
            temporary = path;
            temporary += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()) +
                L"." + std::to_wstring(sequence++);
            file = win32::open_file(temporary, GENERIC_WRITE, 0, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY);
            const DWORD error = GetLastError();
            if (!file && error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
                throw std::runtime_error("Cannot create temporary settings file");
        }
        try {
            if (win32::write_all(file.get(), bytes)) throw std::runtime_error("Cannot write temporary settings file");
            if (!FlushFileBuffers(file.get())) throw std::runtime_error("Cannot flush temporary settings file");
            if (!CloseHandle(file.release())) throw std::runtime_error("Cannot close temporary settings file");
            if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                throw std::runtime_error("Cannot replace settings file");
        } catch (...) {
            file.reset();
            DeleteFileW(temporary.c_str());
            throw;
        }
    }
};

inline std::filesystem::path settings_file_path() {
    std::wstring base(GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0), L'\0');
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), static_cast<DWORD>(base.size()));
    if (!length || length >= base.size()) throw std::runtime_error("LOCALAPPDATA unavailable");
    base.resize(length);
    return std::filesystem::path(base) / L"LiuKai" / L"settings.conf";
}
} // namespace boshiamy
#endif
