#ifndef LIUKAI_WINDOWS_ANALYSIS_TRANSPORT_HPP
#define LIUKAI_WINDOWS_ANALYSIS_TRANSPORT_HPP

#include "analysis_records.hpp"
#include "analysis_security.hpp"
#include "tsf/doctor_transport.hpp"

#include <array>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <new>

namespace boshiamy::analysis {

inline constexpr std::size_t kAnalysisQueueCapacity = 64;
inline constexpr std::size_t kAnalysisBatchCapacity = 16;
inline constexpr std::uint64_t kAnalysisBatchIntervalMs = 250;
inline constexpr std::uint64_t kAnalysisHeartbeatTimeoutMs = doctor::kCollectorHeartbeatTimeoutMs;
// 通過驗證的文字最多 64 個碼位，每個碼位最多 4 個位元組。
inline constexpr std::size_t kAnalysisCodeByteCapacity = kAnalysisMaxTextCodePoints * 4;
inline constexpr std::size_t kAnalysisMaximumSidCodeUnits = 184;
inline constexpr std::size_t kAnalysisPublisherCapacity = 16;
inline constexpr std::size_t kAnalysisStorageAlignment = 4096;
inline constexpr std::size_t kAnalysisStorageBytes = 24'576;
inline constexpr std::uint32_t kAnalysisTransportProtocol = 2;
inline constexpr std::uint32_t kInvalidAnalysisPublisherSlot = 0xffffffffu;

using AnalysisWriteResult = doctor::WriteResult;
using AnalysisReadResult = doctor::ReadResult;

struct AnalysisIdentityFacts {
    DWORD process_id = 0;
    std::uint64_t process_creation = 0;
    DWORD session_id = 0;
    std::uint32_t integrity_rid = 0;
    bool elevated = false;
    bool app_container = false;
    std::int32_t token_result_hr = E_UNEXPECTED;
    std::wstring user_sid;
};

struct AnalysisIdentityPolicy {
    /** 只收同一位使用者、同一工作階段、一般完整性的程序；系統帳號一律排除。 */
    static bool qualified(const AnalysisIdentityFacts& candidate, const AnalysisIdentityFacts& host) noexcept {
        return candidate.token_result_hr == S_OK && candidate.process_id && candidate.process_creation &&
            doctor::detail::ordinary_same_user(candidate, host.user_sid, host.session_id) &&
            !doctor::detail::service_account(candidate.user_sid);
    }

    static bool same_sid(const std::wstring& left, const std::wstring& right) noexcept {
        return !left.empty() && left == right;
    }
};

enum class AnalysisPublisherState : std::uint8_t {
    Free = 0,
    UnknownInactive = 1,
    UnknownFocused = 2,
    SensitiveInactive = 3,
    SensitiveFocused = 4,
    OrdinaryInactive = 5,
    OrdinaryFocused = 6,
    Terminal = 15,
};

inline bool analysis_publisher_owner_state(AnalysisPublisherState state) noexcept {
    return state >= AnalysisPublisherState::UnknownInactive && state <= AnalysisPublisherState::OrdinaryFocused;
}

// inline：同一命名空間的佇列類別直接使用這些名稱，測試仍可用完整名稱取用。
inline namespace analysis_transport_detail {

inline constexpr LONG64 kStorageReady = 0x524f43594c414e41LL;
inline constexpr LONG64 kStorageInitializing = 0x494e495453414e41LL;
inline constexpr std::uint64_t kPublisherGenerationMaximum = (1ULL << 60) - 1;

using doctor::detail::read_i64;

// 發佈者欄位：低 4 位元是狀態，其餘是每次更新都遞增的世代；世代用盡就永久停用該欄位。
inline AnalysisPublisherState publisher_state(std::uint64_t word) noexcept {
    return static_cast<AnalysisPublisherState>(word & 15);
}
inline std::uint64_t publisher_generation(std::uint64_t word) noexcept { return word >> 4; }
inline std::uint64_t publisher_word(std::uint64_t generation, AnalysisPublisherState state) noexcept {
    return generation << 4 | static_cast<std::uint64_t>(state);
}
inline std::uint64_t next_publisher_word(std::uint64_t expected, AnalysisPublisherState state) noexcept {
    const auto generation = publisher_generation(expected);
    return generation >= kPublisherGenerationMaximum
        ? publisher_word(kPublisherGenerationMaximum, AnalysisPublisherState::Terminal)
        : publisher_word(generation + 1, state);
}

inline AnalysisPublisherState publisher_state(doctor::ScopeClass scope, bool focused) noexcept {
    const auto inactive = scope == doctor::ScopeClass::Ordinary ? AnalysisPublisherState::OrdinaryInactive
        : scope == doctor::ScopeClass::Sensitive                ? AnalysisPublisherState::SensitiveInactive
                                                                : AnalysisPublisherState::UnknownInactive;
    return static_cast<AnalysisPublisherState>(static_cast<int>(inactive) + focused);
}
inline AnalysisPublisherState publisher_state(const doctor::ScopeObservation& scope, bool focused) noexcept {
    return publisher_state(doctor::classify_scope(scope), focused);
}

inline bool compare_exchange_publisher(
    volatile LONG64* slot, std::uint64_t expected, std::uint64_t desired, std::uint64_t* published) noexcept {
    if (!doctor::detail::QueueAccess::replace(*slot, expected, desired)) return false;
    *published = desired;
    return true;
}

}  // namespace analysis_transport_detail

struct AnalysisPublisherToken {
    std::uint32_t slot_index = kInvalidAnalysisPublisherSlot;
    std::uint64_t word = 0;

    bool valid() const noexcept {
        return slot_index < kAnalysisPublisherCapacity &&
            analysis_publisher_owner_state(publisher_state(word));
    }
};

struct AnalysisCaptureContext {
    std::int64_t generation = 0;
    AnalysisPublisherToken publisher;
    bool present = false;

    bool valid() const noexcept { return present && publisher.valid(); }
};

struct AnalysisQueuedObservation {
    std::int64_t generation = 0;
    std::uint64_t publisher_word = 0;
    std::uint32_t kind = 0;
    std::uint32_t reason = 0;
    std::uint32_t code_kind = 0;
    std::uint32_t language = 0;
    std::uint32_t code_available = 0;
    std::uint32_t code_length = 0;
    std::uint32_t unavailable = 0;
    std::uint32_t publisher_index = kInvalidAnalysisPublisherSlot;
    std::uint32_t reserved = 0;
    char code_bytes[kAnalysisCodeByteCapacity]{};
};

inline namespace analysis_transport_detail {

/** output 必須是剛建立的空紀錄。 */
inline bool encode_key(const ObservationKey& key, AnalysisQueuedObservation* output) noexcept {
    try {
        detail::validate_key(key);
    } catch (const std::exception&) {
        return false;
    }
    output->kind = static_cast<std::uint32_t>(key.kind);
    output->reason = static_cast<std::uint32_t>(key.reason);
    output->code_kind = static_cast<std::uint32_t>(key.code_kind);
    output->language = static_cast<std::uint32_t>(key.language);
    output->code_available = key.code_snapshot.has_value();
    if (key.code_snapshot) output->code_length = key.code_snapshot->copy(output->code_bytes, kAnalysisCodeByteCapacity);
    else output->unavailable = static_cast<std::uint32_t>(*key.unavailable_reason);
    return true;
}

/** Windows 以頁為單位保留區段，而版面剛好佔滿整頁；多要一個位元組就能看出區段是否比宣告的大。 */
inline bool mapping_size_exact(HANDLE mapping, std::size_t expected) noexcept {
    const auto mappable = [&](std::size_t size) {
        void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, size);
        return view && UnmapViewOfFile(view);
    };
    return mappable(expected) && !mappable(expected + 1);
}

/** 只保留而未配置的區段（SEC_RESERVE）一讀就會當掉，必須先排除。 */
inline bool mapped_view_committed(const void* view, std::size_t expected) noexcept {
    MEMORY_BASIC_INFORMATION information{};
    return VirtualQuery(view, &information, sizeof(information)) == sizeof(information) &&
        information.State == MEM_COMMIT && information.Type == MEM_MAPPED && information.RegionSize >= expected &&
        information.Protect == PAGE_READWRITE;
}

inline AnalysisIdentityFacts process_identity(DWORD process_id) {
    AnalysisIdentityFacts result;
    result.process_id = process_id;
    const win32::Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id));
    win32::Handle token;
    if (process && doctor::detail::creation_stamp(process.get(), &result.process_creation))
        token = doctor::detail::process_token(process.get());
    if (!token) {
        result.token_result_hr = win32::last_hresult();
        return result;
    }
    auto context = doctor::detail::token_context(token.get());
    result.session_id = context.session_id;
    result.integrity_rid = context.integrity_rid;
    result.elevated = context.elevated;
    result.app_container = context.app_container;
    result.token_result_hr = context.result;
    result.user_sid = std::move(context.user_sid);
    return result;
}

}  // namespace analysis_transport_detail

inline bool decode_analysis_observation(const AnalysisQueuedObservation& queued, ObservationKey* output) noexcept {
    if (queued.code_available > 1 || queued.code_length > kAnalysisCodeByteCapacity ||
        (queued.code_available ? queued.unavailable : queued.code_length) != 0)
        return false;
    try {
        ObservationKey key{static_cast<ObservationKind>(queued.kind), static_cast<ObservationReason>(queued.reason),
            static_cast<CodeKind>(queued.code_kind), static_cast<Language>(queued.language), {}, {}};
        if (queued.code_available) key.code_snapshot.emplace(queued.code_bytes, queued.code_length);
        else key.unavailable_reason = static_cast<CodeUnavailableReason>(queued.unavailable);
        detail::validate_key(key);
        *output = std::move(key);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

inline std::wstring analysis_mapping_name(DWORD process_id, std::uint64_t process_creation) {
    wchar_t name[96]{};
    std::swprintf(name, std::size(name), L"Local\\LiuKaiAnalysis-%lu-%016llx", process_id, process_creation);
    return name;
}

inline AnalysisIdentityFacts analysis_own_identity() {
    return process_identity(GetCurrentProcessId());
}

struct AnalysisMappingSecurity : win32::Security {
    using Security::Security;

    static AnalysisMappingSecurity create(const std::wstring& user_sid) {
        return user_sid.empty() ? AnalysisMappingSecurity(E_ACCESSDENIED)
                                : AnalysisMappingSecurity(L"D:P(A;;0x6;;;" + user_sid + L")S:(ML;;NW;;;ME)");
    }
};

inline bool analysis_mapping_security_valid(HANDLE mapping, const std::wstring& expected_owner_sid) {
    return analysis_exclusive_object(mapping, expected_owner_sid, FILE_MAP_READ | FILE_MAP_WRITE);
}

/** 建在共享記憶體上的多生產者有界佇列；所有欄位都可能被另一個程序同時改寫。 */
class AnalysisQueue : doctor::detail::QueueAccess {
public:
    struct Slot {
        volatile LONG64 sequence = 0;
        volatile LONG accepted = 0;
        AnalysisQueuedObservation observation{};
    };

    struct alignas(8) PublisherSlot {
        volatile LONG64 word = 0;
    };

    struct Control {
        volatile LONG64 magic = 0;
        volatile LONG protocol = kAnalysisTransportProtocol;
        volatile LONG capacity = kAnalysisQueueCapacity;
        volatile LONG64 storage_size = kAnalysisStorageBytes;
        volatile LONG64 enabled = 0;
        volatile LONG64 generation = 0;
        volatile LONG64 heartbeat_ms = 0;
        volatile LONG64 write_index = 0;
        volatile LONG64 read_index = 0;
        volatile LONG64 dropped = 0;
        volatile LONG process_id = 0;
        volatile LONG64 process_creation = 0;
        volatile LONG identity_generation = 2;
        volatile LONG sid_code_units = 0;
        wchar_t user_sid[kAnalysisMaximumSidCodeUnits]{};
        volatile LONG publisher_capacity = kAnalysisPublisherCapacity;
        volatile LONG reserved = 0;
    };

    struct alignas(kAnalysisStorageAlignment) Storage {
        Control control{};
        std::array<PublisherSlot, kAnalysisPublisherCapacity> publishers{};
        std::array<Slot, kAnalysisQueueCapacity> slots{};
    };

    static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && sizeof(wchar_t) == 2,
        "Analysis transport requires lock-free 64-bit atomics and Windows wchar_t.");
    static_assert(sizeof(Control) == 472 && sizeof(Slot) == 328 && sizeof(Storage) == kAnalysisStorageBytes &&
            offsetof(Control, storage_size) == 16 && offsetof(Storage, publishers) == 472 &&
            offsetof(Storage, slots) == 600,
        "Analysis transport ABI changed.");

    static constexpr std::size_t storage_bytes() noexcept { return sizeof(Storage); }
    static constexpr std::size_t capacity() noexcept { return kAnalysisQueueCapacity; }

    explicit AnalysisQueue(void* storage) noexcept : storage_(static_cast<Storage*>(storage)) {}

    /** 核對版面宣告；區段的實際大小在對應時已經查過。 */
    bool valid() const noexcept {
        if (!storage_) return false;
        auto& control = storage_->control;
        return load(control.magic) == static_cast<std::uint64_t>(kStorageReady) &&
            load(control.protocol) == kAnalysisTransportProtocol &&
            load(control.capacity) == kAnalysisQueueCapacity &&
            load(control.storage_size) == storage_bytes() &&
            load(control.publisher_capacity) == kAnalysisPublisherCapacity;
    }

    bool initialize_if_empty() noexcept { return initialize_created(0, 0, std::wstring()); }

    bool initialize_created(
        DWORD process_id, std::uint64_t process_creation, const std::wstring& user_sid) noexcept {
        const bool anonymous = process_id == 0;
        if (!storage_ || anonymous != (process_creation == 0) || anonymous != user_sid.empty() ||
            user_sid.size() > kAnalysisMaximumSidCodeUnits)
            return false;
        auto& control = storage_->control;
        if (!replace(control.magic, 0, kStorageInitializing)) return valid();
        for (auto& publisher : storage_->publishers) publisher.word = 0;
        for (std::size_t index = 0; index < kAnalysisQueueCapacity; ++index) {
            storage_->slots[index] = Slot{};
            storage_->slots[index].sequence = index;
        }
        Control fresh;
        fresh.magic = kStorageInitializing;
        control = fresh;
        write_identity(process_id, process_creation, user_sid);
        store(control.magic, kStorageReady);
        return true;
    }

    bool publish_identity(DWORD process_id, std::uint64_t process_creation, const std::wstring& user_sid) noexcept {
        if (!valid() || !process_id || !process_creation || user_sid.empty() ||
            user_sid.size() > kAnalysisMaximumSidCodeUnits)
            return false;
        // 奇數代表正在改寫，讀取端會放棄。
        InterlockedIncrement(&storage_->control.identity_generation);
        write_identity(process_id, process_creation, user_sid);
        InterlockedIncrement(&storage_->control.identity_generation);
        return true;
    }

    bool identity_valid(DWORD process_id, std::uint64_t process_creation, const std::wstring& user_sid) const {
        if (!valid()) return false;
        auto& control = storage_->control;
        const auto before = load(control.identity_generation);
        const auto sid_units = load(control.sid_code_units);
        if (before & 1 || sid_units > kAnalysisMaximumSidCodeUnits) return false;
        const bool matches = load(control.process_id) == process_id &&
            load(control.process_creation) == process_creation &&
            AnalysisIdentityPolicy::same_sid(std::wstring(control.user_sid, sid_units), user_sid);
        return matches && load(control.identity_generation) == before;
    }

    bool publish_permit(std::int64_t generation, bool enabled, std::uint64_t heartbeat_ms) noexcept {
        if (!valid() || generation <= 0) return false;
        auto& control = storage_->control;
        store(control.enabled, 0);
        store(control.generation, generation);
        store(control.heartbeat_ms, heartbeat_ms);
        store(control.enabled, enabled);
        return true;
    }

    bool disable() noexcept { return valid() && InterlockedExchange64(&storage_->control.enabled, 0) >= 0; }

    bool refresh_heartbeat(std::uint64_t heartbeat_ms) noexcept {
        return valid() && InterlockedExchange64(&storage_->control.heartbeat_ms, heartbeat_ms) >= 0;
    }

    /** scope 可以是 ScopeObservation 或已分類的 ScopeClass。 */
    template <typename Scope>
    bool claim_publisher(const Scope& scope, bool focused, AnalysisPublisherToken* output) noexcept {
        *output = AnalysisPublisherToken{};
        if (!valid()) return false;
        for (std::uint32_t index = 0; index < kAnalysisPublisherCapacity; ++index) {
            auto* slot = &storage_->publishers[index].word;
            const auto expected = read_i64(slot);
            if (publisher_state(expected) != AnalysisPublisherState::Free) continue;
            const auto next = next_publisher_word(expected, publisher_state(scope, focused));
#if defined(BOSHIAMY_ANALYSIS_TRANSPORT_TESTING)
            if (pre_claim_cas_test_hook_) pre_claim_cas_test_hook_(pre_claim_cas_test_context_, index, expected, next);
#endif
            AnalysisPublisherToken claimed{index, 0};
            if (compare_exchange_publisher(slot, expected, next, &claimed.word) && claimed.valid()) {
                *output = claimed;
                return true;
            }
        }
        return false;
    }

    template <typename Scope>
    bool update_publisher(AnalysisPublisherToken* token, const Scope& scope, bool focused) noexcept {
        return advance_publisher(token, publisher_state(scope, focused)) && token->valid();
    }

    bool release_publisher(AnalysisPublisherToken* token) noexcept {
        if (!advance_publisher(token, AnalysisPublisherState::Free)) return false;
        *token = AnalysisPublisherToken{};
        return true;
    }

    AnalysisCaptureContext capture(const AnalysisPublisherToken& publisher, std::uint64_t now_ms) const noexcept {
        if (!storage_) return {};
        const auto generation = static_cast<std::int64_t>(load(storage_->control.generation));
        if (!capture_current(generation, publisher, now_ms)) return {};
        return {generation, publisher, true};
    }

    AnalysisWriteResult offer(const AnalysisCaptureContext& context, const ObservationKey& key) noexcept {
        return offer(context, key, GetTickCount64());
    }

    AnalysisWriteResult offer(
        const AnalysisCaptureContext& context, const ObservationKey& key, std::uint64_t now_ms) noexcept {
        AnalysisQueuedObservation encoded;
        if (!valid() || !context.valid() || !encode_key(key, &encoded)) return AnalysisWriteResult::Invalid;
        if (!capture_current(context.generation, context.publisher, now_ms)) return AnalysisWriteResult::Disabled;
        encoded.generation = context.generation;
        encoded.publisher_word = context.publisher.word;
        encoded.publisher_index = context.publisher.slot_index;

        auto& control = storage_->control;
        // 讀取位置超過寫入位置代表區段已毀損，不再寫入。
        std::uint64_t position = load(control.write_index);
        const bool damaged = position < load(control.read_index);
        Slot* slot = damaged ? nullptr : claim_write(control, storage_->slots, &position);
        if (!slot) {
            increment(control.dropped);
            return AnalysisWriteResult::Full;
        }
        slot->observation = encoded;
        // 佔到位置後許可可能已被收回；位置仍要交出去，但標成不採用。
        const bool still_current = capture_current(context.generation, context.publisher, now_ms);
        slot->accepted = still_current;
        store(slot->sequence, position + 1);
        if (still_current) return AnalysisWriteResult::Written;
        increment(control.dropped);
        return AnalysisWriteResult::Disabled;
    }

    AnalysisReadResult read(AnalysisQueuedObservation* output, std::uint64_t now_ms) noexcept {
        if (!valid()) return AnalysisReadResult::Invalid;
        auto& control = storage_->control;
        std::uint64_t position = 0;
        std::size_t attempts = kAnalysisQueueCapacity;
        while (Slot* slot = claim_read(control, storage_->slots, &position, &attempts)) {
            const AnalysisQueuedObservation queued = slot->observation;
            const bool accepted = load(slot->accepted) != 0;
            store(slot->sequence, position + kAnalysisQueueCapacity);
            if (!accepted) continue;
            const bool malformed = queued.publisher_index >= kAnalysisPublisherCapacity || queued.reserved != 0;
            if (!malformed &&
                capture_current(queued.generation, {queued.publisher_index, queued.publisher_word}, now_ms)) {
                *output = queued;
                return AnalysisReadResult::Read;
            }
            increment(control.dropped);
            if (malformed) return AnalysisReadResult::Invalid;
        }
        return AnalysisReadResult::Empty;
    }

    bool discard_all() noexcept {
        if (!valid()) return false;
        AnalysisQueuedObservation ignored;
        for (std::size_t count = 0; count < kAnalysisQueueCapacity * 2; ++count)
            if (read(&ignored, 0) == AnalysisReadResult::Empty) break;
        return true;
    }

    std::uint64_t dropped() const noexcept { return valid() ? load(storage_->control.dropped) : 0; }

    std::uint64_t queued() const noexcept { return valid() ? queued_count(storage_->control) : 0; }

#if defined(BOSHIAMY_ANALYSIS_TRANSPORT_TESTING)
    using PreClaimCasTestHook = void (*)(void*, std::size_t, std::uint64_t, std::uint64_t) noexcept;

    void set_pre_claim_cas_test_hook(PreClaimCasTestHook hook, void* context) noexcept {
        pre_claim_cas_test_hook_ = hook;
        pre_claim_cas_test_context_ = context;
    }
#endif

protected:
    Storage* storage_ = nullptr;

private:
    bool advance_publisher(AnalysisPublisherToken* token, AnalysisPublisherState desired) noexcept {
        if (!valid() || !token->valid()) return false;
        const auto next = next_publisher_word(token->word, desired);
        if (compare_exchange_publisher(&storage_->publishers[token->slot_index].word, token->word, next, &token->word))
            return true;
        *token = AnalysisPublisherToken{};
        return false;
    }

    void write_identity(DWORD process_id, std::uint64_t process_creation, const std::wstring& user_sid) noexcept {
        auto& control = storage_->control;
        control.process_id = process_id;
        control.process_creation = process_creation;
        std::wcsncpy(control.user_sid, user_sid.c_str(), kAnalysisMaximumSidCodeUnits);
        control.sid_code_units = user_sid.size();
    }

    /** 許可仍有效：收集端開著且心跳新鮮，發佈者仍是同一個取得焦點的一般欄位。 */
    bool capture_current(
        std::int64_t generation, const AnalysisPublisherToken& publisher, std::uint64_t now_ms) const noexcept {
        if (publisher.slot_index >= kAnalysisPublisherCapacity || !valid() || generation <= 0) return false;
        auto& control = storage_->control;
        auto* slot = &storage_->publishers[publisher.slot_index].word;
        if (!load(control.enabled) || read_i64(slot) != publisher.word ||
            publisher_state(publisher.word) != AnalysisPublisherState::OrdinaryFocused)
            return false;
        // 收集端改許可時會先關閉再寫入，所以讀完世代後要再確認一次開關與發佈者。
        return collector_alive(control, now_ms) && load(control.generation) == static_cast<std::uint64_t>(generation) &&
            read_i64(slot) == publisher.word && load(control.enabled);
    }

#if defined(BOSHIAMY_ANALYSIS_TRANSPORT_TESTING)
    PreClaimCasTestHook pre_claim_cas_test_hook_ = nullptr;
    void* pre_claim_cas_test_context_ = nullptr;
#endif
};

/** 擁有共享記憶體對應的佇列；大小、安全性與身分全部通過才會接上，任何一步失敗都不留下對應。 */
class AnalysisMappedQueue : public AnalysisQueue {
public:
    AnalysisMappedQueue() noexcept : AnalysisQueue(nullptr) {}

    /** 建立自己的共享記憶體；同一程序的另一個執行個體已經建好時改為接上它。 */
    HRESULT create(const AnalysisIdentityFacts& owner) {
        auto security = AnalysisMappingSecurity::create(owner.user_sid);
        if (FAILED(security.result)) return security.result;
        win32::Handle mapping;
        bool existing = false;
        const HRESULT created = doctor::detail::create_mapping(
            analysis_mapping_name(owner.process_id, owner.process_creation), &security.attributes, storage_bytes(),
            &mapping, &existing);
        return FAILED(created) ? created : map(std::move(mapping), owner, !existing);
    }

    HRESULT open(const AnalysisIdentityFacts& owner) {
        win32::Handle mapping;
        const HRESULT opened = doctor::detail::open_mapping(
            analysis_mapping_name(owner.process_id, owner.process_creation), &mapping);
        return FAILED(opened) ? opened : map(std::move(mapping), owner, false);
    }

    /** 改用呼叫端擁有的儲存區；nullptr 代表中斷。 */
    void attach(Storage* storage) noexcept {
        storage_ = storage;
        view_.reset();
        mapping_.reset();
    }

private:
    /** created 為真時負責初始化；接上既有區段時只核對，不寫入任何內容。 */
    HRESULT map(win32::Handle mapping, const AnalysisIdentityFacts& owner, bool created) {
        const HRESULT bad_format = HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
        if (!mapping_size_exact(mapping.get(), storage_bytes())) return bad_format;
        auto view = doctor::detail::map_view(mapping.get(), storage_bytes());
        if (!view) return win32::last_hresult();
        if (!mapped_view_committed(view.get(), storage_bytes())) return bad_format;
        if (!analysis_mapping_security_valid(mapping.get(), owner.user_sid)) return E_ACCESSDENIED;
        AnalysisQueue queue(view.get());
        if (created && !queue.initialize_created(owner.process_id, owner.process_creation, owner.user_sid))
            return E_UNEXPECTED;
        if (!queue.identity_valid(owner.process_id, owner.process_creation, owner.user_sid)) return bad_format;
        storage_ = static_cast<Storage*>(view.get());
        view_ = std::move(view);
        mapping_ = std::move(mapping);
        return S_OK;
    }

    win32::Handle mapping_;
    win32::View view_;
};

/** TSF 端：第一次啟用時接上佇列並占用一個發佈者欄位；失敗後要等 deactivate 才會重試。 */
class AnalysisProducer {
public:
    AnalysisProducer() = default;
    AnalysisProducer(const AnalysisProducer&) = delete;
    AnalysisProducer& operator=(const AnalysisProducer&) = delete;
    ~AnalysisProducer() { close(); }

    bool ensure() noexcept {
        if (activation_checked_) return qualified();
        try {
            identity_ = analysis_own_identity();
            if (AnalysisIdentityPolicy::qualified(identity_, identity_)) return claim(queue_.create(identity_));
            return claim(identity_.token_result_hr == S_OK ? E_ACCESSDENIED : identity_.token_result_hr);
        } catch (const std::bad_alloc&) {
            return claim(E_OUTOFMEMORY);
        }
    }

    bool ensure(AnalysisQueue::Storage* storage) noexcept {
        if (activation_checked_) return qualified();
        queue_.attach(storage);
        return claim(queue_.valid() ? S_OK : HRESULT_FROM_WIN32(ERROR_BAD_FORMAT));
    }

    AnalysisCaptureContext capture() const noexcept {
        return qualified() ? queue_.capture(publisher_, GetTickCount64()) : AnalysisCaptureContext{};
    }

    AnalysisWriteResult offer(const AnalysisCaptureContext& context, const ObservationKey& observation) noexcept {
        return qualified() ? queue_.offer(context, observation) : AnalysisWriteResult::Disabled;
    }

    bool publish_scope(const doctor::ScopeObservation& scope) noexcept {
        return publish(doctor::classify_scope(scope), focused_);
    }
    bool publish_focus(bool focused) noexcept { return publish(scope_class_, focused); }

    const AnalysisIdentityFacts& identity() const noexcept { return identity_; }
    std::uint64_t process_creation() const noexcept { return identity_.process_creation; }
    bool qualified() const noexcept { return publisher_.valid(); }
    HRESULT last_hr() const noexcept { return last_hr_; }

    void deactivate() noexcept {
        close();
        activation_checked_ = false;
        identity_ = AnalysisIdentityFacts{};
        scope_class_ = doctor::ScopeClass::Unknown;
        focused_ = false;
        last_hr_ = E_UNEXPECTED;
    }

private:
    bool claim(HRESULT opened) noexcept {
        activation_checked_ = true;
        last_hr_ = opened;
        if (SUCCEEDED(opened) && !queue_.claim_publisher(scope_class_, focused_, &publisher_))
            last_hr_ = HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);
        if (FAILED(last_hr_)) close();
        return qualified();
    }

    bool publish(doctor::ScopeClass scope_class, bool focused) noexcept {
        const bool active = qualified();
        if (active && !queue_.update_publisher(&publisher_, scope_class, focused)) {
            last_hr_ = HRESULT_FROM_WIN32(ERROR_BAD_FORMAT);
            close();
            return false;
        }
        // 啟用前先記住狀態，占用欄位時才有正確的初始值；啟用失敗後就不再追蹤。
        if (active || !activation_checked_) {
            scope_class_ = scope_class;
            focused_ = focused;
        }
        return active;
    }

    void close() noexcept {
        queue_.release_publisher(&publisher_);
        publisher_ = AnalysisPublisherToken{};
        queue_.attach(nullptr);
    }

    bool activation_checked_ = false;
    AnalysisIdentityFacts identity_{};
    AnalysisPublisherToken publisher_{};
    doctor::ScopeClass scope_class_ = doctor::ScopeClass::Unknown;
    bool focused_ = false;
    AnalysisMappedQueue queue_;
    HRESULT last_hr_ = E_UNEXPECTED;
};

/** 收集端看到的某個程序的佇列。 */
class AnalysisCollectorView : public AnalysisMappedQueue {
public:
    AnalysisCollectorView(DWORD process_id, std::uint64_t process_creation) noexcept
        : process_id_(process_id), process_creation_(process_creation) {}

    bool open() noexcept {
        attach(nullptr);
        try {
            const auto target = process_identity(process_id_);
            const bool trusted = target.process_creation == process_creation_ &&
                AnalysisIdentityPolicy::qualified(target, analysis_own_identity());
            last_hr_ = trusted ? AnalysisMappedQueue::open(target) : E_ACCESSDENIED;
        } catch (const std::bad_alloc&) {
            last_hr_ = E_OUTOFMEMORY;
        }
        return SUCCEEDED(last_hr_);
    }

    HRESULT last_hr() const noexcept { return last_hr_; }

private:
    DWORD process_id_;
    std::uint64_t process_creation_;
    HRESULT last_hr_ = E_UNEXPECTED;
};

}  // namespace boshiamy::analysis

#endif
