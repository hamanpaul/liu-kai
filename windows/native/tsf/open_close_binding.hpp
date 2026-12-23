#ifndef BOSHIAMY_OPEN_CLOSE_BINDING_HPP
#define BOSHIAMY_OPEN_CLOSE_BINDING_HPP

#include "com_support.hpp"

#include <functional>
#include <memory>
#include <mutex>

namespace boshiamy {

// The owner and callback run on the TSF STA; this object does not marshal callback calls.
class OpenCloseBinding {
    class Sink final : public com::Object<com::Exposed<ITfCompartmentEventSink, IID_ITfCompartmentEventSink>> {
        std::shared_ptr<void> lifetime_;
        std::recursive_mutex mutex_;
        std::function<void()> callback_;
        GUID watched_guid_;

    public:
        Sink(std::function<void()> callback, std::shared_ptr<void> lifetime, REFGUID watched_guid)
            : lifetime_(std::move(lifetime)), callback_(std::move(callback)), watched_guid_(watched_guid) {}
        HRESULT STDMETHODCALLTYPE OnChange(REFGUID guid) override {
            if (guid != watched_guid_) return S_OK;
            // callback 可能解除訂閱；自己與正在執行的 callback 都要活到呼叫結束。
            const com::Ref<Sink> pin(this);
            try {
                const std::lock_guard<std::recursive_mutex> lock(mutex_);
                if (const auto callback = callback_) callback();
                return S_OK;
            } catch (const std::bad_alloc&) {
                return E_OUTOFMEMORY;
            } catch (...) {
                return E_FAIL;
            }
        }
        void disable() {
            const std::lock_guard<std::recursive_mutex> lock(mutex_);
            callback_ = {};
        }
    };

    com::Subscription events_;
    com::Ref<Sink> sink_;
    com::Ref<ITfCompartment> compartment_; // 訂閱期間才有值。
    TfClientId client_ = 0;

    HRESULT store(LONG value) {
        VARIANT variant;
        VariantInit(&variant);
        variant.vt = VT_I4;
        variant.lVal = value;
        return compartment_->SetValue(client_, &variant);
    }

public:
    OpenCloseBinding() = default;
    OpenCloseBinding(const OpenCloseBinding&) = delete;
    OpenCloseBinding& operator=(const OpenCloseBinding&) = delete;
    ~OpenCloseBinding() { detach(); }

    HRESULT attach(ITfThreadMgr* manager, TfClientId client, std::function<void()> callback,
                   std::shared_ptr<void> lifetime = {}, REFGUID guid = GUID_COMPARTMENT_KEYBOARD_OPENCLOSE) {
        if (!manager) return E_INVALIDARG;
        com::Ref<ITfCompartment> compartment;
        HRESULT hr = detach();
        if (SUCCEEDED(hr)) hr = com::open_compartment(manager, guid, compartment);
        return FAILED(hr) ? hr : attach(compartment, client, std::move(callback), std::move(lifetime), guid);
    }

    HRESULT attach(ITfCompartment* compartment, TfClientId client, std::function<void()> callback,
                   std::shared_ptr<void> lifetime = {}, REFGUID guid = GUID_COMPARTMENT_KEYBOARD_OPENCLOSE) {
        if (!compartment) return E_INVALIDARG;
        HRESULT hr = detach();
        if (FAILED(hr)) return hr;
        const auto sink = com::adopt(new (std::nothrow) Sink(std::move(callback), std::move(lifetime), guid));
        if (!sink) return E_OUTOFMEMORY;
        hr = events_.advise(compartment, IID_ITfCompartmentEventSink, sink);
        if (FAILED(hr)) {
            sink->disable();
            return hr;
        }
        sink_ = sink;
        compartment_ = compartment;
        client_ = client;
        return S_OK;
    }

    HRESULT read_long(LONG& result) const {
        return compartment_ ? com::read_long(compartment_, result) : E_UNEXPECTED;
    }

    HRESULT update_bits(DWORD mask, DWORD bits) {
        LONG current = 0;
        const HRESULT hr = read_long(current);
        if (FAILED(hr)) return hr;
        const LONG updated = static_cast<LONG>((current & ~mask) | (bits & mask));
        return updated == current ? S_FALSE : store(updated);
    }

    HRESULT read(bool& open) const {
        LONG value = 0;
        const HRESULT hr = read_long(value);
        if (hr == S_OK) open = value != 0;
        return hr;
    }

    HRESULT write(bool open) {
        bool current = false;
        const HRESULT hr = read(current);
        if (FAILED(hr)) return hr;
        return hr == S_OK && current == open ? S_FALSE : store(open);
    }

    HRESULT detach() {
        if (!compartment_) return S_FALSE;
        sink_->disable();
        const HRESULT hr = events_.unadvise();
        if (FAILED(hr)) return hr;
        sink_.reset();
        compartment_.reset();
        return S_OK;
    }

    bool subscribed() const { return compartment_; }
};

} // namespace boshiamy

#endif
