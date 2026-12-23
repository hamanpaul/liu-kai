#pragma once
#include "profile_display_snapshot.hpp"
#include <algorithm>

/** PDE1：把共用設定檔原本的不透明內容與名稱快照包在一起；沒有這個標頭的就是舊日誌的原始內容。 */
namespace boshiamy::installer::profile_display_payload {
using namespace setup;
using profile_display_state::DisplaySnapshot;

struct Payload {
    std::vector<BYTE> legacy;
    bool has_display = false;
    DisplaySnapshot display;
};

inline constexpr size_t kMaxPayloadBytes = 1048576;
/** 檔案格式是小端序的四個 32 位元數字。 */
struct Header {
    uint32_t magic = 0x31454450; // 'PDE1'
    uint32_t version = 1;
    uint32_t legacy_size = 0;
    uint32_t display_size = 0;
};

inline HRESULT encode(const std::vector<BYTE>& legacy, const DisplaySnapshot& display, std::vector<BYTE>* out) {
    if (!out) return E_POINTER;
    out->clear();
    return contained_outcome(kInvalidData, [&] {
        std::vector<BYTE> snapshot;
        demand_that(profile_display_state::encode(display, &snapshot) == S_OK &&
            sizeof(Header) + legacy.size() + snapshot.size() <= kMaxPayloadBytes, kInvalidData);
        Header header;
        header.legacy_size = static_cast<uint32_t>(legacy.size());
        header.display_size = static_cast<uint32_t>(snapshot.size());
        const auto* start = reinterpret_cast<const BYTE*>(&header);
        std::vector<BYTE> result(start, start + sizeof(header));
        result.insert(result.end(), legacy.begin(), legacy.end());
        result.insert(result.end(), snapshot.begin(), snapshot.end());
        *out = std::move(result);
    });
}

inline HRESULT decode(const std::vector<BYTE>& bytes, Payload* out) {
    if (!out) return E_POINTER;
    *out = {};
    return contained_outcome(kInvalidData, [&] {
        demand_that(bytes.size() <= kMaxPayloadBytes, kInvalidData);
        const Header expected;
        Header header{0, 0, 0, 0};
        std::copy_n(bytes.begin(), std::min(bytes.size(), sizeof(header)), reinterpret_cast<BYTE*>(&header));
        if (header.magic != expected.magic) {
            out->legacy = bytes;
            return;
        }
        demand_that(bytes.size() >= sizeof(header) && header.version == expected.version && header.display_size &&
            uint64_t{header.legacy_size} + header.display_size == bytes.size() - sizeof(header), kInvalidData);
        Payload value;
        const auto body = bytes.begin() + sizeof(header);
        value.legacy.assign(body, body + header.legacy_size);
        demand(profile_display_state::decode({body + header.legacy_size, bytes.end()}, &value.display));
        value.has_display = true;
        *out = std::move(value);
    });
}

} // namespace boshiamy::installer::profile_display_payload
