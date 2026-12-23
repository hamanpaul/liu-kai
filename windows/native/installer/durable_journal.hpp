#pragma once

// 可在當機後復原的交易日誌：每筆紀錄以 SHA-256 串接前一筆，更新時整檔換置。
#include "storage.hpp"
#include <atomic>
#include <functional>
#include <utility>

namespace boshiamy::installer::durable_journal {
namespace fs = std::filesystem;
/** 測試注入失敗的位置；最後兩個只有快照使用。 */
enum class FaultPoint {
    after_partial_write, before_flush, after_flush_before_replace, before_replace, after_publish, before_readback
};
struct FaultInjector { std::function<bool(FaultPoint)> fail; };
struct Identity {
    // Schema 1／2 是目前使用者的 COM；schema 3 明確包含 HKLM64。
    uint32_t schema_version = 1;
    std::string owner;
    std::string token;
    std::wstring install_root;
    // 安裝目錄外的專用 ledger；空字串代表舊版放在安裝目錄內的位置。
    std::wstring storage_root;
    std::string package_version;
    std::string package_manifest_sha256;
};
struct Intent {
    uint64_t sequence = 0;
    std::string resource;
    std::string action;
    std::string expected_before_fingerprint;
    std::string desired_fingerprint;
};
struct Observation {
    uint64_t sequence = 0;
    HRESULT operation_status = E_FAIL;
    std::string observed_fingerprint;
    bool mutation_may_have_occurred = false;
};
struct Event {
    enum class Kind : uint8_t { intent = 1, observation = 2, commit = 3 } kind = Kind::intent;
    Intent intent;
    Observation observation;
    std::string commit_fingerprint;
};
/** 讀取失敗時仍保留已驗證的前段紀錄。 */
struct Document {
    Identity identity;
    std::vector<Event> events;
    uint64_t last_complete_sequence = 0;
    bool committed = false;
    bool all_operations_succeeded = true;
};

namespace detail {
using storage::Digest;
using storage::safe_token;
using storage::same_path;
using storage::sha256;
using storage::valid_hash;
constexpr std::string_view magic = "LKJRN001";
constexpr size_t max_journal_size = 16u * 1024u * 1024u;
constexpr size_t max_record_size = 1024u * 1024u;

/**
 * 欄位順序只由 fields() 定義一次，讀寫走同一份；整數為 little-endian，與 Windows 的記憶體排列相同。
 * 任何一次超界或超過上限之後，ok 一直是 false。
 */
struct Codec {
    std::string out;
    std::string_view in;
    size_t at = 0;
    bool reading = false;
    bool ok = true;

    /** 寫入；接在 prefix 後面。 */
    explicit Codec(std::string prefix = {}) : out(std::move(prefix)) {}
    static Codec reader(std::string_view image) {
        Codec io;
        io.in = image;
        io.reading = true;
        return io;
    }

    std::string_view bytes(size_t size) {
        ok = ok && size <= in.size() - at;
        const auto found = in.substr(at, ok ? size : 0);
        at += found.size();
        return found;
    }
    void raw(void* data, size_t size) {
        if (!reading) {
            out.append(static_cast<const char*>(data), size);
            return;
        }
        const auto found = bytes(size);
        std::memcpy(data, found.data(), found.size());
    }
    template <typename T> void number(T& value) { raw(&value, sizeof(value)); }
    void number(bool& value) {
        uint8_t byte = value;
        number(byte);
        ok = ok && byte <= 1;
        value = byte != 0;
    }
    /** 32 位元的元素個數，後面接內容。 */
    template <typename List> void list(List& items, size_t maximum) {
        auto count = static_cast<uint32_t>(items.size());
        number(count);
        const size_t size = count * sizeof(items[0]);
        ok = ok && count <= maximum && (!reading || size <= in.size() - at);
        items.resize(ok ? count : 0);
        raw(items.data(), items.size() * sizeof(items[0]));
    }
    void text(std::string& value) { list(value, 128); }
    void path(std::wstring& value) {
        std::string stored = win32::to_utf8(value);
        ok = ok && stored.empty() == value.empty();
        list(stored, 32768);
        if (reading) value = win32::to_wide(stored);
    }
    bool done() const { return ok && at == in.size(); }
};

inline bool machine_com_scope(const Identity& id) { return id.schema_version == 3; }
inline const wchar_t* ledger_namespace(bool machine_com_x64) {
    return machine_com_x64 ? L".liukai-installer-ledger-machine-com-x64" : L".liukai-installer-ledger";
}
inline const wchar_t* ledger_namespace(const Identity& id) { return ledger_namespace(machine_com_scope(id)); }
/** 同一個安裝目錄與範圍的所有 ledger 所在的目錄。 */
inline fs::path ledger_base(const fs::path& install_root, bool machine_com_x64, const std::string& owner) {
    return install_root.lexically_normal().parent_path() / ledger_namespace(machine_com_x64) / owner;
}
inline fs::path storage_root(const Identity& id) { return id.schema_version == 1 ? id.install_root : id.storage_root; }

inline bool valid_identity(const Identity& id) {
    if (id.schema_version < 1 || id.schema_version > 3 || !safe_token(id.owner) || !safe_token(id.token) ||
        !safe_token(id.package_version) || !valid_hash(id.package_manifest_sha256) ||
        !fs::path(id.install_root).is_absolute())
        return false;
    if (id.schema_version == 1) return id.storage_root.empty();
    return fs::path(id.storage_root).is_absolute() &&
        same_path(id.storage_root, ledger_base(id.install_root, machine_com_scope(id), id.owner) / id.token);
}

inline bool same_identity(const Identity& a, const Identity& b) {
    return a.schema_version == b.schema_version && a.owner == b.owner && a.token == b.token &&
        same_path(a.install_root, b.install_root) && same_path(a.storage_root, b.storage_root) &&
        a.package_version == b.package_version && a.package_manifest_sha256 == b.package_manifest_sha256;
}

inline void fields(Codec& io, Identity& id) {
    io.number(id.schema_version);
    io.text(id.owner);
    io.text(id.token);
    io.path(id.install_root);
    io.text(id.package_version);
    io.text(id.package_manifest_sha256);
    if (id.schema_version >= 2) io.path(id.storage_root);
}
inline void fields(Codec& io, Event& event) {
    io.number(event.kind);
    if (event.kind == Event::Kind::intent) {
        io.number(event.intent.sequence);
        io.text(event.intent.resource);
        io.text(event.intent.action);
        io.text(event.intent.expected_before_fingerprint);
        io.text(event.intent.desired_fingerprint);
    } else if (event.kind == Event::Kind::observation) {
        io.number(event.observation.sequence);
        io.number(event.observation.operation_status);
        io.text(event.observation.observed_fingerprint);
        io.number(event.observation.mutation_may_have_occurred);
    } else {
        io.text(event.commit_fingerprint);
    }
}

inline std::string header_payload(Identity id) {
    Codec io;
    fields(io, id);
    return io.ok ? io.out : std::string{};
}
inline bool read_identity(std::string_view payload, Identity* id) {
    auto io = Codec::reader(payload);
    fields(io, *id);
    return io.done() && valid_identity(*id);
}
inline bool parse_header(const std::string& image, size_t* at, Identity* id, Digest* chain) {
    auto io = Codec::reader(image);
    const bool known = io.bytes(magic.size()) == magic;
    std::string payload;
    io.list(payload, max_record_size);
    Digest actual{};
    if (!known || !io.ok || !sha256(io.in.substr(0, io.at), &actual)) return false;
    io.number(*chain);
    *at = io.at;
    return io.ok && actual == *chain && read_identity(payload, id);
}
inline std::string make_header(const Identity& id) {
    std::string payload = header_payload(id);
    Codec io{std::string(magic)};
    io.list(payload, max_record_size);
    Digest chain{};
    if (payload.empty() || !sha256(io.out, &chain)) return {};
    io.number(chain);
    return io.out;
}

/** 只有 schema 3 的 ledger 可以記錄 HKLM 的 COM 登錄。 */
inline bool valid_event(const Identity& id, const Event& event) {
    const Intent& intent = event.intent;
    if (event.kind == Event::Kind::intent)
        return safe_token(intent.resource) && safe_token(intent.action) &&
            valid_hash(intent.expected_before_fingerprint) && valid_hash(intent.desired_fingerprint) &&
            (intent.resource != "com-machine-x64" || machine_com_scope(id));
    if (event.kind == Event::Kind::observation) return valid_hash(event.observation.observed_fingerprint);
    return event.kind == Event::Kind::commit && valid_hash(event.commit_fingerprint);
}

/** 從 at 開始的兩筆是同一步驟的 intent 與成功的 observation。 */
inline bool closed_step(const Document& document, size_t at, const std::string& resource, const std::string& action) {
    if (at + 1 >= document.events.size()) return false;
    const Event& opened = document.events[at];
    const Event& closed = document.events[at + 1];
    return opened.kind == Event::Kind::intent && opened.intent.resource == resource &&
        opened.intent.action == action && closed.kind == Event::Kind::observation &&
        closed.observation.sequence == opened.intent.sequence && closed.observation.operation_status == S_OK &&
        closed.observation.observed_fingerprint == opened.intent.desired_fingerprint;
}
/** 另外要求改動前與目標的指紋完全符合。 */
inline bool closed_step(const Document& document, size_t at, const Intent& expected) {
    return closed_step(document, at, expected.resource, expected.action) &&
        document.events[at].intent.expected_before_fingerprint == expected.expected_before_fingerprint &&
        document.events[at].intent.desired_fingerprint == expected.desired_fingerprint;
}

/** 事件能否接在目前的紀錄之後：intent 與 observation 成對，提交前必須全部成功且沒有未完成的 intent。 */
inline bool accepts(const Document& document, const Event& event) {
    const bool pending = !document.events.empty() && document.events.back().kind == Event::Kind::intent;
    if (document.committed || pending != (event.kind == Event::Kind::observation)) return false;
    if (pending) return event.observation.sequence == document.events.back().intent.sequence;
    if (event.kind == Event::Kind::intent) return event.intent.sequence == document.last_complete_sequence + 1;
    return document.last_complete_sequence && document.all_operations_succeeded;
}
inline bool apply_event(Document* document, const Event& event) {
    if (!accepts(*document, event)) return false;
    if (event.kind == Event::Kind::observation) {
        const Observation& observation = event.observation;
        if (FAILED(observation.operation_status) ||
            observation.observed_fingerprint != document->events.back().intent.desired_fingerprint)
            document->all_operations_succeeded = false;
        document->last_complete_sequence = observation.sequence;
    }
    document->committed = event.kind == Event::Kind::commit;
    document->events.push_back(event);
    return true;
}

/** 紀錄的雜湊涵蓋前一筆的雜湊。 */
inline bool extend(Digest* chain, std::string_view payload) {
    return storage::Sha256().add(storage::bytes_of(*chain)).add(payload).finish(chain);
}

/** 不符時中止；尾端損壞時，out 仍保留之前有效的事件。 */
inline void parse(const std::string& image, const Identity& expected, Document* out, Digest* chain) {
    auto io = Codec::reader(image);
    Identity found;
    demand_that(image.size() <= max_journal_size && parse_header(image, &io.at, &found, chain), kInvalidData);
    out->identity = found;
    demand_that(same_identity(found, expected), kConflict);
    while (!io.done()) {
        std::string payload;
        Digest recorded{};
        io.list(payload, max_record_size);
        io.number(recorded);
        demand_that(io.ok && !payload.empty() && !out->committed, kInvalidData);
        demand_that(extend(chain, payload), E_FAIL);
        demand_that(*chain == recorded, HRESULT_FROM_WIN32(ERROR_CRC));
        Event event;
        auto record = Codec::reader(payload);
        fields(record, event);
        demand_that(record.done() && valid_event(found, event) && apply_event(out, event), kInvalidData);
    }
}

/** 失敗時錯誤碼在 GetLastError。 */
inline bool read_file(const fs::path& path, std::string* out) {
    const auto file = win32::open_file(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING,
                                       FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT);
    if (!file) return false;
    if (!storage::plain_handle(file.get(), false)) {
        SetLastError(ERROR_ACCESS_DENIED);
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || static_cast<uint64_t>(size.QuadPart) > max_journal_size) return false;
    out->resize(static_cast<size_t>(size.QuadPart));
    const DWORD error = win32::read_exact(file.get(), out->data(), out->size());
    if (error) SetLastError(error);
    return !error;
}

inline std::atomic<uint64_t> temp_counter{0};
inline bool inject(const FaultInjector* faults, FaultPoint point) {
    try {
        return faults && faults->fail && faults->fail(point);
    } catch (...) {
        return true;
    }
}

/** 綁定身分的 ledger 檔案；日誌與快照共用每次存取前的位置檢查、獨占與換檔。 */
class LedgerFile {
public:
    LedgerFile(fs::path path, Identity identity, const FaultInjector* faults = nullptr, DWORD lock_timeout_ms = 30000)
        : LedgerFile(std::move(path), identity, storage_root(identity), faults, lock_timeout_ms) {}
    LedgerFile(fs::path path, Identity identity, fs::path root, const FaultInjector* faults = nullptr,
               DWORD lock_timeout_ms = 30000)
        : path_(std::move(path)), identity_(std::move(identity)), root_(std::move(root)), faults_(faults),
          lock_timeout_ms_(lock_timeout_ms) {}

protected:
    const fs::path path_;
    const Identity identity_;
    const fs::path root_;
    const FaultInjector* const faults_;
    const DWORD lock_timeout_ms_;

    /** 作業期間擋住 ledger 目錄改名或刪除，並排除同時操作同一檔案的行程。位置不安全時傳回 unsafe。 */
    template <class Body> HRESULT exclusively(const Identity& checked, HRESULT unsafe, Body&& body) const {
        return attempt([&] {
            demand_that(safe(), unsafe);
            demand_that(valid_identity(checked), E_INVALIDARG);
            const auto directory = win32::open_file(root_, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                    OPEN_EXISTING,
                                                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
            demand_api(directory != nullptr);
            // 開著目錄只能擋住目錄本身；子項目仍要靠安裝目錄的 ACL 防止不受信任的程式替換。
            demand_that(storage::plain_handle(directory.get(), true), E_ACCESSDENIED);
            std::wstring name = path_.lexically_normal().wstring();
            CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
            const std::string text = win32::to_utf8(name);
            const std::string hash = storage::sha256_bytes(text);
            demand_that(!text.empty() && !hash.empty(), E_FAIL);
            const storage::NamedLock lock(L"Local\\LiuKaiJournal-" + storage::widen_ascii(hash), lock_timeout_ms_);
            body();
        });
    }
    std::string contents() const {
        std::string image;
        demand_api(read_file(path_, &image));
        return image;
    }
    /**
     * 寫入並 flush 同目錄的暫存檔，再以換檔發布；失敗時刪除暫存檔，原檔維持不變。
     * expected_old 為換掉前必須仍相同的原檔內容；nullptr 代表檔案必須還不存在。
     */
    void publish(const std::string& image, const std::string* expected_old = nullptr) const {
        fs::path temp;
        win32::Handle file;
        for (unsigned tries = 0; tries < 64 && !file; ++tries) {
            // 正式檔名可能已接近 MAX_PATH，暫存檔名必須保持很短；CREATE_NEW 加上行程與序號仍能獨占。
            temp = path_.parent_path() / (L".lkj-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                          std::to_wstring(temp_counter.fetch_add(1)) + L".tmp");
            file = storage::create_new(temp);
            const DWORD error = GetLastError();
            demand_api(file || error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS);
        }
        demand_that(file != nullptr, HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS));
        const HRESULT result = attempt([&] {
            const auto reach = [&](FaultPoint point) {
                demand_that(!inject(faults_, point), HRESULT_FROM_WIN32(ERROR_WRITE_FAULT));
            };
            const bool partial = inject(faults_, FaultPoint::after_partial_write);
            const std::string_view content(image.data(), partial ? image.size() / 2 : image.size());
            demand_win32(win32::write_all(file.get(), content));
            demand_that(!partial, HRESULT_FROM_WIN32(ERROR_WRITE_FAULT));
            reach(FaultPoint::before_flush);
            demand_api(FlushFileBuffers(file.get()));
            file.reset();
            reach(FaultPoint::after_flush_before_replace);
            reach(FaultPoint::before_replace);
            demand_that(!expected_old || contents() == *expected_old, kConflict);
            const DWORD flags = MOVEFILE_WRITE_THROUGH | (expected_old ? MOVEFILE_REPLACE_EXISTING : 0);
            demand_api(MoveFileExW(temp.c_str(), path_.c_str(), flags));
        });
        file.reset();
        demand_api(result == S_OK || DeleteFileW(temp.c_str()));
        demand(result);
    }

private:
    bool safe() const {
        const fs::path expected = storage_root(identity_);
        if (expected.empty() || (!root_.empty() && !same_path(root_, expected)) || !path_.is_absolute() ||
            !same_path(path_.parent_path(), expected) || !storage::plain_directory_chain(expected))
            return false;
        const fs::path install = fs::path(identity_.install_root).lexically_normal();
        if (identity_.schema_version >= 2 &&
            (same_path(install, expected) || same_path(install.parent_path(), expected) ||
             !storage::plain_directory_chain(install, storage::MissingDirectory::allow_last)))
            return false;
        return path_.has_filename() &&
            (storage::missing(path_) || !(GetFileAttributesW(path_.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT));
    }
};
} // namespace detail

class Store : detail::LedgerFile {
public:
    using LedgerFile::LedgerFile;

    HRESULT create() {
        return exclusively(identity_, E_INVALIDARG, [&] {
            const std::string image = detail::make_header(identity_);
            demand_that(!image.empty(), E_FAIL);
            publish(image);
        });
    }
    HRESULT read(const Identity& expected, Document* out) const {
        if (!out) return E_POINTER;
        *out = {};
        return exclusively(expected, E_ACCESSDENIED, [&] {
            detail::Digest chain{};
            detail::parse(contents(), expected, out, &chain);
        });
    }
    HRESULT append_intent(const std::string& resource, const std::string& action, const std::string& before,
                          const std::string& desired, uint64_t* sequence) {
        if (!sequence) return E_POINTER;
        *sequence = 0;
        Event event;
        event.intent = {0, resource, action, before, desired};
        return append(event, sequence);
    }
    HRESULT append_observation(uint64_t sequence, HRESULT operation_status, const std::string& observed,
                               bool may_mutate) {
        Event event;
        event.kind = Event::Kind::observation;
        event.observation = {sequence, operation_status, observed, may_mutate};
        return append(event);
    }
    HRESULT append_commit(const std::string& final_fingerprint) {
        Event event;
        event.kind = Event::Kind::commit;
        event.commit_fingerprint = final_fingerprint;
        return append(event);
    }

private:
    HRESULT append(Event event, uint64_t* assigned_sequence = nullptr) {
        if (!detail::valid_event(identity_, event)) return E_INVALIDARG;
        return exclusively(identity_, E_INVALIDARG, [&] {
            const std::string image = contents();
            Document document;
            detail::Digest chain{};
            detail::parse(image, identity_, &document, &chain);
            event.intent.sequence = document.last_complete_sequence + 1;
            demand_that(detail::accepts(document, event), kUncertain);
            detail::Codec payload;
            detail::fields(payload, event);
            demand_that(detail::extend(&chain, payload.out), E_FAIL);
            detail::Codec io{image};
            io.list(payload.out, detail::max_record_size);
            io.number(chain);
            demand_that(io.out.size() <= detail::max_journal_size, HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE));
            publish(io.out, &image);
            if (assigned_sequence) *assigned_sequence = event.intent.sequence;
        });
    }
};
} // namespace boshiamy::installer::durable_journal
