#ifndef LIUKAI_TSF_COM_SUPPORT_HPP
#define LIUKAI_TSF_COM_SUPPORT_HPP

#include <windows.h>
#include <msctf.h>
#include <oleauto.h>

#include <atomic>
#include <string_view>
#include <utility>

/** TSF 元件共用的 COM 樣板：參考持有、IUnknown 實作、BSTR 與 compartment 的整數值。 */
namespace boshiamy::com {

/** 持有一個參考。由指標建構時自行 AddRef；put() 與 query() 接手對方已經加過的參考，只能用在還是空的時候。 */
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
    ~Ref() {
        if (value_) value_->Release();
    }
    operator T*() const noexcept { return value_; }
    T* operator->() const noexcept { return value_; }
    T** put() noexcept { return &value_; }
    HRESULT query(IUnknown* source, REFIID iid) noexcept {
        return source->QueryInterface(iid, reinterpret_cast<void**>(&value_));
    }
};

/** IUnknown 的共同實作，初始參考數為 1；衍生類別只回答自己支援哪些 IID。 */
template <class... Interfaces>
class Object : public Interfaces... {
    std::atomic<ULONG> references_{1};

    virtual void* find_interface(REFIID iid) noexcept = 0;

public:
    virtual ~Object() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = find_interface(iid);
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

/** 例外不可以穿過 COM 邊界。 */
template <class Call>
HRESULT guarded(HRESULT on_exception, Call call) noexcept {
    try {
        return call();
    } catch (...) {
        return on_exception;
    }
}

/** 有些實作回報成功卻沒有給物件。 */
template <class T>
HRESULT require(HRESULT hr, const Ref<T>& object) noexcept {
    return hr == S_OK && !object ? E_UNEXPECTED : hr;
}

inline HRESULT copy_bstr(std::wstring_view text, BSTR* out) noexcept {
    if (!out) return E_POINTER;
    *out = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    return *out ? S_OK : E_OUTOFMEMORY;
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
