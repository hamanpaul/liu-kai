#pragma once
#include "../installer/durable_journal.hpp"

/** 事後核對耐久日誌時共用的判斷。 */
namespace boshiamy::installer::msi_journal {
using durable_journal::Document;
using durable_journal::Event;
using durable_journal::Identity;
using durable_journal::Store;

inline const HRESULT kInvalidData = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
inline const HRESULT kMismatch = HRESULT_FROM_WIN32(ERROR_REVISION_MISMATCH);
inline const std::string kNoHash(64, '0');

/** 十六進位 SHA-256；失敗時為空字串，不會等於任何有效紀錄，日誌也會拒收。 */
inline std::string hash_text(const std::string& image) {
    durable_journal::detail::Digest digest{};
    std::string text;
    if (!durable_journal::detail::sha256(image, &digest)) return text;
    for (const auto byte : digest)
        for (const int nibble : {byte >> 4, byte & 15}) text += "0123456789abcdef"[nibble];
    return text;
}

/** 已提交、每一步都成功，而且正好 count 個事件。 */
inline bool read_completed(const Store& log, const Identity& identity, size_t count, Document* document) {
    return log.read(identity, document) == S_OK && document->committed && document->all_operations_succeeded &&
        document->events.size() == count;
}

/** event 起的一組意圖與觀察是這個動作，並得到預期結果。Store::read 已保證兩者成對且序號相符，這裡不再重複檢查。 */
inline bool succeeded(const Event* event, const char* resource, const char* action) {
    const auto& intent = event[0].intent;
    const auto& result = event[1].observation;
    return intent.resource == resource && intent.action == action && result.operation_status == S_OK &&
        result.observed_fingerprint == intent.desired_fingerprint;
}
}
