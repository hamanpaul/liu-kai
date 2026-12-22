#pragma once
#include "../installer/package_categories.hpp"
#include "journal-checks.hpp"
#include <optional>
namespace boshiamy::installer::msi_modern_categories {
namespace c = package_categories;
using c::Categories;
using namespace msi_journal;
inline constexpr HRESULT kInvalidState = storage::uncertain;

/** 呼叫端須提供可耐久保存的 observer 並持有生命週期鎖；失敗或結果不明的修改留給日誌復原處理。 */
class Observer {
public:
    virtual ~Observer() = default;
    virtual HRESULT begin(const Categories& before, const Categories& target) = 0;
    virtual HRESULT before(const GUID& id, bool add, const Categories& expected, const Categories& target) = 0;
    virtual HRESULT after(const GUID& id, bool add, HRESULT operation, HRESULT read, const Categories* observed) = 0;
    virtual HRESULT commit(const Categories& state) = 0;
};

/** 依此順序加入或移除，復原時反向；名稱寫進日誌。 */
struct Extra {
    GUID id;
    const char* name;
};
inline const Extra kExtras[] = {{c::immersive, "immersive"}, {c::input_mode, "input-mode"}};

inline const char* verb(bool add) { return add ? "add" : "remove"; }
inline Categories category_set(bool with_extras) {
    Categories state{GUID_TFCAT_TIP_KEYBOARD, c::tray, c::ui};
    if (with_extras) state.insert(state.end(), {c::immersive, c::input_mode});
    return state;
}
inline Categories toggled(Categories state, const GUID& id, bool add) {
    if (add) state.push_back(id);
    else state.erase(std::remove(state.begin(), state.end(), id), state.end());
    return state;
}

/** 類別集合的指紋；有未知或重複的類別，或雜湊失敗時為空字串，日誌會拒收。 */
inline std::string category_fingerprint(const Identity& identity, const Categories& state) {
    const auto known = category_set(true);
    char mask = 0;
    for (const auto& id : state) {
        const char bit = 1 << (std::find(known.begin(), known.end(), id) - known.begin());
        if ((mask & bit) || !c::known(id)) return {};
        mask |= bit;
    }
    const auto header = durable_journal::detail::header_payload(identity);
    return storage::sha256_bytes(header + "LiuKai-modern-category-set-v1:" + mask);
}

class DurableObserver final : public Observer {
    struct Step {
        GUID id;
        bool add;
        Categories target;
    };
    Store& store_;
    Identity identity_;
    Categories latest_, final_;
    std::optional<Step> pending_;
    uint64_t sequence_ = 0;
public:
    DurableObserver(Store& store, Identity identity) : store_(store), identity_(std::move(identity)) {}
    HRESULT begin(const Categories& before, const Categories& target) override {
        const auto hash = category_fingerprint(identity_, before);
        if (!latest_.empty()) return kInvalidState;
        if (hash.empty()) return E_INVALIDARG;
        HRESULT hr = store_.create();
        if (hr == S_OK) hr = store_.append_intent("category-set", "capture", kNoHash, hash, &sequence_);
        if (hr == S_OK) hr = store_.append_observation(sequence_, S_OK, hash, false);
        if (hr != S_OK) return hr;
        latest_ = before;
        final_ = target;
        return S_OK;
    }
    HRESULT before(const GUID& id, bool add, const Categories& expected, const Categories& target) override {
        if (pending_ || !c::same(latest_, expected) || !c::extra(id)) return kInvalidState;
        const HRESULT hr = store_.append_intent(kExtras[id == c::input_mode].name, verb(add),
            category_fingerprint(identity_, expected), category_fingerprint(identity_, target), &sequence_);
        if (hr == S_OK) pending_ = Step{id, add, target};
        return hr;
    }
    HRESULT after(const GUID& id, bool add, HRESULT operation, HRESULT read, const Categories* observed) override {
        if (!pending_ || id != pending_->id || add != pending_->add) return kInvalidState;
        const bool seen = read == S_OK && observed;
        HRESULT recorded = operation != S_OK ? operation : read;
        if (recorded == S_OK && !seen) recorded = E_UNEXPECTED;
        if (recorded == S_OK && !c::same(*observed, pending_->target)) recorded = kMismatch;
        const auto hash = seen ? category_fingerprint(identity_, *observed) : kNoHash;
        const HRESULT hr = store_.append_observation(sequence_, recorded, hash, true);
        if (hr != S_OK) return hr;
        if (seen) latest_ = *observed;
        pending_.reset();
        return S_OK;
    }
    HRESULT commit(const Categories& state) override {
        if (pending_ || !c::same(state, latest_) || !c::same(state, final_)) return kInvalidState;
        const auto hash = category_fingerprint(identity_, state);
        const HRESULT hr = store_.append_commit(hash);
        if (hr != S_OK) return hr;
        Document document;
        return store_.read(identity_, &document) == S_OK && document.committed && document.all_operations_succeeded &&
            document.events.back().commit_fingerprint == hash ? S_OK : kInvalidData;
    }
};

inline HRESULT confirm(c::Store& store, const Categories& expected) {
    Categories live;
    const HRESULT hr = c::capture(store, &live);
    return hr != S_OK || c::same(live, expected) ? hr : kMismatch;
}

/** 驗證完整的事件內容與實際類別，不是只看提交旗標。唯讀，也不代表可以復原未完成的日誌。 */
inline HRESULT inspect_committed(c::Store& categories, Store& journal, const Identity& identity, bool added) {
    Document document;
    if (!read_completed(journal, identity, 7, &document)) return kInvalidData;
    auto state = category_set(!added);
    auto before = kNoHash, hash = category_fingerprint(identity, state);
    const Event* event = document.events.data();
    const auto matches = [&](const char* resource, const char* action) {
        return succeeded(event, resource, action) && event->intent.expected_before_fingerprint == before &&
            event->intent.desired_fingerprint == hash;
    };
    if (!matches("category-set", "capture") || event[1].observation.mutation_may_have_occurred) return kInvalidData;
    for (const auto& extra : kExtras) {
        event += 2;
        state = toggled(state, extra.id, added);
        before = hash;
        hash = category_fingerprint(identity, state);
        if (!matches(extra.name, verb(added))) return kInvalidData;
    }
    return event[2].commit_fingerprint == hash ? confirm(categories, state) : kInvalidData;
}

/** 先記意圖，確認現況未變才修改，再記錄讀回的結果；current 隨之前進。 */
inline HRESULT apply_step(c::Store& store, Observer& journal, const GUID& id, bool add, Categories* current) {
    const auto next = toggled(*current, id, add);
    HRESULT hr = journal.before(id, add, *current, next);
    if (hr != S_OK) return hr;
    Categories live;
    HRESULT read = c::capture(store, &live);
    HRESULT operation = read == S_OK && !c::same(live, *current) ? kMismatch : read;
    if (operation == S_OK) {
        operation = add ? store.add(id) : store.remove(id);
        read = c::capture(store, &live);
    }
    hr = journal.after(id, add, operation, read, read == S_OK ? &live : nullptr);
    if (hr == S_OK) hr = operation != S_OK ? operation : read;
    *current = next;
    return hr != S_OK || c::same(live, next) ? hr : kMismatch;
}

inline HRESULT transition(c::Store& store, const Categories& expected, bool add, Observer& journal) {
    HRESULT hr = confirm(store, expected);
    if (hr != S_OK) return hr;
    if (!c::same(expected, category_set(!add))) {
        const auto extras = std::count_if(expected.begin(), expected.end(), c::extra);
        return add && extras && expected.size() - extras == 3 ? HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)
                                                              : kInvalidState;
    }
    auto current = expected;
    hr = journal.begin(current, category_set(add));
    for (const auto& extra : kExtras)
        if (hr == S_OK) hr = apply_step(store, journal, extra.id, add, &current);
    return hr == S_OK ? journal.commit(current) : hr;
}

/** 只復原確定成功的步驟：懸而未決的意圖必須現況仍是上一個完成狀態，失敗的操作必須曾讀回同一個未變狀態。 */
inline HRESULT recover_partial(c::Store& categories, Store& forward, const Identity& identity, bool was_add,
                               Observer& recovery) {
    Document document;
    const auto& events = document.events;
    const auto original = category_set(!was_add);
    auto current = original;
    auto hash = category_fingerprint(identity, current);
    if (forward.read(identity, &document) != S_OK || document.committed || events.size() < 2 || events.size() > 6 ||
        !succeeded(events.data(), "category-set", "capture") || events[0].intent.desired_fingerprint != hash ||
        events[0].intent.expected_before_fingerprint != kNoHash) return kInvalidData;
    for (size_t at = 2; at < events.size(); at += 2) {
        const auto& extra = kExtras[at / 2 - 1];
        const auto& intent = events[at].intent;
        const auto next = toggled(current, extra.id, was_add);
        const auto next_hash = category_fingerprint(identity, next);
        if (intent.resource != extra.name || intent.action != verb(was_add) ||
            intent.expected_before_fingerprint != hash || intent.desired_fingerprint != next_hash) return kInvalidData;
        if (at + 1 == events.size()) break; // 尚無結果：只能證明上一個狀態是安全的。
        const auto& result = events[at + 1].observation;
        const bool applied = result.operation_status == S_OK;
        if (result.observed_fingerprint != (applied ? next_hash : hash) || (!applied && at + 2 != events.size()))
            return kInvalidState;
        if (!applied) break;
        current = next;
        hash = next_hash;
    }
    HRESULT hr = confirm(categories, current);
    if (hr == S_OK) hr = recovery.begin(current, original);
    for (const auto& id : {c::input_mode, c::immersive})
        if (hr == S_OK && c::contains(current, id) == was_add)
            hr = apply_step(categories, recovery, id, !was_add, &current);
    return hr == S_OK ? recovery.commit(current) : hr;
}
}
