#ifndef LIUKAI_WINDOWS_TSF_TEST_MANAGER_HPP
#define LIUKAI_WINDOWS_TSF_TEST_MANAGER_HPP

#include <windows.h>
#include <msctf.h>
#include <ctfutb.h>
#include <oleauto.h>
#include <olectl.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class TsfTestManager final {
public:
    enum class UiPublication {
        Begin,
        Update
    };
    using UiObserver=std::function<void(UiPublication)>;

private:
    class Adapter final
        : public ITfThreadMgrEx,
          public ITfSource,
          public ITfCompartmentMgr,
          public ITfUIElementMgr,
          public ITfLangBarItemMgr,
          public ITfKeystrokeMgr {
        struct PreservedKey {
            GUID command;
            TF_PRESERVEDKEY key;
            std::wstring description;
        };

        std::atomic<ULONG> refs_{1};
        ITfThreadMgr* real_;
        ITfThreadMgrEx* extended_=nullptr;
        ITfSource* source_=nullptr;
        ITfCompartmentMgr* compartments_=nullptr;
        ITfUIElementMgr* ui_elements_=nullptr;
        ITfLangBarItemMgr* language_bar_=nullptr;
        TfClientId expected_client_;
        ITfKeyEventSink* key_sink_=nullptr;
        unsigned advice_calls_=0;
        unsigned unadvice_calls_=0;
        HRESULT advice_result_=E_UNEXPECTED;
        HRESULT unadvice_result_=E_UNEXPECTED;
        std::vector<PreservedKey> preserved_;
        bool ui_observer_pending_=false;
        UiPublication observed_ui_publication_=UiPublication::Begin;
        UiObserver ui_observer_;
        bool ui_result_pending_=false;
        UiPublication overridden_ui_publication_=UiPublication::Begin;
        HRESULT ui_result_=S_OK;

        static bool same_key(
            const TF_PRESERVEDKEY& first,
            const TF_PRESERVEDKEY& second) {
            return first.uVKey==second.uVKey&&
                first.uModifiers==second.uModifiers;
        }

    public:
        Adapter(ITfThreadMgr* real,TfClientId client)
            : real_(real),expected_client_(client) {
            real_->AddRef();
            real_->QueryInterface(
                IID_ITfThreadMgrEx,
                reinterpret_cast<void**>(&extended_));
            real_->QueryInterface(
                IID_ITfSource,
                reinterpret_cast<void**>(&source_));
            real_->QueryInterface(
                IID_ITfCompartmentMgr,
                reinterpret_cast<void**>(&compartments_));
            real_->QueryInterface(
                IID_ITfUIElementMgr,
                reinterpret_cast<void**>(&ui_elements_));
            real_->QueryInterface(
                IID_ITfLangBarItemMgr,
                reinterpret_cast<void**>(&language_bar_));
        }

        Adapter(const Adapter&)=delete;
        Adapter& operator=(const Adapter&)=delete;

        ~Adapter() {
            ITfKeyEventSink* key_sink=key_sink_;
            key_sink_=nullptr;
            if(key_sink)key_sink->Release();
            if(language_bar_)language_bar_->Release();
            if(ui_elements_)ui_elements_->Release();
            if(compartments_)compartments_->Release();
            if(source_)source_->Release();
            if(extended_)extended_->Release();
            real_->Release();
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(
            REFIID iid,void** output) override {
            if(!output)return E_POINTER;
            *output=nullptr;
            if(IsEqualIID(iid,IID_IUnknown)) {
                *output=static_cast<IUnknown*>(
                    static_cast<ITfThreadMgrEx*>(this));
            } else if(IsEqualIID(iid,IID_ITfThreadMgr)) {
                *output=static_cast<ITfThreadMgr*>(
                    static_cast<ITfThreadMgrEx*>(this));
            } else if(IsEqualIID(iid,IID_ITfThreadMgrEx)&&extended_) {
                *output=static_cast<ITfThreadMgrEx*>(this);
            } else if(IsEqualIID(iid,IID_ITfSource)&&source_) {
                *output=static_cast<ITfSource*>(this);
            } else if(IsEqualIID(iid,IID_ITfCompartmentMgr)&&
                      compartments_) {
                *output=static_cast<ITfCompartmentMgr*>(this);
            } else if(IsEqualIID(iid,IID_ITfUIElementMgr)&&ui_elements_) {
                *output=static_cast<ITfUIElementMgr*>(this);
            } else if(IsEqualIID(iid,IID_ITfLangBarItemMgr)&&
                      language_bar_) {
                *output=static_cast<ITfLangBarItemMgr*>(this);
            } else if(IsEqualIID(iid,IID_ITfKeystrokeMgr)) {
                *output=static_cast<ITfKeystrokeMgr*>(this);
            } else {
                return E_NOINTERFACE;
            }
            AddRef();
            return S_OK;
        }

        ULONG STDMETHODCALLTYPE AddRef() override {
            return refs_.fetch_add(1,std::memory_order_relaxed)+1;
        }

        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG remaining=
                refs_.fetch_sub(1,std::memory_order_acq_rel)-1;
            if(!remaining)delete this;
            return remaining;
        }

        ULONG ref_count() const {
            return refs_.load(std::memory_order_acquire);
        }

        // Application ThreadMgr activation remains owned by the fixture.
        HRESULT STDMETHODCALLTYPE Activate(TfClientId* client) override {
            if(!client)return E_POINTER;
            *client=expected_client_;
            return S_FALSE;
        }

        HRESULT STDMETHODCALLTYPE Deactivate() override {
            return E_NOTIMPL;
        }

        HRESULT STDMETHODCALLTYPE CreateDocumentMgr(ITfDocumentMgr** document)override{return real_->CreateDocumentMgr(document);}
        HRESULT STDMETHODCALLTYPE EnumDocumentMgrs(IEnumTfDocumentMgrs** documents)override{return real_->EnumDocumentMgrs(documents);}
        HRESULT STDMETHODCALLTYPE GetFocus(ITfDocumentMgr** document)override{return real_->GetFocus(document);}
        HRESULT STDMETHODCALLTYPE SetFocus(ITfDocumentMgr* document)override{return real_->SetFocus(document);}
        HRESULT STDMETHODCALLTYPE AssociateFocus(HWND window,ITfDocumentMgr* document,ITfDocumentMgr** previous)override{return real_->AssociateFocus(window,document,previous);}
        HRESULT STDMETHODCALLTYPE IsThreadFocus(WINBOOL* focused)override{return real_->IsThreadFocus(focused);}
        HRESULT STDMETHODCALLTYPE GetFunctionProvider(REFCLSID clsid,ITfFunctionProvider** provider)override{return real_->GetFunctionProvider(clsid,provider);}
        HRESULT STDMETHODCALLTYPE EnumFunctionProviders(IEnumTfFunctionProviders** providers)override{return real_->EnumFunctionProviders(providers);}
        HRESULT STDMETHODCALLTYPE GetGlobalCompartment(ITfCompartmentMgr** compartments)override{return real_->GetGlobalCompartment(compartments);}
        HRESULT STDMETHODCALLTYPE ActivateEx(TfClientId* client,DWORD)override{if(!client)return E_POINTER;*client=expected_client_;return S_FALSE;}
        HRESULT STDMETHODCALLTYPE GetActiveFlags(DWORD* flags)override{return extended_->GetActiveFlags(flags);}

        HRESULT STDMETHODCALLTYPE AdviseSink(REFIID iid,IUnknown* sink,DWORD* cookie)override{return source_->AdviseSink(iid,sink,cookie);}
        HRESULT STDMETHODCALLTYPE UnadviseSink(DWORD cookie)override{return source_->UnadviseSink(cookie);}
        HRESULT STDMETHODCALLTYPE GetCompartment(REFGUID id,ITfCompartment** compartment)override{return compartments_->GetCompartment(id,compartment);}
        HRESULT STDMETHODCALLTYPE ClearCompartment(TfClientId client,REFGUID id)override{return compartments_->ClearCompartment(client,id);}
        HRESULT STDMETHODCALLTYPE EnumCompartments(IEnumGUID** compartments)override{return compartments_->EnumCompartments(compartments);}

        HRESULT prepare_ui_publication(
            UiPublication publication,bool* overridden) noexcept {
            if(!overridden)return E_POINTER;
            *overridden=false;
            UiObserver observer;
            if(ui_observer_pending_&&
               observed_ui_publication_==publication){
                ui_observer_pending_=false;
                observer=std::move(ui_observer_);
            }
            HRESULT replacement=S_OK;
            if(ui_result_pending_&&
               overridden_ui_publication_==publication){
                ui_result_pending_=false;
                replacement=ui_result_;
                *overridden=true;
            }
            if(observer){
                try{observer(publication);}
                catch(...){
                    *overridden=true;
                    return E_UNEXPECTED;
                }
            }
            return replacement;
        }

        HRESULT STDMETHODCALLTYPE BeginUIElement(ITfUIElement* element,WINBOOL* show,DWORD* id)override{
            bool overridden=false;
            const HRESULT result=prepare_ui_publication(
                UiPublication::Begin,&overridden);
            if(FAILED(result)||overridden){
                if(show)*show=FALSE;
                if(id)*id=0xffffffffu;
                return result;
            }
            return ui_elements_->BeginUIElement(element,show,id);
        }
        HRESULT STDMETHODCALLTYPE UpdateUIElement(DWORD id)override{
            bool overridden=false;
            const HRESULT result=prepare_ui_publication(
                UiPublication::Update,&overridden);
            return FAILED(result)||overridden?
                result:ui_elements_->UpdateUIElement(id);
        }
        HRESULT STDMETHODCALLTYPE EndUIElement(DWORD id)override{return ui_elements_->EndUIElement(id);}
        HRESULT STDMETHODCALLTYPE GetUIElement(DWORD id,ITfUIElement** element)override{return ui_elements_->GetUIElement(id,element);}
        HRESULT STDMETHODCALLTYPE EnumUIElements(IEnumTfUIElements** elements)override{return ui_elements_->EnumUIElements(elements);}

        HRESULT STDMETHODCALLTYPE EnumItems(IEnumTfLangBarItems** items)override{return language_bar_->EnumItems(items);}
        HRESULT STDMETHODCALLTYPE GetItem(REFGUID id,ITfLangBarItem** item)override{return language_bar_->GetItem(id,item);}
        HRESULT STDMETHODCALLTYPE AddItem(ITfLangBarItem* item)override{return language_bar_->AddItem(item);}
        HRESULT STDMETHODCALLTYPE RemoveItem(ITfLangBarItem* item)override{return language_bar_->RemoveItem(item);}
        HRESULT STDMETHODCALLTYPE AdviseItemSink(ITfLangBarItemSink* sink,DWORD* cookie,REFGUID item)override{return language_bar_->AdviseItemSink(sink,cookie,item);}
        HRESULT STDMETHODCALLTYPE UnadviseItemSink(DWORD cookie)override{return language_bar_->UnadviseItemSink(cookie);}
        HRESULT STDMETHODCALLTYPE GetItemFloatingRect(DWORD thread,REFGUID item,RECT* rectangle)override{return language_bar_->GetItemFloatingRect(thread,item,rectangle);}
        HRESULT STDMETHODCALLTYPE GetItemsStatus(ULONG count,const GUID* items,DWORD* status)override{return language_bar_->GetItemsStatus(count,items,status);}
        HRESULT STDMETHODCALLTYPE GetItemNum(ULONG* count)override{return language_bar_->GetItemNum(count);}
        HRESULT STDMETHODCALLTYPE GetItems(ULONG count,ITfLangBarItem** items,TF_LANGBARITEMINFO* info,DWORD* status,ULONG* fetched)override{return language_bar_->GetItems(count,items,info,status,fetched);}
        HRESULT STDMETHODCALLTYPE AdviseItemsSink(ULONG count,ITfLangBarItemSink** sinks,const GUID* items,DWORD* cookies)override{return language_bar_->AdviseItemsSink(count,sinks,items,cookies);}
        HRESULT STDMETHODCALLTYPE UnadviseItemsSink(ULONG count,DWORD* cookies)override{return language_bar_->UnadviseItemsSink(count,cookies);}

        HRESULT STDMETHODCALLTYPE AdviseKeyEventSink(
            TfClientId client,ITfKeyEventSink* sink,
            WINBOOL foreground) override {
            ++advice_calls_;
            if(client!=expected_client_||foreground!=TRUE||!sink) {
                advice_result_=E_INVALIDARG;
                return advice_result_;
            }
            if(key_sink_) {
                advice_result_=CONNECT_E_ADVISELIMIT;
                return advice_result_;
            }
            sink->AddRef();
            key_sink_=sink;
            advice_result_=S_OK;
            return advice_result_;
        }

        HRESULT STDMETHODCALLTYPE UnadviseKeyEventSink(
            TfClientId client) override {
            ++unadvice_calls_;
            if(client!=expected_client_||!key_sink_) {
                unadvice_result_=E_INVALIDARG;
                return unadvice_result_;
            }
            ITfKeyEventSink* sink=key_sink_;
            key_sink_=nullptr;
            sink->Release();
            unadvice_result_=S_OK;
            return unadvice_result_;
        }

        HRESULT STDMETHODCALLTYPE GetForeground(CLSID* clsid)override{if(!clsid)return E_POINTER;*clsid=GUID_NULL;return key_sink_?S_OK:S_FALSE;}
        HRESULT STDMETHODCALLTYPE TestKeyDown(WPARAM,LPARAM,WINBOOL* eaten)override{if(!eaten)return E_POINTER;*eaten=FALSE;return E_NOTIMPL;}
        HRESULT STDMETHODCALLTYPE TestKeyUp(WPARAM,LPARAM,WINBOOL* eaten)override{if(!eaten)return E_POINTER;*eaten=FALSE;return E_NOTIMPL;}
        HRESULT STDMETHODCALLTYPE KeyDown(WPARAM,LPARAM,WINBOOL* eaten)override{if(!eaten)return E_POINTER;*eaten=FALSE;return E_NOTIMPL;}
        HRESULT STDMETHODCALLTYPE KeyUp(WPARAM,LPARAM,WINBOOL* eaten)override{if(!eaten)return E_POINTER;*eaten=FALSE;return E_NOTIMPL;}
        HRESULT STDMETHODCALLTYPE GetPreservedKey(ITfContext*,const TF_PRESERVEDKEY* key,GUID* command)override{
            if(!key||!command)return E_POINTER;*command=GUID_NULL;
            for(const auto& entry:preserved_)if(same_key(*key,entry.key)){*command=entry.command;return S_OK;}
            return S_FALSE;
        }
        HRESULT STDMETHODCALLTYPE IsPreservedKey(REFGUID command,const TF_PRESERVEDKEY* key,WINBOOL* registered)override{
            if(!key||!registered)return E_POINTER;*registered=FALSE;
            for(const auto& entry:preserved_)if(IsEqualGUID(command,entry.command)&&same_key(*key,entry.key)){*registered=TRUE;break;}
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE PreserveKey(TfClientId client,REFGUID command,const TF_PRESERVEDKEY* key,const WCHAR* description,ULONG length)override{
            if(client!=expected_client_||!key||(!description&&length))return E_INVALIDARG;
            for(const auto& entry:preserved_)if(IsEqualGUID(command,entry.command)&&same_key(*key,entry.key))return TF_E_ALREADY_EXISTS;
            preserved_.push_back({command,*key,description?std::wstring(description,length):std::wstring()});
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE UnpreserveKey(REFGUID command,const TF_PRESERVEDKEY* key)override{
            if(!key)return E_POINTER;
            for(auto entry=preserved_.begin();entry!=preserved_.end();++entry)
                if(IsEqualGUID(command,entry->command)&&same_key(*key,entry->key)){preserved_.erase(entry);return S_OK;}
            return CONNECT_E_NOCONNECTION;
        }
        HRESULT STDMETHODCALLTYPE SetPreservedKeyDescription(REFGUID command,const WCHAR* description,ULONG length)override{
            if(!description&&length)return E_INVALIDARG;
            for(auto& entry:preserved_)if(IsEqualGUID(command,entry.command)){entry.description=description?std::wstring(description,length):std::wstring();return S_OK;}
            return E_INVALIDARG;
        }
        HRESULT STDMETHODCALLTYPE GetPreservedKeyDescription(REFGUID command,BSTR* description)override{
            if(!description)return E_POINTER;*description=nullptr;
            for(const auto& entry:preserved_)if(IsEqualGUID(command,entry.command)){*description=SysAllocStringLen(entry.description.data(),static_cast<UINT>(entry.description.size()));return *description?S_OK:E_OUTOFMEMORY;}
            return E_INVALIDARG;
        }
        HRESULT STDMETHODCALLTYPE SimulatePreservedKey(ITfContext*,REFGUID,WINBOOL* eaten)override{if(!eaten)return E_POINTER;*eaten=FALSE;return E_NOTIMPL;}

        bool advised_once_to(
            TfClientId client,ITfKeyEventSink* sink) const {
            return advice_calls_==1&&advice_result_==S_OK&&
                client==expected_client_&&key_sink_==sink;
        }

        bool unadvised_once() const {
            return unadvice_calls_==1&&unadvice_result_==S_OK&&
                !key_sink_&&preserved_.empty();
        }

        std::size_t preserved_key_count() const {
            return preserved_.size();
        }

        void observe_next_ui_publication(
            UiPublication publication,UiObserver observer) {
            ui_observer_pending_=true;
            observed_ui_publication_=publication;
            ui_observer_=std::move(observer);
        }

        void override_next_ui_publication(
            UiPublication publication,HRESULT result) {
            if(SUCCEEDED(result))return;
            ui_result_pending_=true;
            overridden_ui_publication_=publication;
            ui_result_=result;
        }

        bool ui_test_controls_pending() const {
            return ui_observer_pending_||ui_result_pending_;
        }
    };

    struct ReleaseAdapter {
        void operator()(Adapter* adapter) const {
            adapter->Release();
        }
    };

    std::unique_ptr<Adapter,ReleaseAdapter> adapter_;

public:
    TsfTestManager(ITfThreadMgr* real,TfClientId client)
        : adapter_(new Adapter(real,client)) {}

    TsfTestManager(const TsfTestManager&)=delete;
    TsfTestManager& operator=(const TsfTestManager&)=delete;

    ITfThreadMgr* get() const {
        return static_cast<ITfThreadMgr*>(
            static_cast<ITfThreadMgrEx*>(adapter_.get()));
    }

    bool advised_once_to(
        TfClientId client,ITfKeyEventSink* sink) const {
        return adapter_->advised_once_to(client,sink);
    }

    bool unadvised_once() const {
        return adapter_->unadvised_once();
    }

    std::size_t preserved_key_count() const {
        return adapter_->preserved_key_count();
    }

    ULONG ref_count() const {
        return adapter_->ref_count();
    }

    void observe_next_ui_publication(
        UiPublication publication,UiObserver observer) {
        adapter_->observe_next_ui_publication(
            publication,std::move(observer));
    }

    void override_next_ui_publication(
        UiPublication publication,HRESULT result) {
        adapter_->override_next_ui_publication(publication,result);
    }

    bool ui_test_controls_pending() const {
        return adapter_->ui_test_controls_pending();
    }
};

#endif
