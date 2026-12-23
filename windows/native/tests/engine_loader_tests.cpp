// 字表檔載入：程序內共用、其他語言延後載入、檔案損壞的影響範圍，以及升級刪除舊版字表後的替代來源。
#include "../engine_loader.hpp"
#include <fstream>
#include <iostream>
#include <thread>
#define CHECK(x) do { if (!(x)) { std::cerr << #x << " line " << __LINE__ << '\n'; return 1; } } while (0)

namespace fs = std::filesystem;
using namespace boshiamy;

static void write(const fs::path& path, const std::string& text) {
    std::ofstream(path, std::ios::binary) << text;
}
static void write_tables(const fs::path& directory, const std::string& simplified = "SIMPLIFIED\ta\t\xe7\xae\x80\t1\t0\r\n") {
    fs::create_directories(directory);
    write(directory / "dictionary.tsv", "section\tcode\ttext\tfreq\torder\r\n"
        "TRADITIONAL\ta\t\xe5\xb0\x8d\t1\t0\r\n"
        "TRADITIONAL\tab\t\xe5\xad\x97\t1\t0\r\n" + simplified +
        "JAPANESE\ta\t\xe3\x81\x82\t1\t0\r\n");
    write(directory / "readings.tsv", "\xe5\xb0\x8d\t\xe3\x84\x89\n\xe5\xad\x97\t\xe3\x84\x89\n");
}
static std::string first_candidate(const Engine& loaded, Mode mode, const std::string& keys) {
    Engine engine = loaded;
    engine.set_mode(mode);
    Outcome outcome;
    for (const char key : keys) outcome = key == ' ' ? engine.key(Key::Space) : engine.key(key);
    return outcome.candidates.empty() ? std::string{} : outcome.candidates.front().text;
}

static fs::path registered;
static std::unique_ptr<Engine> load_upgradable(const fs::path& directory) {
    return load_engine_from(directory, [] { return registered; });
}

int main() {
    const auto root = fs::temp_directory_path() / ("liukai-engine-loader-" + std::to_string(GetCurrentProcessId()));
    const struct Cleanup {
        fs::path root;
        ~Cleanup() { std::error_code error; fs::remove_all(root, error); }
    } cleanup{root};
    const auto versions = root / "versions";
    write_tables(versions / "1" / "x64");

    CHECK(!load_engine_from(root / "missing"));
    registered = versions / "1" / "x64";
    const auto before = load_upgradable(registered);
    CHECK(before);
    CHECK(first_candidate(*before, Mode::Traditional, "a") == "\xe5\xb0\x8d");

    // 升級後舊版字表消失；仍在執行的程序只改讀註冊中的版本，不理會其他殘留的版本。
    write_tables(versions / "0" / "x64", "SIMPLIFIED\ta\t\xe8\x88\x8a\t1\t0\r\n");
    write_tables(versions / "2" / "x64");
    write_tables(versions / "3" / "x64", "SIMPLIFIED\ta\t\xe8\x88\x8a\t1\t0\r\n");
    fs::remove_all(versions / "1");
    registered = versions / "2" / "x64";
    CHECK(first_candidate(*before, Mode::Simplified, "a") == "\xe7\xae\x80");
    CHECK(first_candidate(*before, Mode::Japanese, "a") == "\xe3\x81\x82");
    CHECK(!first_candidate(*before, Mode::Traditional, "'a ").empty());

    // 沒有註冊時不從宿主程式的工作目錄找字表。
    write_tables(root / "removed" / "versions" / "1" / "x64");
    const auto removed = load_upgradable(root / "removed" / "versions" / "1" / "x64");
    CHECK(removed);
    fs::remove_all(root / "removed");
    registered.clear();
    const auto working = fs::current_path();
    fs::current_path(versions / "0" / "x64");
    const auto planted = first_candidate(*removed, Mode::Simplified, "a");
    const bool relative = static_cast<bool>(load_engine_from({}));
    fs::current_path(working);
    CHECK(planted.empty() && !relative);

    // 升級途中新舊字表都不在：暫時沒有候選字，新版字表就位後恢復。
    write_tables(root / "gap" / "versions" / "1" / "x64");
    registered = root / "gap" / "versions" / "2" / "x64";
    const auto during = load_upgradable(root / "gap" / "versions" / "1" / "x64");
    CHECK(during);
    fs::remove_all(root / "gap" / "versions" / "1");
    CHECK(first_candidate(*during, Mode::Simplified, "a").empty());
    CHECK(first_candidate(*during, Mode::Traditional, "a") == "\xe5\xb0\x8d");
    write_tables(registered);
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    CHECK(first_candidate(*during, Mode::Simplified, "a") == "\xe7\xae\x80");
    CHECK(!first_candidate(*during, Mode::Traditional, "'a ").empty());

    // 推薦碼檔損壞只會少了建議，不影響打字。
    const auto recommendations = root / "recommendations";
    write_tables(recommendations);
    write(recommendations / "recommended-codes.tsv", std::string(70 * 1024, '\0'));
    const auto typing = load_engine_from(recommendations);
    CHECK(typing);
    CHECK(first_candidate(*typing, Mode::Traditional, "ab") == "\xe5\xad\x97");

    // 其他語言的資料列損壞時只有該語言沒有候選字。
    const auto damaged = root / "damaged";
    write_tables(damaged, "SIMPLIFIED\ta\n");
    const auto partial = load_engine_from(damaged);
    CHECK(partial);
    CHECK(first_candidate(*partial, Mode::Traditional, "ab") == "\xe5\xad\x97");
    CHECK(first_candidate(*partial, Mode::Simplified, "a").empty());
    CHECK(first_candidate(*partial, Mode::Japanese, "a") == "\xe3\x81\x82");

    // 繁中資料列損壞就視為沒有可用的字表。
    write(damaged / "dictionary.tsv", "section\tcode\ttext\tfreq\torder\nTRADITIONAL\ta\n");
    bool rejected = false;
    try { load_engine_from(damaged); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);

    // 只有標頭、沒有繁中資料列也一樣；字表補齊後可以重新載入。
    write(damaged / "dictionary.tsv", "section\tcode\ttext\tfreq\torder\n");
    CHECK(!load_engine_from(damaged));
    write(damaged / "dictionary.tsv", "section\tcode\ttext\tfreq\torder\nSIMPLIFIED\ta\t\xe7\xae\x80\t1\t0\n");
    CHECK(!load_engine_from(damaged));
    write_tables(damaged);
    CHECK(load_engine_from(damaged));
    std::cout << "engine_loader_tests passed\n";
}
