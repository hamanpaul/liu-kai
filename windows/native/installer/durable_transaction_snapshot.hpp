#pragma once

// 綁定身分的完整狀態快照，與日誌的 intent／observation 紀錄分開存放。
#include "dual_architecture_transaction.hpp"
#include "durable_journal.hpp"

namespace boshiamy::installer::durable_snapshot {
namespace fs = std::filesystem;
namespace journal = boshiamy::installer::durable_journal;
namespace jd = boshiamy::installer::durable_journal::detail;
constexpr size_t resource_count = static_cast<size_t>(Resource::count);
using installer::ResourceStates;
constexpr size_t legacy_resource_count = 6;
constexpr size_t max_snapshot_size = 16u * 1024u * 1024u;
constexpr size_t max_string_units = 32768;
constexpr size_t max_private_data = 1024u * 1024u;
constexpr size_t max_identity_size = 65536;
// Schema 2 固定是目前使用者的六項資源；schema 3 多了綁定機器範圍的第七項，兩者不能互相重播。
inline uint32_t schema_for(const journal::Identity& identity) { return jd::machine_com_scope(identity) ? 3 : 2; }
inline size_t count_for(const journal::Identity& identity) {
    return jd::machine_com_scope(identity) ? resource_count : legacy_resource_count;
}
enum class FaultPoint {
    after_partial_write, before_flush, after_flush_before_replace, before_replace,
    after_publish, before_readback
};
struct FaultInjector { std::function<bool(FaultPoint)> fail; };

namespace detail {
constexpr std::string_view magic = "LKTSNP01";

inline bool valid_utf16(const std::wstring& value) { return value.empty() || !win32::to_utf8(value).empty(); }

struct Writer : jd::Writer {
    void units(const std::wstring& value) {
        ok = ok && value.size() <= max_string_units && valid_utf16(value);
        number(static_cast<uint32_t>(value.size()));
        out.append(reinterpret_cast<const char*>(value.data()), value.size() * sizeof(wchar_t));
    }
    void blob(const std::vector<unsigned char>& value) {
        ok = ok && value.size() <= max_private_data;
        text({reinterpret_cast<const char*>(value.data()), value.size()});
    }
};
struct Reader : jd::Reader {
    void units(std::wstring& value) {
        uint32_t size = 0;
        number(size);
        ok = ok && size <= max_string_units;
        const auto raw = bytes(size * sizeof(wchar_t));
        value.resize(raw.size() / sizeof(wchar_t));
        std::memcpy(value.data(), raw.data(), raw.size());
        ok = ok && valid_utf16(value);
    }
    void blob(std::vector<unsigned char>& value) {
        const auto raw = counted(max_private_data);
        value.assign(raw.begin(), raw.end());
    }
};
template <typename Codec, typename State> void fields(Codec& io, State& state) {
    io.number(state.present);
    io.number(state.created_by_lifecycle);
    io.units(state.owner);
    io.units(state.path);
    io.units(state.threading_model);
    io.blob(state.private_data);
}

inline bool encode(const journal::Identity& identity, const ResourceStates& states, std::string* out) {
    if (!jd::valid_identity(identity)) return false;
    // 舊範圍不能帶有、擷取或計算 HKLM 資源的指紋。
    if (!jd::machine_com_scope(identity) &&
        states[installer::detail::index(Resource::machine_com_x64)] != ResourceState{})
        return false;
    const std::string payload = jd::header_payload(identity);
    Writer io;
    io.out = magic;
    io.number(schema_for(identity));
    io.text(payload);
    const auto count = static_cast<uint32_t>(count_for(identity));
    io.number(count);
    for (uint32_t i = 0; i < count; ++i) {
        io.number(i);
        fields(io, states[i]);
    }
    jd::Digest digest{};
    if (!io.ok || payload.empty() || payload.size() > max_identity_size ||
        io.out.size() > max_snapshot_size - digest.size() || !jd::sha256(io.out, &digest))
        return false;
    io.number(digest);
    *out = std::move(io.out);
    return true;
}
inline HRESULT decode(const std::string& image, const journal::Identity& expected, ResourceStates* output,
                      std::string* fingerprint) {
    if (!output) return E_POINTER;
    *output = {};
    if (fingerprint) fingerprint->clear();
    jd::Digest digest{};
    if (image.size() > max_snapshot_size || image.size() < magic.size() + 12 + digest.size())
        return storage::invalid_data;
    Reader io;
    io.in = std::string_view(image).substr(0, image.size() - digest.size());
    if (io.bytes(magic.size()) != magic) return storage::invalid_data;
    if (!jd::sha256(io.in, &digest)) return E_FAIL;
    if (std::memcmp(digest.data(), image.data() + io.in.size(), digest.size())) return HRESULT_FROM_WIN32(ERROR_CRC);
    uint32_t schema = 0;
    uint32_t count = 0;
    journal::Identity found;
    io.number(schema);
    const auto payload = io.counted(max_identity_size);
    io.number(count);
    if (!io.ok || schema != schema_for(expected) || !jd::read_identity(payload, &found)) return storage::invalid_data;
    if (!jd::same_identity(found, expected)) return storage::conflict;
    if (count != count_for(expected)) return storage::invalid_data;
    ResourceStates decoded{};
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t resource = 0;
        io.number(resource);
        io.ok = io.ok && resource == i;
        fields(io, decoded[i]);
    }
    if (!io.done()) return storage::invalid_data;
    *output = std::move(decoded);
    if (fingerprint) *fingerprint = storage::hex(storage::bytes_of(digest));
    return S_OK;
}
/** 提交紀錄使用的指紋：整份快照影像的 SHA-256。 */
inline bool full_state_fingerprint(const journal::Identity& identity, const ResourceStates& states,
                                   std::string* output) {
    std::string image;
    if (!encode(identity, states, &image)) return false;
    *output = storage::sha256_bytes(image);
    return !output->empty();
}
} // namespace detail

class Store {
public:
    Store(fs::path snapshot_path, journal::Identity identity, const FaultInjector* faults = nullptr,
          DWORD lock_timeout_ms = 30000)
        : Store(std::move(snapshot_path), identity, jd::storage_root(identity), faults, lock_timeout_ms) {}
    Store(fs::path snapshot_path, journal::Identity identity, fs::path storage_root,
          const FaultInjector* faults = nullptr, DWORD lock_timeout_ms = 30000)
        : location_{std::move(snapshot_path), std::move(identity), std::move(storage_root), lock_timeout_ms},
          faults_(faults) {}

    HRESULT create(const ResourceStates& states) {
        if (!jd::valid_identity(location_.identity) || !location_.safe()) return E_INVALIDARG;
        const jd::PathGuard guard(location_);
        if (FAILED(guard.status())) return guard.status();
        std::string image;
        if (!detail::encode(location_.identity, states, &image)) return storage::invalid_data;
        const journal::FaultInjector relay{[this](journal::FaultPoint point) {
            return inject(static_cast<FaultPoint>(point));
        }};
        const HRESULT published = jd::write_image(location_.path, image, nullptr, &relay);
        if (FAILED(published)) return published;
        if (inject(FaultPoint::after_publish) || inject(FaultPoint::before_readback)) return E_FAIL;
        std::string observed;
        ResourceStates verified{};
        if (!jd::read_file(location_.path, &observed)) return win32::last_hresult();
        if (observed != image) return storage::conflict;
        const HRESULT status = detail::decode(observed, location_.identity, &verified, nullptr);
        return SUCCEEDED(status) && verified != states ? storage::conflict : status;
    }
    HRESULT read(const journal::Identity& expected, ResourceStates* out, std::string* fingerprint = nullptr) const {
        if (!out) return E_POINTER;
        *out = {};
        if (fingerprint) fingerprint->clear();
        if (!jd::valid_identity(expected) || !location_.safe()) return E_INVALIDARG;
        const jd::PathGuard guard(location_);
        if (FAILED(guard.status())) return guard.status();
        std::string image;
        if (!jd::read_file(location_.path, &image)) return win32::last_hresult();
        return detail::decode(image, expected, out, fingerprint);
    }

private:
    // 前四個注入點與日誌相同，列舉值必須一致。
    static_assert(int(FaultPoint::before_replace) == int(journal::FaultPoint::before_replace));
    bool inject(FaultPoint point) const {
        try {
            return faults_ && faults_->fail && faults_->fail(point);
        } catch (...) {
            return true;
        }
    }
    jd::Location location_;
    const FaultInjector* faults_;
};

/** 讀取這個身分的 ledger 目錄中的紀錄。 */
inline HRESULT read_journal(const journal::Identity& identity, journal::Document* out,
                            const char* name = "transaction.journal") {
    return journal::Store(jd::storage_root(identity) / name, identity).read(identity, out);
}
inline HRESULT read_snapshot(const journal::Identity& identity, ResourceStates* out, std::string* fingerprint = nullptr,
                             const char* name = "transaction.snapshot") {
    return Store(jd::storage_root(identity) / name, identity).read(identity, out, fingerprint);
}
} // namespace boshiamy::installer::durable_snapshot
