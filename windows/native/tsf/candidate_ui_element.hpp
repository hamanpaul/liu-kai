#ifndef BOSHIAMY_CANDIDATE_UI_ELEMENT_HPP
#define BOSHIAMY_CANDIDATE_UI_ELEMENT_HPP

#include "com_support.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace boshiamy::candidate_ui {

// Microsoft SDK ITfCandidateListUIElement IID and method order. MinGW's
// msctf.h omits this interface, so keep the compatible declaration local.
inline constexpr IID iid_candidate_list_ui_element{
    0xea1ea138,0x19df,0x11d7,{0xa6,0xd2,0x00,0x06,0x5b,0x84,0x43,0x5c}};
struct CandidateListUiElement : ITfUIElement {
    virtual HRESULT STDMETHODCALLTYPE GetUpdatedFlags(DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDocumentMgr(ITfDocumentMgr**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCount(UINT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSelection(UINT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetString(UINT,BSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPageIndex(UINT*,UINT,UINT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPageIndex(UINT*,UINT) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentPage(UINT*) = 0;
};

// Microsoft SDK msctf.h declares ITfCandidateListUIElementBehavior as an
// extension of ITfCandidateListUIElement. MinGW omits the declaration.
inline constexpr IID iid_candidate_list_ui_element_behavior{
    0x85fad185,0x58ce,0x497a,{0x94,0x60,0x35,0x53,0x66,0xb6,0x4b,0x9a}};
struct CandidateListUiElementBehavior : CandidateListUiElement {
    virtual HRESULT STDMETHODCALLTYPE SetSelection(UINT) = 0;
    virtual HRESULT STDMETHODCALLTYPE Finalize() = 0;
    virtual HRESULT STDMETHODCALLTYPE Abort() = 0;
};

// MinGW's bundled msctf.h also omits ITfReadingInformationUIElement. Keep
// the SDK ABI here so reading hints are not exposed as selectable candidates.
inline constexpr IID iid_reading_information_ui_element{
    0xea1ea139,0x19df,0x11d7,{0xa6,0xd2,0x00,0x06,0x5b,0x84,0x43,0x5c}};
struct ReadingInformationUiElement : ITfUIElement {
    virtual HRESULT STDMETHODCALLTYPE GetUpdatedFlags(DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetContext(ITfContext**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetString(BSTR*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMaxReadingStringLength(UINT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetErrorIndex(UINT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsVerticalOrderPreferred(BOOL*) = 0;
};

// A snapshot owns a reference to document／context while the element is active;
// end_snapshot releases it even if a host retains the COM object.
struct Snapshot {
    std::wstring description;
    GUID guid{};
    com::Ref<ITfDocumentMgr> document;
    std::vector<std::wstring> strings;
    std::vector<UINT> page_starts;
    UINT selection = 0;
    UINT current_page = 0;
    DWORD updated_flags = 0;

    /** 交出內容，只留下元素結束後仍可查詢的欄位。 */
    Snapshot take() { return std::exchange(*this, {std::move(description), guid}); }
};
struct ReadingSnapshot {
    com::Ref<ITfContext> context;
    std::wstring text;
    DWORD updated_flags = 0x1f;

    ReadingSnapshot take() { return std::exchange(*this, {nullptr, {}, 0}); }
};
struct Callbacks {
    std::function<HRESULT(const std::vector<UINT>&)> set_page_indices;
    std::function<HRESULT(UINT)> set_selection;
    std::function<HRESULT(UINT)> finalize;
    std::function<HRESULT()> abort;
    std::function<HRESULT(BOOL)> show;
    std::function<HRESULT(BOOL*)> is_shown;
};

using Lock = std::lock_guard<std::mutex>;

/** 候選清單與讀音提示共用的部分：資料快照、生命週期與顯示狀態。釋放主機物件與呼叫 callbacks 都在鎖外。 */
template <class Element, class Interface, class SnapshotType>
class UiElement : public com::Object<Interface> {
public:
    using Data = SnapshotType;

    static Element* Create(const Data& snapshot, std::weak_ptr<Callbacks> callbacks,
                           std::shared_ptr<void> module_pin) noexcept {
        try {
            return new Element(snapshot, std::move(callbacks), std::move(module_pin));
        } catch (...) {
            return nullptr;
        }
    }
    UiElement(const Data& snapshot, std::weak_ptr<Callbacks> callbacks, std::shared_ptr<void> module_pin)
        : module_pin_(std::move(module_pin)), data_(snapshot), callbacks_(std::move(callbacks)) {}

    HRESULT replace(const Data& next, bool preserve_flags = false) noexcept {
        return com::guarded(E_OUTOFMEMORY, [&]() -> HRESULT {
            Data copy = next;
            const Lock lock(mutex_);
            if (ended_) return E_UNEXPECTED;
            if (preserve_flags) copy.updated_flags = data_.updated_flags;
            std::swap(data_, copy);
            ++generation_;
            return S_OK;
        });
    }
    void end_snapshot() noexcept {
        Data last;
        const Lock lock(mutex_);
        if (ended_) return;
        ended_ = true;
        last = data_.take();
        callbacks_.reset();
        visibility_.requested = false;
        ++generation_;
    }
    void apply_begin_show(BOOL show) noexcept {
        const Lock lock(mutex_);
        if (!ended_ && !visibility_.explicitly) visibility_.requested = show != FALSE;
    }
    bool native_requested() const noexcept {
        const Lock lock(mutex_);
        return visibility_.requested;
    }

    HRESULT STDMETHODCALLTYPE Show(BOOL requested) override {
        Visibility previous;
        std::uint64_t serial;
        {
            const Lock lock(mutex_);
            if (ended_) return requested ? S_FALSE : S_OK;
            previous = std::exchange(visibility_, {requested != FALSE, true});
            serial = ++generation_;
        }
        const HRESULT hr = forward(E_UNEXPECTED, E_FAIL, &Callbacks::show, requested);
        const Lock lock(mutex_);
        if (FAILED(hr) && !ended_ && generation_ == serial) {
            visibility_ = previous;
            ++generation_;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE IsShown(BOOL* out) override {
        if (!out) return E_POINTER;
        BOOL shown = FALSE;
        const HRESULT hr = forward(S_FALSE, E_FAIL, &Callbacks::is_shown, &shown);
        *out = shown;
        return hr;
    }

protected:
    /** 在鎖外呼叫 callbacks 的一個成員；沒有提供時回傳 missing。 */
    template <class Action, class... Arguments>
    HRESULT forward(HRESULT missing, HRESULT on_exception, Action Callbacks::*action, const Arguments&... arguments) {
        std::shared_ptr<Callbacks> callbacks;
        {
            const Lock lock(mutex_);
            if (ended_) return S_FALSE;
            callbacks = callbacks_.lock();
        }
        if (!callbacks || !((*callbacks).*action)) return missing;
        return com::guarded(on_exception, [&] { return ((*callbacks).*action)(arguments...); });
    }
    /** 在鎖內把 get() 的值交給主機。 */
    template <class T, class Get>
    HRESULT give(T* out, Get get) const noexcept {
        if (!out) return E_POINTER;
        const Lock lock(mutex_);
        *out = get();
        return ended_ ? Element::getter_after_end : S_OK;
    }
    template <class Site>
    HRESULT give_site(const com::Ref<Site>& site, Site** out) const noexcept {
        if (!out) return E_POINTER;
        const Lock lock(mutex_);
        *out = site;
        if (!site) return S_FALSE;
        site->AddRef();
        return S_OK;
    }

private:
    struct Visibility {
        bool requested = true;
        bool explicitly = false;
    };

    void* find_interface(REFIID iid) noexcept override {
        const bool found = iid == IID_IUnknown || iid == IID_ITfUIElement || Element::supports(iid);
        return found ? static_cast<Interface*>(this) : nullptr;
    }

    std::shared_ptr<void> module_pin_;

protected:
    mutable std::mutex mutex_;
    Data data_;
    std::weak_ptr<Callbacks> callbacks_;
    bool ended_ = false;
    Visibility visibility_;
    // 每次資料或顯示狀態改變就加一，用來認出呼叫 callbacks 期間的重入更新。
    std::uint64_t generation_ = 0;
};

class CandidateUiElement final
    : public UiElement<CandidateUiElement, CandidateListUiElementBehavior, Snapshot> {
    /** 主機要求的變更：先在鎖內以 check 驗證，引擎接受後才以 apply 更新自己的資料。 */
    template <class Action, class Argument, class Check, class Apply>
    HRESULT change(HRESULT on_exception, Action Callbacks::*action, const Argument& argument, Check check,
                   Apply apply) {
        std::uint64_t generation;
        {
            const Lock lock(mutex_);
            const HRESULT valid = check();
            if (valid != S_OK) return valid;
            generation = generation_;
        }
        const HRESULT hr = forward(E_UNEXPECTED, on_exception, action, argument);
        if (hr != S_OK) return hr;
        const Lock lock(mutex_);
        if (ended_) return S_FALSE;
        // A reentrant engine publish is authoritative over this setter.
        if (generation_ == generation) {
            apply();
            ++generation_;
        }
        return S_OK;
    }

public:
    static constexpr HRESULT getter_after_end = S_OK;
    static constexpr bool update_after_begin = false;

    using UiElement::UiElement;
    static bool supports(REFIID iid) noexcept {
        return iid == iid_candidate_list_ui_element || iid == iid_candidate_list_ui_element_behavior;
    }
    /** End 通知期間主機仍可讀最後的資料，但不能再觸發動作。 */
    void before_end() noexcept {
        const Lock lock(mutex_);
        callbacks_.reset();
    }

    HRESULT STDMETHODCALLTYPE GetDescription(BSTR* out) override {
        const Lock lock(mutex_);
        return com::copy_bstr(data_.description, out);
    }
    HRESULT STDMETHODCALLTYPE GetGUID(GUID* out) override {
        return give(out, [&] { return data_.guid; });
    }
    HRESULT STDMETHODCALLTYPE GetUpdatedFlags(DWORD* out) override {
        return give(out, [&] { return data_.updated_flags; });
    }
    HRESULT STDMETHODCALLTYPE GetDocumentMgr(ITfDocumentMgr** out) override { return give_site(data_.document, out); }
    HRESULT STDMETHODCALLTYPE GetCount(UINT* out) override {
        return give(out, [&] { return static_cast<UINT>(data_.strings.size()); });
    }
    HRESULT STDMETHODCALLTYPE GetCurrentPage(UINT* out) override {
        return give(out, [&] { return data_.current_page; });
    }
    HRESULT STDMETHODCALLTYPE GetSelection(UINT* out) override {
        if (!out) return E_POINTER;
        const Lock lock(mutex_);
        const bool empty = data_.strings.empty();
        *out = empty ? 0 : data_.selection;
        return empty ? S_FALSE : S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetString(UINT index, BSTR* out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        const Lock lock(mutex_);
        return index < data_.strings.size() ? com::copy_bstr(data_.strings[index], out) : E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetPageIndex(UINT* indices, UINT capacity, UINT* count) override {
        if (!count) return E_POINTER;
        const Lock lock(mutex_);
        const auto& pages = data_.page_starts;
        *count = static_cast<UINT>(pages.size());
        if (!indices) return S_OK;
        if (capacity < *count) return E_INVALIDARG;
        std::copy(pages.begin(), pages.end(), indices);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelection(UINT index) override {
        return change(E_FAIL, &Callbacks::set_selection, index,
            [&] { return ended_ ? S_FALSE : index < data_.strings.size() ? S_OK : E_INVALIDARG; },
            [&] {
                data_.selection = index;
                data_.current_page = 0;
                for (UINT page = 1; page < data_.page_starts.size() && data_.page_starts[page] <= index; ++page)
                    data_.current_page = page;
            });
    }
    HRESULT STDMETHODCALLTYPE SetPageIndex(UINT* indices, UINT count) override {
        if (!indices) return E_POINTER;
        return com::guarded(E_OUTOFMEMORY, [&] {
            std::vector<UINT> pages;
            return change(E_OUTOFMEMORY, &Callbacks::set_page_indices, pages,
                [&]() -> HRESULT {
                    const std::size_t candidates = data_.strings.size();
                    if (!ended_ && candidates == 0) return E_FAIL;
                    if (count == 0 || count > candidates) return E_INVALIDARG;
                    pages.assign(indices, indices + count);
                    const bool increasing =
                        std::adjacent_find(pages.begin(), pages.end(), std::greater_equal<>()) == pages.end();
                    return pages[0] == 0 && increasing && pages.back() < candidates ? S_OK : E_INVALIDARG;
                },
                [&] {
                    data_.page_starts = std::move(pages);
                    // The engine's accepted host page map resets its cursor.
                    data_.selection = 0;
                    data_.current_page = 0;
                });
        });
    }
    HRESULT STDMETHODCALLTYPE Finalize() override {
        UINT selection = 0;
        give(&selection, [&] { return data_.selection; });
        return forward(E_UNEXPECTED, E_FAIL, &Callbacks::finalize, selection);
    }
    HRESULT STDMETHODCALLTYPE Abort() override { return forward(E_UNEXPECTED, E_FAIL, &Callbacks::abort); }
};

class ReadingUiElement final : public UiElement<ReadingUiElement, ReadingInformationUiElement, ReadingSnapshot> {
public:
    static constexpr HRESULT getter_after_end = S_FALSE;
    static constexpr bool update_after_begin = true;

    using UiElement::UiElement;
    static bool supports(REFIID iid) noexcept { return iid == iid_reading_information_ui_element; }
    void before_end() noexcept { end_snapshot(); }

    HRESULT STDMETHODCALLTYPE GetDescription(BSTR* out) override { return com::copy_bstr(L"嘸．改讀音提示", out); }
    HRESULT STDMETHODCALLTYPE GetGUID(GUID* out) override {
        static constexpr GUID guid{0x8a38b065,0xf809,0x4bf4,{0x9a,0xf3,0x17,0x54,0xd9,0x4c,0x43,0x10}};
        if (!out) return E_POINTER;
        *out = guid;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetUpdatedFlags(DWORD* out) override {
        return give(out, [&] { return data_.updated_flags; });
    }
    HRESULT STDMETHODCALLTYPE GetContext(ITfContext** out) override { return give_site(data_.context, out); }
    HRESULT STDMETHODCALLTYPE GetString(BSTR* out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        const Lock lock(mutex_);
        return ended_ ? S_FALSE : com::copy_bstr(data_.text, out);
    }
    HRESULT STDMETHODCALLTYPE GetMaxReadingStringLength(UINT* out) override {
        return give(out, [&] { return static_cast<UINT>(data_.text.size()); });
    }
    HRESULT STDMETHODCALLTYPE GetErrorIndex(UINT* out) override {
        return give(out, [] { return static_cast<UINT>(-1); });
    }
    HRESULT STDMETHODCALLTYPE IsVerticalOrderPreferred(BOOL* out) override {
        return give(out, [] { return FALSE; });
    }
};

/** 一個元素從 Begin 到 End 的狀態機。呼叫主機時不持有鎖，主機可能同步重入任何成員。 */
template <class Element>
class UiController final : public std::enable_shared_from_this<UiController<Element>> {
    using Data = typename Element::Data;
    enum class State { Idle, Beginning, Active, Ending, EndFailed };
    static constexpr DWORD invalid_id = 0xffffffffu;

    mutable std::mutex mutex_;
    std::shared_ptr<void> module_pin_;
    com::Ref<ITfUIElementMgr> manager_;
    com::Ref<Element> element_;  // 只有 Idle 時為空。
    DWORD id_ = invalid_id;
    State state_ = State::Idle;
    bool pending_end_ = false;
    bool host_notifications_ = false;

    UiController(ITfUIElementMgr* manager, std::shared_ptr<void> module_pin)
        : module_pin_(std::move(module_pin)), manager_(manager) {}

    HRESULT publish(const Data& snapshot, bool preserve_flags, bool notify) noexcept {
        const auto self = this->weak_from_this().lock();
        if (!self) return E_UNEXPECTED;
        com::Ref<Element> element;
        DWORD id;
        {
            const Lock lock(mutex_);
            if (state_ != State::Active) return E_PENDING;
            element = element_;
            id = id_;
        }
        const HRESULT hr = element->replace(snapshot, preserve_flags);
        if (FAILED(hr)) return hr;
        {
            const Lock lock(mutex_);
            if (state_ != State::Active || id_ != id || element_ != element) return S_FALSE;
        }
        return notify ? manager_->UpdateUIElement(id) : hr;
    }

public:
    static std::shared_ptr<UiController> Create(ITfUIElementMgr* manager, std::shared_ptr<void> module_pin) {
        return std::shared_ptr<UiController>(manager ? new UiController(manager, std::move(module_pin)) : nullptr);
    }
    ~UiController() {
        if (!element_) return;
        element_->before_end();
        if (id_ != invalid_id) manager_->EndUIElement(id_);
        element_->end_snapshot();
    }

    HRESULT begin(const Data& snapshot, std::weak_ptr<Callbacks> callbacks) noexcept {
        const auto self = this->weak_from_this().lock();
        if (!self) return E_UNEXPECTED;
        com::Ref<Element> element;
        *element.put() = Element::Create(snapshot, std::move(callbacks), module_pin_);
        if (!element) return E_OUTOFMEMORY;
        {
            const Lock lock(mutex_);
            if (state_ != State::Idle) return E_PENDING;
            element_ = element;
            state_ = State::Beginning;
            pending_end_ = host_notifications_ = false;
        }
        BOOL show = TRUE;
        DWORD id = invalid_id;
        const HRESULT hr = manager_->BeginUIElement(element, &show, &id);
        if (hr != S_OK) {
            {
                const Lock lock(mutex_);
                state_ = State::Idle;
                element_ = nullptr;
            }
            element->end_snapshot();
            return hr;
        }
        {
            const Lock lock(mutex_);
            id_ = id;
            state_ = State::Active;
            host_notifications_ = show == FALSE;
            element->apply_begin_show(show);
        }
        if (pending_end_) return end();
        return Element::update_after_begin ? update(snapshot) : hr;
    }
    HRESULT update(const Data& snapshot) noexcept { return publish(snapshot, false, true); }
    HRESULT silent_replace(const Data& snapshot, bool preserve_flags = false) noexcept {
        return publish(snapshot, preserve_flags, false);
    }
    HRESULT end() noexcept {
        const auto self = this->weak_from_this().lock();
        if (!self) return E_UNEXPECTED;
        com::Ref<Element> element, finished;
        bool deferred;
        DWORD id;
        {
            const Lock lock(mutex_);
            if (state_ == State::Idle) return S_FALSE;
            if (state_ == State::Ending) return S_OK;
            deferred = state_ == State::Beginning;
            if (deferred) pending_end_ = true;
            else state_ = State::Ending;
            element = element_;
            id = id_;
        }
        // Disable actions before notifying the host, while keeping the final
        // immutable data readable during its synchronous End callback.
        element->before_end();
        const HRESULT hr = deferred ? S_OK : manager_->EndUIElement(id);
        // Document Release may reenter end(); State::Ending prevents a second
        // notification. Failed notifications still clear data before returning.
        element->end_snapshot();
        if (deferred) return hr;
        const Lock lock(mutex_);
        state_ = hr == S_OK ? State::Idle : State::EndFailed;
        if (hr == S_OK) {
            std::swap(finished, element_);
            id_ = invalid_id;
        }
        return hr;
    }
    bool suppressed() const noexcept {
        const Lock lock(mutex_);
        return state_ == State::Active && !element_->native_requested();
    }
    bool host_notifications() const noexcept {
        const Lock lock(mutex_);
        return state_ == State::Active && host_notifications_;
    }
    DWORD id() const noexcept {
        const Lock lock(mutex_);
        return id_;
    }
};

using CandidateUiController = UiController<CandidateUiElement>;
using ReadingUiController = UiController<ReadingUiElement>;

} // namespace boshiamy::candidate_ui

#endif
