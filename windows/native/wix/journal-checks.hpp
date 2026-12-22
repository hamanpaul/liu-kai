#pragma once
#include "../installer/durable_journal.hpp"

/** 事後核對耐久日誌時共用的判斷。 */
namespace boshiamy::installer::msi_journal {
using durable_journal::Document;
using durable_journal::Event;
using durable_journal::Identity;
using durable_journal::Store;

inline constexpr HRESULT kInvalidData = storage::invalid_data;
inline constexpr HRESULT kMismatch = storage::conflict;
inline const std::string kNoHash(64, '0');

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
