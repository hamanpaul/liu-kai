#ifndef LIUKAI_TSF_COM_SUPPORT_HPP
#define LIUKAI_TSF_COM_SUPPORT_HPP

#include <windows.h>
#include <msctf.h>
#include <oleauto.h>
#include <olectl.h>

#include <atomic>
#include <initializer_list>
#include <new>
#include <string_view>
#include <utility>

/** TSF 元件共用的 COM 樣板：參考持有、IUnknown 實作、edit session、事件訂閱、BSTR 與 compartment。 */
namespace boshiamy::com {

/** 持有一個參考，由指標建構時自行 AddRef。Release 可能同步重入，所以一律先換掉成員再釋放舊值。 */
template <class T>
class Ref {
    T* value_ = nullptr;

public:
    Ref() = default;
    Ref(T* value) noexcept : value_(value) {
        if (value_) value_->AddRef();
    }
    Ref(const Ref& other) noexcept : Ref(other.value_) {}
    Ref(Ref&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Ref& operator=(Ref other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    ~Ref() { reset(); }

    operator T*() const noexcept { return value_; }
    T* operator->() const noexcept { return value_; }
    void reset() noexcept {
        if (T* const old = std::exchange(value_, nullptr)) old->Release();
    }
    /** 給會寫入「已經加過參考」的指標的函式。 */
    T** out() noexcept {
        reset();
        return &value_;
    }
};

/** 接手已經加過的參考，例如剛建立的物件。 */
template <class T>
Ref<T> adopt(T* owned) noexcept {
    Ref<T> result;
    *result.out() = owned;
    return result;
}

template <class T>
HRESULT query(IUnknown* from, REFIID iid, Ref<T>& to) noexcept {
    return from ? from->QueryInterface(iid, reinterpret_cast<void**>(to.out())) : E_POINTER;
}

/** COM 只保證 IUnknown 的位址可以代表同一個物件。 */
inline bool same_object(IUnknown* left, IUnknown* right) noexcept {
    Ref<IUnknown> first, second;
    return left && right && SUCCEEDED(query(left, IID_IUnknown, first)) &&
        SUCCEEDED(query(right, IID_IUnknown, second)) && first == second;
}

inline HRESULT first_failure(std::initializer_list<HRESULT> results) noexcept {
    for (const HRESULT hr : results)
        if (FAILED(hr)) return hr;
    return S_OK;
}

/** 有些實作回報成功卻沒有給物件。 */
template <class T>
HRESULT require(HRESULT hr, const Ref<T>& object) noexcept {
    return hr == S_OK && !object ? E_UNEXPECTED : hr;
}

/** 例外不可以穿過 COM 邊界。 */
template <class Call>
HRESULT guarded(HRESULT on_exception, Call call) noexcept {
    try {
        return call();
    } catch (...) {
        return on_exception;
    }
}

/** 一個公開的介面與可以查到它的 IID。 */
template <class T, const IID&... Ids>
struct Exposed {
    using Interface = T;
    static bool matches(REFIID iid) { return (IsEqualIID(iid, Ids) || ...); }
};

/** 實作一或多個介面的物件，初始參考數為 1；第一個介面也代表 IUnknown。 */
template <class First, class... Rest>
class Object : public First::Interface, public Rest::Interface... {
    std::atomic<ULONG> references_{1};

protected:
    virtual ~Object() = default;

public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        const bool primary = IsEqualIID(iid, IID_IUnknown) || First::matches(iid);
        *out = primary ? static_cast<typename First::Interface*>(this) : nullptr;
        ((Rest::matches(iid) ? void(*out = static_cast<typename Rest::Interface*>(this)) : void()), ...);
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --references_;
        if (!left) delete this;
        return left;
    }
};

/** 以可呼叫物件表示的 edit session；它需要的參考都存在擷取裡。 */
template <class Body>
class EditSession final : public Object<Exposed<ITfEditSession, IID_ITfEditSession>> {
    Body body_;

public:
    explicit EditSession(Body&& body) : body_(std::move(body)) {}
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override { return body_(cookie); }
};

/** 配置失敗時為空。 */
template <class Body>
Ref<ITfEditSession> edit_session(Body body) {
    return adopt<ITfEditSession>(new (std::nothrow) EditSession<Body>(std::move(body)));
}

/** ITfSource 上的一個事件訂閱。 */
class Subscription {
    Ref<ITfSource> source_;
    DWORD cookie_ = TF_INVALID_COOKIE;

    void drop() noexcept {
        cookie_ = TF_INVALID_COOKIE;
        source_.reset();
    }

public:
    explicit operator bool() const noexcept { return source_; }
    HRESULT advise(IUnknown* from, REFIID iid, IUnknown* sink) noexcept {
        HRESULT hr = query(from, IID_ITfSource, source_);
        if (source_) hr = source_->AdviseSink(iid, sink, &cookie_);
        if (FAILED(hr)) drop();
        return hr;
    }
    /** 失敗時保留訂閱讓呼叫端之後重試；主機已不認得這個訂閱則視為完成。 */
    HRESULT unadvise() noexcept {
        const HRESULT hr = source_ && cookie_ != TF_INVALID_COOKIE ? source_->UnadviseSink(cookie_) : S_OK;
        if (FAILED(hr) && hr != CONNECT_E_NOCONNECTION) return hr;
        drop();
        return S_OK;
    }
    void cancel() noexcept {
        unadvise();
        drop();
    }
};

inline HRESULT copy_bstr(std::wstring_view text, BSTR* out) noexcept {
    if (!out) return E_POINTER;
    *out = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    return *out ? S_OK : E_OUTOFMEMORY;
}

/** 主機的 compartment；不存在時會建立。 */
inline HRESULT open_compartment(IUnknown* owner, REFGUID id, Ref<ITfCompartment>& compartment) noexcept {
    Ref<ITfCompartmentMgr> manager;
    const HRESULT hr = query(owner, IID_ITfCompartmentMgr, manager);
    return SUCCEEDED(hr) ? manager->GetCompartment(id, compartment.out()) : hr;
}

/** 沒有設定過的 compartment 回傳 S_FALSE；只有 S_OK 時才寫入 result。 */
inline HRESULT read_long(ITfCompartment* compartment, LONG& result) noexcept {
    VARIANT value;
    VariantInit(&value);
    HRESULT hr = compartment->GetValue(&value);
    if (hr == S_OK && value.vt != VT_I4) hr = value.vt == VT_EMPTY ? S_FALSE : DISP_E_TYPEMISMATCH;
    if (hr == S_OK) result = value.lVal;
    VariantClear(&value);
    return hr;
}

} // namespace boshiamy::com

#endif
