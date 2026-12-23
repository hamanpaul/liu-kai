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
using journal::FaultInjector;
using journal::FaultPoint;

namespace detail {
constexpr std::string_view magic = "LKTSNP01";

inline void fields(jd::Codec& io, ResourceState& state) {
    io.number(state.present);
    io.number(state.created_by_lifecycle);
    for (std::wstring* text : {&state.owner, &state.path, &state.threading_model}) {
        io.list(*text, max_string_units);
        io.ok = io.ok && (text->empty() || !win32::to_utf8(*text).empty());
    }
    io.list(state.private_data, max_private_data);
}

inline bool encode(const journal::Identity& identity, ResourceStates states, std::string* out) {
    // 舊範圍不能帶有、擷取或計算 HKLM 資源的指紋。
    if (!jd::valid_identity(identity) ||
        (!jd::machine_com_scope(identity) &&
         states[installer::detail::index(Resource::machine_com_x64)] != ResourceState{}))
        return false;
    std::string payload = jd::header_payload(identity);
    uint32_t schema = schema_for(identity);
    auto count = static_cast<uint32_t>(count_for(identity));
    jd::Codec io{std::string(magic)};
    io.number(schema);
    io.list(payload, max_identity_size);
    io.number(count);
    for (uint32_t i = 0; i < count; ++i) {
        io.number(i);
        fields(io, states[i]);
    }
    jd::Digest digest{};
    if (!io.ok || payload.empty() || io.out.size() > max_snapshot_size - digest.size() ||
        !jd::sha256(io.out, &digest))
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
    return attempt([&] {
        jd::Digest digest{};
        demand_that(image.size() <= max_snapshot_size && image.size() >= magic.size() + 12 + digest.size(),
                    kInvalidData);
        auto io = jd::Codec::reader(std::string_view(image).substr(0, image.size() - digest.size()));
        demand_that(io.bytes(magic.size()) == magic, kInvalidData);
        demand_that(jd::sha256(io.in, &digest), E_FAIL);
        demand_that(!image.compare(io.in.size(), image.npos, storage::bytes_of(digest)),
                    HRESULT_FROM_WIN32(ERROR_CRC));
        uint32_t schema = 0;
        uint32_t count = 0;
        std::string payload;
        journal::Identity found;
        io.number(schema);
        io.list(payload, max_identity_size);
        io.number(count);
        demand_that(io.ok && schema == schema_for(expected) && jd::read_identity(payload, &found), kInvalidData);
        demand_that(jd::same_identity(found, expected), kConflict);
        demand_that(count == count_for(expected), kInvalidData);
        ResourceStates decoded{};
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t resource = 0;
            io.number(resource);
            io.ok = io.ok && resource == i;
            fields(io, decoded[i]);
        }
        demand_that(io.done(), kInvalidData);
        *output = std::move(decoded);
        if (fingerprint) *fingerprint = storage::hex(storage::bytes_of(digest));
    });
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

class Store : jd::LedgerFile {
public:
    using LedgerFile::LedgerFile;

    HRESULT create(const ResourceStates& states) {
        return exclusively(identity_, E_INVALIDARG, [&] {
            std::string image;
            demand_that(detail::encode(identity_, states, &image), kInvalidData);
            publish(image);
            for (const FaultPoint point : {FaultPoint::after_publish, FaultPoint::before_readback})
                demand_that(!jd::inject(faults_, point), E_FAIL);
            ResourceStates verified{};
            const std::string observed = contents();
            demand_that(observed == image, kConflict);
            demand(detail::decode(observed, identity_, &verified, nullptr));
            demand_that(verified == states, kConflict);
        });
    }
    HRESULT read(const journal::Identity& expected, ResourceStates* out, std::string* fingerprint = nullptr) const {
        if (!out) return E_POINTER;
        *out = {};
        if (fingerprint) fingerprint->clear();
        return exclusively(expected, E_INVALIDARG,
                           [&] { demand(detail::decode(contents(), expected, out, fingerprint)); });
    }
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
