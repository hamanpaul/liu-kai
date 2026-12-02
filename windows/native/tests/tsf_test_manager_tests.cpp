#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <msctf.h>
#include <objbase.h>

#include <atomic>
#include <iostream>
#include <memory>

#include "tsf_test_manager.hpp"

class CountingKeySink final : public ITfKeyEventSink {
    std::atomic<ULONG> refs_{1};
    unsigned release_calls_=0;

public:
    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid,void** output) override {
        if(!output)return E_POINTER;
        *output=nullptr;
        if(!IsEqualIID(iid,IID_IUnknown)&&
           !IsEqualIID(iid,IID_ITfKeyEventSink)) {
            return E_NOINTERFACE;
        }
        *output=static_cast<ITfKeyEventSink*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.fetch_add(1,std::memory_order_relaxed)+1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ++release_calls_;
        return refs_.fetch_sub(1,std::memory_order_acq_rel)-1;
    }

    HRESULT STDMETHODCALLTYPE OnSetFocus(WINBOOL) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnTestKeyDown(
        ITfContext*,WPARAM,LPARAM,WINBOOL* eaten) override {
        if(eaten)*eaten=FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnTestKeyUp(
        ITfContext*,WPARAM,LPARAM,WINBOOL* eaten) override {
        if(eaten)*eaten=FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnKeyDown(
        ITfContext*,WPARAM,LPARAM,WINBOOL* eaten) override {
        if(eaten)*eaten=FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnKeyUp(
        ITfContext*,WPARAM,LPARAM,WINBOOL* eaten) override {
        if(eaten)*eaten=FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPreservedKey(
        ITfContext*,REFGUID,WINBOOL* eaten) override {
        if(eaten)*eaten=FALSE;
        return S_OK;
    }

    ULONG ref_count() const {
        return refs_.load(std::memory_order_acquire);
    }

    unsigned release_calls() const {
        return release_calls_;
    }
};

#define REQUIRE_TEST(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return false; \
    } \
} while (0)

static bool verify_lifetimes(ITfThreadMgr* real,TfClientId client) {
    {
        CountingKeySink sink;
        auto adapter=
            std::make_unique<TsfTestManager>(real,client);
        ITfThreadMgr* thread=nullptr;
        ITfKeystrokeMgr* keys=nullptr;
        IUnknown* canonical=nullptr;
        IUnknown* thread_identity=nullptr;
        IUnknown* key_identity=nullptr;
        REQUIRE_TEST(adapter->get()->QueryInterface(
            IID_ITfThreadMgr,reinterpret_cast<void**>(&thread))==S_OK);
        REQUIRE_TEST(adapter->get()->QueryInterface(
            IID_ITfKeystrokeMgr,reinterpret_cast<void**>(&keys))==S_OK);
        REQUIRE_TEST(adapter->get()->QueryInterface(
            IID_IUnknown,reinterpret_cast<void**>(&canonical))==S_OK);
        REQUIRE_TEST(thread->QueryInterface(
            IID_IUnknown,reinterpret_cast<void**>(&thread_identity))==S_OK);
        REQUIRE_TEST(keys->QueryInterface(
            IID_IUnknown,reinterpret_cast<void**>(&key_identity))==S_OK);
        REQUIRE_TEST(
            canonical==thread_identity&&canonical==key_identity);
        key_identity->Release();
        thread_identity->Release();
        canonical->Release();
        keys->Release();
        thread->Release();
        REQUIRE_TEST(adapter->ref_count()==1);

        REQUIRE_TEST(adapter->get()->QueryInterface(
            IID_ITfKeystrokeMgr,reinterpret_cast<void**>(&keys))==S_OK);
        const GUID command={
            0x3d5b8ec1,0xa710,0x4f26,
            {0x9a,0x32,0x51,0x6c,0xb3,0x6f,0x12,0x11}};
        const TF_PRESERVEDKEY key={VK_SPACE,TF_MOD_CONTROL};
        const TF_PRESERVEDKEY other_key={VK_SPACE,TF_MOD_SHIFT};
        REQUIRE_TEST(keys->PreserveKey(
            client,command,&key,L"x",1)==S_OK);
        REQUIRE_TEST(keys->PreserveKey(
            client,command,&key,L"x",1)==TF_E_ALREADY_EXISTS);
        REQUIRE_TEST(adapter->preserved_key_count()==1);
        REQUIRE_TEST(keys->PreserveKey(
            client,command,&other_key,L"y",1)==S_OK);
        REQUIRE_TEST(adapter->preserved_key_count()==2);
        REQUIRE_TEST(keys->UnpreserveKey(command,&other_key)==S_OK);
        REQUIRE_TEST(keys->UnpreserveKey(command,&key)==S_OK);
        REQUIRE_TEST(keys->AdviseKeyEventSink(
            client,&sink,TRUE)==S_OK);
        REQUIRE_TEST(adapter->advised_once_to(client,&sink));
        REQUIRE_TEST(keys->UnadviseKeyEventSink(client)==S_OK);
        REQUIRE_TEST(adapter->unadvised_once());
        REQUIRE_TEST(sink.ref_count()==1&&sink.release_calls()==1);
        keys->Release();
        REQUIRE_TEST(adapter->ref_count()==1);
    }

    CountingKeySink residual;
    {
        auto adapter=
            std::make_unique<TsfTestManager>(real,client);
        ITfKeystrokeMgr* keys=nullptr;
        REQUIRE_TEST(adapter->get()->QueryInterface(
            IID_ITfKeystrokeMgr,reinterpret_cast<void**>(&keys))==S_OK);
        REQUIRE_TEST(keys->AdviseKeyEventSink(
            client,&residual,TRUE)==S_OK);
        REQUIRE_TEST(adapter->advised_once_to(client,&residual));
        REQUIRE_TEST(residual.ref_count()==2);
        keys->Release();
        REQUIRE_TEST(adapter->ref_count()==1);
    }
    REQUIRE_TEST(
        residual.ref_count()==1&&residual.release_calls()==1);
    return true;
}

int main() {
    HRESULT initialized=
        CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(initialized))return 1;
    ITfThreadMgr* real=nullptr;
    if(CoCreateInstance(
        CLSID_TF_ThreadMgr,nullptr,CLSCTX_INPROC_SERVER,
        IID_ITfThreadMgr,reinterpret_cast<void**>(&real))!=S_OK) {
        CoUninitialize();
        return 1;
    }
    ITfThreadMgrEx* extended=nullptr;
    TfClientId client=0;
    bool setup=real->QueryInterface(
        IID_ITfThreadMgrEx,reinterpret_cast<void**>(&extended))==S_OK;
    if(setup) {
        setup=extended->ActivateEx(
            &client,TF_TMAE_NOACTIVATETIP)==S_OK;
        extended->Release();
    }
    const bool passed=setup&&verify_lifetimes(real,client);
    const HRESULT deactivated=real->Deactivate();
    real->Release();
    CoUninitialize();
    if(!passed||deactivated!=S_OK)return 1;
    std::cout<<"TSF test manager lifetime, identity and preserved keys passed\n";
    return 0;
}
