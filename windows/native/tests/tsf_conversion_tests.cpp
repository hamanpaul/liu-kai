#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <msctf.h>
#include <objbase.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include "../tsf/service.cpp"
#include "../tsf/compartment_ids.hpp"
#include "tsf_test_manager.hpp"
#define REQUIRE(x) do{if(!(x)){std::cerr<<#x<<" failed at line "<<__LINE__<<"\n";return 1;}}while(0)
static HRESULT compartment(ITfThreadMgr* mgr,TfClientId client,REFGUID guid,LONG& flags,bool write){
 ITfCompartmentMgr* cm=nullptr;HRESULT hr=mgr->QueryInterface(IID_ITfCompartmentMgr,reinterpret_cast<void**>(&cm));if(FAILED(hr))return hr;
 ITfCompartment* value=nullptr;hr=cm->GetCompartment(guid,&value);cm->Release();if(FAILED(hr))return hr;
 VARIANT v;VariantInit(&v);if(write){v.vt=VT_I4;v.lVal=flags;hr=value->SetValue(client,&v);}else{hr=value->GetValue(&v);if(hr==S_OK){if(v.vt==VT_I4)flags=v.lVal;else hr=DISP_E_TYPEMISMATCH;}}VariantClear(&v);value->Release();return hr;
}
int main(){
 REQUIRE(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)==S_OK);
 auto dictionary=dll_directory()/L"dictionary.tsv",settings=dll_directory()/L"conversion-settings.conf";
 {std::ofstream f(dictionary,std::ios::binary);f<<"section\tcode\ttext\tfreq\torder\nTRADITIONAL\ta\t甲\t1\t1\n";REQUIRE(f.good());}
 boshiamy::Settings configuration;configuration.inherit_system=false;configuration.default_english=true;configuration.save(settings);
 ITfThreadMgr* mgr=nullptr;REQUIRE(CoCreateInstance(CLSID_TF_ThreadMgr,nullptr,CLSCTX_INPROC_SERVER,IID_ITfThreadMgr,reinterpret_cast<void**>(&mgr))==S_OK);TfClientId client=0;
 // This test owns the Service under test; do not activate another registered TIP.
 ITfThreadMgrEx* isolated=nullptr;REQUIRE(mgr->QueryInterface(IID_ITfThreadMgrEx,reinterpret_cast<void**>(&isolated))==S_OK);
 HRESULT activation=isolated->ActivateEx(&client,TF_TMAE_NOACTIVATETIP);isolated->Release();REQUIRE(activation==S_OK);
 ITfDocumentMgr* document=nullptr;ITfContext* context=nullptr;TfEditCookie cookie=0;REQUIRE(mgr->CreateDocumentMgr(&document)==S_OK);REQUIRE(document->CreateContext(client,0,nullptr,&context,&cookie)==S_OK);REQUIRE(document->Push(context)==S_OK);
 auto set_conversion=[&](LONG flags){return compartment(mgr,client,boshiamy::kConversionCompartment,flags,true);};
 auto flags=[&](){LONG value=-1;if(compartment(mgr,client,boshiamy::kConversionCompartment,value,false)!=S_OK)throw std::runtime_error("conversion read");return value;};
 REQUIRE(set_conversion(0x401)==S_OK);std::cout<<"conversion.seed="<<std::hex<<flags()<<std::dec<<"\n";
 unsigned settings_loads=0,language_bar_syncs=0;bool fail_next_settings_load=false;
 AnalysisServiceTestHooks test_hooks;
 test_hooks.settings_loader=[&](const std::filesystem::path& path){
  ++settings_loads;
  if(fail_next_settings_load){fail_next_settings_load=false;throw std::runtime_error("transient settings read failure");}
  return boshiamy::Settings::load(path);
 };
 test_hooks.language_bar_sync=[&](){++language_bar_syncs;};
 auto* service=new Service(launch_tool_process,settings,boshiamy::AssociatedPhrases{},DoctorScopeReader{},launch_tool_process_arguments,std::move(test_hooks));
 auto service_manager=std::make_unique<TsfTestManager>(mgr,client);REQUIRE(service->Activate(service_manager->get(),client)==S_OK);REQUIRE(service->Activate(service_manager->get(),client)==S_OK);REQUIRE(service_manager->advised_once_to(client,static_cast<ITfKeyEventSink*>(service)));REQUIRE(service_manager->preserved_key_count()==2);REQUIRE(settings_loads==1);auto* bar=service->language_bar_item();REQUIRE(bar&&bar->display_state().english&&!bar->display_state().fullwidth&&flags()==0x400);
 auto reload_unhandled=[&](){BOOL eaten=TRUE;return service->key_down_for_state(context,VK_F1,false,false,false,&eaten)==S_OK&&!eaten;};
 const unsigned unchanged_loads=settings_loads,unchanged_syncs=language_bar_syncs;
 REQUIRE(reload_unhandled());REQUIRE(reload_unhandled());REQUIRE(reload_unhandled());
 REQUIRE(settings_loads==unchanged_loads&&language_bar_syncs==unchanged_syncs);
 std::cout<<"conversion.activated="<<std::hex<<flags()<<" status="<<service->conversion_result()<<std::dec<<"\n";
 REQUIRE(service->menu_command(boshiamy::MenuCommand::Fullwidth)==S_OK);
 std::cout<<"conversion.fullwidth="<<std::hex<<flags()<<" status="<<service->conversion_result()<<std::dec<<"\n";
 REQUIRE(flags()==0x408&&"English fullwidth changes FULLSHAPE, clears NATIVE, and preserves unrelated 0x400");
 REQUIRE(service->menu_command(boshiamy::MenuCommand::Halfwidth)==S_OK&&flags()==0x400);
 auto press=[&](WPARAM key,bool shift=false){BOOL eaten=FALSE;return service->key_down_for_state(context,key,shift,false,false,&eaten)==S_OK&&eaten;};
 REQUIRE(press(VK_SPACE,true)&&flags()==0x408);REQUIRE(press(VK_SPACE,true)&&flags()==0x400);
 REQUIRE(set_conversion(0x809)==S_OK);REQUIRE(!bar->display_state().english&&bar->display_state().fullwidth&&"external NATIVE and FULLSHAPE bits update both language and shape");
 // The existing fullwidth digit case exercises English literal input.
 REQUIRE(set_conversion(0x808)==S_OK);REQUIRE(bar->display_state().english&&bar->display_state().fullwidth);
 REQUIRE(press('1')&&flags()==0x808);
 REQUIRE(set_conversion(0x801)==S_OK);REQUIRE(!bar->display_state().fullwidth&&!bar->display_state().english);
 REQUIRE(set_conversion(0x800)==S_OK);REQUIRE(bar->display_state().english&&!bar->display_state().fullwidth);
 // A standalone Shift tap must persistently change language in either direction.
 auto tap_shift=[&](){BOOL down=FALSE,test_up=FALSE,up=FALSE;const LPARAM scan=static_cast<LPARAM>(0x2a)<<16;
  return service->test_key_down_for_state(context,VK_SHIFT,scan,true,false,false,&down)==S_OK &&
   service->test_key_up_for_state(context,VK_SHIFT,scan,false,false,&test_up)==S_OK && test_up &&
   service->key_up_for_state(context,VK_SHIFT,scan,false,false,&up)==S_OK && up;};
 REQUIRE(tap_shift()&&!bar->display_state().english);
 REQUIRE(tap_shift()&&bar->display_state().english);
 // Back-to-back callbacks must not lose a standalone tap inside the service.
 {bool expected=bar->display_state().english;
  for(int i=0;i<100;++i){expected=!expected;REQUIRE(tap_shift());REQUIRE(bar->display_state().english==expected);}}
 {
  const unsigned before_loads=settings_loads,before_syncs=language_bar_syncs;
  configuration.shift_toggle=false;configuration.save(settings);REQUIRE(reload_unhandled());
  REQUIRE(settings_loads==before_loads+1&&language_bar_syncs==before_syncs+1);
  const bool english=bar->display_state().english;
  REQUIRE(!tap_shift()&&bar->display_state().english==english);
 }
 {
  const unsigned before_loads=settings_loads,before_syncs=language_bar_syncs;
  REQUIRE(std::filesystem::remove(settings));REQUIRE(reload_unhandled());
  REQUIRE(settings_loads==before_loads+1&&language_bar_syncs==before_syncs+1);
  const unsigned missing_loads=settings_loads,missing_syncs=language_bar_syncs;
  REQUIRE(reload_unhandled());REQUIRE(reload_unhandled());
  REQUIRE(settings_loads==missing_loads&&language_bar_syncs==missing_syncs);
  configuration.shift_toggle=false;configuration.save(settings);REQUIRE(reload_unhandled());
  REQUIRE(settings_loads==missing_loads+1&&language_bar_syncs==missing_syncs+1);
  const bool english=bar->display_state().english;
  REQUIRE(!tap_shift()&&bar->display_state().english==english);
 }
 {
  configuration.shift_toggle=true;configuration.save(settings);
  const unsigned before_loads=settings_loads,before_syncs=language_bar_syncs;
  fail_next_settings_load=true;REQUIRE(reload_unhandled());
  REQUIRE(settings_loads==before_loads+1&&language_bar_syncs==before_syncs);
  REQUIRE(!service->settings_load_error().empty());
  REQUIRE(reload_unhandled());
  REQUIRE(settings_loads==before_loads+2&&language_bar_syncs==before_syncs+1);
  REQUIRE(service->settings_load_error().empty());
  const bool english=bar->display_state().english;
  REQUIRE(tap_shift()&&bar->display_state().english==!english);
  REQUIRE(tap_shift()&&bar->display_state().english==english);
 }
 // A host may omit the scan code on the release while supplying it on press.
 {BOOL down=FALSE,test_up=FALSE,up=FALSE;const LPARAM scan=static_cast<LPARAM>(0x2a)<<16;
  REQUIRE(service->test_key_down_for_state(context,VK_SHIFT,scan,true,false,false,&down)==S_OK);
  REQUIRE(service->test_key_up_for_state(context,VK_SHIFT,0,false,false,&test_up)==S_OK&&test_up);
  REQUIRE(service->key_up_for_state(context,VK_SHIFT,0,false,false,&up)==S_OK&&up&&!bar->display_state().english);
  REQUIRE(tap_shift()&&bar->display_state().english);}
 BOOL eaten=TRUE;REQUIRE(service->test_key_down_for_state(context,'1',0,false,false,false,&eaten)==S_OK&&!eaten);REQUIRE(flags()==0x800);
 REQUIRE(service->menu_command(boshiamy::MenuCommand::Chinese)==S_OK);REQUIRE(press('A'));
 REQUIRE(set_conversion(0x809)==S_OK);REQUIRE(bar->display_state().fullwidth);REQUIRE(press(VK_SPACE));
 REQUIRE(press('A')&&press(VK_SPACE,true)&&!bar->display_state().fullwidth&&flags()==0x801);REQUIRE(press(VK_SPACE));
 bar->AddRef();REQUIRE(service->Deactivate()==S_OK);REQUIRE(service_manager->unadvised_once());REQUIRE(service_manager->preserved_key_count()==0);service->Release();REQUIRE(service_manager->ref_count()==1);service_manager.reset();REQUIRE(set_conversion(0x809)==S_OK);REQUIRE(!bar->display_state().fullwidth);bar->Release();
 configuration.inherit_system=true;configuration.save(settings);LONG closed=0;REQUIRE(compartment(mgr,client,GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,closed,true)==S_OK);REQUIRE(set_conversion(0x808)==S_OK);
 auto* inherited=new Service(launch_tool_process,settings);auto inherited_manager=std::make_unique<TsfTestManager>(mgr,client);REQUIRE(inherited->Activate(inherited_manager->get(),client)==S_OK);REQUIRE(inherited->Activate(inherited_manager->get(),client)==S_OK);REQUIRE(inherited_manager->advised_once_to(client,static_cast<ITfKeyEventSink*>(inherited)));REQUIRE(inherited_manager->preserved_key_count()==2);REQUIRE(inherited->language_bar_item()->display_state().english&&inherited->language_bar_item()->display_state().fullwidth&&flags()==0x808);
 REQUIRE(inherited->Deactivate()==S_OK);REQUIRE(inherited_manager->unadvised_once());REQUIRE(inherited_manager->preserved_key_count()==0);inherited->Release();REQUIRE(inherited_manager->ref_count()==1);inherited_manager.reset();document->Pop(TF_POPF_ALL);context->Release();document->Release();mgr->Deactivate();mgr->Release();std::filesystem::remove(dictionary);std::filesystem::remove(settings);CoUninitialize();REQUIRE(DllCanUnloadNow()==S_OK);
 std::cout<<"TSF FULLSHAPE publish, external notifications, flag preservation and inherited shape passed\n";
}
