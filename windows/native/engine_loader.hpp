#ifndef BOSHIAMY_ENGINE_LOADER_HPP
#define BOSHIAMY_ENGINE_LOADER_HPP
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "dictionary.hpp"
#include <filesystem>

namespace boshiamy {
// Null when the file cannot be opened. It closes with the source, so an
// installer can replace the tables while host processes are running. An unknown
// directory must not turn into the working directory of the host.
inline ByteSource source_of(const std::filesystem::path& path) {
    if (!path.is_absolute()) return nullptr;
    constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const HANDLE opened = CreateFileW(path.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (opened == INVALID_HANDLE_VALUE) return nullptr;
    return [file = std::shared_ptr<void>(opened, CloseHandle)](char* data, std::size_t size) -> std::size_t {
        DWORD read = 0;
        if (ReadFile(file.get(), data, static_cast<DWORD>(size), &read, nullptr)) return read;
        throw std::runtime_error("table read failed");
    };
}

// Where the input method is registered now; empty when it is not.
inline std::filesystem::path registered_directory() {
    wchar_t server[MAX_PATH]{};
    DWORD size = sizeof(server);
    if (RegGetValueW(HKEY_CLASSES_ROOT, L"CLSID\\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\\InprocServer32", nullptr,
            RRF_RT_REG_SZ, nullptr, server, &size)) return {};
    return std::filesystem::path(server).parent_path();
}

// Null without a usable dictionary. Everything but the traditional table is
// optional: it is read when first needed, and a broken one only disables
// itself. All engines in the process share one copy of the tables for as long
// as the files on disk stay the same.
//
// An upgrade removes this version's tables while running processes keep its
// DLL loaded; tables first needed after that come from the registered version.
inline std::unique_ptr<Engine> load_engine_from(const std::filesystem::path& directory,
                                                std::filesystem::path (*registered)() = registered_directory) {
    static constexpr const wchar_t* names[] = {
        L"dictionary.tsv", L"readings.tsv", L"phonetic-candidates.tsv", L"recommended-codes.tsv"};
    struct Loaded {
        std::filesystem::path directory;
        std::array<std::uint64_t, 8> stamps{};
        Engine engine;
    };
    static std::mutex mutex;
    static std::unique_ptr<const Loaded> cache;

    auto loaded = std::make_unique<Loaded>();
    loaded->directory = directory;
    for (std::size_t at = 0; at < 4; ++at) {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW((directory / names[at]).c_str(), GetFileExInfoStandard, &data)) continue;
        const auto& written = data.ftLastWriteTime;
        loaded->stamps[at * 2] = std::uint64_t{data.nFileSizeHigh} << 32 | data.nFileSizeLow;
        loaded->stamps[at * 2 + 1] = std::uint64_t{written.dwHighDateTime} << 32 | written.dwLowDateTime;
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (!cache || cache->directory != directory || cache->stamps != loaded->stamps) {
        const auto dictionary = source_of(directory / names[0]);
        if (!dictionary) return nullptr;
        const auto later = [&](std::size_t name) {
            return [=] {
                auto source = source_of(directory / names[name]);
                return source ? source : source_of(registered() / names[name]);
            };
        };
        auto [sections, entries] = load_dictionary(dictionary, 0);
        if (!entries) return nullptr;
        for (std::size_t at = 1; at < sections.size(); ++at)
            sections[at] = LazyTable<CodeTable>(
                [open = later(0), at] { return load_dictionary(open(), at).sections[at].get(); });
        auto& engine = loaded->engine = Engine(sections);
        engine.set_readings(Readings(later(1)));
        engine.set_phonetic_candidates(PhoneticCandidateIndex(later(2)));
        engine.set_observed_primary_homophones(ObservedPrimaryHomophoneIndex::built_in());
        try {
            if (const auto recommendations = source_of(directory / names[3]))
                engine.set_recommendations(RecommendedCodes::parse(recommendations));
        } catch (...) {
            // A broken file only loses the recommendations.
        }
        cache = std::move(loaded);
    }
    return std::make_unique<Engine>(cache->engine);
}
} // namespace boshiamy
#endif
