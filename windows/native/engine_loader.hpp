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
// installer can replace the tables while host processes are running.
inline ByteSource source_of(const std::filesystem::path& path) {
    const HANDLE opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (opened == INVALID_HANDLE_VALUE) return nullptr;
    return [file = std::shared_ptr<void>(opened, CloseHandle)](char* data, std::size_t size) -> std::size_t {
        DWORD read = 0;
        if (!ReadFile(file.get(), data, static_cast<DWORD>(size), &read, nullptr)) throw std::runtime_error("table read failed");
        return read;
    };
}

// Null without a usable dictionary. The other tables are optional: they are
// read when homophone or Zhuyin input first needs them, and a broken one only
// disables itself. All engines in the process share one copy of the tables
// for as long as the files on disk stay the same.
inline std::unique_ptr<Engine> load_engine_from(const std::filesystem::path& directory) {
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
        loaded->stamps[at * 2] = std::uint64_t{data.nFileSizeHigh} << 32 | data.nFileSizeLow;
        loaded->stamps[at * 2 + 1] = std::uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32 | data.ftLastWriteTime.dwLowDateTime;
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (!cache || cache->directory != directory || cache->stamps != loaded->stamps) {
        const auto dictionary = source_of(directory / names[0]);
        if (!dictionary) return nullptr;
        const auto later = [&](std::size_t name) {
            return [path = directory / names[name]] { return source_of(path); };
        };
        auto& engine = loaded->engine = load_dictionary(dictionary).make_engine();
        engine.set_readings(Readings(later(1)));
        engine.set_phonetic_candidates(PhoneticCandidateIndex(later(2)));
        engine.set_observed_primary_homophones(ObservedPrimaryHomophoneIndex::built_in());
        if (const auto recommendations = source_of(directory / names[3]))
            engine.set_recommendations(RecommendedCodes::parse(recommendations));
        cache = std::move(loaded);
    }
    return std::make_unique<Engine>(cache->engine);
}
} // namespace boshiamy
#endif
