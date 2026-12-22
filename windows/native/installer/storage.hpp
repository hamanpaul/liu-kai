#pragma once

// 安裝程式共用：中止流程、SHA-256、名稱與雜湊格式檢查、路徑檢查、新檔寫入與具名鎖。
#include "../tsf/registration_support.hpp"
#include <bcrypt.h>
#include <array>
#include <climits>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace boshiamy::installer {
// kConflict：實際狀態與預期不符，呼叫端不得繼續改動。kUncertain：紀錄不足以判斷目前狀態。
using namespace setup;

/** 執行 body；demand 中止時傳回它的 HRESULT，其他例外照樣往外丟。 */
template <class Body> HRESULT attempt(Body&& body) {
    try {
        body();
        return S_OK;
    } catch (const Refusal& refusal) {
        return refusal.status;
    }
}
/** 其他例外也不外漏，一律換成 otherwise。 */
template <class Body> HRESULT attempt(HRESULT otherwise, Body&& body) {
    try {
        return attempt(body);
    } catch (...) {
        return otherwise;
    }
}
/** 以 GetLastError 回報錯誤的 API；失敗就中止。 */
inline void demand_api(bool succeeded) {
    if (!succeeded) throw Refusal{win32::last_hresult()};
}
} // namespace boshiamy::installer

namespace boshiamy::installer::storage {
namespace fs = std::filesystem;
using Digest = std::array<uint8_t, 32>;
// wix 的日誌檢查以這些名稱引用相同的狀態。
constexpr HRESULT conflict = kConflict;
constexpr HRESULT uncertain = kUncertain;
constexpr HRESULT invalid_data = kInvalidData;

template <typename T> std::string_view bytes_of(const T& value) {
    return {reinterpret_cast<const char*>(&value), sizeof(value)};
}
inline std::string hex(std::string_view bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    for (const uint8_t byte : bytes) {
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 15]);
    }
    return text;
}

class Sha256 {
public:
    // 不用 BCRYPT_SHA256_ALG_HANDLE：有些建置腳本沒有把 _WIN32_WINNT 設到 Windows 10。
    Sha256()
        : ok_(BCryptOpenAlgorithmProvider(&provider_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
              BCryptCreateHash(provider_, &hash_, nullptr, 0, nullptr, 0, 0) >= 0) {}
    ~Sha256() {
        if (hash_) BCryptDestroyHash(hash_);
        if (provider_) BCryptCloseAlgorithmProvider(provider_, 0);
    }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    Sha256& add(std::string_view data) {
        const auto bytes = reinterpret_cast<PUCHAR>(const_cast<char*>(data.data()));
        ok_ = ok_ && data.size() <= ULONG_MAX &&
            (data.empty() || BCryptHashData(hash_, bytes, static_cast<ULONG>(data.size()), 0) >= 0);
        return *this;
    }
    bool finish(Digest* out) {
        return ok_ && BCryptFinishHash(hash_, out->data(), static_cast<ULONG>(out->size()), 0) >= 0;
    }
    /** 小寫十六進位；失敗時為空字串。 */
    std::string text() {
        Digest digest{};
        return finish(&digest) ? hex(bytes_of(digest)) : std::string{};
    }

private:
    BCRYPT_ALG_HANDLE provider_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    bool ok_;
};

inline bool sha256(std::string_view data, Digest* out) { return Sha256().add(data).finish(out); }
inline std::string sha256_bytes(std::string_view data) { return Sha256().add(data).text(); }

/** 讀不完整個檔案時為空字串。 */
inline std::string sha256_file(const fs::path& path) {
    const auto file = win32::open_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
    Sha256 hash;
    std::string buffer(128 * 1024, '\0');
    DWORD count = 0;
    while (file && ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) {
        if (!count) return hash.text();
        hash.add({buffer.data(), count});
    }
    return {};
}

inline bool lowercase_hex(std::string_view value, size_t size) {
    return value.size() == size && value.find_first_not_of("0123456789abcdef") == value.npos;
}
inline bool valid_hash(std::string_view value) { return lowercase_hex(value, 64); }

/** 可直接當檔名與日誌欄位的 ASCII 名稱。 */
inline bool safe_token(std::string_view value) {
    return !value.empty() && value.size() <= 64 && value.back() != '.' && value.find("..") == value.npos &&
        value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") == value.npos;
}

inline std::wstring widen_ascii(std::string_view value) { return {value.begin(), value.end()}; }

inline bool same_path(const fs::path& left, const fs::path& right) {
    return _wcsicmp(left.lexically_normal().c_str(), right.lexically_normal().c_str()) == 0;
}

inline bool reparse(const fs::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

/** 確定不存在；沒有權限查詢等情況不算。 */
inline bool missing(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

enum class MissingDirectory { refuse, allow_last, create };
/** 逐層確認路徑都是一般目錄，沒有 reparse point 或「..」。 */
inline bool plain_directory_chain(const fs::path& path, MissingDirectory policy = MissingDirectory::refuse) {
    if (!path.is_absolute()) return false;
    fs::path current = path.root_path();
    for (const auto& part : path.relative_path()) {
        if (part.empty() || part == L".") continue;
        if (part == L"..") return false;
        current /= part;
        if (policy != MissingDirectory::refuse && missing(current)) {
            if (policy == MissingDirectory::allow_last) return same_path(current, path);
            if (!CreateDirectoryW(current.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
        }
        if (!win32::plain_directory(current)) return false;
    }
    return true;
}

/** 已開啟的項目不是 reparse point，而且是（或不是）目錄。 */
inline bool plain_handle(HANDLE file, bool directory) {
    FILE_ATTRIBUTE_TAG_INFO tag{};
    return GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof(tag)) &&
        !(tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        !(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == !directory;
}

/** 建立不共享的新檔；同名檔案已存在時失敗。 */
inline win32::Handle create_new(const fs::path& path) {
    return win32::open_file(path, GENERIC_WRITE, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH);
}

/** 持有期間排除其他行程。前一個持有者異常結束時仍可繼續：受保護的檔案每次存取都會重新驗證。 */
class NamedLock {
public:
    NamedLock(const std::wstring& name, DWORD timeout_ms) : mutex_(CreateMutexW(nullptr, FALSE, name.c_str())) {
        const DWORD wait = mutex_ ? WaitForSingleObject(mutex_.get(), timeout_ms) : WAIT_FAILED;
        demand_that(wait != WAIT_TIMEOUT, HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        demand_api(wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED);
    }
    ~NamedLock() { ReleaseMutex(mutex_.get()); }

private:
    win32::Handle mutex_;
};
} // namespace boshiamy::installer::storage
