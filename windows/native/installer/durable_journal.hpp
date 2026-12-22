#pragma once

// 可在當機後復原的交易日誌：每筆紀錄以 SHA-256 串接前一筆，更新時整檔換置。
#include "storage.hpp"
#include <atomic>
#include <cstring>
#include <functional>
#include <utility>

namespace boshiamy::installer::durable_journal {
namespace fs = std::filesystem;
enum class FaultPoint { after_partial_write, before_flush, after_flush_before_replace, before_replace };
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

/** 欄位順序只由 fields() 定義一次，寫入與讀取共用；整數為 little-endian，與 Windows 的記憶體排列相同。 */
struct Writer {
    std::string out;
    bool ok = true;

    template <typename T> void number(const T& value) { out.append(storage::bytes_of(value)); }
    void text(std::string_view value) {
        number(static_cast<uint32_t>(value.size()));
        out.append(value);
    }
    void path(const std::wstring& value) {
        const std::string bytes = win32::to_utf8(value);
        ok = ok && bytes.empty() == value.empty();
        text(bytes);
    }
};
/** 任何一次超界之後，後續讀取全部失敗。 */
struct Reader {
    std::string_view in;
    size_t at = 0;
    bool ok = true;

    std::string_view bytes(size_t size) {
        ok = ok && size <= in.size() - at;
        const auto found = in.substr(at, ok ? size : 0);
        at += found.size();
        return found;
    }
    std::string_view counted(size_t maximum) {
        uint32_t size = 0;
        number(size);
        ok = ok && size <= maximum;
        return bytes(size);
    }
    template <typename T> void number(T& value) {
        const auto raw = bytes(sizeof(value));
        std::memcpy(&value, raw.data(), raw.size());
    }
    void number(bool& value) {
        uint8_t raw = 0;
        number(raw);
        ok = ok && raw <= 1;
        value = raw != 0;
    }
    void text(std::string& value) { value = counted(128); }
    void path(std::wstring& value) { value = win32::to_wide(counted(32768)); }
    bool done() const { return ok && at == in.size(); }
};

inline bool machine_com_scope(const Identity& id) { return id.schema_version == 3; }
inline const wchar_t* ledger_namespace(bool machine_com_x64) {
    return machine_com_x64 ? L".liukai-installer-ledger-machine-com-x64" : L".liukai-installer-ledger";
}
inline const wchar_t* ledger_namespace(const Identity& id) { return ledger_namespace(machine_com_scope(id)); }
inline fs::path storage_root(const Identity& id) { return id.schema_version == 1 ? id.install_root : id.storage_root; }

inline bool valid_identity(const Identity& id) {
    if (id.schema_version < 1 || id.schema_version > 3 || !safe_token(id.owner) || !safe_token(id.token) ||
        !safe_token(id.package_version) || !valid_hash(id.package_manifest_sha256) ||
        !fs::path(id.install_root).is_absolute())
        return false;
    if (id.schema_version == 1) return id.storage_root.empty();
    const fs::path parent = fs::path(id.install_root).lexically_normal().parent_path();
    return fs::path(id.storage_root).is_absolute() &&
        same_path(id.storage_root, parent / ledger_namespace(id) / id.owner / id.token);
}

inline bool same_identity(const Identity& a, const Identity& b) {
    return a.schema_version == b.schema_version && a.owner == b.owner && a.token == b.token &&
        same_path(a.install_root, b.install_root) && same_path(a.storage_root, b.storage_root) &&
        a.package_version == b.package_version && a.package_manifest_sha256 == b.package_manifest_sha256;
}

/** 綁定身分的檔案位置，以及每次存取前的檢查。日誌與快照共用。 */
struct Location {
    fs::path path;
    Identity identity;
    fs::path root;
    DWORD lock_timeout_ms;

    bool safe() const {
        const fs::path expected = storage_root(identity);
        if (expected.empty() || (!root.empty() && !same_path(root, expected)) || !path.is_absolute() ||
            !same_path(path.parent_path(), expected) || !storage::plain_directory_chain(expected))
            return false;
        const fs::path install = fs::path(identity.install_root).lexically_normal();
        if (identity.schema_version >= 2 &&
            (same_path(install, expected) || same_path(install.parent_path(), expected) ||
             !storage::plain_directory_chain(install, storage::MissingDirectory::allow_last)))
            return false;
        return path.has_filename() &&
            (storage::missing(path) || !(GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT));
    }
};

/** 作業期間擋住 ledger 目錄改名或刪除，並排除同時操作同一檔案的行程。 */
class PathGuard {
public:
    explicit PathGuard(const Location& location)
        : directory_(win32::open_file(location.root, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT)) {
        if (!directory_) {
            status_ = win32::last_hresult();
            return;
        }
        // 開著目錄只能擋住目錄本身；子項目仍要靠安裝目錄的 ACL 防止不受信任的程式替換。
        if (!storage::plain_handle(directory_.get(), true)) {
            status_ = E_ACCESSDENIED;
            return;
        }
        std::wstring name = location.path.lexically_normal().wstring();
        CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
        const std::string text = win32::to_utf8(name);
        const std::string hash = storage::sha256_bytes(text);
        if (text.empty() || hash.empty()) return;
        status_ = lock_.emplace(L"Local\\LiuKaiJournal-" + storage::widen_ascii(hash), location.lock_timeout_ms,
                                ERROR_TIMEOUT, S_OK).status();
    }
    HRESULT status() const { return status_; }

private:
    win32::Handle directory_;
    std::optional<storage::NamedLock> lock_;
    HRESULT status_ = E_FAIL;
};

template <typename Codec> void fields(Codec& io, Identity& id) {
    io.number(id.schema_version);
    io.text(id.owner);
    io.text(id.token);
    io.path(id.install_root);
    io.text(id.package_version);
    io.text(id.package_manifest_sha256);
    if (id.schema_version >= 2) io.path(id.storage_root);
}
template <typename Codec> void fields(Codec& io, Event& event) {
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
    Writer io;
    fields(io, id);
    return io.ok ? io.out : std::string{};
}
inline bool read_identity(std::string_view payload, Identity* id) {
    Reader io{payload};
    fields(io, *id);
    return io.done() && valid_identity(*id);
}
inline bool parse_header(const std::string& image, size_t* at, Identity* id, Digest* chain) {
    Reader io{image};
    const bool known = io.bytes(magic.size()) == magic;
    const auto payload = io.counted(max_record_size);
    Digest actual{};
    if (!known || !io.ok || !sha256(io.in.substr(0, io.at), &actual)) return false;
    io.number(*chain);
    *at = io.at;
    return io.ok && actual == *chain && read_identity(payload, id);
}
inline std::string make_header(const Identity& id) {
    const std::string payload = header_payload(id);
    Writer io{std::string(magic)};
    io.text(payload);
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
inline bool advance(Digest* chain, std::string_view payload) {
    return storage::Sha256().add(storage::bytes_of(*chain)).add(payload).finish(chain);
}

/** 尾端損壞時，out 仍保留之前有效的事件。 */
inline HRESULT parse_result(const std::string& image, const Identity& expected, Document* out, Digest* chain) {
    *out = {};
    Reader io{image};
    Identity found;
    if (image.size() > max_journal_size || !parse_header(image, &io.at, &found, chain)) return storage::invalid_data;
    out->identity = found;
    if (!same_identity(found, expected)) return storage::conflict;
    while (!io.done()) {
        const auto payload = io.counted(max_record_size);
        Digest recorded{};
        io.number(recorded);
        if (!io.ok || payload.empty() || out->committed) return storage::invalid_data;
        if (!advance(chain, payload)) return E_FAIL;
        if (*chain != recorded) return HRESULT_FROM_WIN32(ERROR_CRC);
        Event event;
        Reader record{payload};
        fields(record, event);
        if (!record.done() || !valid_event(found, event) || !apply_event(out, event)) return storage::invalid_data;
    }
    return S_OK;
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

/**
 * 寫入並 flush 同目錄的暫存檔，再以換檔發布；失敗時刪除暫存檔，原檔維持不變。
 * expected_old 為換掉前必須仍相同的原檔內容；nullptr 代表檔案必須還不存在。
 */
inline HRESULT write_image(const fs::path& path, const std::string& image, const std::string* expected_old,
                           const FaultInjector* faults) {
    fs::path temp;
    win32::Handle file;
    for (unsigned attempt = 0; attempt < 64 && !file; ++attempt) {
        // 正式檔名可能已接近 MAX_PATH，暫存檔名必須保持很短；CREATE_NEW 加上行程與序號仍能獨占。
        temp = path.parent_path() / (L".lkj-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                     std::to_wstring(temp_counter.fetch_add(1)) + L".tmp");
        file = storage::create_new(temp);
        const DWORD error = GetLastError();
        if (!file && error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return win32::last_hresult();
    }
    if (!file) return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    const auto publish = [&]() -> HRESULT {
        const HRESULT injected = HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
        const bool partial = inject(faults, FaultPoint::after_partial_write);
        const std::string_view content = std::string_view(image).substr(0, partial ? image.size() / 2 : image.npos);
        // HRESULT_FROM_WIN32 是會重複求值的巨集，寫入必須先完成並存下結果。
        const DWORD error = win32::write_all(file.get(), content);
        if (error) return HRESULT_FROM_WIN32(error);
        if (partial || inject(faults, FaultPoint::before_flush)) return injected;
        if (!FlushFileBuffers(file.get())) return win32::last_hresult();
        file.reset();
        if (inject(faults, FaultPoint::after_flush_before_replace) || inject(faults, FaultPoint::before_replace))
            return injected;
        std::string current;
        if (expected_old && !read_file(path, &current)) return win32::last_hresult();
        if (expected_old && current != *expected_old) return storage::conflict;
        const DWORD flags = MOVEFILE_WRITE_THROUGH | (expected_old ? MOVEFILE_REPLACE_EXISTING : 0);
        return MoveFileExW(temp.c_str(), path.c_str(), flags) ? S_OK : win32::last_hresult();
    };
    const HRESULT result = publish();
    file.reset();
    return SUCCEEDED(result) || DeleteFileW(temp.c_str()) ? result : win32::last_hresult();
}
} // namespace detail

class Store {
public:
    Store(fs::path journal_path, Identity identity, const FaultInjector* faults = nullptr,
          DWORD lock_timeout_ms = 30000)
        : Store(std::move(journal_path), identity, detail::storage_root(identity), faults, lock_timeout_ms) {}
    Store(fs::path journal_path, Identity identity, fs::path storage_root, const FaultInjector* faults = nullptr,
          DWORD lock_timeout_ms = 30000)
        : location_{std::move(journal_path), std::move(identity), std::move(storage_root), lock_timeout_ms},
          faults_(faults) {}

    HRESULT create() {
        if (!detail::valid_identity(location_.identity) || !location_.safe()) return E_INVALIDARG;
        const detail::PathGuard guard(location_);
        if (FAILED(guard.status())) return guard.status();
        const std::string image = detail::make_header(location_.identity);
        return image.empty() ? E_FAIL : detail::write_image(location_.path, image, nullptr, faults_);
    }
    HRESULT read(const Identity& expected, Document* out) const {
        if (!out) return E_POINTER;
        *out = {};
        if (!location_.safe()) return E_ACCESSDENIED;
        if (!detail::valid_identity(expected)) return E_INVALIDARG;
        const detail::PathGuard guard(location_);
        if (FAILED(guard.status())) return guard.status();
        std::string image;
        detail::Digest chain{};
        if (!detail::read_file(location_.path, &image)) return win32::last_hresult();
        return detail::parse_result(image, expected, out, &chain);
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
        return append(event, nullptr);
    }
    HRESULT append_commit(const std::string& final_fingerprint) {
        Event event;
        event.kind = Event::Kind::commit;
        event.commit_fingerprint = final_fingerprint;
        return append(event, nullptr);
    }

private:
    detail::Location location_;
    const FaultInjector* faults_;

    HRESULT append(Event event, uint64_t* assigned_sequence) {
        const Identity& id = location_.identity;
        if (!detail::valid_identity(id) || !detail::valid_event(id, event) || !location_.safe()) return E_INVALIDARG;
        const detail::PathGuard guard(location_);
        if (FAILED(guard.status())) return guard.status();
        std::string image;
        if (!detail::read_file(location_.path, &image)) return win32::last_hresult();
        Document document;
        detail::Digest chain{};
        const HRESULT loaded = detail::parse_result(image, id, &document, &chain);
        if (FAILED(loaded)) return loaded;
        event.intent.sequence = document.last_complete_sequence + 1;
        if (!detail::accepts(document, event)) return storage::uncertain;
        detail::Writer payload;
        detail::fields(payload, event);
        if (!detail::advance(&chain, payload.out)) return E_FAIL;
        detail::Writer io{image};
        io.text(payload.out);
        io.number(chain);
        if (io.out.size() > detail::max_journal_size) return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
        const HRESULT written = detail::write_image(location_.path, io.out, &image, faults_);
        if (SUCCEEDED(written) && assigned_sequence) *assigned_sequence = event.intent.sequence;
        return written;
    }
};
} // namespace boshiamy::installer::durable_journal
