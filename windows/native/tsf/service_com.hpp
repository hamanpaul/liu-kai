#ifndef LIUKAI_TSF_SERVICE_COM_HPP
#define LIUKAI_TSF_SERVICE_COM_HPP
#include <windows.h>
#include <msctf.h>
#include <olectl.h>
#include <atomic>
#include <initializer_list>
#include <new>
#include <utility>

/** 文字服務共用的小型 COM 工具：參考持有、物件樣板、edit session、事件訂閱與範圍還原。 */
namespace boshiamy::text_service {

/** 持有一個 COM 參考。Release 可能同步重入，所以一律先換掉成員再釋放舊值。 */
template <typename T> class ComPtr {
    T* value_ = nullptr;

public:
    ComPtr() = default;
    explicit ComPtr(T* owned) noexcept : value_(owned) {}
    ComPtr(const ComPtr& other) noexcept : value_(other.value_) {
        if (value_) value_->AddRef();
    }
    ComPtr(ComPtr&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    ComPtr& operator=(ComPtr other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    ~ComPtr() { reset(); }

    operator T*() const noexcept { return value_; }
    T* operator->() const noexcept { return value_; }
    void reset() noexcept {
        if (T* old = std::exchange(value_, nullptr)) old->Release();
    }
    T** out() noexcept {
        reset();
        return &value_;
    }
};

template <typename T> ComPtr<T> share(T* value) noexcept {
    if (value) value->AddRef();
    return ComPtr<T>(value);
}

template <typename T> HRESULT query(IUnknown* from, REFIID id, ComPtr<T>& to) noexcept {
    return from ? from->QueryInterface(id, reinterpret_cast<void**>(to.out())) : E_POINTER;
}

/** COM 只保證 IUnknown 的位址可以代表同一個物件。 */
inline bool same_object(IUnknown* left, IUnknown* right) noexcept {
    ComPtr<IUnknown> first, second;
    return left && right && SUCCEEDED(query(left, IID_IUnknown, first)) &&
        SUCCEEDED(query(right, IID_IUnknown, second)) && first == second;
}

inline HRESULT first_failure(std::initializer_list<HRESULT> results) noexcept {
    for (const HRESULT hr : results)
        if (FAILED(hr)) return hr;
    return S_OK;
}

/** 一個公開的介面與可以查到它的 IID。 */
template <typename T, const IID&... Ids> struct Exposed {
    using Interface = T;
    static bool matches(REFIID id) { return (IsEqualIID(id, Ids) || ...); }
};

/** 實作一或多個介面的 COM 物件；第一個介面也代表 IUnknown。 */
template <typename First, typename... Rest>
class ComObject : public First::Interface, public Rest::Interface... {
    std::atomic<ULONG> refs_{1};

protected:
    virtual ~ComObject() = default;

public:
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        const bool primary = IsEqualIID(id, IID_IUnknown) || First::matches(id);
        *out = primary ? static_cast<typename First::Interface*>(this) : nullptr;
        ((Rest::matches(id) ? void(*out = static_cast<typename Rest::Interface*>(this)) : void()), ...);
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG left = --refs_;
        if (!left) delete this;
        return left;
    }
};

/** 以可呼叫物件表示的 edit session；它需要的參考都存在擷取裡。 */
template <typename Body> class EditSession final : public ComObject<Exposed<ITfEditSession, IID_ITfEditSession>> {
    Body body_;

public:
    explicit EditSession(Body&& body) : body_(std::move(body)) {}
    STDMETHODIMP DoEditSession(TfEditCookie cookie) override { return body_(cookie); }
};

/** 配置失敗時為空。 */
template <typename Body> ComPtr<ITfEditSession> edit_session(Body body) {
    return ComPtr<ITfEditSession>(new (std::nothrow) EditSession<Body>(std::move(body)));
}

/** ITfSource 上的一個事件訂閱。 */
class SinkSubscription {
    ComPtr<ITfSource> source_;
    DWORD cookie_ = TF_INVALID_COOKIE;

public:
    explicit operator bool() const noexcept { return source_; }
    HRESULT advise(IUnknown* from, REFIID id, IUnknown* sink) noexcept {
        HRESULT hr = query(from, IID_ITfSource, source_);
        if (source_) hr = source_->AdviseSink(id, sink, &cookie_);
        if (FAILED(hr)) drop();
        return hr;
    }
    /** 失敗時保留訂閱讓呼叫端之後重試；主機已不認得這個訂閱則視為完成。 */
    HRESULT unadvise() noexcept {
        const HRESULT hr = source_ && cookie_ != TF_INVALID_COOKIE ? source_->UnadviseSink(cookie_) : S_OK;
        return hr == CONNECT_E_NOCONNECTION ? S_OK : hr;
    }
    void drop() noexcept {
        cookie_ = TF_INVALID_COOKIE;
        source_.reset();
    }
    void cancel() noexcept {
        unadvise();
        drop();
    }
};

/** 在範圍內改變一個值，離開時還原。 */
template <typename T> class ValueScope {
    T& target_;
    const T previous_;

public:
    ValueScope(T& target, T value) noexcept : target_(target), previous_(std::exchange(target, value)) {}
    ValueScope(const ValueScope&) = delete;
    ~ValueScope() { target_ = previous_; }
};

} // namespace boshiamy::text_service
#endif
