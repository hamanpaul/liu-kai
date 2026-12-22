#pragma once

// 驗證套件、把版本目錄與共用檔案發布到安裝目錄，並在失敗時復原。
#include "storage.hpp"
#include <objbase.h>
#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

namespace boshiamy::installer::files {
namespace fs = std::filesystem;

// 測試掛鉤；回傳 false 代表模擬失敗。
struct DeploymentFaults {
    // 目的檔已寫入一部分。
    std::function<bool(const std::string&, size_t)> after_copy_chunk;
    // 複製後遭到竄改；發布前仍會重新計算整個版本目錄的雜湊。
    std::function<bool(const std::string&, const fs::path&)> after_copy_verified;
    std::function<bool(const std::string&, const fs::path&, const fs::path&)> before_rename;
    std::function<bool(const std::string&, const fs::path&)> after_rename;
};

struct DeploymentRequest {
    fs::path package_root;
    fs::path install_root;
    std::string owner;
    std::string expected_old_version;
    std::string expected_old_cli_sha256;
    std::string expected_old_branding_sha256;
    const DeploymentFaults* faults = nullptr;
    bool include_machine_com_x64 = false;
};

struct DeploymentSnapshot {
    std::string version;
    std::string manifest_sha256;
    std::string installer_cli_sha256;
    std::string branding_sha256;
    fs::path x64_dll;
    fs::path x86_dll;
    bool has_x86 = true;
    fs::path branding_dll;
    fs::path installer_cli;
};
struct DeploymentPaths : DeploymentSnapshot {
    fs::path version_root;
};

namespace detail {
using storage::reparse;
using storage::sha256_bytes;
using storage::sha256_file;
using storage::valid_hash;
using storage::widen_ascii;

struct Json {
    enum class Kind { null_value, boolean, number, string, array, object } kind = Kind::null_value;
    uint64_t number = 0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;

    /** 沒有這個欄位時是 null；型別不符時內容為空。 */
    const Json& operator[](const char* key) const {
        static const Json missing;
        const auto found = object.find(key);
        return found == object.end() ? missing : found->second;
    }
};

/** 套件資訊用的嚴格 JSON：名稱不可重複、數字只能是非負整數、\u 只接受 ASCII，最多 32 層。 */
class JsonParser {
public:
    explicit JsonParser(std::string_view input) : rest_(input) { take("\xef\xbb\xbf"); }
    bool parse(Json* value) { return read_value(value, 0) && next("") && rest_.empty(); }

private:
    std::string_view rest_;

    bool take(std::string_view token) {
        const bool found = rest_.substr(0, token.size()) == token;
        if (found) rest_.remove_prefix(token.size());
        return found;
    }
    /** 略過空白後取得 token。 */
    bool next(std::string_view token) {
        rest_.remove_prefix(std::min(rest_.find_first_not_of(" \n\r\t"), rest_.size()));
        return take(token);
    }
    bool escape(char* out) {
        constexpr std::string_view codes = "\"\\/bfnrt";
        if (take("u")) {
            unsigned value = 0;
            const char* end = rest_.data() + std::min<size_t>(rest_.size(), 4);
            const bool complete = rest_.size() >= 4 && std::from_chars(rest_.data(), end, value, 16).ptr == end;
            if (!complete || value > 0x7f) return false;
            rest_.remove_prefix(4);
            *out = static_cast<char>(value);
            return true;
        }
        const size_t at = rest_.empty() ? codes.npos : codes.find(rest_.front());
        if (at == codes.npos) return false;
        rest_.remove_prefix(1);
        *out = "\"\\/\b\f\n\r\t"[at];
        return true;
    }
    bool string(std::string* out) {
        if (!next("\"")) return false;
        while (!rest_.empty()) {
            char unit = rest_.front();
            rest_.remove_prefix(1);
            if (unit == '"') return true;
            if (static_cast<unsigned char>(unit) < 0x20 || (unit == '\\' && !escape(&unit))) return false;
            out->push_back(unit);
        }
        return false;
    }
    bool read_value(Json* out, unsigned depth) {
        if (depth > 32) return false;
        if (next("{")) {
            out->kind = Json::Kind::object;
            if (next("}")) return true;
            do {
                std::string key;
                Json value;
                if (!string(&key) || !next(":") || !read_value(&value, depth + 1) ||
                    !out->object.emplace(std::move(key), std::move(value)).second)
                    return false;
            } while (next(","));
            return next("}");
        }
        if (take("[")) {
            out->kind = Json::Kind::array;
            if (next("]")) return true;
            do {
                if (!read_value(&out->array.emplace_back(), depth + 1)) return false;
            } while (next(","));
            return next("]");
        }
        if (rest_.substr(0, 1) == "\"") {
            out->kind = Json::Kind::string;
            return string(&out->string);
        }
        if (take("null")) return true;
        out->kind = Json::Kind::boolean;
        if (take("true") || take("false")) return true;
        out->kind = Json::Kind::number;
        const auto parsed = std::from_chars(rest_.data(), rest_.data() + rest_.size(), out->number);
        const size_t length = static_cast<size_t>(parsed.ptr - rest_.data());
        if (parsed.ec != std::errc{} || (length > 1 && rest_.front() == '0')) return false;
        rest_.remove_prefix(length);
        return true;
    }
};

/** 可直接當版本目錄或擁有者名稱；排除 DOS 裝置名稱。 */
inline bool safe_label(const std::string& value) {
    const std::string device = value.substr(0, value.find('.'));
    for (const char* reserved : {"CON", "PRN", "AUX", "NUL"})
        if (!_stricmp(device.c_str(), reserved)) return false;
    const bool port = !_strnicmp(device.c_str(), "COM", 3) || !_strnicmp(device.c_str(), "LPT", 3);
    return storage::safe_token(value) && !(port && device.size() == 4 && device[3] >= '1' && device[3] <= '9');
}
inline bool safe_relative(const std::string& value) {
    if (value.find_first_of("\\:") != value.npos) return false;
    for (size_t at = 0, end = 0; end != value.npos; at = end + 1) {
        end = value.find('/', at);
        const std::string part = value.substr(at, end - at);
        if (part.empty() || part == "." || part == "..") return false;
    }
    return true;
}
/** 讀不到或超過上限時為空字串。 */
inline std::string read_text(const fs::path& path) {
    std::string text;
    return win32::read_file(path, 16u << 20, &text) == ERROR_SUCCESS ? text : std::string{};
}
inline bool read_bytes(const fs::path& path, std::vector<uint8_t>* bytes) {
    std::string image;
    if (win32::read_file(path, 64u << 20, &image) != ERROR_SUCCESS) return false;
    bytes->assign(image.begin(), image.end());
    return true;
}
inline uint32_t u32le(const std::vector<uint8_t>& data, size_t at) {
    uint32_t value = 0;
    std::memcpy(&value, data.data() + at, sizeof(value));
    return value;
}
inline bool write_text_new(const fs::path& path, const std::string& text) {
    if (reparse(path.parent_path())) return false;
    const auto file = storage::create_new(path);
    return file && win32::write_all(file.get(), text) == ERROR_SUCCESS && FlushFileBuffers(file.get());
}
inline bool absolute_no_reparse(const fs::path& path, bool must_exist) {
    if (!path.is_absolute()) return false;
    fs::path current = path.root_path();
    for (const auto& component : path.relative_path()) {
        current /= component;
        std::error_code error;
        static_cast<void>(fs::symlink_status(current, error));
        if (error ? must_exist : reparse(current)) return false;
    }
    return true;
}
inline bool is_within(const fs::path& root, const fs::path& candidate) {
    const std::wstring parent = fs::absolute(root).lexically_normal().wstring();
    const std::wstring child = fs::absolute(candidate).lexically_normal().wstring();
    return child.size() > parent.size() && !_wcsnicmp(parent.c_str(), child.c_str(), parent.size()) &&
        (child[parent.size()] == L'\\' || child[parent.size()] == L'/');
}
inline bool remove_tree_no_reparse(const fs::path& path) {
    std::error_code error;
    if (reparse(path)) return false;
    if (fs::is_directory(path, error)) {
        for (fs::directory_iterator it(path, error), end; !error && it != end; it.increment(error))
            if (!remove_tree_no_reparse(it->path())) return false;
        if (error) return false;
    } else if (!fs::is_regular_file(path, error)) {
        return false;
    }
    return fs::remove(path, error);
}
/** 目錄內恰好是這些名稱，而且沒有 reparse point。 */
inline bool contains_exactly(const fs::path& directory, const std::set<fs::path>& expected) {
    std::set<fs::path> found;
    std::error_code error;
    for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        if (reparse(it->path())) return false;
        found.insert(it->path().filename());
    }
    return !error && found == expected;
}

struct PeInfo {
    int bits = 0;
    bool dll = false;
    bool resource_only = false;
};
/** 不是可辨識的 x86／x64 映像時 bits 為 0。 */
inline PeInfo pe_info(const fs::path& path) {
    PeInfo info;
    std::string image;
    if (win32::read_file(path, 64u << 20, &image) != ERROR_SUCCESS || image.size() < sizeof(IMAGE_DOS_HEADER))
        return info;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.data());
    const size_t at = static_cast<uint32_t>(dos->e_lfanew);
    const size_t optional = at + offsetof(IMAGE_NT_HEADERS32, OptionalHeader);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || optional > image.size()) return info;
    // Magic 與進入點在 32 與 64 位元的選用標頭中位置相同。
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(image.data() + at);
    const IMAGE_FILE_HEADER& header = nt->FileHeader;
    const size_t sections = optional + header.SizeOfOptionalHeader;
    if (nt->Signature != IMAGE_NT_SIGNATURE || header.SizeOfOptionalHeader < 20 ||
        sections + header.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > image.size())
        return info;
    const WORD magic = nt->OptionalHeader.Magic;
    if (header.Machine == IMAGE_FILE_MACHINE_AMD64 && magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) info.bits = 64;
    if (header.Machine == IMAGE_FILE_MACHINE_I386 && magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) info.bits = 32;
    info.dll = header.Characteristics & IMAGE_FILE_DLL;
    const auto* section = reinterpret_cast<const IMAGE_SECTION_HEADER*>(image.data() + sections);
    info.resource_only = info.dll && !nt->OptionalHeader.AddressOfEntryPoint && header.NumberOfSections == 1 &&
        !std::strncmp(reinterpret_cast<const char*>(section->Name), ".rsrc", IMAGE_SIZEOF_SHORT_NAME) &&
        !(section->Characteristics & IMAGE_SCN_MEM_EXECUTE);
    return info;
}
inline bool architecture(const fs::path& path, bool x64, bool want_dll) {
    const PeInfo info = pe_info(path);
    return info.bits == (x64 ? 64 : 32) && info.dll == want_dll;
}
inline bool resource_only_branding(const fs::path& path) {
    const PeInfo info = pe_info(path);
    return info.bits && info.resource_only;
}

inline bool validate_recommendation_provenance(const fs::path& path, const std::string& asset_hash) {
    Json doc;
    if (!JsonParser(read_text(path)).parse(&doc)) return false;
    const Json& source = doc["source"];
    const std::vector<Json>& sections = doc["sections"].array;
    return doc["schema"].number == 1 && !doc["evidence"].string.empty() && !doc["coverage"].string.empty() &&
        doc["entries"].number && doc["asset_sha256"].string == asset_hash && !doc["scope"].string.empty() &&
        !source["kind"].string.empty() && safe_relative(source["file"].string) &&
        valid_hash(source["sha256"].string) && source["page"].number &&
        doc["runtime_evidence"].kind == Json::Kind::boolean && !sections.empty() &&
        std::none_of(sections.begin(), sections.end(), [](const Json& item) { return item.string.empty(); });
}

struct Row {
    std::string hash;
    uint64_t bytes = 0;
};
struct Package {
    std::string version;
    std::map<std::string, Row> files;
    std::string cli_hash;
    std::string branding_hash;
    std::string manifest_sha256;
    bool has_x86 = true;
    bool legacy = false;

    std::vector<std::string> architectures() const {
        return has_x86 ? std::vector<std::string>{"x64", "x86"} : std::vector<std::string>{"x64"};
    }
};
/** 每個架構目錄的檔案，依複製順序；前三個是程式。舊版沒有 phonetic-candidates，但仍要認得已安裝的舊版本。 */
inline std::vector<std::string> arch_files(bool legacy = false) {
    std::vector<std::string> names = {"BoshiamyTsf.dll", "LiuKaiLookup.exe", "LiuKaiSettings.exe",
                                      "dictionary.tsv", "readings.tsv", "recommended-codes.tsv",
                                      "recommended-codes-source.json", "THIRD_PARTY_NOTICES.md"};
    if (!legacy) names.insert(names.end() - 1, {"phonetic-candidates.tsv", "phonetic-candidates-source.json"});
    return names;
}
inline std::string version_prefix(const std::string& version, const std::string& arch) {
    return "versions/" + version + "/" + arch + "/";
}

/** 檔案清單必須恰好是該版面的檔案；只有已安裝的版本可以是舊版面。 */
inline bool parse_manifest(const std::string& image, bool allow_legacy, Package* out) {
    Json doc;
    if (!JsonParser(image).parse(&doc) || doc.object.size() != 7) return false;
    const std::vector<Json>& architectures = doc["architectures"].array;
    const std::vector<Json>& rows = doc["files"].array;
    Package package;
    package.version = doc["version"].string;
    package.has_x86 = architectures.size() == 2;
    if (doc["format"].string != "liukai-windows-package-v1" || !safe_label(package.version) ||
        doc["installer_cli"].string != "LiuKaiInstaller.exe" || doc["branding"].string != "shared/branding.dll" ||
        doc["manifest_sha256_scope"].string != "All staged files except manifest.json itself." ||
        architectures.size() != package.architectures().size())
        return false;
    package.legacy = allow_legacy && rows.size() == 2 + architectures.size() * arch_files(true).size();
    std::set<std::string> expected = {"LiuKaiInstaller.exe", "shared/branding.dll"};
    for (size_t i = 0; i < architectures.size(); ++i) {
        const std::string arch = package.architectures()[i];
        if (architectures[i].string != arch) return false;
        for (const auto& name : arch_files(package.legacy))
            expected.insert(version_prefix(package.version, arch) + name);
    }
    for (const Json& item : rows) {
        const Row row{item["sha256"].string, item["bytes"].number};
        if (item.object.size() != 3 || item["bytes"].kind != Json::Kind::number || !valid_hash(row.hash) ||
            !expected.erase(item["path"].string))
            return false;
        package.files.emplace(item["path"].string, row);
    }
    if (!expected.empty()) return false;
    package.cli_hash = package.files["LiuKaiInstaller.exe"].hash;
    package.branding_hash = package.files["shared/branding.dll"].hash;
    package.manifest_sha256 = sha256_bytes(image);
    *out = std::move(package);
    return true;
}
inline bool matches(const fs::path& file, const Row& row) {
    std::error_code error;
    return fs::is_regular_file(file) && fs::file_size(file, error) == row.bytes && !error &&
        sha256_file(file) == row.hash;
}
/** 程式的架構正確，而且兩個架構的資料檔相同。 */
inline bool valid_version_contents(const fs::path& version_root, const Package& package) {
    const auto hash = [&](const char* arch, const std::string& name) {
        return package.files.at(version_prefix(package.version, arch) + name).hash;
    };
    for (const auto& arch : package.architectures()) {
        const fs::path directory = version_root / arch;
        const bool x64 = arch == "x64";
        if (!architecture(directory / "BoshiamyTsf.dll", x64, true) ||
            !architecture(directory / "LiuKaiLookup.exe", x64, false) ||
            !architecture(directory / "LiuKaiSettings.exe", x64, false))
            return false;
    }
    const auto names = arch_files(package.legacy);
    for (size_t i = 3; package.has_x86 && i < names.size(); ++i)
        if (hash("x64", names[i]) != hash("x86", names[i])) return false;
    return validate_recommendation_provenance(version_root / "x64" / "recommended-codes-source.json",
                                              hash("x64", "recommended-codes.tsv"));
}
inline bool parse_package(const fs::path& root, Package* package) {
    if (!absolute_no_reparse(root, true) || !fs::is_directory(root)) return false;
    Package result;
    if (!parse_manifest(read_text(root / "manifest.json"), false, &result) || !valid_hash(result.manifest_sha256))
        return false;
    for (const auto& [name, row] : result.files)
        if (!absolute_no_reparse(root / name, true) || !matches(root / name, row)) return false;
    if (!architecture(root / "LiuKaiInstaller.exe", true, false) ||
        !resource_only_branding(root / "shared" / "branding.dll") ||
        !valid_version_contents(root / "versions" / result.version, result))
        return false;
    // 不接受 manifest 沒有描述的檔案或目錄。
    std::set<std::string> directories = {"shared", "versions", "versions/" + result.version};
    for (const auto& arch : result.architectures()) directories.insert("versions/" + result.version + "/" + arch);
    size_t files = 0;
    std::error_code error;
    for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        const std::string name = it->path().lexically_relative(root).generic_string();
        if (reparse(it->path())) return false;
        if (it->is_directory(error)) {
            if (!directories.count(name)) return false;
            continue;
        }
        if (!it->is_regular_file(error) || (name != "manifest.json" && !result.files.count(name))) return false;
        ++files;
    }
    if (error || files != result.files.size() + 1) return false;
    *package = std::move(result);
    return true;
}

inline std::string owner_contents(const std::string& owner) { return "liukai-owner-v1\n" + owner + "\n"; }
inline std::string version_owner_contents(const std::string& owner, const std::string& version) {
    return "liukai-version-owner-v1\n" + owner + "\n" + version + "\n";
}
inline std::string state_contents(const std::string& owner, const std::string& version, const std::string& cli,
                                  const std::string& branding) {
    return "liukai-install-state-v1\nowner=" + owner + "\ncurrent=" + version + "\ncli_sha256=" + cli +
        "\nbranding_sha256=" + branding + "\n";
}
inline bool validate_installed_version(const fs::path& version_root, const std::string& owner,
                                       const std::string& version, bool* has_x86 = nullptr) {
    Package package;
    if (!safe_label(version) || !fs::is_directory(version_root) || reparse(version_root) ||
        read_text(version_root / ".liukai-version-owner") != version_owner_contents(owner, version) ||
        !parse_manifest(read_text(version_root / "package-manifest.json"), true, &package) ||
        package.version != version)
        return false;
    const std::string prefix = "versions/" + version + "/";
    for (const auto& [name, row] : package.files)
        if (!name.rfind(prefix, 0) && !matches(version_root / name.substr(prefix.size()), row)) return false;
    if (!valid_version_contents(version_root, package)) return false;
    const auto names = arch_files(package.legacy);
    std::set<fs::path> top = {".liukai-version-owner", "package-manifest.json"};
    for (const auto& arch : package.architectures()) {
        top.insert(arch);
        if (!contains_exactly(version_root / arch, {names.begin(), names.end()})) return false;
    }
    if (has_x86) *has_x86 = package.has_x86;
    return contains_exactly(version_root, top);
}

/** 安裝狀態檔的內容；預設值代表尚未安裝。 */
struct InstallState {
    std::string version;
    std::string cli_hash;
    std::string branding_hash;

    bool expected_by(const DeploymentRequest& request) const {
        return version == request.expected_old_version && cli_hash == request.expected_old_cli_sha256 &&
            branding_hash == request.expected_old_branding_sha256;
    }
    /** 已安裝的程式與圖示資源仍是狀態檔記錄的內容。 */
    bool matches_files(const fs::path& root) const {
        const fs::path cli = root / "LiuKaiInstaller.exe";
        const fs::path branding = root / "shared" / "branding.dll";
        return sha256_file(cli) == cli_hash && architecture(cli, true, false) &&
            sha256_file(branding) == branding_hash && resource_only_branding(branding);
    }
};
inline bool parse_state(const std::string& text, const std::string& owner, InstallState* state) {
    std::istringstream in(text);
    std::string line;
    std::map<std::string, std::string> fields;
    if (!std::getline(in, line) || line != "liukai-install-state-v1") return false;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const size_t equals = line.find('=');
        if (equals == line.npos || !fields.emplace(line.substr(0, equals), line.substr(equals + 1)).second)
            return false;
    }
    *state = {fields["current"], fields["cli_sha256"], fields["branding_sha256"]};
    return fields["owner"] == owner && fields.size() == 4 && safe_label(state->version) &&
        valid_hash(state->cli_hash) && valid_hash(state->branding_hash);
}

/** 交易暫存目錄只能有這些項目，發現其他內容時一律不清除；exact_types 另外要求每一項是目錄或檔案都符合。 */
inline bool known_transaction_inventory(const fs::path& transaction, bool exact_types = false) {
    const fs::path version = "version";
    std::map<fs::path, bool> directories = {{version, true}, {version / "x64", true}, {version / "x86", true}};
    for (const char* name : {".txn-owner", "new-cli", "new-branding", "old-cli", "old-branding", "old-state",
                             "new-state", "new-owner", "version/.liukai-version-owner",
                             "version/package-manifest.json"})
        directories.emplace(name, false);
    for (const auto& name : arch_files()) {
        directories.emplace(version / "x64" / name, false);
        directories.emplace(version / "x86" / name, false);
    }
    std::error_code error;
    for (fs::recursive_directory_iterator it(transaction, error), end; !error && it != end; it.increment(error)) {
        const auto known = directories.find(it->path().lexically_relative(transaction));
        if (reparse(it->path()) || known == directories.end() ||
            ((exact_types || it.depth() == 2) && it->is_directory(error) != known->second))
            return false;
    }
    return !error;
}
inline bool safe_remove_tree(const fs::path& root, const fs::path& target, const std::string& marker_name,
                             const std::string& marker_value) {
    const fs::path parent = fs::absolute(target).lexically_normal().parent_path();
    const fs::path base = fs::absolute(root).lexically_normal();
    return is_within(root, target) && (parent == base || parent == base / "versions") &&
        read_text(target / marker_name) == marker_value && remove_tree_no_reparse(target);
}
inline bool copy_verified(const fs::path& source, const fs::path& destination, const Row& expected,
                          const std::string& relative, const DeploymentFaults* faults) {
    if (sha256_file(source) != expected.hash || reparse(source) || reparse(destination.parent_path())) return false;
    const auto input = win32::open_file(source, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
    if (!input) return false;
    auto output = storage::create_new(destination);
    std::string buffer(128 * 1024, '\0');
    uint64_t total = 0;
    for (size_t chunk = 1; output; ++chunk) {
        DWORD count = 0;
        if (!ReadFile(input.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) return false;
        if (!count) break;
        if (win32::write_all(output.get(), {buffer.data(), count}) != ERROR_SUCCESS) return false;
        total += count;
        if (faults && faults->after_copy_chunk && !faults->after_copy_chunk(relative, chunk)) return false;
    }
    if (!output || !FlushFileBuffers(output.get())) return false;
    output.reset();
    return total == expected.bytes && sha256_file(source) == expected.hash &&
        sha256_file(destination) == expected.hash &&
        (!faults || !faults->after_copy_verified || faults->after_copy_verified(relative, destination));
}
/** published 只在確實換名後才成為 true，即使之後的掛鉤回報失敗。 */
inline bool rename_checked(const fs::path& from, const fs::path& to, const std::string& relative = {},
                           const DeploymentFaults* faults = nullptr, bool* published = nullptr,
                           const std::string& expected_source_hash = {}) {
    if (faults && faults->before_rename && !faults->before_rename(relative, from, to)) return false;
    // 掛鉤可以模擬同時寫入的程式，因此換名前一刻再次確認暫存內容。
    if (!expected_source_hash.empty() && sha256_file(from) != expected_source_hash) return false;
    if (reparse(from) || reparse(from.parent_path()) || reparse(to) || reparse(to.parent_path()) || fs::exists(to))
        return false;
    std::error_code error;
    fs::rename(from, to, error);
    if (error) return false;
    if (published) *published = true;
    return !faults || !faults->after_rename || faults->after_rename(relative, to);
}
inline bool remove_path(const fs::path& path) {
    std::error_code error;
    fs::remove(path, error);
    return !error;
}
inline bool make_directories(const fs::path& path) {
    std::error_code error;
    fs::create_directories(path, error);
    return !error;
}
inline void locate(const fs::path& root, const std::string& version, bool has_x86, DeploymentSnapshot* out) {
    const fs::path version_root = root / "versions" / version;
    out->version = version;
    out->has_x86 = has_x86;
    out->x64_dll = version_root / "x64" / "BoshiamyTsf.dll";
    if (has_x86) out->x86_dll = version_root / "x86" / "BoshiamyTsf.dll";
    out->branding_dll = root / "shared" / "branding.dll";
    out->installer_cli = root / "LiuKaiInstaller.exe";
}
} // namespace detail

class PreparedDeployment;
class FileDeployment {
public:
    // 讀取目前部署的狀態，供呼叫端填入 expected_old_*。這不是鎖；prepare() 與 apply() 都會重新檢查整個套件與安裝目錄。
    static HRESULT inspect(const fs::path& install_root, const std::string& owner, DeploymentSnapshot* out);
    static HRESULT prepare(const DeploymentRequest& request, std::unique_ptr<PreparedDeployment>* out);
};

class PreparedDeployment {
    friend class FileDeployment;

    /** 一個會被換掉的檔案；changed 代表目前位置上的是本次發布的內容。 */
    struct Published {
        fs::path live;
        fs::path backup;
        std::string old_hash;
        std::string new_hash;
        bool changed = false;
        bool moved = false;

        bool undo() {
            const auto holds = [&](const std::string& hash) { return storage::sha256_file(live) == hash; };
            if (!moved && !fs::exists(backup)) {
                if (!changed) return true;
                changed = !fs::exists(live) || !holds(new_hash) || !detail::remove_path(live);
                return !changed;
            }
            bool restored = true;
            if (fs::exists(live)) {
                if (changed && holds(new_hash)) restored = detail::remove_path(live);
                else restored = holds(old_hash);
            }
            if (!fs::exists(live) && fs::exists(backup)) restored = detail::rename_checked(backup, live) && restored;
            if (fs::exists(live) && holds(old_hash)) {
                changed = false;
                moved = false;
            }
            return restored;
        }
    };

    DeploymentRequest request_;
    detail::Package package_;
    DeploymentPaths paths_;
    fs::path txn_;
    std::string token_;
    Published cli_;
    Published branding_;
    Published state_;
    bool fresh_ = false;
    bool applied_ = false;
    bool recovery_pending_ = false;
    bool finished_ = false;
    bool created_version_ = false;
    bool no_op_ = false;
    bool owner_created_ = false;

    PreparedDeployment(const DeploymentRequest& request, detail::Package package)
        : request_(request), package_(std::move(package)) {
        const fs::path& root = request_.install_root;
        detail::locate(root, package_.version, package_.has_x86, &paths_);
        paths_.manifest_sha256 = package_.manifest_sha256;
        paths_.installer_cli_sha256 = package_.cli_hash;
        paths_.branding_sha256 = package_.branding_hash;
        paths_.version_root = root / "versions" / package_.version;
        cli_.live = paths_.installer_cli;
        cli_.new_hash = package_.cli_hash;
        branding_.live = paths_.branding_dll;
        branding_.new_hash = package_.branding_hash;
        state_.live = root / ".liukai-install-state";
        state_.new_hash = detail::sha256_bytes(new_state());
    }
    std::string new_state() const {
        return detail::state_contents(request_.owner, package_.version, package_.cli_hash, package_.branding_hash);
    }
    std::string transaction_owner() const { return request_.owner + "\n" + token_ + "\n"; }
    bool owned() const {
        return detail::read_text(request_.install_root / ".liukai-owner") == detail::owner_contents(request_.owner);
    }
    HRESULT clean_txn() {
        if (txn_.empty() || !fs::exists(txn_)) return S_OK;
        const bool removed = detail::known_transaction_inventory(txn_) &&
            detail::safe_remove_tree(request_.install_root, txn_, ".txn-owner", transaction_owner());
        return removed ? S_OK : E_ACCESSDENIED;
    }
    HRESULT undo_applied() {
        const fs::path& root = request_.install_root;
        bool restored = state_.undo();
        restored = cli_.undo() && restored;
        restored = branding_.undo() && restored;
        if (created_version_ && fs::exists(paths_.version_root)) {
            const std::string marker = detail::version_owner_contents(request_.owner, package_.version);
            created_version_ =
                !detail::validate_installed_version(paths_.version_root, request_.owner, package_.version) ||
                !detail::safe_remove_tree(root, paths_.version_root, ".liukai-version-owner", marker);
            restored = restored && !created_version_;
        }
        if (owner_created_ && fs::exists(root / ".liukai-owner")) {
            owner_created_ = !owned() || !detail::remove_path(root / ".liukai-owner");
            restored = restored && !owner_created_;
        }
        for (const char* name : {"shared", "versions"}) {
            std::error_code error;
            const bool empty = fs::is_directory(root / name) && fs::is_empty(root / name, error);
            if (error || (empty && !detail::remove_path(root / name))) restored = false;
        }
        // 任何一項狀態不符而拒絕清理時，保留備份與暫存目錄。
        if (!restored) return E_ACCESSDENIED;
        const HRESULT cleaned = clean_txn();
        if (FAILED(cleaned)) return cleaned;
        if (fresh_ && fs::is_directory(root) && !detail::remove_path(root)) return E_ACCESSDENIED;
        applied_ = false;
        return S_OK;
    }
    HRESULT abort_apply(HRESULT cause) {
        HRESULT cleanup = E_ACCESSDENIED;
        try {
            cleanup = undo_applied();
        } catch (...) {
        }
        recovery_pending_ = FAILED(cleanup);
        return recovery_pending_ ? cleanup : cause;
    }

    /** 確認舊狀態並建立交易暫存目錄；失敗時沒有留下任何東西。 */
    HRESULT begin() {
        const fs::path& root = request_.install_root;
        // 改動前一刻重新讀取套件與整個安裝目錄。
        std::unique_ptr<PreparedDeployment> rechecked;
        const HRESULT preflight = FileDeployment::prepare(request_, &rechecked);
        if (FAILED(preflight)) return preflight;
        if (rechecked->package_.manifest_sha256 != package_.manifest_sha256) return storage::conflict;
        const detail::InstallState target{package_.version, package_.cli_hash, package_.branding_hash};
        fresh_ = !fs::exists(root);
        // 呼叫端指定的舊狀態就是目前安裝的內容，而且版本目錄與套件完全相同：視為重試，不建立暫存目錄也不重新發布，
        // 但仍讓外層記錄一次沒有改動的 TSF 交易與提交。
        no_op_ = !fresh_ && target.expected_by(request_) &&
            detail::sha256_file(paths_.version_root / "package-manifest.json") == package_.manifest_sha256 &&
            detail::validate_installed_version(paths_.version_root, request_.owner, package_.version);
        if (no_op_) return S_OK;
        std::error_code error;
        detail::InstallState old;
        if (fresh_) {
            if (!old.expected_by(request_)) return storage::conflict;
            if (!fs::create_directory(root, error)) return E_ACCESSDENIED;
        } else {
            if (!fs::is_directory(root) || !owned()) return E_ACCESSDENIED;
            const std::string text = detail::read_text(state_.live);
            if (!detail::parse_state(text, request_.owner, &old) || !old.expected_by(request_) ||
                !old.matches_files(root))
                return storage::conflict;
            state_.old_hash = detail::sha256_bytes(text);
        }
        cli_.old_hash = old.cli_hash;
        branding_.old_hash = old.branding_hash;
        GUID id{};
        if (token_.empty() && CoCreateGuid(&id) == S_OK) token_ = storage::hex(storage::bytes_of(id));
        txn_ = root / (".txn-" + token_);
        if (!token_.empty() && fs::create_directory(txn_, error)) {
            cli_.backup = txn_ / "old-cli";
            branding_.backup = txn_ / "old-branding";
            state_.backup = txn_ / "old-state";
            return S_OK;
        }
        if (fresh_) fs::remove(root, error);
        return token_.empty() ? E_FAIL : HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    }
    bool copy(const std::string& relative, const fs::path& destination, const detail::Row& row, const char* label) {
        return detail::copy_verified(request_.package_root / relative, destination, row, label, request_.faults);
    }
    bool replace(const fs::path& staged, Published* file, const std::string& label) {
        if (fs::exists(file->live) &&
            (storage::sha256_file(file->live) != file->old_hash ||
             !detail::rename_checked(file->live, file->backup, "backup-" + label, request_.faults)))
            return false;
        if (detail::rename_checked(staged, file->live, label, request_.faults, &file->changed, file->new_hash))
            return storage::sha256_file(file->live) == file->new_hash;
        // 發布後才失敗可能代表其他程式改了目標：保留備份與暫存目錄，由 undo_applied() 依發布紀錄與目前雜湊決定。
        if (!file->changed && fs::exists(file->backup)) detail::rename_checked(file->backup, file->live);
        return false;
    }
    HRESULT publish() {
        const fs::path& root = request_.install_root;
        const fs::path stage = txn_ / "version";
        const auto same_manifest = [&](const fs::path& path) {
            return storage::sha256_file(path) == package_.manifest_sha256;
        };
        const fs::path manifest = request_.package_root / "manifest.json";
        const std::string marker = detail::version_owner_contents(request_.owner, package_.version);
        if (!detail::write_text_new(txn_ / ".txn-owner", transaction_owner())) return E_FAIL;
        for (const auto& arch : package_.architectures())
            if (!detail::make_directories(stage / arch)) return E_FAIL;
        if (!detail::write_text_new(stage / ".liukai-version-owner", marker)) return E_FAIL;
        for (const auto& arch : package_.architectures()) {
            for (const auto& name : detail::arch_files()) {
                const std::string relative = detail::version_prefix(package_.version, arch) + name;
                if (!same_manifest(manifest)) return storage::conflict;
                if (!copy(relative, stage / arch / name, package_.files.at(relative), relative.c_str())) return E_FAIL;
            }
        }
        if (!same_manifest(manifest)) return storage::conflict;
        if (!copy("manifest.json", stage / "package-manifest.json", {package_.manifest_sha256, fs::file_size(manifest)},
                  "package-manifest.json"))
            return E_FAIL;
        if (!same_manifest(manifest) || !same_manifest(stage / "package-manifest.json")) return storage::conflict;
        if (!detail::validate_installed_version(stage, request_.owner, package_.version))
            return HRESULT_FROM_WIN32(ERROR_CRC);
        for (const auto& [relative, staged] : {std::pair("LiuKaiInstaller.exe", "new-cli"),
                                               std::pair("shared/branding.dll", "new-branding")})
            if (!copy(relative, txn_ / staged, package_.files.at(relative), relative)) return E_FAIL;
        if (!detail::make_directories(root / "versions") || !detail::make_directories(root / "shared")) return E_FAIL;
        if (fs::exists(paths_.version_root)) return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        // 換名成功就立刻記錄擁有權，之後的失敗才能移除這個版本目錄；若它已被外部改動，復原時會拒絕移除並保留證據。
        if (!detail::rename_checked(stage, paths_.version_root, "version-root", request_.faults, &created_version_) ||
            !replace(txn_ / "new-cli", &cli_, "installer-cli") ||
            !replace(txn_ / "new-branding", &branding_, "branding"))
            return E_FAIL;
        if (fs::exists(state_.live) == fresh_) return storage::conflict;
        if (!fresh_) {
            if (storage::sha256_file(state_.live) != state_.old_hash || !owned()) return storage::conflict;
            state_.moved = detail::rename_checked(state_.live, state_.backup, "backup-state", request_.faults);
            if (!state_.moved) return E_FAIL;
        }
        state_.changed = detail::write_text_new(txn_ / "new-state", new_state()) &&
            detail::rename_checked(txn_ / "new-state", state_.live, "install-state", request_.faults);
        if (!state_.changed) return E_FAIL;
        if (!fresh_) return S_OK;
        owner_created_ = detail::write_text_new(txn_ / "new-owner", detail::owner_contents(request_.owner)) &&
            detail::rename_checked(txn_ / "new-owner", root / ".liukai-owner", "install-owner", request_.faults);
        return owner_created_ ? S_OK : E_FAIL;
    }

public:
    const DeploymentPaths& paths() const { return paths_; }
    HRESULT bind_transaction_token(const std::string& token) {
        if (applied_ || recovery_pending_ || finished_ || !token_.empty() || !detail::safe_label(token))
            return E_INVALIDARG;
        token_ = token;
        return S_OK;
    }
    HRESULT apply() {
        if (applied_ || recovery_pending_ || finished_) return E_UNEXPECTED;
        try {
            HRESULT status = begin();
            if (FAILED(status)) return status;
            if (!no_op_) status = publish();
            if (FAILED(status)) return abort_apply(status);
            applied_ = true;
            return S_OK;
        } catch (...) {
            return abort_apply(E_FAIL);
        }
    }
    HRESULT rollback() {
        if ((!applied_ && !recovery_pending_) || finished_) return E_UNEXPECTED;
        const HRESULT status = no_op_ ? S_OK : undo_applied();
        if (FAILED(status)) return status;
        recovery_pending_ = false;
        finished_ = true;
        return S_OK;
    }
    HRESULT finalize() {
        if (!applied_ || finished_) return E_UNEXPECTED;
        const HRESULT status = no_op_ ? S_OK : clean_txn();
        finished_ = SUCCEEDED(status);
        return status;
    }
};

inline HRESULT FileDeployment::prepare(const DeploymentRequest& request, std::unique_ptr<PreparedDeployment>* out) {
    if (!out) return E_POINTER;
    out->reset();
    const fs::path& root = request.install_root;
    const fs::path parent = root.parent_path();
    detail::Package package;
    detail::InstallState state;
    if (!detail::safe_label(request.owner)) return E_INVALIDARG;
    if (!detail::parse_package(request.package_root, &package)) return storage::invalid_data;
    if ((request.include_machine_com_x64 && package.has_x86) || !detail::absolute_no_reparse(root, false) ||
        detail::is_within(request.package_root, root) || detail::is_within(root, request.package_root))
        return E_INVALIDARG;
    if (!fs::is_directory(parent) || detail::reparse(parent)) return HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
    if (fs::exists(root)) {
        if (!fs::is_directory(root) ||
            detail::read_text(root / ".liukai-owner") != detail::owner_contents(request.owner) ||
            !detail::parse_state(detail::read_text(root / ".liukai-install-state"), request.owner, &state))
            return E_ACCESSDENIED;
        if (!state.expected_by(request) || !state.matches_files(root)) return storage::conflict;
        // 既有內容必須全部認得；不接手未知的檔案或目錄。
        if (!detail::contains_exactly(root, {".liukai-owner", ".liukai-install-state", "LiuKaiInstaller.exe",
                                             "shared", "versions"}) ||
            !detail::contains_exactly(root / "shared", {"branding.dll"}))
            return E_ACCESSDENIED;
        bool current_seen = false;
        std::error_code error;
        for (fs::directory_iterator it(root / "versions", error), end; !error && it != end; it.increment(error)) {
            const std::string label = it->path().filename().string();
            if (!detail::validate_installed_version(it->path(), request.owner, label)) return E_ACCESSDENIED;
            current_seen = current_seen || label == state.version;
        }
        if (error || !current_seen) return E_ACCESSDENIED;
    } else if (!state.expected_by(request)) {
        return storage::conflict;
    }
    out->reset(new PreparedDeployment(request, std::move(package)));
    return S_OK;
}

inline HRESULT FileDeployment::inspect(const fs::path& root, const std::string& owner, DeploymentSnapshot* out) {
    if (!out) return E_POINTER;
    *out = {};
    detail::InstallState state;
    bool has_x86 = false;
    if (!detail::safe_label(owner) || !detail::absolute_no_reparse(root, true) || !fs::is_directory(root))
        return E_INVALIDARG;
    if (detail::read_text(root / ".liukai-owner") != detail::owner_contents(owner)) return E_ACCESSDENIED;
    if (!detail::parse_state(detail::read_text(root / ".liukai-install-state"), owner, &state))
        return storage::invalid_data;
    const fs::path version_root = root / "versions" / state.version;
    if (!state.matches_files(root) ||
        !detail::validate_installed_version(version_root, owner, state.version, &has_x86))
        return storage::conflict;
    const std::string manifest = detail::sha256_file(version_root / "package-manifest.json");
    if (manifest.empty()) return storage::invalid_data;
    detail::locate(root, state.version, has_x86, out);
    out->manifest_sha256 = manifest;
    out->installer_cli_sha256 = state.cli_hash;
    out->branding_sha256 = state.branding_hash;
    return S_OK;
}
} // namespace boshiamy::installer::files
