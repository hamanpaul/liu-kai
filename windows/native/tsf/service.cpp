#include <windows.h>
#include <initguid.h>
#include <objbase.h>
#include <msctf.h>
#include <atomic>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <memory>
#include <string>
#include <filesystem>
#include "../dictionary.hpp"
#include "../keyboard_modes.hpp"
#include "candidate_window.hpp"
#include "candidate_ui_element.hpp"
#include "language_bar.hpp"
#include "text_layout.hpp"
#include "../shift_toggle.hpp"
#include "../settings.hpp"
#include "preserved_keys.hpp"
#include "open_close_binding.hpp"
#include "compartment_ids.hpp"
#include "activation_diagnostics.hpp"
#include "doctor_scope.hpp"
#include "../build_info.hpp"
#include "../doctor_paths.hpp"
#include "../analysis_transport.hpp"

#if LIUKAI_TSF_COLD_START_DIAGNOSTICS
namespace {
using ColdStartSummary = boshiamy::tsf_activation::cold_start::Summary;

bool encode_cold_start_summary(const ColdStartSummary& summary,
 char* output,std::size_t capacity,std::size_t* length) noexcept {
 if(!output||!length||capacity==0)return false;
 const int count=std::snprintf(output,capacity,
  "{\"schema\":\"liukai-tsf-cold-start-summary-v1\","
  "\"activationEntryPoint\":%u,\"activationArgumentFlags\":%u,"
  "\"activationEndHresult\":%d,\"keySinkAdviceHresult\":%d,"
  "\"inheritedOpenHresult\":%d,\"inheritedOpenValue\":%d,"
  "\"inheritedConversionHresult\":%d,"
  "\"inheritedConversionValue\":%d,\"modeEnglishInitial\":%d,"
  "\"modeEnglishCurrent\":%d,\"modeFullwidthInitial\":%d,"
  "\"modeFullwidthCurrent\":%d,\"modeEnglishTransitionTotal\":%u,"
  "\"modeFullwidthTransitionTotal\":%u,\"callbackTotal\":%u,"
  "\"gateTotal\":%u,\"englishTotal\":%u,\"unhandledTotal\":%u,"
  "\"editRequestedTotal\":%u,\"editAppliedTotal\":%u,"
  "\"editFailureTotal\":%u,\"firstEditOuterHresult\":%d,"
  "\"firstEditInnerHresult\":%d,"
  "\"activationBeginOrder\":%u,\"activationEndOrder\":%u,"
  "\"keySinkAdviceOrder\":%u,\"inheritedOpenOrder\":%u,"
  "\"inheritedConversionOrder\":%u,\"modeEnglishTransitionOrder\":%u,"
  "\"modeFullwidthTransitionOrder\":%u,\"callbackOrder\":%u,"
  "\"gateOrder\":%u,\"englishOrder\":%u,\"unhandledOrder\":%u,"
  "\"editRequestedOrder\":%u,\"editAppliedOrder\":%u,"
  "\"editFailureOrder\":%u}\n",
  static_cast<unsigned>(summary.activation_entry_point),
  static_cast<unsigned>(summary.activation_argument_flags),
  static_cast<int>(summary.activation_end_hresult),
  static_cast<int>(summary.key_sink_advice_hresult),
  static_cast<int>(summary.inherited_open_hresult),
  static_cast<int>(summary.inherited_open_value),
  static_cast<int>(summary.inherited_conversion_hresult),
  static_cast<int>(summary.inherited_conversion_value),
  static_cast<int>(summary.mode_english_initial),
  static_cast<int>(summary.mode_english_current),
  static_cast<int>(summary.mode_fullwidth_initial),
  static_cast<int>(summary.mode_fullwidth_current),
  static_cast<unsigned>(summary.mode_english_transition_total),
  static_cast<unsigned>(summary.mode_fullwidth_transition_total),
  static_cast<unsigned>(summary.callback_total),
  static_cast<unsigned>(summary.gate_total),
  static_cast<unsigned>(summary.english_total),
  static_cast<unsigned>(summary.unhandled_total),
  static_cast<unsigned>(summary.edit_requested_total),
  static_cast<unsigned>(summary.edit_applied_total),
  static_cast<unsigned>(summary.edit_failure_total),
  static_cast<int>(summary.first_edit_outer_hresult),
  static_cast<int>(summary.first_edit_inner_hresult),
  static_cast<unsigned>(summary.activation_begin_order),
  static_cast<unsigned>(summary.activation_end_order),
  static_cast<unsigned>(summary.key_sink_advice_order),
  static_cast<unsigned>(summary.inherited_open_order),
  static_cast<unsigned>(summary.inherited_conversion_order),
  static_cast<unsigned>(summary.mode_english_transition_order),
  static_cast<unsigned>(summary.mode_fullwidth_transition_order),
  static_cast<unsigned>(summary.callback_order),
  static_cast<unsigned>(summary.gate_order),
  static_cast<unsigned>(summary.english_order),
  static_cast<unsigned>(summary.unhandled_order),
  static_cast<unsigned>(summary.edit_requested_order),
  static_cast<unsigned>(summary.edit_applied_order),
  static_cast<unsigned>(summary.edit_failure_order));
 if(count<0||static_cast<std::size_t>(count)>=capacity)return false;
 *length=static_cast<std::size_t>(count);return true;
}

bool write_cold_start_summary(
 const ColdStartSummary& summary,void*) noexcept {
 wchar_t local_app_data[32768]{};
 const DWORD copied=GetEnvironmentVariableW(
  L"LOCALAPPDATA",local_app_data,
  static_cast<DWORD>(sizeof(local_app_data)/sizeof(local_app_data[0])));
 if(!copied||copied>=sizeof(local_app_data)/sizeof(local_app_data[0]))
  return false;
 wchar_t directory[32768+16]{},path[32768+128]{};
 const int directory_length=std::swprintf(
  directory,sizeof(directory)/sizeof(directory[0]),L"%ls\\LiuKai",
  local_app_data);
 const int path_length=std::swprintf(
  path,sizeof(path)/sizeof(path[0]),L"%ls\\LiuKai\\%ls-%lu.json",
  local_app_data,
  boshiamy::tsf_activation::cold_start::kSummaryFileStem,
  static_cast<unsigned long>(GetCurrentProcessId()));
 if(directory_length<0||
    directory_length>=static_cast<int>(sizeof(directory)/sizeof(directory[0]))||
    path_length<0||
    path_length>=static_cast<int>(sizeof(path)/sizeof(path[0])))
  return false;
 if(!CreateDirectoryW(directory,nullptr)&&
    GetLastError()!=ERROR_ALREADY_EXISTS)return false;
 char encoded[8192]{};
 std::size_t length=0;
 if(!encode_cold_start_summary(
    summary,encoded,sizeof(encoded),&length))
  return false;
 HANDLE file=CreateFileW(path,GENERIC_WRITE,FILE_SHARE_READ,nullptr,
  CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
 if(file==INVALID_HANDLE_VALUE)return false;
 DWORD written=0;
 const BOOL ok=WriteFile(
  file,encoded,static_cast<DWORD>(length),&written,nullptr);
 const BOOL closed=CloseHandle(file);
 return ok&&written==length&&closed;
}

boshiamy::tsf_activation::cold_start::Recorder&
 cold_start_summary() noexcept {
 static boshiamy::tsf_activation::cold_start::Recorder recorder(
  write_cold_start_summary,nullptr);
 return recorder;
}
} // namespace
#define LIUKAI_COLD_START_DIAGNOSTIC(...) \
 do{cold_start_summary().__VA_ARGS__;}while(false)
#else
#define LIUKAI_COLD_START_DIAGNOSTIC(...) do{}while(false)
#endif

static const CLSID CLSID_BoshiamyTsf={0x5d7c4291,0x2b34,0x4ce8,{0x8a,0x11,0x39,0x62,0x71,0x05,0xc4,0x2e}};
static const GUID GUID_BoshiamyProfile={0x7254a21f,0x6eb1,0x4217,{0xa4,0x2c,0xc2,0x73,0x01,0x17,0x5d,0x90}};
static std::atomic<long> objects{0}, locks{0};
struct ModuleObjectLifetime {ModuleObjectLifetime(){++objects;}~ModuleObjectLifetime(){--objects;}};
static HMODULE dll_module() {
 HMODULE self=nullptr;GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(&CLSID_BoshiamyTsf),&self);return self;
}
static std::filesystem::path dll_directory() {
 wchar_t path[MAX_PATH]{};HMODULE self=dll_module();DWORD n=self?GetModuleFileNameW(self,path,MAX_PATH):0;
 return n?std::filesystem::path(path).parent_path():std::filesystem::path();
}
static std::unique_ptr<boshiamy::Engine> load_engine() {
 try {std::ifstream f(dll_directory()/L"dictionary.tsv",std::ios::binary);if(!f)return {};auto d=boshiamy::load_dictionary(f);auto engine=std::make_unique<boshiamy::Engine>(d.make_engine());
  std::ifstream readings(dll_directory()/L"readings.tsv",std::ios::binary);
  if(readings){try{engine->set_readings(boshiamy::Readings::parse(readings));}catch(...){/* Keep ordinary input available if the optional reading model cannot load. */}}
  std::ifstream phonetic_candidates(dll_directory()/L"phonetic-candidates.tsv",std::ios::binary);
  if(phonetic_candidates){try{engine->set_phonetic_candidates(boshiamy::PhoneticCandidateIndex::parse(phonetic_candidates));}catch(...){/* Keep ordinary input and legacy readings available if the optional ordered index cannot load. */}}
  engine->set_observed_primary_homophones(boshiamy::ObservedPrimaryHomophoneIndex::built_in());
  std::ifstream recommendations(dll_directory()/L"recommended-codes.tsv",std::ios::binary);
  if(recommendations){try{engine->set_recommendations(boshiamy::RecommendedCodes::parse(recommendations));}catch(...){/* Unknown recommendations remain absent; never infer from shortest codes. */}}
  return engine;}
 catch(...){return {};}
}
static std::wstring to_wide(const std::string& s) {
 if(s.empty())return {};int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),nullptr,0);if(n<=0)return {};
 std::wstring out((size_t)n,L'\0');MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),out.data(),n);return out;
}
static HRESULT launch_tool_process_arguments(const std::filesystem::path& executable,const std::wstring& argument){
 std::wstring command=L"\""+executable.wstring()+L"\"";
 if(!argument.empty())command+=L" "+argument;
 STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
 auto directory=executable.parent_path();
 if(!CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,directory.c_str(),&startup,&process))return HRESULT_FROM_WIN32(GetLastError());
 CloseHandle(process.hThread);CloseHandle(process.hProcess);return S_OK;
}
static HRESULT launch_tool_process(const std::filesystem::path& executable){return launch_tool_process_arguments(executable,L"");}
class Service;
using DoctorScopeReader=std::function<boshiamy::doctor::ScopeObservation(
 ITfThreadMgr*,TfClientId,ITfContext**)>;
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
enum class TsfEditRoute:std::uint8_t {
 none=0,
 committed_prefix=1,
 commit_existing=2,
 commit_direct=3,
 clear_existing=4,
 update_existing=5,
 start_composition=6,
 no_op=7
};
enum class TsfEditStage:std::uint8_t {
 none=0,
 get_selection=1,
 query_context_composition=2,
 start_composition=3,
 composition_get_range=4,
 set_text=5,
 clone_range=6,
 collapse=7,
 set_selection=8,
 end_composition=9,
 create_range_backup=10,
 get_text=11,
 shift_range_start=12,
 shift_composition_start=13,
 validate_length=14,
 no_composition=15
};
struct EditStageDiagnostic {
 std::uint32_t process_id=0;
 std::uint32_t thread_id=0;
 std::uint64_t operation_id=0;
 HRESULT write_session_hresult=S_OK;
 bool in_write_session=false;
 TsfEditRoute route=TsfEditRoute::none;
 TsfEditStage first_failed_stage=TsfEditStage::none;
 HRESULT failure_hresult=S_OK;
 HRESULT result_hresult=S_OK;
 HRESULT range_context_hresult=E_PENDING;
 std::uint8_t range_context_identity=0; // 0 unknown, 1 same, 2 different
 HRESULT old_document_hresult=E_PENDING,new_document_hresult=E_PENDING;
 std::uint8_t document_identity=0; // 0 unknown, 1 same, 2 different
 HRESULT focus_document_hresult=E_PENDING,focus_top_hresult=E_PENDING;
 std::uint8_t focus_document_relation=0,focus_top_relation=0; // 0 unknown, 1 old, 2 new, 3 other
 HRESULT old_view_hresult=E_PENDING,new_view_hresult=E_PENDING;
 HRESULT old_window_hresult=E_PENDING,new_window_hresult=E_PENDING;
 std::uint8_t window_identity=0; // 0 unknown, 1 same, 2 different
 void note_failure(TsfEditStage stage,HRESULT hr) noexcept {
  if(first_failed_stage!=TsfEditStage::none)return;
  first_failed_stage=stage;failure_hresult=hr;
 }
};
static void write_edit_stage_diagnostic(const EditStageDiagnostic& diagnostic) noexcept {
 wchar_t temporary[MAX_PATH+1]{};
 const DWORD temp_length=GetTempPathW(MAX_PATH+1,temporary);
 if(!temp_length||temp_length>=MAX_PATH+1||
    temp_length<3||temporary[1]!=L':'||temporary[2]!=L'\\'||
    temporary[temp_length-1]!=L'\\')return;
 const DWORD temp_attributes=GetFileAttributesW(temporary);
 if(temp_attributes==INVALID_FILE_ATTRIBUTES||
    !(temp_attributes&FILE_ATTRIBUTE_DIRECTORY)||
    (temp_attributes&FILE_ATTRIBUTE_REPARSE_POINT))return;
 wchar_t path[MAX_PATH+64]{};
 const int path_length=std::swprintf(path,sizeof(path)/sizeof(path[0]),
  L"%lsLiuKaiTsfEditStage-%lu.log",temporary,
  static_cast<unsigned long>(diagnostic.process_id));
 if(path_length<0||path_length>=static_cast<int>(sizeof(path)/sizeof(path[0])))return;
 const DWORD existing_attributes=GetFileAttributesW(path);
 if(existing_attributes!=INVALID_FILE_ATTRIBUTES&&
    (existing_attributes&FILE_ATTRIBUTE_REPARSE_POINT))return;
   char line[640]{};
 const int line_length=std::snprintf(line,sizeof(line),
    "pid=%u tid=%u operation=%llu write_hr=0x%08X write=%u route=%u stage=%u failure_hr=0x%08X result_hr=0x%08X range_context_hr=0x%08X range_identity=%u old_doc_hr=0x%08X new_doc_hr=0x%08X doc_identity=%u focus_doc_hr=0x%08X focus_doc_relation=%u focus_top_hr=0x%08X focus_top_relation=%u old_view_hr=0x%08X new_view_hr=0x%08X old_window_hr=0x%08X new_window_hr=0x%08X window_identity=%u\n",
  static_cast<unsigned>(diagnostic.process_id),
  static_cast<unsigned>(diagnostic.thread_id),
  static_cast<unsigned long long>(diagnostic.operation_id),
  static_cast<unsigned>(diagnostic.write_session_hresult),
  diagnostic.in_write_session?1u:0u,
   static_cast<unsigned>(diagnostic.route),
  static_cast<unsigned>(diagnostic.first_failed_stage),
   static_cast<unsigned>(diagnostic.failure_hresult),
   static_cast<unsigned>(diagnostic.result_hresult),
    static_cast<unsigned>(diagnostic.range_context_hresult),
    static_cast<unsigned>(diagnostic.range_context_identity),
    static_cast<unsigned>(diagnostic.old_document_hresult),
    static_cast<unsigned>(diagnostic.new_document_hresult),
    static_cast<unsigned>(diagnostic.document_identity),
    static_cast<unsigned>(diagnostic.focus_document_hresult),
    static_cast<unsigned>(diagnostic.focus_document_relation),
    static_cast<unsigned>(diagnostic.focus_top_hresult),
    static_cast<unsigned>(diagnostic.focus_top_relation),
    static_cast<unsigned>(diagnostic.old_view_hresult),
    static_cast<unsigned>(diagnostic.new_view_hresult),
    static_cast<unsigned>(diagnostic.old_window_hresult),
    static_cast<unsigned>(diagnostic.new_window_hresult),
    static_cast<unsigned>(diagnostic.window_identity));
 if(line_length<0||line_length>=static_cast<int>(sizeof(line)))return;
 HANDLE file=CreateFileW(path,FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,
  nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
 if(file==INVALID_HANDLE_VALUE)return;
 DWORD written=0;
 (void)WriteFile(file,line,static_cast<DWORD>(line_length),&written,nullptr);
 CloseHandle(file);
}
#endif
struct AnalysisServiceTestHooks {
 using EditRequester=std::function<HRESULT(
  ITfContext*,TfClientId,ITfEditSession*,DWORD,HRESULT*)>;
 std::function<boshiamy::Settings(const std::filesystem::path&)> settings_loader;
 std::function<void()> language_bar_sync;
 boshiamy::analysis::AnalysisQueue::Storage* analysis_storage=nullptr;
 EditRequester request_edit;
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
 std::function<void(EditStageDiagnostic)> edit_stage_failure;
#endif
};
struct SettingsFileStamp {
 bool present=false;
 DWORD volume_serial=0,index_high=0,index_low=0,attributes=0;
 std::uint64_t created=0,last_written=0,size=0;
 bool operator==(const SettingsFileStamp& other)const noexcept{
  return present==other.present&&volume_serial==other.volume_serial&&
   index_high==other.index_high&&index_low==other.index_low&&
   attributes==other.attributes&&created==other.created&&
   last_written==other.last_written&&size==other.size;
 }
 bool operator!=(const SettingsFileStamp& other)const noexcept{return !(*this==other);}
};
static std::optional<SettingsFileStamp> settings_file_stamp(const std::filesystem::path& path) noexcept{
 HANDLE file=CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,
  FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
  FILE_ATTRIBUTE_NORMAL,nullptr);
 if(file==INVALID_HANDLE_VALUE){
  const DWORD error=GetLastError();
  if(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND)
   return SettingsFileStamp{};
  return std::nullopt;
 }
 BY_HANDLE_FILE_INFORMATION info{};
 const bool known=GetFileInformationByHandle(file,&info)!=FALSE;
 CloseHandle(file);
 if(!known)return std::nullopt;
 SettingsFileStamp stamp;
 stamp.present=true;stamp.volume_serial=info.dwVolumeSerialNumber;
 stamp.index_high=info.nFileIndexHigh;stamp.index_low=info.nFileIndexLow;
 stamp.attributes=info.dwFileAttributes;
 stamp.created=(static_cast<std::uint64_t>(info.ftCreationTime.dwHighDateTime)<<32)|
  info.ftCreationTime.dwLowDateTime;
 stamp.last_written=(static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime)<<32)|
  info.ftLastWriteTime.dwLowDateTime;
 stamp.size=(static_cast<std::uint64_t>(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
 return stamp;
}
struct AnalysisEditCapture {
 boshiamy::analysis::AnalysisCaptureContext permit{};
 std::uint64_t scope_generation=0;
};
class CompositionSink final: public ITfCompositionSink {
 std::atomic<ULONG> refs{1}; Service* owner;
public: explicit CompositionSink(Service* s); ~CompositionSink();
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {if(!out)return E_POINTER;*out=nullptr;if(IsEqualIID(id,IID_IUnknown)||IsEqualIID(id,IID_ITfCompositionSink))*out=this;else return E_NOINTERFACE;AddRef();return S_OK;}
 ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;} ULONG STDMETHODCALLTYPE Release() override{ULONG n=--refs;if(!n)delete this;return n;}
 HRESULT STDMETHODCALLTYPE OnCompositionTerminated(TfEditCookie,ITfComposition*) override;
};
class EditRequest final: public ITfEditSession {
 std::atomic<ULONG> refs{1}; Service* owner; ITfContext* context; boshiamy::Outcome outcome;boshiamy::Engine accepted_engine;std::uint64_t doctor_operation_id=0;AnalysisEditCapture analysis_capture_;std::atomic<bool> analysis_offer_attempted{false};
 public: EditRequest(Service*,ITfContext*,const boshiamy::Outcome&,boshiamy::Engine&&,std::uint64_t,const AnalysisEditCapture& = AnalysisEditCapture()); ~EditRequest();
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void**) override; ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;} ULONG STDMETHODCALLTYPE Release() override{ULONG n=--refs;if(!n)delete this;return n;}
 HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie) override;
 HRESULT apply(TfEditCookie);
};
// A composition belongs to the context that created its range.  When a host
// replaces that context, finish the old composition with an edit cookie from
// its own context; never use the new key's cookie on the old range.
class RetiredCompositionEdit final: public ITfEditSession {
 std::atomic<ULONG> refs{1};
 ITfComposition* retired;
public:
 explicit RetiredCompositionEdit(ITfComposition* value):retired(value){retired->AddRef();}
 ~RetiredCompositionEdit(){retired->Release();}
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
  if(!out)return E_POINTER;*out=nullptr;
  if(!IsEqualIID(id,IID_IUnknown)&&!IsEqualIID(id,IID_ITfEditSession))return E_NOINTERFACE;
  *out=this;AddRef();return S_OK;
 }
 ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;}
 ULONG STDMETHODCALLTYPE Release() override{ULONG n=--refs;if(!n)delete this;return n;}
 HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie ec) override {
  ITfRange* range=nullptr;HRESULT hr=retired->GetRange(&range);
  if(FAILED(hr)||!range)return FAILED(hr)?hr:E_UNEXPECTED;
  hr=range->SetText(ec,0,L"",0);range->Release();
  if(SUCCEEDED(hr))hr=retired->EndComposition(ec);
  return hr;
 }
};
class LayoutRefresh final: public ITfEditSession {
 std::atomic<ULONG> refs{1};Service* owner;ITfContext* context;std::size_t generation;
public:
 LayoutRefresh(Service*,ITfContext*,std::size_t);~LayoutRefresh();
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {if(!out)return E_POINTER;*out=nullptr;if(IsEqualIID(id,IID_IUnknown)||IsEqualIID(id,IID_ITfEditSession))*out=this;else return E_NOINTERFACE;AddRef();return S_OK;}
 ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;}
 ULONG STDMETHODCALLTYPE Release() override{ULONG n=--refs;if(!n)delete this;return n;}
 HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie ec) override;
};
class Service final: public ITfTextInputProcessorEx, public ITfKeyEventSink,
 public ITfTextLayoutSink, public ITfThreadMgrEventSink, public ITfTextEditSink {
 struct DoctorScopeLifetime {Service* owner=nullptr;};
 boshiamy::doctor::ProcessProducer doctor;
 boshiamy::analysis::AnalysisProducer analysis;
 AnalysisServiceTestHooks analysis_test_hooks;
 boshiamy::doctor::ContextScopeCache doctor_scope_cache;
 DoctorScopeReader doctor_scope_reader;
 std::shared_ptr<DoctorScopeLifetime> doctor_scope_lifetime;
 std::shared_ptr<void> doctor_scope_pin;
 std::uint64_t doctor_operation_id=0;
 std::uint64_t doctor_pending_test_operation=0;
 ITfContext* doctor_pending_test_context=nullptr;
 std::uint64_t doctor_pending_release_operation=0;
 ITfContext* doctor_pending_release_context=nullptr;
 bool doctor_composing=false;
 bool doctor_context_blocked=false;
 bool doctor_context_gate_blocked=false;
 boshiamy::OpenCloseBinding doctor_keyboard_disabled;
 boshiamy::OpenCloseBinding doctor_empty_context;
 ITfSource* doctor_thread_source=nullptr;DWORD doctor_thread_cookie=TF_INVALID_COOKIE;
 ITfSource* doctor_context_source=nullptr;ITfContext* doctor_context=nullptr;
 ITfReadOnlyProperty* doctor_tracked_property=nullptr;DWORD doctor_context_cookie=TF_INVALID_COOKIE;
 std::uint32_t activation_entry_point=0;DWORD activation_argument_flags=0;bool ui_elements_only_activation=false;
 bool ensure_scope_transports() noexcept {
  const bool doctor_ready=doctor.ensure();
  bool analysis_ready=false;
  if(analysis_test_hooks.analysis_storage)
   analysis_ready=analysis.ensure(
    analysis_test_hooks.analysis_storage);
  else analysis_ready=analysis.ensure();
  return doctor_ready||analysis_ready;
 }
 void publish_analysis_scope(
  const boshiamy::doctor::ScopeObservation& scope) noexcept {
  (void)analysis.publish_scope(scope);
 }
 void publish_analysis_focus(bool focused) noexcept {
  (void)analysis.publish_focus(focused);
 }
 AnalysisEditCapture begin_analysis_edit(ITfContext* context) noexcept {
  AnalysisEditCapture result;
  if(!context||!has_focus||doctor_context_gate_blocked||
     !doctor_scope_cache.is_context(context)||
     doctor_scope_cache.classify(context)!=
      boshiamy::doctor::ScopeClass::Ordinary)return result;
  result.scope_generation=doctor_scope_cache.generation();
  result.permit=analysis.capture();
  return result;
 }
 void offer_analysis_after_adoption(
  ITfContext* context,const AnalysisEditCapture& capture,
  const boshiamy::Outcome& outcome) noexcept {
  if(!outcome.no_match||!capture.permit.valid()||
     !context||!has_focus||doctor_context_gate_blocked||
     !doctor_scope_cache.is_context(context)||
     doctor_scope_cache.classify(context)!=
      boshiamy::doctor::ScopeClass::Ordinary||
     doctor_scope_cache.generation()!=capture.scope_generation)return;
  (void)analysis.offer(capture.permit,*outcome.no_match);
 }
 void doctor_scope_completed(ITfContext* context,std::uint64_t generation,const boshiamy::doctor::ScopeObservation& scope) noexcept {
  if(!doctor_scope_cache.complete(context,generation,scope))return;
  if(doctor_context_gate_blocked&&!scope.context_disabled){
   doctor_observe_blocked_context(context);
   return;
  }
  doctor_context_blocked=doctor_context_gate_blocked||scope.context_disabled;
  doctor.publish_scope(scope);
  publish_analysis_scope(scope);
 }
 void doctor_request_scope(ITfContext* context) noexcept {
  if(!ensure_scope_transports())return;
  if(!context){clear_doctor_scope();return;}
  if(doctor_context_gate_blocked){
   doctor_observe_blocked_context(context);
   return;
  }
  const auto generation=doctor_scope_cache.invalidate(context);
  doctor_context_blocked=doctor_context_gate_blocked;
  doctor.publish_scope(doctor_scope_cache.observation());
  publish_analysis_scope(doctor_scope_cache.observation());
  try{
   if(doctor_scope_reader){
    ITfContext* reader_context=nullptr;
    auto scope=doctor_scope_reader(mgr,client,&reader_context);
    if(reader_context)reader_context->Release();
    doctor_scope_completed(context,generation,scope);
   }
   else{
    std::weak_ptr<DoctorScopeLifetime> lifetime=doctor_scope_lifetime;
    boshiamy::doctor::ScopeRequestResult request_status;
    const auto hr=boshiamy::doctor::request_input_scope(client,context,generation,
     [lifetime](ITfContext* completed,std::uint64_t completed_generation,const boshiamy::doctor::ScopeObservation& scope){
      auto target=lifetime.lock();if(target&&target->owner)target->owner->doctor_scope_completed(completed,completed_generation,scope);
     },&request_status,doctor_scope_pin);
    if(FAILED(hr)){
     boshiamy::doctor::ScopeObservation failed;
     failed.context_available=true;failed.query_result=static_cast<std::int32_t>(hr);
     failed.request_outer_hr=static_cast<std::int32_t>(request_status.outer);
     failed.request_inner_hr=static_cast<std::int32_t>(request_status.inner);
     doctor_scope_completed(context,generation,failed);
    }else if(static_cast<HRESULT>(
        doctor_scope_cache.observation().query_result)==E_PENDING){
     auto pending=doctor_scope_cache.observation();
     pending.request_outer_hr=static_cast<std::int32_t>(request_status.outer);
     pending.request_inner_hr=static_cast<std::int32_t>(request_status.inner);
     doctor_scope_completed(context,generation,pending);
    }
   }
  }catch(...){
   boshiamy::doctor::ScopeObservation failed;
   failed.context_available=true;failed.query_result=static_cast<std::int32_t>(E_UNEXPECTED);
   failed.request_outer_hr=static_cast<std::int32_t>(E_UNEXPECTED);
   doctor_scope_completed(context,generation,failed);
  }
 }
 std::function<void()> doctor_gate_callback() {
  std::weak_ptr<DoctorScopeLifetime> lifetime=doctor_scope_lifetime;
  return [lifetime](){
   auto target=lifetime.lock();
   if(target&&target->owner)target->owner->doctor_context_gate_changed();
  };
 }
 static bool doctor_gate_flag_readable(
  const boshiamy::tsf_activation::ContextFlag& flag) noexcept {
  if(flag.enumerate_result!=S_OK&&flag.enumerate_result!=S_FALSE)return false;
  return !flag.present||
   flag.value_result==S_OK||flag.value_result==S_FALSE;
 }
 static bool doctor_gate_readable(
  const boshiamy::tsf_activation::ContextGates& gates) noexcept {
  return gates.manager_query_result==S_OK&&
   gates.enumeration_result==S_OK&&
   doctor_gate_flag_readable(gates.keyboard_disabled)&&
   doctor_gate_flag_readable(gates.empty_context);
 }
 static bool doctor_gate_blocked(
  const boshiamy::tsf_activation::ContextGates& gates) noexcept {
  return (gates.keyboard_disabled.known&&
    gates.keyboard_disabled.value)||
   (gates.empty_context.known&&gates.empty_context.value);
 }
 void doctor_detach_gate_bindings() noexcept {
  doctor_keyboard_disabled.detach();
  doctor_empty_context.detach();
 }
 void doctor_attach_gate_bindings(ITfContext* context) noexcept {
  doctor_detach_gate_bindings();
  doctor_context_gate_blocked=false;
  ITfCompartmentMgr* compartments=nullptr;
  HRESULT hr=context?context->QueryInterface(
   IID_ITfCompartmentMgr,reinterpret_cast<void**>(&compartments)):E_POINTER;
  ITfCompartment* disabled=nullptr;
  ITfCompartment* empty=nullptr;
  if(SUCCEEDED(hr))
   hr=compartments->GetCompartment(
    GUID_COMPARTMENT_KEYBOARD_DISABLED,&disabled);
  if(SUCCEEDED(hr))
   hr=compartments->GetCompartment(
    GUID_COMPARTMENT_EMPTYCONTEXT,&empty);
  try{
   auto callback=doctor_gate_callback();
   if(SUCCEEDED(hr))
    hr=doctor_keyboard_disabled.attach(
     disabled,client,callback,doctor_scope_pin,
     GUID_COMPARTMENT_KEYBOARD_DISABLED);
   if(SUCCEEDED(hr))
    hr=doctor_empty_context.attach(
     empty,client,std::move(callback),doctor_scope_pin,
     GUID_COMPARTMENT_EMPTYCONTEXT);
  }catch(...){
   hr=E_OUTOFMEMORY;
  }
  if(disabled)disabled->Release();
  if(empty)empty->Release();
  if(compartments)compartments->Release();
  if(FAILED(hr)){
   doctor_detach_gate_bindings();
   doctor_context_gate_blocked=true;
   doctor_observe_blocked_context(context);
   return;
  }
  const auto gates=boshiamy::tsf_activation::read_context_gates(context);
  if(!doctor_gate_readable(gates)||doctor_gate_blocked(gates)){
   doctor_context_gate_blocked=true;
   doctor_observe_blocked_context(context);
  }
 }
 void doctor_context_gate_changed() noexcept {
  if(!doctor_context)return;
  ServicePin pin(this);
  const auto gates=boshiamy::tsf_activation::read_context_gates(
   doctor_context);
  if(!doctor_gate_readable(gates)||doctor_gate_blocked(gates)){
   doctor_context_gate_blocked=true;
   doctor_observe_blocked_context(doctor_context);
   return;
  }
  doctor_context_gate_blocked=false;
  doctor_request_scope(doctor_context);
 }
  static std::uint64_t retire_doctor_pending_operation(
   ITfContext* context,std::uint64_t& pending,ITfContext*& pending_context) noexcept {
   if(!context||pending_context!=context)return 0;
   const auto operation=pending;
   pending=0;pending_context=nullptr;
   return operation;
  }
 void doctor_detach_context() noexcept {
   retire_doctor_pending_operation(doctor_context,doctor_pending_test_operation,doctor_pending_test_context);
   retire_doctor_pending_operation(doctor_context,doctor_pending_release_operation,doctor_pending_release_context);
  doctor_detach_gate_bindings();
  if(doctor_context_source&&doctor_context_cookie!=TF_INVALID_COOKIE){
   doctor_context_source->UnadviseSink(doctor_context_cookie);
  }
  if(doctor_context_source){doctor_context_source->Release();doctor_context_source=nullptr;}
  doctor_context_cookie=TF_INVALID_COOKIE;
  if(doctor_tracked_property){doctor_tracked_property->Release();doctor_tracked_property=nullptr;}
  if(doctor_context){doctor_context->Release();doctor_context=nullptr;}
 }
 void doctor_attach_context(ITfContext* context,bool request_scope=true) noexcept {
  if(context&&!doctor_scope_cache.is_context(context))doctor_scope_cache.invalidate(context);
  if(!context){doctor_detach_context();doctor_request_scope(nullptr);return;}
  if(!doctor_context||!same_context(doctor_context,context)){
   doctor_detach_context();
   doctor_context=context;doctor_context->AddRef();
   doctor_attach_gate_bindings(context);
   doctor_context->QueryInterface(IID_ITfSource,reinterpret_cast<void**>(&doctor_context_source));
   const GUID* tracked[]={&GUID_PROP_INPUTSCOPE};
   doctor_context->TrackProperties(nullptr,0,tracked,1,&doctor_tracked_property);
   if(doctor_context_source){
    doctor_context_source->AdviseSink(IID_ITfTextEditSink,
     static_cast<ITfTextEditSink*>(this),&doctor_context_cookie);
   }
  }
  if(request_scope)doctor_request_scope(context);
 }
 void doctor_advise_thread_events() noexcept {
  if(!mgr||doctor_thread_source)return;
  mgr->QueryInterface(IID_ITfSource,reinterpret_cast<void**>(&doctor_thread_source));
  if(doctor_thread_source&&FAILED(doctor_thread_source->AdviseSink(
      IID_ITfThreadMgrEventSink,static_cast<ITfThreadMgrEventSink*>(this),
      &doctor_thread_cookie))){
   doctor_thread_source->Release();doctor_thread_source=nullptr;
   doctor_thread_cookie=TF_INVALID_COOKIE;
  }
 }
 void doctor_unadvise_thread_events() noexcept {
  if(doctor_thread_source&&doctor_thread_cookie!=TF_INVALID_COOKIE)
   doctor_thread_source->UnadviseSink(doctor_thread_cookie);
  if(doctor_thread_source)doctor_thread_source->Release();
  doctor_thread_source=nullptr;doctor_thread_cookie=TF_INVALID_COOKIE;
 }
 void refresh_doctor_scope() noexcept {
  if(!ensure_scope_transports())return;
  ITfContext* context=boshiamy::doctor::focused_context(mgr);
  doctor_attach_context(context);
  if(context)context->Release();
 }
 void clear_doctor_scope() noexcept {
  doctor_pending_test_operation=0;doctor_pending_test_context=nullptr;
  doctor_pending_release_operation=0;doctor_pending_release_context=nullptr;
  doctor_detach_context();
  doctor_scope_cache.clear();
  doctor_context_blocked=false;
  doctor_context_gate_blocked=false;
  doctor.publish_scope(doctor_scope_cache.observation());
 publish_analysis_scope(doctor_scope_cache.observation());
 }
 boshiamy::doctor::ScopeClass doctor_scope_for_context(ITfContext* context) const noexcept {
  if(doctor_context_gate_blocked||doctor_context_blocked)
   return boshiamy::doctor::ScopeClass::Sensitive;
  return doctor_scope_cache.classify(context);
 }
 std::uint64_t begin_doctor_operation(ITfContext* context) noexcept {
  doctor_operation_id=doctor.begin_per_key_operation(
   doctor_scope_for_context(context));
  return doctor_operation_id;
 }
 std::uint64_t continue_doctor_operation(ITfContext* context,std::uint64_t& pending,ITfContext*& pending_context) noexcept {
   const auto operation=retire_doctor_pending_operation(context,pending,pending_context);
   if(operation&&doctor_scope_for_context(context)==boshiamy::doctor::ScopeClass::Ordinary)
    doctor_operation_id=operation;
   else begin_doctor_operation(context);
  return doctor_operation_id;
 }
 void doctor_observe_blocked_context(ITfContext* context) noexcept {
  doctor_context_blocked=true;
  doctor_context_gate_blocked=true;
  doctor_operation_id=0;
  boshiamy::doctor::ScopeObservation blocked;
  blocked.context_available=true;blocked.context_disabled=true;
  blocked.query_result=static_cast<std::int32_t>(E_PENDING);
  blocked.app_property_hr=static_cast<std::int32_t>(S_OK);
  if(context){
   const auto generation=doctor_scope_cache.invalidate(context);
   doctor_scope_cache.complete(context,generation,blocked);
  }
  doctor.publish_scope(blocked);
  publish_analysis_scope(blocked);
 }
 static bool doctor_per_key_event(boshiamy::doctor::Event event) noexcept {
  switch(event){
   case boshiamy::doctor::Event::TestDown:
   case boshiamy::doctor::Event::KeyDown:
   case boshiamy::doctor::Event::EditRequest:
   case boshiamy::doctor::Event::EditApplied:
   case boshiamy::doctor::Event::ShiftTestUp:
    case boshiamy::doctor::Event::ExtendedInterfaceQuery:
   case boshiamy::doctor::Event::ShiftUp:
   case boshiamy::doctor::Event::EngineAction:
   case boshiamy::doctor::Event::CandidateUpdate:
   case boshiamy::doctor::Event::CandidatePublish:
   case boshiamy::doctor::Event::SettingsReload:return true;
   default:return false;
  }
 }
 static std::uint32_t doctor_elapsed_us(std::uint64_t started) noexcept {
  const auto now=boshiamy::doctor::monotonic_nanoseconds();
  const auto elapsed=now>=started?(now-started)/1000:0;
  return elapsed>0xffffffffULL?0xffffffffu:static_cast<std::uint32_t>(elapsed);
 }
 std::uint64_t trace(boshiamy::doctor::Event event,ITfContext* context=nullptr,HRESULT result=S_OK,HRESULT session=S_FALSE,BOOL eaten=FALSE,ITfThreadMgr* inspection_manager=nullptr,std::uint64_t operation_id=0,std::uint32_t duration_us=0) noexcept {
  (void)context;(void)inspection_manager;
  const auto scope=doctor_scope_for_context(context);
  if(doctor_per_key_event(event)&&(scope!=boshiamy::doctor::ScopeClass::Ordinary||operation_id==0))return 0;
  if(operation_id==0)operation_id=doctor.begin_operation();
  if(operation_id==0)return 0;
  boshiamy::doctor::EventRecord record;
  record.operation_id=operation_id;
  record.monotonic_ns=boshiamy::doctor::monotonic_nanoseconds();
  record.event_code=static_cast<std::uint32_t>(event);
  record.callback_source=static_cast<std::uint32_t>(event);
  record.scope=static_cast<std::uint32_t>(scope);
  record.result_code=static_cast<std::int32_t>(FAILED(result)?result:session);
  record.duration_us=duration_us;
  record.flags=(has_focus?1u:0u)|(engine?2u:0u)|(modes.english()?4u:0u)|(doctor_composing?8u:0u)|(eaten?16u:0u);
  return doctor.try_write(record)==boshiamy::doctor::WriteResult::Written?operation_id:0;
 }
 std::uint64_t trace_operation(boshiamy::doctor::Event event,ITfContext* context,HRESULT result,HRESULT session,std::uint64_t operation_id,BOOL eaten=FALSE,std::uint32_t duration_us=0) noexcept {
  return trace(event,context,result,session,eaten,nullptr,operation_id,duration_us);
 }
 HRESULT request_doctor_edit(ITfContext* context,ITfEditSession* edit,DWORD flags,HRESULT* session,std::uint64_t operation) {
  const auto started=boshiamy::doctor::monotonic_nanoseconds();
  LIUKAI_COLD_START_DIAGNOSTIC(edit_requested());
  HRESULT hr=E_UNEXPECTED;
  if(analysis_test_hooks.request_edit)
   hr=analysis_test_hooks.request_edit(context,client,edit,flags,session);
  else hr=context->RequestEditSession(client,edit,flags,session);
  if(FAILED(hr)||(session&&FAILED(*session)))
   LIUKAI_COLD_START_DIAGNOSTIC(edit_failed(
    hr,FAILED(hr)||!session?
     boshiamy::tsf_activation::cold_start::kUnobservedHresult:*session));
  trace_operation(boshiamy::doctor::Event::EditRequest,context,hr,session?*session:E_POINTER,
   operation,SUCCEEDED(hr)&&session&&SUCCEEDED(*session),doctor_elapsed_us(started));
  return hr;
 }
 std::atomic<ULONG> refs{1}; ITfThreadMgr* mgr=nullptr; ITfKeystrokeMgr* keys=nullptr; TfClientId client=0; bool advised=false;
 boshiamy::preserved_keys::PreservedKeys preserved_keys;
 boshiamy::preserved_keys::OperationResult preserved_registration{E_UNEXPECTED,S_OK};
 HRESULT preserved_cleanup_status=S_FALSE;
 boshiamy::ShiftToggleTracker shift_toggle;
 bool shift_uppercase=false,shift_lower_symbols=false;
 std::filesystem::path settings_path;
 std::optional<boshiamy::Settings> applied_settings;
 std::optional<SettingsFileStamp> applied_settings_stamp;
 std::string settings_error;
 bool initial_settings_applied=false;
 HRESULT inherited_open_status=S_FALSE;
 boshiamy::OpenCloseBinding open_close;
 HRESULT open_close_status=E_UNEXPECTED,open_close_cleanup_status=S_FALSE;
 boshiamy::OpenCloseBinding conversion;
 HRESULT conversion_status=E_UNEXPECTED,conversion_cleanup_status=S_FALSE,shape_inheritance_status=S_FALSE;
 bool publishing_open=false,publishing_conversion=false,handling_open_change=false;
 struct FlagScope {bool& flag;explicit FlagScope(bool& value):flag(value){flag=true;}~FlagScope(){flag=false;}};
 struct ServicePin {Service* owner;explicit ServicePin(Service* value):owner(value){owner->AddRef();}~ServicePin(){owner->Release();}};
 void observe_mode_state() noexcept {
  LIUKAI_COLD_START_DIAGNOSTIC(mode_state(
   modes.english(),modes.fullwidth()));
 }
 void observe_callback_decline(bool english_routing=false) noexcept {
  LIUKAI_COLD_START_DIAGNOSTIC(callback_disposition(
   english_routing&&modes.english()?
    boshiamy::tsf_activation::cold_start::CallbackDisposition::English:
    boshiamy::tsf_activation::cold_start::CallbackDisposition::Unhandled));
 }
 std::optional<bool> pending_open;
 void apply_pending_open(){
  if(!pending_open||!engine||!engine->snapshot().composition.empty())return;
  bool desired=*pending_open;pending_open.reset();reset_shift_gesture();
  if(modes.english()==desired){dismiss_learning_hint();modes.toggle_english();}
  observe_mode_state();
  if(language_bar)language_bar->update_display(engine->snapshot().mode,modes);
  publish_open();publish_fullshape();
 }
 void open_close_changed(){
  if(publishing_open||handling_open_change||!mgr||!engine)return;
  ServicePin pin(this);
  FlagScope notification(handling_open_change);
  bool open=false;open_close_status=open_close.read(open);
  if(open_close_status==S_OK){pending_open=open;apply_pending_open();}
 }
 void publish_open(){
  if(publishing_open||pending_open||!open_close.subscribed())return;
  FlagScope publishing(publishing_open);open_close_status=open_close.write(!modes.english());
 }
 void conversion_changed(){
  if(publishing_conversion||handling_open_change||!mgr||!engine)return;
  ServicePin pin(this);FlagScope notification(handling_open_change);
  LONG flags=0;conversion_status=conversion.read_long(flags);
  if(conversion_status==S_OK){
   bool fullwidth=(static_cast<DWORD>(flags)&boshiamy::kFullshapeMask)!=0;
   if(modes.fullwidth()!=fullwidth)modes.toggle_fullwidth();
   observe_mode_state();
   pending_open=(static_cast<DWORD>(flags)&boshiamy::kNativeMask)!=0;
   apply_pending_open();
   if(language_bar)language_bar->update_display(engine->snapshot().mode,modes);
  }
 }
 void publish_fullshape(){
  if(publishing_conversion||!conversion.subscribed())return;
  FlagScope publishing(publishing_conversion);
  DWORD mask=boshiamy::kFullshapeMask;
  DWORD bits=modes.fullwidth()?boshiamy::kFullshapeMask:0;
  // Keep a host's requested language bit while an active composition defers it.
  if(!pending_open){mask|=boshiamy::kNativeMask;if(!modes.english())bits|=boshiamy::kNativeMask;}
  conversion_status=conversion.update_bits(mask,bits);
 }
 void attach_open_close(){
  open_close_status=open_close.attach(mgr,client,[this](){open_close_changed();},std::make_shared<ModuleObjectLifetime>());
  if(SUCCEEDED(open_close_status))publish_open();
  conversion_status=conversion.attach(mgr,client,[this](){conversion_changed();},std::make_shared<ModuleObjectLifetime>(),boshiamy::kConversionCompartment);
  if(SUCCEEDED(conversion_status))publish_fullshape();
 }
 std::optional<bool> inherited_fullshape(){
  ITfCompartmentMgr* cm=nullptr;ITfCompartment* value=nullptr;std::optional<bool> result;
  shape_inheritance_status=mgr->QueryInterface(IID_ITfCompartmentMgr,reinterpret_cast<void**>(&cm));
  if(SUCCEEDED(shape_inheritance_status))shape_inheritance_status=cm->GetCompartment(boshiamy::kConversionCompartment,&value);
  if(cm)cm->Release();
  if(value){VARIANT flags;VariantInit(&flags);shape_inheritance_status=value->GetValue(&flags);if(shape_inheritance_status==S_OK){if(flags.vt==VT_I4)result=(static_cast<DWORD>(flags.lVal)&boshiamy::kFullshapeMask)!=0;else if(flags.vt==VT_EMPTY)shape_inheritance_status=S_FALSE;else shape_inheritance_status=DISP_E_TYPEMISMATCH;}VariantClear(&flags);value->Release();}
  return result;
 }
 std::optional<bool> inherited_open(){
  ITfCompartmentMgr* compartments=nullptr;ITfCompartment* compartment=nullptr;std::optional<bool> result;
  inherited_open_status=mgr->QueryInterface(IID_ITfCompartmentMgr,(void**)&compartments);
  if(SUCCEEDED(inherited_open_status))inherited_open_status=compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,&compartment);
  if(compartments)compartments->Release();
  if(compartment){VARIANT value;VariantInit(&value);inherited_open_status=compartment->GetValue(&value);if(SUCCEEDED(inherited_open_status)){if(value.vt==VT_I4)result=value.lVal!=0;else if(value.vt==VT_EMPTY)inherited_open_status=S_FALSE;else inherited_open_status=DISP_E_TYPEMISMATCH;}VariantClear(&value);compartment->Release();}
  return result;
 }
 void reload_settings(bool initial=false,ITfContext* doctor_context=nullptr,std::uint64_t operation_id=0){
  if(settings_path.empty()||!engine)return;
  ITfContext* const context=doctor_context;
  const auto operation=operation_id;
  const auto started=boshiamy::doctor::monotonic_nanoseconds();
  const auto observed_stamp=settings_file_stamp(settings_path);
  if(!initial&&observed_stamp&&applied_settings_stamp&&
     *observed_stamp==*applied_settings_stamp){
   trace_operation(boshiamy::doctor::Event::SettingsReload,context,S_OK,S_OK,operation,FALSE,doctor_elapsed_us(started));
   return;
  }
  try{
   auto next=analysis_test_hooks.settings_loader?
    analysis_test_hooks.settings_loader(settings_path):boshiamy::Settings::load(settings_path);
   bool first_profile=initial&&!initial_settings_applied;
   if(next.reverse_mode==boshiamy::ReverseMode::Associated)next.reverse_mode=boshiamy::ReverseMode::Recommended;
   next.related_enter_space=false;
   if(!applied_settings||*applied_settings!=next){
    if(!applied_settings||applied_settings->shift_toggle!=next.shift_toggle)set_shift_toggle_enabled(next.shift_toggle);
    shift_uppercase=next.shift_uppercase;shift_lower_symbols=next.shift_lower_symbols;engine->set_show_extensions(next.show_extensions);engine->set_speed_hint_only(next.speed_hint_only);engine->set_reverse_mode(next.reverse_mode);engine->set_related_enter_space(next.related_enter_space);applied_settings=next;
   }
   if(first_profile){
    if(next.inherit_system){
     auto open=inherited_open();
     LIUKAI_COLD_START_DIAGNOSTIC(inherited_open(
      inherited_open_status,open?(*open?1:0):-1));
     if(open&&modes.english()==*open)modes.toggle_english();
     observe_mode_state();
     auto shape=inherited_fullshape();
     LIUKAI_COLD_START_DIAGNOSTIC(inherited_conversion(
      shape_inheritance_status,shape?(*shape?1:0):-1));
     if(shape&&modes.fullwidth()!=*shape)modes.toggle_fullwidth();
     observe_mode_state();
    }
    else {if(modes.english()!=next.default_english)modes.toggle_english();engine->set_mode(next.default_language);clear_composing_document();}
    initial_settings_applied=true;
   }
   settings_error.clear();sync_language_bar();
   const auto loaded_stamp=settings_file_stamp(settings_path);
   if(observed_stamp&&loaded_stamp&&*observed_stamp==*loaded_stamp)
    applied_settings_stamp=*loaded_stamp;
   else applied_settings_stamp.reset();
   trace_operation(boshiamy::doctor::Event::SettingsReload,context,S_OK,S_OK,operation,FALSE,doctor_elapsed_us(started));
  }catch(const std::exception& error){
   applied_settings_stamp.reset();
   settings_error=error.what();
   const HRESULT load_failure=E_FAIL;
   trace_operation(boshiamy::doctor::Event::SettingsReload,context,load_failure,S_OK,operation,FALSE,doctor_elapsed_us(started));
  }
 }
 ITfContext* shift_context=nullptr;
 ITfContext* query_release_context=nullptr;unsigned query_release_keys=0;
 static unsigned query_release_bit(WPARAM key){return key==VK_RETURN?1u:key==VK_LEFT?2u:key==VK_PRIOR?4u:key==VK_NEXT?8u:0u;}
 void clear_query_releases(){query_release_keys=0;if(query_release_context){query_release_context->Release();query_release_context=nullptr;}}
 void forget_query_release(WPARAM key){query_release_keys&=~query_release_bit(key);if(!query_release_keys)clear_query_releases();}
 void remember_query_release(ITfContext* ctx,WPARAM key){
  if(!same_context(ctx,query_release_context))clear_query_releases();
  if(!query_release_context){query_release_context=ctx;ctx->AddRef();}
  query_release_keys|=query_release_bit(key);
 }
 bool owns_query_release(ITfContext* ctx,WPARAM key)const{return (query_release_keys&query_release_bit(key))&&same_context(ctx,query_release_context);}
 void reset_shift_gesture(){shift_toggle.reset();if(shift_context){shift_context->Release();shift_context=nullptr;}}
 void reset_unavailable_key_up_state(){
  doctor_pending_release_operation=0;doctor_pending_release_context=nullptr;
  clear_query_releases();reset_shift_gesture();
 }
 static unsigned shift_key(WPARAM key,LPARAM flags){if(key==VK_SHIFT){unsigned scan=(static_cast<ULONG_PTR>(flags)>>16)&0xff;if(scan==0x2a)return VK_LSHIFT;if(scan==0x36)return VK_RSHIFT;}return static_cast<unsigned>(key);}
 static bool is_shift(WPARAM key){return key==VK_SHIFT||key==VK_LSHIFT||key==VK_RSHIFT;}
 void observe_shift_down(ITfContext* ctx,WPARAM key,LPARAM flags,bool control,bool alt,bool composing){
  if(!has_focus||!shift_toggle.enabled()){reset_shift_gesture();return;}
  if(shift_context&&!same_context(ctx,shift_context))reset_shift_gesture();
  const unsigned observed=shift_key(key,flags);
  // Use the state attached to this queued key message. The physical state
  // may already reflect a later press when fast taps are processed.
  bool other_shift_down=false;
  if(observed==VK_LSHIFT)other_shift_down=(GetKeyState(VK_RSHIFT)&0x8000)!=0;
  else if(observed==VK_RSHIFT)other_shift_down=(GetKeyState(VK_LSHIFT)&0x8000)!=0;
  else if(observed==VK_SHIFT)other_shift_down=(GetKeyState(VK_LSHIFT)&0x8000)!=0&&(GetKeyState(VK_RSHIFT)&0x8000)!=0;
  shift_toggle.key_down(observed,control,alt,composing,(static_cast<ULONG_PTR>(flags)&(1ull<<30))!=0,other_shift_down);
  if(shift_toggle.pending()&&!shift_context){shift_context=ctx;ctx->AddRef();}
 }
 bool has_focus=true,layout_refresh_pending=false,layout_subscription_active=false;
 std::size_t layout_generation=0;
 ITfContext* candidate_context=nullptr;ITfSource* layout_source=nullptr;DWORD layout_cookie=TF_INVALID_COOKIE;bool related_focus_cleanup_pending=false;
 HRESULT layout_watch_status=E_UNEXPECTED,layout_cleanup_status=S_OK;
 static bool same_context(ITfContext* a,ITfContext* b){if(!a||!b)return false;IUnknown *x=nullptr,*y=nullptr;HRESULT hx=a->QueryInterface(IID_IUnknown,(void**)&x),hy=b->QueryInterface(IID_IUnknown,(void**)&y);bool same=SUCCEEDED(hx)&&SUCCEEDED(hy)&&x==y;if(x)x->Release();if(y)y->Release();return same;}
 static bool same_document(ITfDocumentMgr* a,ITfDocumentMgr* b){if(!a||!b)return false;IUnknown *x=nullptr,*y=nullptr;HRESULT hx=a->QueryInterface(IID_IUnknown,(void**)&x),hy=b->QueryInterface(IID_IUnknown,(void**)&y);bool same=SUCCEEDED(hx)&&SUCCEEDED(hy)&&x==y;if(x)x->Release();if(y)y->Release();return same;}
 // Some TSF hosts omit WM_KEYDOWN's previous-state bit on repeats. Keep the
 // engine's confirmation key pending until this context reports its release.
 bool owns_phonetic_confirmation_key(ITfContext* ctx,WPARAM key) const {
  if(!engine||!candidate_context)return false;
  const char confirming_key=engine->phonetic_confirmation_key();
  return confirming_key!=0&&key==static_cast<WPARAM>(confirming_key)&&candidate_context&&same_context(ctx,candidate_context);
 }
 bool suppress_phonetic_confirmation_repeat(ITfContext* ctx,WPARAM key,bool shift,bool control,bool alt) const {
  return !shift&&!control&&!alt&&has_focus&&owns_phonetic_confirmation_key(ctx,key);
 }
 HRESULT stop_watching_context(){
  ++layout_generation;layout_refresh_pending=false;layout_subscription_active=false;
  if(layout_source&&layout_cookie!=TF_INVALID_COOKIE){
   HRESULT h=layout_source->UnadviseSink(layout_cookie);
   if(FAILED(h)&&h!=CONNECT_E_NOCONNECTION){layout_cleanup_status=h;return h;}
  }
  auto* source=layout_source;auto* context=candidate_context;
  layout_source=nullptr;layout_cookie=TF_INVALID_COOKIE;candidate_context=nullptr;layout_watch_status=E_UNEXPECTED;
  if(source)source->Release();
  if(context)context->Release();
  layout_cleanup_status=S_OK;return S_OK;
 }
 void watch_context(ITfContext* ctx){
  if(layout_subscription_active&&same_context(ctx,candidate_context))return;
   if(candidate_context&&!same_context(ctx,candidate_context)&&engine)engine->clear_phonetic_confirmation_key();
  if(FAILED(stop_watching_context()))return;
  candidate_context=ctx;candidate_context->AddRef();
  layout_watch_status=ctx->QueryInterface(IID_ITfSource,(void**)&layout_source);
  if(SUCCEEDED(layout_watch_status))layout_watch_status=layout_source->AdviseSink(boshiamy::layout_sink_iid,static_cast<ITfTextLayoutSink*>(this),&layout_cookie);
  if(FAILED(layout_watch_status)&&layout_source){layout_source->Release();layout_source=nullptr;layout_cookie=TF_INVALID_COOKIE;}
  layout_subscription_active=SUCCEEDED(layout_watch_status);
 }
 void request_candidate_refresh(){
  if(!mgr||!engine||!layout_subscription_active||(!composition&&engine->snapshot().hint.empty())||!candidate_context||!has_focus||layout_refresh_pending)return;
  std::size_t generation=layout_generation;auto* read=new(std::nothrow) LayoutRefresh(this,candidate_context,generation);if(!read)return;
  layout_refresh_pending=true;HRESULT session=E_FAIL;HRESULT h=candidate_context->RequestEditSession(client,read,TF_ES_ASYNC|TF_ES_READ,&session);read->Release();
  if((FAILED(h)||FAILED(session))&&generation==layout_generation){layout_refresh_pending=false;if(candidate_window)candidate_window->hide();}
 }
 HRESULT refresh_candidate(ITfContext* ctx,TfEditCookie ec,std::size_t generation){
  if(generation!=layout_generation)return S_FALSE;
  layout_refresh_pending=false;
  if(!mgr||!engine||!layout_subscription_active||(!composition&&engine->snapshot().hint.empty())||!has_focus||!same_context(ctx,candidate_context))return S_FALSE;
  update_candidate(ctx,ec,engine->snapshot());return S_OK;
 }
 std::function<HRESULT(const std::filesystem::path&)> launch_tool;
 std::function<HRESULT(const std::filesystem::path&,const std::wstring&)> launch_doctor_tool;
 boshiamy::KeyboardModes modes;
 std::unique_ptr<boshiamy::CandidateWindow> candidate_window;
 std::shared_ptr<boshiamy::candidate_ui::CandidateUiController> candidate_ui;
 std::shared_ptr<boshiamy::candidate_ui::Callbacks> candidate_ui_callbacks;
 std::vector<std::wstring> candidate_ui_last_strings;
 bool candidate_ui_last_valid=false;
 std::shared_ptr<boshiamy::candidate_ui::ReadingUiController> reading_ui;
 std::shared_ptr<boshiamy::candidate_ui::Callbacks> reading_ui_callbacks;
 struct CandidateTarget {Service* owner=nullptr;};
 std::shared_ptr<CandidateTarget> candidate_ui_target;
 std::shared_ptr<CandidateTarget> reading_ui_target;
 bool candidate_ui_publishing=false;
 // A Show request changes native visibility, not the host notification role
 // selected by BeginUIElement. Only its synchronous publication uses this.
 int candidate_ui_show_request=-1;
 struct CandidatePlacement {HWND owner=nullptr;RECT anchor{},workarea{};UINT dpi=96;bool valid=false;} candidate_placement;
 void hide_candidate(){if(candidate_window)candidate_window->hide();}
 void paint_candidate(){
  if(!has_focus||!engine||!candidate_placement.valid){hide_candidate();return;}
  const auto out=engine->snapshot();
  const bool hint=out.composition.empty()&&!out.hint.empty();
  const bool element_suppressed=hint?(reading_ui&&reading_ui->suppressed()):(candidate_ui&&candidate_ui->suppressed());
  const bool element_missing=hint?(!reading_ui||reading_ui->id()==0xffffffffu):(!candidate_ui||candidate_ui->id()==0xffffffffu);
  if((!hint&&(!composition||out.composition.empty()))||element_suppressed||(ui_elements_only_activation&&element_missing)){hide_candidate();return;}
  const auto place=candidate_placement;
  if(!place.owner||!IsWindow(place.owner)){hide_candidate();return;}
  if(!candidate_window||!candidate_window->hwnd()||candidate_window->owner()!=place.owner)candidate_window=std::make_unique<boshiamy::CandidateWindow>(place.owner);
  candidate_window->update(out,place.anchor,place.dpi,place.workarea);
 }
 HRESULT end_candidate_ui(){
  candidate_ui_last_strings.clear();candidate_ui_last_valid=false;
  if(candidate_ui_target)candidate_ui_target->owner=nullptr;
  candidate_ui_target.reset();candidate_ui_callbacks.reset();
  auto controller=candidate_ui;
  const bool publishing=candidate_ui_publishing;candidate_ui_publishing=true;
  const HRESULT ended=controller?controller->end():S_OK;
  candidate_ui_publishing=publishing;return ended;
 }
 HRESULT end_reading_ui(){
  if(reading_ui_target)reading_ui_target->owner=nullptr;
  reading_ui_target.reset();reading_ui_callbacks.reset();
  auto controller=reading_ui;
  const bool publishing=candidate_ui_publishing;candidate_ui_publishing=true;
  const HRESULT ended=controller?controller->end():S_OK;
  candidate_ui_publishing=publishing;return ended;
 }
 boshiamy::candidate_ui::Snapshot candidate_snapshot(ITfDocumentMgr* document,const boshiamy::Outcome& out){
  boshiamy::candidate_ui::Snapshot snapshot;snapshot.description=L"嘸．改";
  snapshot.guid={0x22fa1048,0xf1d3,0x465c,{0x92,0xc8,0xee,0xb1,0xd5,0x86,0x86,0xe1}};
  snapshot.document=document;snapshot.updated_flags=0x3e;
  if(out.layout_candidates)for(const auto& value:*out.layout_candidates)snapshot.strings.push_back(to_wide(boshiamy::candidate_display_text(value)));
  for(auto start:out.candidate_page_indices)snapshot.page_starts.push_back(static_cast<UINT>(start));
  // An active empty list still describes page zero. Keep the same host object
  // and its Show/Begin policy while the user edits an unmatched composition.
  if(snapshot.strings.empty())snapshot.page_starts={0};
  snapshot.current_page=static_cast<UINT>(out.page);
  snapshot.selection=out.candidate_selection<snapshot.strings.size()?static_cast<UINT>(out.candidate_selection):0;
  return snapshot;
 }
 bool behavior_context_ready() const {
  return mgr&&engine&&composition&&has_focus&&candidate_context&&candidate_ui_target&&
      candidate_ui_target->owner==this;
 }
 HRESULT behavior_set_selection(UINT index){
  if(!behavior_context_ready())return E_UNEXPECTED;
  if(!engine->set_candidate_selection_global(index))return E_INVALIDARG;
  if(!candidate_ui_publishing)publish_candidate(candidate_context);
  return S_OK;
 }
 HRESULT behavior_apply(boshiamy::Engine&& trial,const boshiamy::Outcome& out){
  if(!behavior_context_ready()||candidate_ui_publishing)return E_UNEXPECTED;
  const auto operation=begin_doctor_operation(candidate_context);doctor_composing=!out.composition.empty();
  auto* context=candidate_context;context->AddRef();
  auto* edit=new(std::nothrow) EditRequest(this,context,out,std::move(trial),operation);
  if(!edit){context->Release();return E_OUTOFMEMORY;}
  HRESULT session=E_FAIL;
  HRESULT hr=request_doctor_edit(context,edit,TF_ES_SYNC|TF_ES_READWRITE,&session,operation);
  edit->Release();context->Release();
  if(FAILED(hr)||FAILED(session))return FAILED(hr)?hr:session;
  if(mgr){publish_candidate(candidate_context,operation);sync_language_bar();}
  clear_query_releases();
  return S_OK;
 }
 HRESULT behavior_finalize(UINT index){
  if(!behavior_context_ready()||candidate_ui_publishing)return E_UNEXPECTED;
  boshiamy::Engine trial=*engine;boshiamy::Outcome out;
  if(!trial.finalize_candidate_selection_global(index,out))return E_INVALIDARG;
  return behavior_apply(std::move(trial),out);
 }
 HRESULT behavior_abort(){
  if(!behavior_context_ready()||candidate_ui_publishing)return E_UNEXPECTED;
  if(engine->snapshot().related_stage)return E_INVALIDARG;
  boshiamy::Engine trial=*engine;auto out=trial.key(boshiamy::Key::Escape);
  return behavior_apply(std::move(trial),out);
 }
 std::wstring reading_hint_display(const boshiamy::Outcome& out){
  std::wstring value=to_wide(out.hint);for(auto& ch:value)if(ch>=L'a'&&ch<=L'z')ch-=L'a'-L'A';
  const wchar_t* label=out.hint_kind==boshiamy::HintKind::Recommended?L"建議碼：":out.hint_kind==boshiamy::HintKind::All?L"所有拆碼：":L"最簡碼：";
  return std::wstring(label)+value;
 }
 void publish_candidate(ITfContext* context,std::uint64_t operation_id=0) noexcept {
  if(candidate_ui_publishing)return;
  ITfContext* const publication_context=context;
  const auto operation=operation_id;
  const auto started=boshiamy::doctor::monotonic_nanoseconds();
  try{
   const HRESULT publication=publish_candidate_impl(publication_context);
   trace_operation(boshiamy::doctor::Event::CandidatePublish,publication_context,publication,publication,operation,publication==S_OK,doctor_elapsed_us(started));
  }catch(...){
   hide_candidate();end_candidate_ui();end_reading_ui();
   trace_operation(boshiamy::doctor::Event::CandidatePublish,publication_context,E_FAIL,E_FAIL,operation,FALSE,doctor_elapsed_us(started));
  }
 }
 HRESULT publish_candidate_impl(ITfContext* context){
  if(candidate_ui_publishing)return S_FALSE;
  ServicePin pin(this);FlagScope publishing(candidate_ui_publishing);
  const auto out=engine?engine->snapshot():boshiamy::Outcome{};
  const bool learning_hint=out.composition.empty()&&!out.hint.empty();
  if(!has_focus||(!learning_hint&&(!composition||out.composition.empty()))){
   end_candidate_ui();end_reading_ui();paint_candidate();return S_FALSE;
  }
  if(learning_hint){
   end_candidate_ui();
   if(!reading_ui||!context){if(ui_elements_only_activation)hide_candidate();else paint_candidate();return S_FALSE;}
   auto controller=reading_ui;
   boshiamy::candidate_ui::ReadingSnapshot snapshot{};snapshot.context=context;snapshot.text=reading_hint_display(out);snapshot.updated_flags=0x1f;
   if(!reading_ui_callbacks){
    reading_ui_target=std::make_shared<CandidateTarget>();reading_ui_target->owner=this;
    std::weak_ptr<CandidateTarget> target=reading_ui_target;
    reading_ui_callbacks=std::make_shared<boshiamy::candidate_ui::Callbacks>();
    reading_ui_callbacks->show=[target](BOOL show)->HRESULT{auto handle=target.lock();if(!handle||!handle->owner)return E_UNEXPECTED;ServicePin service(handle->owner);if(!show)service.owner->hide_candidate();if(!service.owner->candidate_ui_publishing)service.owner->publish_candidate(service.owner->candidate_context);return S_OK;};
    reading_ui_callbacks->is_shown=[target](BOOL* shown)->HRESULT{if(!shown)return E_POINTER;*shown=FALSE;auto handle=target.lock();if(!handle||!handle->owner)return S_FALSE;ServicePin service(handle->owner);*shown=service.owner->candidate_window&&service.owner->candidate_window->visible();return S_OK;};
   }
   auto callbacks=reading_ui_callbacks;
   HRESULT publication=controller->id()==0xffffffffu?controller->begin(snapshot,callbacks):controller->update(snapshot);
   if(reading_ui!=controller||!mgr||!has_focus)return publication;
   if(FAILED(publication)){end_reading_ui();if(ui_elements_only_activation)hide_candidate();else paint_candidate();return publication;}
   if(controller->id()!=0xffffffffu)paint_candidate();
   return publication;
  }
  end_reading_ui();
  auto controller=candidate_ui;
  if(!controller){if(ui_elements_only_activation)hide_candidate();else paint_candidate();return S_FALSE;}
  ITfDocumentMgr* document=nullptr;
  const HRESULT document_result=context?context->GetDocumentMgr(&document):E_POINTER;
  if(FAILED(document_result)||!document){if(document)document->Release();end_candidate_ui();hide_candidate();return FAILED(document_result)?document_result:S_FALSE;}
  auto release_document=[](ITfDocumentMgr* value){value->Release();};
  std::unique_ptr<ITfDocumentMgr,decltype(release_document)> document_scope(document,release_document);
  auto snapshot=candidate_snapshot(document,out);
  HRESULT publication=S_FALSE;
  if(!candidate_ui_callbacks){
   candidate_ui_target=std::make_shared<CandidateTarget>();candidate_ui_target->owner=this;
   std::weak_ptr<CandidateTarget> target=candidate_ui_target;
   candidate_ui_callbacks=std::make_shared<boshiamy::candidate_ui::Callbacks>();
   candidate_ui_callbacks->show=[target](BOOL show)->HRESULT{
    auto handle=target.lock();if(!handle||!handle->owner)return E_UNEXPECTED;
    ServicePin service(handle->owner);
    if(!show)service.owner->hide_candidate();
    if(!service.owner->candidate_ui_publishing){
     const int previous=service.owner->candidate_ui_show_request;
     service.owner->candidate_ui_show_request=show?1:0;
     service.owner->publish_candidate(service.owner->candidate_context);
     service.owner->candidate_ui_show_request=previous;
    }
    return S_OK;
   };
   candidate_ui_callbacks->is_shown=[target](BOOL* shown)->HRESULT{
    if(!shown)return E_POINTER;*shown=FALSE;
    auto handle=target.lock();if(!handle||!handle->owner)return S_FALSE;
    ServicePin service(handle->owner);
    *shown=service.owner->candidate_window&&service.owner->candidate_window->visible();return S_OK;
   };
   candidate_ui_callbacks->set_page_indices=[target](const std::vector<UINT>& starts)->HRESULT{
    auto handle=target.lock();if(!handle||!handle->owner)return E_UNEXPECTED;
    ServicePin service(handle->owner);auto* owner=service.owner;
    if(!owner->engine||!owner->composition||!owner->has_focus)return E_UNEXPECTED;
    std::vector<std::size_t> indices(starts.begin(),starts.end());
    if(!owner->engine->set_candidate_page_indices(indices))return E_INVALIDARG;
    // The UIElement setter writes its own page map after this callback.
    // Setter-only changes send no Update and do not resize the native popup;
    // the next accepted edit refreshes its contents and page selection.
    return S_OK;
   };
   candidate_ui_callbacks->set_selection=[target](UINT index)->HRESULT{
    auto handle=target.lock();if(!handle||!handle->owner)return E_UNEXPECTED;
    ServicePin service(handle->owner);return service.owner->behavior_set_selection(index);
   };
   candidate_ui_callbacks->finalize=[target](UINT index)->HRESULT{
    auto handle=target.lock();if(!handle||!handle->owner)return E_UNEXPECTED;
    ServicePin service(handle->owner);return service.owner->behavior_finalize(index);
   };
   candidate_ui_callbacks->abort=[target]()->HRESULT{
    auto handle=target.lock();if(!handle||!handle->owner)return E_UNEXPECTED;
    ServicePin service(handle->owner);return service.owner->behavior_abort();
   };
   auto empty=snapshot;
   empty.strings.clear();empty.page_starts.clear();empty.selection=0;empty.current_page=0;
   empty.updated_flags=0;
   publication=controller->begin(empty,candidate_ui_callbacks);
   if(SUCCEEDED(publication)&&candidate_ui==controller&&mgr&&has_focus&&candidate_ui_callbacks&&controller->id()!=0xffffffffu){
    if(controller->host_notifications()){
     empty.updated_flags=0x24;
     publication=controller->update(empty);
     if(SUCCEEDED(publication)&&candidate_ui==controller&&mgr&&has_focus&&candidate_ui_callbacks&&controller->id()!=0xffffffffu){
      auto accepted=candidate_snapshot(document,engine->snapshot());
      if(!accepted.strings.empty()){
       accepted.updated_flags=0x3e;
       publication=controller->update(accepted);
      }else{accepted.updated_flags=0x24;publication=controller->silent_replace(accepted);}
     }
    }else{
     auto accepted=candidate_snapshot(document,engine->snapshot());
     accepted.updated_flags=0;
     publication=controller->silent_replace(accepted);
    }
   }
  }else{
   if(candidate_ui_show_request==0){
    snapshot.updated_flags=0x24;
    publication=controller->update(snapshot);
   }else if(candidate_ui_show_request==1){
    publication=controller->silent_replace(snapshot,true);
   }else if(controller->host_notifications()){
    snapshot.updated_flags=candidate_ui_last_valid&&snapshot.strings==candidate_ui_last_strings?0x24:0x3e;
    publication=controller->update(snapshot);
   }else publication=controller->silent_replace(snapshot,true);
  }
  if(FAILED(publication)){end_candidate_ui();hide_candidate();return publication;}
  if(candidate_ui==controller&&mgr&&has_focus&&controller->id()!=0xffffffffu){
   auto accepted=candidate_snapshot(document,engine->snapshot());
   candidate_ui_last_strings=std::move(accepted.strings);candidate_ui_last_valid=true;
  }
  // A host sink can synchronously deactivate the TIP during Begin/Update.
  if(candidate_ui==controller&&mgr&&has_focus)paint_candidate();
  return publication;
 }
 struct MenuTarget {Service* owner=nullptr;};
 std::shared_ptr<MenuTarget> menu_target;
 boshiamy::LanguageBarItem* language_bar=nullptr;
 ITfLangBarItemMgr* language_bar_manager=nullptr;
 bool language_bar_added=false;
 HRESULT language_bar_status=E_UNEXPECTED;
 void sync_language_bar(){if(analysis_test_hooks.language_bar_sync)analysis_test_hooks.language_bar_sync();apply_pending_open();publish_open();publish_fullshape();observe_mode_state();if(language_bar&&engine)language_bar->update_display(engine->snapshot().mode,modes);}
 void detach_language_bar(){
  if(menu_target)menu_target->owner=nullptr;
  if(language_bar_manager){if(language_bar_added&&language_bar)language_bar_manager->RemoveItem(language_bar);language_bar_manager->Release();language_bar_manager=nullptr;}
  language_bar_added=false;
  if(language_bar){language_bar->Release();language_bar=nullptr;}
  menu_target.reset();language_bar_status=E_UNEXPECTED;
 }
 void attach_language_bar(){
  menu_target=std::make_shared<MenuTarget>();menu_target->owner=this;auto target=menu_target;
  language_bar=new boshiamy::LanguageBarItem(CLSID_BoshiamyTsf,[target](boshiamy::MenuCommand command)->HRESULT {return target->owner?target->owner->menu_command(command):E_UNEXPECTED;},boshiamy::IconSource::from_resource(dll_module(),101),std::make_shared<ModuleObjectLifetime>());
  try{
   language_bar->set_doctor_metadata(to_wide(boshiamy::build_info::product_version),boshiamy::doctor::doctor_directory().wstring());
   language_bar->set_doctor_status_reader([target](){return target->owner&&target->owner->doctor.can_write();});
  }
  catch(...){language_bar->set_doctor_metadata(to_wide(boshiamy::build_info::product_version),L"無法取得資料夾");}
  sync_language_bar();
  language_bar_status=mgr->QueryInterface(IID_ITfLangBarItemMgr,(void**)&language_bar_manager);
  if(SUCCEEDED(language_bar_status)){language_bar_status=language_bar_manager->AddItem(language_bar);language_bar_added=SUCCEEDED(language_bar_status);}
 }
 boshiamy::doctor::ColdLoad doctor_cold_load;
 std::unique_ptr<boshiamy::Engine> engine; ITfComposition* composition=nullptr; ITfDocumentMgr* composing_document=nullptr; CompositionSink* compSink=nullptr;
 friend class EditRequest; friend class CompositionSink; friend class LayoutRefresh;
 HRESULT cancel_related_seed_on_focus_loss(){
  if(!engine)return S_FALSE;
  if(!engine->snapshot().related_stage){related_focus_cleanup_pending=false;return S_FALSE;}
  if(!candidate_context){related_focus_cleanup_pending=true;if(candidate_window)candidate_window->hide();return E_UNEXPECTED;}
  boshiamy::Engine trial=*engine;trial.cancel_related_on_focus_loss();const auto outcome=trial.snapshot();
  const auto operation=begin_doctor_operation(candidate_context);doctor_composing=!outcome.composition.empty();
  ITfContext* context=candidate_context;context->AddRef();auto* edit=new(std::nothrow)EditRequest(this,context,outcome,std::move(trial),operation);if(!edit){context->Release();related_focus_cleanup_pending=true;if(candidate_window)candidate_window->hide();return E_OUTOFMEMORY;}
  HRESULT session=E_FAIL;HRESULT hr=request_doctor_edit(context,edit,TF_ES_SYNC|TF_ES_READWRITE,&session,operation);edit->Release();
  context->Release();
  if(FAILED(hr)||FAILED(session)){related_focus_cleanup_pending=true;if(candidate_window)candidate_window->hide();return FAILED(hr)?hr:session;}
  related_focus_cleanup_pending=false;publish_candidate(nullptr,operation);sync_language_bar();return S_OK;
 }
 void dismiss_learning_hint(bool stop_watch=true){
  if(engine&&!engine->snapshot().hint.empty()){engine->dismiss_hint();if(stop_watch&&!composition)stop_watching_context();if(candidate_window)candidate_window->hide();}
  end_reading_ui();
 }
 void clear_composition(ITfComposition* c){if(c && composition==c){ServicePin pin(this);composition=nullptr;c->Release();stop_watching_context();candidate_placement.valid=false;hide_candidate();end_candidate_ui();end_reading_ui();}}
 void clear_composing_document(){ITfDocumentMgr* old=composing_document;composing_document=nullptr;if(old)old->Release();}
 void adopt_composing_document(ITfContext* context,const boshiamy::Outcome& outcome){
  if(outcome.composition.empty()){clear_composing_document();return;}
  ITfDocumentMgr* document=nullptr;
  if(!context||FAILED(context->GetDocumentMgr(&document))||!document){clear_composing_document();return;}
  clear_composing_document();composing_document=document;
 }
 bool key_has_new_focused_document(ITfContext* context) const {
  if(!context||!mgr||!composing_document||!engine||
     engine->snapshot().composition.empty())return false;
  ITfDocumentMgr *key_document=nullptr,*focused=nullptr;
  const HRESULT key_hr=context->GetDocumentMgr(&key_document);
  const HRESULT focus_hr=mgr->GetFocus(&focused);
  const bool changed=SUCCEEDED(key_hr)&&key_document&&
   !same_document(key_document,composing_document)&&
   SUCCEEDED(focus_hr)&&same_document(key_document,focused);
  if(key_document)key_document->Release();
  if(focused)focused->Release();
  return changed;
 }
 ITfContext* composition_owner_context() const {
  if(!composition)return nullptr;
  ITfRange* range=nullptr;
  if(FAILED(composition->GetRange(&range))||!range)return nullptr;
  ITfContext* owner=nullptr;
  range->GetContext(&owner);range->Release();
  return owner;
 }
 bool composition_matches_context(ITfContext* context) const {
  if(!composition)return true;
  ITfContext* owner=composition_owner_context();
  const bool matches=same_context(owner,context);
  if(owner)owner->Release();
  return matches;
 }
 void retire_composition(bool try_sync=false) {
  if(!composition)return;
  ITfComposition* old=composition;
  ITfContext* owner=composition_owner_context();
  auto* cleanup=owner?new(std::nothrow) RetiredCompositionEdit(old):nullptr;
  // Keep the cleanup's own reference before dropping the service's slot.
  // A late OnCompositionTerminated for old cannot clear a new composition.
  clear_composition(old);
  if(cleanup){
   HRESULT session=E_FAIL;
   HRESULT request=E_FAIL;
   // A key callback precedes the new context's write session.  Try to remove
   // the old provisional text now, so a late cleanup cannot race the new key.
   if(try_sync)
    request=owner->RequestEditSession(client,cleanup,TF_ES_SYNC|TF_ES_READWRITE,&session);
   if(!try_sync||FAILED(request)||FAILED(session))
    owner->RequestEditSession(client,cleanup,TF_ES_ASYNC|TF_ES_READWRITE,&session);
   cleanup->Release();
  }
  if(owner)owner->Release();
 }
 void update_candidate(ITfContext* ctx,TfEditCookie ec,const boshiamy::Outcome& out,bool retry_layout=false,bool defer_publication=false,std::uint64_t operation_id=0) {
  ITfContext* const update_context=ctx;
  const auto operation=operation_id;
  const auto started=boshiamy::doctor::monotonic_nanoseconds();
  auto trace_update=[&](HRESULT result){
   trace_operation(boshiamy::doctor::Event::CandidateUpdate,update_context,result,result,operation,result==S_OK,doctor_elapsed_us(started));
  };
  candidate_placement.valid=false;
  const bool learning_hint=out.composition.empty()&&!out.hint.empty();
  if(!has_focus||(!learning_hint&&(out.composition.empty()||!composition))){hide_candidate();if(!defer_publication)publish_candidate(update_context,operation);return;}
  ITfContextView* view=nullptr;ITfRange* range=nullptr;ITfRange* caret=nullptr;
  HRESULT h=ctx->GetActiveView(&view);
  if(SUCCEEDED(h)){
   if(learning_hint){TF_SELECTION selection{};ULONG fetched=0;h=ctx->GetSelection(ec,TF_DEFAULT_SELECTION,1,&selection,&fetched);range=selection.range;if(SUCCEEDED(h)&&(!fetched||!range))h=E_FAIL;}
   else h=composition->GetRange(&range);
  }
  if(SUCCEEDED(h))h=range->Clone(&caret);
  if(range)range->Release();
  if(SUCCEEDED(h))h=caret->Collapse(ec,learning_hint?TF_ANCHOR_END:TF_ANCHOR_START);
  RECT anchor{};BOOL clipped=FALSE;
  if(SUCCEEDED(h))h=view->GetTextExt(ec,caret,&anchor,&clipped);
  if(caret)caret->Release();
  HWND owner=nullptr;
  if(SUCCEEDED(h)&&(FAILED(view->GetWnd(&owner))||!owner))owner=GetFocus();
  if(view)view->Release();
  // A host can finish layout only after this write session ends. Queue one
  // read instead of leaving the popup hidden until another physical key.
  // The read path does not retry itself, so a persistently missing layout
  // cannot create an endless chain of edit sessions.
  if(h==TF_E_NOLAYOUT&&retry_layout)request_candidate_refresh();
  if(FAILED(h)||!owner||!IsWindow(owner)||anchor.bottom<=anchor.top||anchor.right<anchor.left){hide_candidate();trace_update(FAILED(h)?h:S_FALSE);if(!defer_publication)publish_candidate(update_context,operation);return;}
  MONITORINFO monitor{};monitor.cbSize=sizeof(monitor);
  if(!GetMonitorInfoW(MonitorFromRect(&anchor,MONITOR_DEFAULTTONEAREST),&monitor)){hide_candidate();trace_update(S_FALSE);if(!defer_publication)publish_candidate(update_context,operation);return;}
  using DpiForWindow=UINT(WINAPI*)(HWND);auto dpiForWindow=reinterpret_cast<DpiForWindow>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"GetDpiForWindow"));
  UINT dpi=dpiForWindow?dpiForWindow(owner):96;
  candidate_placement={owner,anchor,monitor.rcWork,dpi?dpi:96,true};
  trace_update(S_OK);
  // Publish only after the accepted trial has become the engine state. A host
  // can call SetPageIndex synchronously from Begin/Update; committing a stale
  // trial after that callback would silently discard the host's page layout.
  if(!defer_publication)publish_candidate(update_context,operation);
 }
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
 void observe_edit_range_context(ITfContext* expected,ITfRange* range,
  EditStageDiagnostic* diagnostic) noexcept {
  if(!diagnostic||!expected||!range)return;
  ITfContext* actual=nullptr;
  diagnostic->range_context_hresult=range->GetContext(&actual);
  if(SUCCEEDED(diagnostic->range_context_hresult)&&actual){
   diagnostic->range_context_identity=same_context(expected,actual)?1:2;
   if(diagnostic->range_context_identity==2){
    ITfDocumentMgr* focus_document=nullptr;
    if(mgr)diagnostic->focus_document_hresult=mgr->GetFocus(&focus_document);
    if(SUCCEEDED(diagnostic->focus_document_hresult)&&focus_document){
     ITfContext* focus_top=nullptr;
     diagnostic->focus_top_hresult=focus_document->GetTop(&focus_top);
     if(SUCCEEDED(diagnostic->focus_top_hresult)&&focus_top){
      IUnknown *old_id=nullptr,*new_id=nullptr,*focus_id=nullptr;
      const HRESULT old_hr=actual->QueryInterface(IID_IUnknown,(void**)&old_id);
      const HRESULT new_hr=expected->QueryInterface(IID_IUnknown,(void**)&new_id);
      const HRESULT focus_hr=focus_top->QueryInterface(IID_IUnknown,(void**)&focus_id);
      if(SUCCEEDED(old_hr)&&old_id&&SUCCEEDED(new_hr)&&new_id&&old_id!=new_id&&
         SUCCEEDED(focus_hr)&&focus_id)
       diagnostic->focus_top_relation=focus_id==old_id?1:focus_id==new_id?2:3;
      if(old_id)old_id->Release();if(new_id)new_id->Release();if(focus_id)focus_id->Release();
     }
     if(focus_top)focus_top->Release();
    }
    ITfDocumentMgr *old_document=nullptr,*new_document=nullptr;
    diagnostic->old_document_hresult=actual->GetDocumentMgr(&old_document);
    diagnostic->new_document_hresult=expected->GetDocumentMgr(&new_document);
    if(SUCCEEDED(diagnostic->old_document_hresult)&&old_document&&
       SUCCEEDED(diagnostic->new_document_hresult)&&new_document){
     IUnknown *old_id=nullptr,*new_id=nullptr;
     const HRESULT old_id_hr=old_document->QueryInterface(IID_IUnknown,(void**)&old_id);
     const HRESULT new_id_hr=new_document->QueryInterface(IID_IUnknown,(void**)&new_id);
     if(SUCCEEDED(old_id_hr)&&old_id&&SUCCEEDED(new_id_hr)&&new_id)
      diagnostic->document_identity=old_id==new_id?1:2;
     if(SUCCEEDED(diagnostic->focus_document_hresult)&&focus_document&&
        old_id&&new_id&&old_id!=new_id){
      IUnknown* focus_id=nullptr;
      const HRESULT focus_id_hr=focus_document->QueryInterface(IID_IUnknown,(void**)&focus_id);
      if(SUCCEEDED(focus_id_hr)&&focus_id)
       diagnostic->focus_document_relation=focus_id==old_id?1:focus_id==new_id?2:3;
      if(focus_id)focus_id->Release();
     }
     if(old_id)old_id->Release();if(new_id)new_id->Release();
    }
    if(old_document)old_document->Release();if(new_document)new_document->Release();
    if(focus_document)focus_document->Release();
    ITfContextView *old_view=nullptr,*new_view=nullptr;
    diagnostic->old_view_hresult=actual->GetActiveView(&old_view);
    diagnostic->new_view_hresult=expected->GetActiveView(&new_view);
    if(SUCCEEDED(diagnostic->old_view_hresult)&&old_view&&
       SUCCEEDED(diagnostic->new_view_hresult)&&new_view){
     HWND old_window=nullptr,new_window=nullptr;
     diagnostic->old_window_hresult=old_view->GetWnd(&old_window);
     diagnostic->new_window_hresult=new_view->GetWnd(&new_window);
     if(SUCCEEDED(diagnostic->old_window_hresult)&&old_window&&
        SUCCEEDED(diagnostic->new_window_hresult)&&new_window)
      diagnostic->window_identity=old_window==new_window?1:2;
    }
    if(old_view)old_view->Release();if(new_view)new_view->Release();
   }
  }
  if(actual)actual->Release();
 }
#endif
 HRESULT write_composition(ITfContext* ctx,TfEditCookie ec,ITfRange* range,const std::wstring& text
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  ,EditStageDiagnostic* diagnostic
#endif
 ){
   if(text.size()>static_cast<std::size_t>(std::numeric_limits<LONG>::max())){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic)diagnostic->note_failure(TsfEditStage::validate_length,E_INVALIDARG);
#endif
    return E_INVALIDARG;
   }
  HRESULT hr=range->SetText(ec,0,text.data(),static_cast<LONG>(text.size()));
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&FAILED(hr))diagnostic->note_failure(TsfEditStage::set_text,hr);
#endif
  if(FAILED(hr))return hr;
  ITfRange* caret=nullptr;hr=range->Clone(&caret);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&FAILED(hr))diagnostic->note_failure(TsfEditStage::clone_range,hr);
#endif
  if(SUCCEEDED(hr))hr=caret->Collapse(ec,TF_ANCHOR_END);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&FAILED(hr))diagnostic->note_failure(TsfEditStage::collapse,hr);
#endif
  if(SUCCEEDED(hr)){TF_SELECTION selection{};selection.range=caret;selection.style.ase=TF_AE_NONE;selection.style.fInterimChar=FALSE;hr=ctx->SetSelection(ec,1,&selection);}
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&FAILED(hr))diagnostic->note_failure(TsfEditStage::set_selection,hr);
#endif
  if(caret)caret->Release();return hr;
 }
  HRESULT write_committed_prefix(ITfContext* ctx,TfEditCookie ec,const std::wstring& commit,const std::wstring& composing
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
   ,EditStageDiagnostic* diagnostic
#endif
  ){
   if(!composition){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic)diagnostic->note_failure(TsfEditStage::no_composition,E_UNEXPECTED);
#endif
    return E_UNEXPECTED;
   }
  const auto combined=commit+composing;
   if(combined.size()>static_cast<std::size_t>(std::numeric_limits<LONG>::max())){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic)diagnostic->note_failure(TsfEditStage::validate_length,E_INVALIDARG);
#endif
    return E_INVALIDARG;
   }
  ITfRange *range=nullptr,*original_start=nullptr,*next=nullptr,*caret=nullptr;ITfRangeBackup* backup=nullptr;
  TF_SELECTION before{};ULONG fetched=0;bool changed=false;std::wstring original;
  HRESULT h=composition->GetRange(&range);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
   if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::composition_get_range,h);
#endif
  do{
   if(FAILED(h))break;
    h=range->Clone(&original_start);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::clone_range,h);
#endif
    if(FAILED(h))break;
    h=original_start->Collapse(ec,TF_ANCHOR_START);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::collapse,h);
#endif
    if(FAILED(h))break;
    h=ctx->GetSelection(ec,TF_DEFAULT_SELECTION,1,&before,&fetched);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&(FAILED(h)||!fetched))diagnostic->note_failure(TsfEditStage::get_selection,FAILED(h)?h:E_FAIL);
#endif
    if(FAILED(h)||!fetched){if(SUCCEEDED(h))h=E_FAIL;break;}
   h=ctx->CreateRangeBackup(ec,range,&backup);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h)&&h!=E_NOTIMPL)diagnostic->note_failure(TsfEditStage::create_range_backup,h);
#endif
   if(h==E_NOTIMPL){
    wchar_t buffer[512]{};ULONG length=0;h=range->GetText(ec,0,buffer,512,&length);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::get_text,h);
#endif
    if(SUCCEEDED(h)&&length>=512)h=E_INVALIDARG;
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     if(diagnostic&&h==E_INVALIDARG)diagnostic->note_failure(TsfEditStage::validate_length,h);
#endif
    if(SUCCEEDED(h))original.assign(buffer,length);
   }
   if(FAILED(h))break;
    h=range->SetText(ec,0,combined.data(),static_cast<LONG>(combined.size()));
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::set_text,h);
#endif
    if(FAILED(h))break;changed=true;
    h=range->Clone(&next);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::clone_range,h);
#endif
    if(FAILED(h))break;
   LONG shifted=0;h=next->ShiftStart(ec,static_cast<LONG>(commit.size()),&shifted,nullptr);
   if(SUCCEEDED(h)&&shifted!=static_cast<LONG>(commit.size()))h=E_FAIL;
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::shift_range_start,h);
#endif
   if(FAILED(h))break;
    h=composition->ShiftStart(ec,next);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::shift_composition_start,h);
#endif
    if(FAILED(h))break;
    h=next->Clone(&caret);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::clone_range,h);
#endif
    if(FAILED(h))break;
    h=caret->Collapse(ec,TF_ANCHOR_END);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::collapse,h);
#endif
    if(FAILED(h))break;
   TF_SELECTION after{};after.range=caret;after.style.ase=TF_AE_NONE;after.style.fInterimChar=FALSE;
   h=ctx->SetSelection(ec,1,&after);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::set_selection,h);
#endif
  }while(false);
  if(FAILED(h)&&changed){
   HRESULT restored=composition->ShiftStart(ec,original_start);
   HRESULT text=backup?backup->Restore(ec,range):range->SetText(ec,0,original.data(),static_cast<LONG>(original.size()));
   HRESULT selection=ctx->SetSelection(ec,1,&before);
   if(FAILED(restored))h=restored;else if(FAILED(text))h=text;else if(FAILED(selection))h=selection;
  }
  if(before.range)before.range->Release();if(backup)backup->Release();if(caret)caret->Release();if(next)next->Release();if(original_start)original_start->Release();if(range)range->Release();return h;
 }
 HRESULT apply_edit(ITfContext* ctx,TfEditCookie ec,const boshiamy::Outcome& out
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  ,EditStageDiagnostic* diagnostic
#endif
 ) {
  // Every route below may touch the active composition.  Its range must
  // belong to the context that issued this edit cookie.
  if(composition&&!composition_matches_context(ctx))return TF_E_NOLOCK;
  const std::wstring commit=to_wide(out.commit), composing=to_wide(boshiamy::composition_display(out.composition));
   if(commit.size()>static_cast<std::size_t>(std::numeric_limits<LONG>::max())||composing.size()>static_cast<std::size_t>(std::numeric_limits<LONG>::max())){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic)diagnostic->note_failure(TsfEditStage::validate_length,E_INVALIDARG);
#endif
    return E_INVALIDARG;
   }
   if(!commit.empty()&&!composing.empty()){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic)diagnostic->route=TsfEditRoute::committed_prefix;
#endif
    return write_committed_prefix(ctx,ec,commit,composing
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     ,diagnostic
#endif
    );
   }
  if(!out.commit.empty()) {
    if(composition){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     if(diagnostic)diagnostic->route=TsfEditRoute::commit_existing;
#endif
     ITfRange* r=nullptr;HRESULT h=composition->GetRange(&r);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::composition_get_range,h);
#endif
     if(SUCCEEDED(h)){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
      observe_edit_range_context(ctx,r,diagnostic);
#endif
      h=r->SetText(ec,0,commit.data(),(LONG)commit.size());
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
      if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::set_text,h);
#endif
     }
     if(FAILED(h)){if(r)r->Release();return h;}
     ITfComposition* old=composition;h=old->EndComposition(ec);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::end_composition,h);
#endif
     clear_composition(old);
     if(SUCCEEDED(h)){
      h=r->Collapse(ec,TF_ANCHOR_END);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
      if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::collapse,h);
#endif
      if(SUCCEEDED(h)){
       TF_SELECTION selection{};selection.range=r;selection.style.ase=TF_AE_NONE;selection.style.fInterimChar=FALSE;
       h=ctx->SetSelection(ec,1,&selection);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
       if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::set_selection,h);
#endif
      }
     }
     r->Release();return h;
    }
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic)diagnostic->route=TsfEditRoute::commit_direct;
#endif
    TF_SELECTION selection{};ULONG fetched=0;HRESULT h=ctx->GetSelection(ec,TF_DEFAULT_SELECTION,1,&selection,&fetched);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&(FAILED(h)||!fetched))diagnostic->note_failure(TsfEditStage::get_selection,FAILED(h)?h:E_FAIL);
#endif
    if(FAILED(h)||!fetched)return FAILED(h)?h:E_FAIL;
   h=selection.range->SetText(ec,0,commit.data(),(LONG)commit.size());
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::set_text,h);
#endif
   if(SUCCEEDED(h))h=selection.range->Collapse(ec,TF_ANCHOR_END);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::collapse,h);
#endif
   if(SUCCEEDED(h)){selection.style.ase=TF_AE_NONE;selection.style.fInterimChar=FALSE;h=ctx->SetSelection(ec,1,&selection);}
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::set_selection,h);
#endif
   selection.range->Release();return h;
  }
  if(composing.empty()) {
    if(!composition){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     if(diagnostic)diagnostic->route=TsfEditRoute::no_op;
#endif
     return S_OK;
    }
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic)diagnostic->route=TsfEditRoute::clear_existing;
#endif
    ITfRange* r=nullptr;HRESULT h=composition->GetRange(&r);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::composition_get_range,h);
#endif
    if(SUCCEEDED(h)){
     h=r->SetText(ec,0,L"",0);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::set_text,h);
#endif
     r->Release();
    }
    if(FAILED(h))return h;
    ITfComposition* old=composition;h=old->EndComposition(ec);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::end_composition,h);
#endif
    if(SUCCEEDED(h))clear_composition(old);return h;
  }
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
   if(diagnostic)diagnostic->route=composition?TsfEditRoute::update_existing:TsfEditRoute::start_composition;
#endif
   if(composition){ITfRange* r=nullptr;HRESULT h=composition->GetRange(&r);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
    if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::composition_get_range,h);
#endif
    if(SUCCEEDED(h)){
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     observe_edit_range_context(ctx,r,diagnostic);
#endif
     h=write_composition(ctx,ec,r,composing
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
     ,diagnostic
#endif
     );r->Release();}return h;}
  TF_SELECTION selection{};ULONG fetched=0;HRESULT h=ctx->GetSelection(ec,TF_DEFAULT_SELECTION,1,&selection,&fetched);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&(FAILED(h)||!fetched))diagnostic->note_failure(TsfEditStage::get_selection,FAILED(h)?h:E_FAIL);
#endif
  if(FAILED(h)||!fetched)return FAILED(h)?h:E_FAIL;
  ITfContextComposition* cc=nullptr;h=ctx->QueryInterface(IID_ITfContextComposition,(void**)&cc);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::query_context_composition,h);
#endif
  if(FAILED(h)){selection.range->Release();return h;}
  h=cc->StartComposition(ec,selection.range,compSink,&composition);cc->Release();selection.range->Release();
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::start_composition,h);
#endif
  if(FAILED(h))return h;
  ITfRange* r=nullptr;h=composition->GetRange(&r);
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
  if(diagnostic&&FAILED(h))diagnostic->note_failure(TsfEditStage::composition_get_range,h);
#endif
  if(SUCCEEDED(h)){h=write_composition(ctx,ec,r,composing
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
   ,diagnostic
#endif
   );r->Release();}return h;
 }
public:
 explicit Service(std::function<HRESULT(const std::filesystem::path&)> launcher=launch_tool_process,std::filesystem::path configuration={},boshiamy::AssociatedPhrases fixture_phrases={},DoctorScopeReader scope_reader={},std::function<HRESULT(const std::filesystem::path&,const std::wstring&)> doctor_launcher=launch_tool_process_arguments,AnalysisServiceTestHooks test_hooks={}):doctor_scope_reader(std::move(scope_reader)),settings_path(std::move(configuration)),launch_tool(std::move(launcher)),launch_doctor_tool(std::move(doctor_launcher)),engine(boshiamy::doctor::measure_cold_load(doctor_cold_load,load_engine)){analysis_test_hooks=std::move(test_hooks);doctor_scope_lifetime=std::make_shared<DoctorScopeLifetime>();doctor_scope_lifetime->owner=this;doctor_scope_pin=std::make_shared<ModuleObjectLifetime>();const bool doctor_ready=doctor.ensure();auto doctor_cold_record=boshiamy::doctor::make_cold_load_record(doctor_cold_load);doctor_cold_load.state=boshiamy::doctor::ColdLoad::State::Done;if(doctor_ready&&doctor_cold_record&&doctor.can_write())(void)doctor.try_write(*doctor_cold_record);if(engine)engine->set_associated_phrases(std::move(fixture_phrases));shift_toggle.set_enabled(true);++objects;trace(boshiamy::doctor::Event::Created);} ~Service(){if(doctor_scope_lifetime)doctor_scope_lifetime->owner=nullptr;clear_doctor_scope();analysis.deactivate();doctor_unadvise_thread_events();end_reading_ui();end_candidate_ui();reading_ui.reset();candidate_ui.reset();conversion.detach();open_close.detach();reset_shift_gesture();clear_query_releases();stop_watching_context();clear_composing_document();detach_language_bar();candidate_window.reset();if(composition){composition->Release();composition=nullptr;}if(compSink){compSink->Release();compSink=nullptr;}if(keys){preserved_keys.clear(*keys);keys->Release();}if(mgr)mgr->Release();LIUKAI_COLD_START_DIAGNOSTIC(publish());--objects;}
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {if(!out)return E_POINTER;*out=nullptr;if(IsEqualIID(id,IID_IUnknown)||IsEqualIID(id,IID_ITfTextInputProcessor))*out=static_cast<ITfTextInputProcessor*>(this);else if(IsEqualIID(id,boshiamy::tsf_activation::kTextInputProcessorExIid)){*out=static_cast<ITfTextInputProcessorEx*>(this);trace(boshiamy::doctor::Event::ExtendedInterfaceQuery,nullptr,S_OK);}else if(IsEqualIID(id,IID_ITfKeyEventSink))*out=static_cast<ITfKeyEventSink*>(this);else if(IsEqualIID(id,IID_ITfThreadMgrEventSink))*out=static_cast<ITfThreadMgrEventSink*>(this);else if(IsEqualIID(id,IID_ITfTextEditSink))*out=static_cast<ITfTextEditSink*>(this);else if(IsEqualIID(id,boshiamy::layout_sink_iid))*out=static_cast<ITfTextLayoutSink*>(this);else return E_NOINTERFACE;AddRef();return S_OK;}
 ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;} ULONG STDMETHODCALLTYPE Release() override{ULONG n=--refs;if(!n)delete this;return n;}
 HRESULT STDMETHODCALLTYPE Activate(ITfThreadMgr* m,TfClientId c) override {
  return activate_from(m,c,1,0);
 }
 HRESULT STDMETHODCALLTYPE ActivateEx(ITfThreadMgr* m,TfClientId c,DWORD flags) override {
  return activate_from(m,c,2,flags);
 }
 HRESULT activate_from(ITfThreadMgr* m,TfClientId c,std::uint32_t entry,DWORD flags) {
  activation_entry_point=entry;activation_argument_flags=flags;ui_elements_only_activation=entry==2&&(flags&TF_TMAE_UIELEMENTENABLEDONLY)!=0;
  LIUKAI_COLD_START_DIAGNOSTIC(activation_begin(entry,flags));
  observe_mode_state();
  trace(boshiamy::doctor::Event::ActivateBegin,nullptr,S_OK,S_FALSE,FALSE,m);
  HRESULT hr=activate_impl(m,c);trace(boshiamy::doctor::Event::ActivateEnd,nullptr,hr);
  LIUKAI_COLD_START_DIAGNOSTIC(activation_end(hr));
  if(FAILED(hr))LIUKAI_COLD_START_DIAGNOSTIC(publish());
  return hr;
 }
 HRESULT activate_impl(ITfThreadMgr* m,TfClientId c) {if(!m)return E_INVALIDARG;if(mgr==m){analysis_test_hooks.analysis_storage?static_cast<void>(analysis.ensure(analysis_test_hooks.analysis_storage)):static_cast<void>(analysis.ensure());publish_analysis_focus(has_focus);refresh_doctor_scope();return S_OK;}if(mgr||keys||layout_source||candidate_context||candidate_ui||reading_ui||open_close.subscribed()||conversion.subscribed()){HRESULT cleanup=Deactivate();if(FAILED(cleanup))return cleanup;}has_focus=true;publish_analysis_focus(true);analysis_test_hooks.analysis_storage?static_cast<void>(analysis.ensure(analysis_test_hooks.analysis_storage)):static_cast<void>(analysis.ensure());ui_elements_only_activation=activation_entry_point==2&&(activation_argument_flags&TF_TMAE_UIELEMENTENABLEDONLY)!=0;mgr=m;mgr->AddRef();client=c;doctor_advise_thread_events();refresh_doctor_scope();reload_settings(true);
  compSink=new(std::nothrow) CompositionSink(this);if(!compSink){Deactivate();return E_OUTOFMEMORY;}
  // With no local dictionary, activation succeeds while every key remains available to the application.
  if(!engine)return S_OK;
  ITfUIElementMgr* ui_manager=nullptr;
  if(SUCCEEDED(m->QueryInterface(IID_ITfUIElementMgr,reinterpret_cast<void**>(&ui_manager)))&&ui_manager){
   try{candidate_ui=boshiamy::candidate_ui::CandidateUiController::Create(ui_manager,std::make_shared<ModuleObjectLifetime>());reading_ui=boshiamy::candidate_ui::ReadingUiController::Create(ui_manager,std::make_shared<ModuleObjectLifetime>());}
   catch(...){ui_manager->Release();Deactivate();return E_OUTOFMEMORY;}
   ui_manager->Release();
  }
  HRESULT hr=m->QueryInterface(IID_ITfKeystrokeMgr,(void**)&keys);if(SUCCEEDED(hr))hr=keys->AdviseKeyEventSink(c,this,TRUE);
  trace(boshiamy::doctor::Event::KeySinkAdvice,nullptr,hr);
  LIUKAI_COLD_START_DIAGNOSTIC(key_sink_advice(hr));
  if(SUCCEEDED(hr)){advised=true;preserved_registration=preserved_keys.register_all(*keys,client);attach_open_close();attach_language_bar();return S_OK;}
  Deactivate();return hr;
 }
 HRESULT STDMETHODCALLTYPE Deactivate() override {
  ServicePin pin(this);
  HRESULT result=deactivate_impl();trace(boshiamy::doctor::Event::Deactivate,nullptr,result);
  LIUKAI_COLD_START_DIAGNOSTIC(publish());
  return result;
 }
 HRESULT deactivate_impl() {
  has_focus=false;publish_analysis_focus(false);clear_doctor_scope();doctor_unadvise_thread_events();if(engine)engine->clear_phonetic_confirmation_key();candidate_placement.valid=false;hide_candidate();HRESULT reading_cleanup=end_reading_ui();HRESULT ui_cleanup=end_candidate_ui();if(SUCCEEDED(ui_cleanup))candidate_ui.reset();if(SUCCEEDED(reading_cleanup))reading_ui.reset();clear_query_releases();dismiss_learning_hint(false);conversion_cleanup_status=conversion.detach();open_close_cleanup_status=open_close.detach();pending_open.reset();reset_shift_gesture();HRESULT layout_cleanup=stop_watching_context();detach_language_bar();candidate_window.reset();ui_elements_only_activation=false;HRESULT hr=FAILED(ui_cleanup)?ui_cleanup:FAILED(reading_cleanup)?reading_cleanup:FAILED(layout_cleanup)?layout_cleanup:FAILED(conversion_cleanup_status)?conversion_cleanup_status:FAILED(open_close_cleanup_status)?open_close_cleanup_status:S_OK;
  if(keys){preserved_cleanup_status=preserved_keys.clear(*keys).operation;if(FAILED(preserved_cleanup_status)&&SUCCEEDED(hr))hr=preserved_cleanup_status;
   if(advised){HRESULT unadvised=keys->UnadviseKeyEventSink(client);if(FAILED(unadvised)&&SUCCEEDED(hr))hr=unadvised;}advised=false;
   if(!preserved_keys.owns(boshiamy::preserved_keys::Key::language_toggle)&&!preserved_keys.owns(boshiamy::preserved_keys::Key::shape_toggle)){keys->Release();keys=nullptr;}
  }
  clear_composing_document();if(composition){composition->Release();composition=nullptr;}if(compSink){compSink->Release();compSink=nullptr;}if(mgr){mgr->Release();mgr=nullptr;}client=0;analysis.deactivate();return hr;
 }
 boshiamy::preserved_keys::OperationResult preserved_key_result()const{return preserved_registration;}
 HRESULT preserved_key_cleanup_result()const{return preserved_cleanup_status;}
 boshiamy::LanguageBarItem* language_bar_item() const {return language_bar;}
 HRESULT language_bar_result() const {return language_bar_status;}
 const std::string& settings_load_error()const{return settings_error;}
 HRESULT inheritance_result()const{return inherited_open_status;}
 HRESULT open_close_result()const{return open_close_status;}
 HRESULT open_close_cleanup_result()const{return open_close_cleanup_status;}
 HRESULT layout_cleanup_result()const{return layout_cleanup_status;}
 HRESULT conversion_result()const{return conversion_status;}
 HRESULT shape_inheritance_result()const{return shape_inheritance_status;}
 HRESULT menu_command(boshiamy::MenuCommand command){
  if(!engine||!mgr)return E_UNEXPECTED;
  if(command==boshiamy::MenuCommand::DoctorSettings||command==boshiamy::MenuCommand::DoctorFolder)
   return launch_doctor_tool?launch_doctor_tool(dll_directory()/L"LiuKaiSettings.exe",command==boshiamy::MenuCommand::DoctorSettings?L"--doctor-settings":L"--doctor-folder"):E_UNEXPECTED;
  apply_pending_open();
  if(!engine->snapshot().composition.empty())return E_PENDING;
  dismiss_learning_hint();
  using boshiamy::MenuCommand;using boshiamy::Mode;
  switch(command){
  case MenuCommand::Settings:return launch_tool?launch_tool(dll_directory()/L"LiuKaiSettings.exe"):E_UNEXPECTED;
  case MenuCommand::Lookup:return launch_tool?launch_tool(dll_directory()/L"LiuKaiLookup.exe"):E_UNEXPECTED;
  case MenuCommand::Traditional:engine->set_mode(Mode::Traditional);break;
  case MenuCommand::Simplified:engine->set_mode(Mode::Simplified);break;
  case MenuCommand::TradToSimplified:engine->set_mode(Mode::TradToSimplified);break;
  case MenuCommand::Japanese:engine->set_mode(Mode::Japanese);break;
  case MenuCommand::Fast:engine->set_mode(Mode::Fast);break;
  case MenuCommand::English:if(!modes.english())modes.toggle_english();break;
  case MenuCommand::Chinese:if(modes.english())modes.toggle_english();break;
  case MenuCommand::Fullwidth:if(!modes.fullwidth())modes.toggle_fullwidth();break;
  case MenuCommand::Halfwidth:if(modes.fullwidth())modes.toggle_fullwidth();break;
  default:return E_INVALIDARG;
  }
  if(engine->snapshot().composition.empty())clear_composing_document();
  sync_language_bar();return S_OK;
 }
 HWND candidate_window_handle() const{return candidate_window?candidate_window->hwnd():nullptr;}
 HRESULT layout_watch_result() const{return layout_watch_status;}
 HRESULT STDMETHODCALLTYPE OnInitDocumentMgr(ITfDocumentMgr*) override{return S_OK;}
 HRESULT STDMETHODCALLTYPE OnUninitDocumentMgr(ITfDocumentMgr* document) override{
  auto* context=boshiamy::doctor::document_context(document);
  if(context){if(doctor_scope_cache.is_context(context))clear_doctor_scope();context->Release();}
  return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnSetFocus(ITfDocumentMgr* focus,ITfDocumentMgr*) override{
  ServicePin pin(this);
  // Focus may round-trip while the same field is active.  Retire only the
  // TSF composition; the next key resets roots if its focused document differs.
  const bool left_composition_document=engine&&
   !engine->snapshot().composition.empty()&&composing_document&&
   !same_document(focus,composing_document);
  if(left_composition_document){
   retire_composition(true);
   if(engine)engine->clear_phonetic_confirmation_key();
   doctor_composing=false;
   clear_query_releases();reset_shift_gesture();
  }
  auto* context=boshiamy::doctor::document_context(focus);
  if(context)doctor_attach_context(context);else clear_doctor_scope();
  if(context)context->Release();
  return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnPushContext(ITfContext* context) override{
  if(!context)return E_POINTER;
  auto* focused=boshiamy::doctor::focused_context(mgr);
  if(focused&&same_context(focused,context))doctor_attach_context(context);
  if(focused)focused->Release();
  return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnPopContext(ITfContext* context) override{
  if(context&&doctor_scope_cache.is_context(context))refresh_doctor_scope();
  return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnEndEdit(ITfContext* context,TfEditCookie cookie,ITfEditRecord* record) override{
  if(!context)return E_POINTER;
  const bool invalid=doctor_scope_cache.needs_refresh(context);
  if(!doctor_scope_cache.is_context(context))doctor_attach_context(context,false);
  if(invalid||boshiamy::doctor::input_scope_property_changed(record)){
   const auto generation=doctor_scope_cache.invalidate(context);
   const auto observation=boshiamy::doctor::read_input_scope_with_cookie(context,cookie);
   doctor_scope_completed(context,generation,observation);
  }
  return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnSetFocus(BOOL focused) override{ServicePin pin(this);has_focus=focused!=FALSE;publish_analysis_focus(has_focus);if(!has_focus){clear_doctor_scope();if(engine)engine->clear_phonetic_confirmation_key();clear_query_releases();dismiss_learning_hint();reset_shift_gesture();++layout_generation;layout_refresh_pending=false;cancel_related_seed_on_focus_loss();end_candidate_ui();if(candidate_window)candidate_window->on_focus_lost();}else{refresh_doctor_scope();if(related_focus_cleanup_pending)cancel_related_seed_on_focus_loss();if(engine&&engine->snapshot().composition.empty())reload_settings();if(related_focus_cleanup_pending){if(candidate_window)candidate_window->hide();}else request_candidate_refresh();}trace(boshiamy::doctor::Event::Focus);return S_OK;}
  HRESULT STDMETHODCALLTYPE OnLayoutChange(ITfContext* ctx,TfLayoutCode code,ITfContextView*) override{if(!layout_subscription_active||!same_context(ctx,candidate_context))return S_OK;if(code==TF_LC_DESTROY){ServicePin pin(this);if(engine)engine->clear_phonetic_confirmation_key();if(!composition&&engine)engine->dismiss_hint();stop_watching_context();candidate_placement.valid=false;hide_candidate();end_reading_ui();end_candidate_ui();return S_OK;}request_candidate_refresh();return S_OK;}
 static bool root_key(WPARAM w,char& ch){ if(w>=0x41&&w<=0x5a){ch=(char)('a'+(w-0x41));return true;} switch(w){case VK_OEM_COMMA:ch=',';return true;case VK_OEM_PERIOD:ch='.';return true;case VK_OEM_7:ch=static_cast<char>(39);return true;case VK_OEM_4:ch='[';return true;case VK_OEM_6:ch=']';return true;default:return false;} }
 static bool lower_symbol_key(WPARAM w){return w==VK_OEM_COMMA||w==VK_OEM_PERIOD||w==VK_OEM_7||w==VK_OEM_4||w==VK_OEM_6;}
 static bool auxiliary_key(WPARAM w,char& ch){switch(w){case VK_OEM_1:ch=';';return true;case VK_OEM_2:ch='/';return true;case VK_OEM_MINUS:ch='-';return true;default:return false;}}
 static bool has_shortcut_modifier(bool control,bool alt){return control||alt;}
 static bool should_handle_key(WPARAM w,bool shift,bool control,bool alt,bool composing,bool hasCandidates){
  if(has_shortcut_modifier(control,alt))return false;
  char root=0,aux=0;bool mapped=root_key(w,root),extra=auxiliary_key(w,aux);
  return (extra&&composing&&!shift)||(mapped&&!(shift&&(root==','||root=='.')))||(shift&&(root==','||root=='.')&&hasCandidates)||
   (w==VK_SPACE&&composing)||(w==VK_RETURN&&composing)||(w==VK_BACK&&composing)||(w==VK_ESCAPE&&composing)||
   ((w==VK_PRIOR||w==VK_NEXT)&&hasCandidates)||(w>=0x30&&w<=0x39&&composing);
 }
 bool handles_key(WPARAM w,bool shift,bool control,bool alt,bool composing,bool hasCandidates,const boshiamy::Outcome* override_state=nullptr,std::optional<bool> english_override=std::nullopt) const {
  if(alt)return false;
  if(w==VK_SPACE&&shift&&!control)return true;
  if(!composing&&w==VK_SPACE&&control&&!shift)return true;
  if(control)return false;
  if(english_override.value_or(modes.english()))return modes.fullwidth()&&boshiamy::printable_ascii((int)w,shift,false).has_value();
  if(shift_lower_symbols&&shift&&lower_symbol_key(w))return true;
  const auto state=override_state?*override_state:(engine?engine->snapshot():boshiamy::Outcome{});
  if(!shift&&(w==VK_UP||w==VK_DOWN))return state.query==boshiamy::QueryStage::Homophones&&!state.candidates.empty();
  if(w==VK_RETURN&&(state.query_preview||state.query==boshiamy::QueryStage::PhoneticInput))return true;
  if(w==VK_LEFT&&!shift&&state.query_preview)return true;
  if((w==VK_PRIOR||w==VK_NEXT)&&composing&&state.query==boshiamy::QueryStage::None)return true;
  return should_handle_key(w,shift,control,alt,composing,hasCandidates);
 }
void set_shift_uppercase(bool uppercase){shift_uppercase=uppercase;}
 void set_shift_toggle_enabled(bool enabled){reset_shift_gesture();shift_toggle.set_enabled(enabled);}
 HRESULT finish_query_preview(ITfContext* ctx,bool preserve,std::uint64_t operation_id=0){
  const auto operation=operation_id;
  const auto engine_started=boshiamy::doctor::monotonic_nanoseconds();
  boshiamy::Engine trial=*engine;
  auto out=preserve?trial.commit_query_preview():trial.key(boshiamy::Key::Escape);
  trace_operation(boshiamy::doctor::Event::EngineAction,ctx,S_OK,S_OK,operation,FALSE,doctor_elapsed_us(engine_started));
  doctor_composing=!out.composition.empty();
  auto* edit=new(std::nothrow) EditRequest(this,ctx,out,std::move(trial),operation);if(!edit)return E_OUTOFMEMORY;
  HRESULT session=E_FAIL;HRESULT hr=request_doctor_edit(ctx,edit,TF_ES_SYNC|TF_ES_READWRITE,&session,operation);edit->Release();
  if(FAILED(hr)||FAILED(session))return FAILED(hr)?hr:session;
  publish_candidate(ctx,operation);clear_query_releases();sync_language_bar();return S_OK;
 }
 HRESULT test_key_down_for_state(ITfContext* ctx,WPARAM w,LPARAM flags,bool shift,bool control,bool alt,BOOL* eaten){
  ServicePin pin(this);
  LIUKAI_COLD_START_DIAGNOSTIC(callback());
   const auto started=boshiamy::doctor::monotonic_nanoseconds();
   doctor_operation_id=0;
   std::uint64_t operation=0;
  HRESULT hr=test_key_down_impl(ctx,w,flags,shift,control,alt,eaten,&operation);
   trace_operation(boshiamy::doctor::Event::TestDown,ctx,hr,S_FALSE,operation,eaten?*eaten:FALSE,doctor_elapsed_us(started));
   if(SUCCEEDED(hr)&&eaten&&*eaten){doctor_pending_test_operation=operation;doctor_pending_test_context=operation?ctx:nullptr;}
   return hr;
 }
 HRESULT test_key_down_impl(ITfContext* ctx,WPARAM w,LPARAM flags,bool shift,bool control,bool alt,BOOL* eaten,std::uint64_t* operation_output=nullptr){
  if(!eaten)return E_POINTER;*eaten=FALSE;
  if(!engine||!mgr||!ctx||candidate_ui_publishing){observe_callback_decline();return S_OK;}
  if(boshiamy::tsf_activation::classify_context(boshiamy::tsf_activation::read_context_gates(ctx))==boshiamy::tsf_activation::ContextDisposition::Blocked){
   LIUKAI_COLD_START_DIAGNOSTIC(callback_disposition(
    boshiamy::tsf_activation::cold_start::CallbackDisposition::Gate));
   doctor_observe_blocked_context(ctx);return S_OK;
  }
   const auto operation=begin_doctor_operation(ctx);
  if(operation_output)*operation_output=operation;
  apply_pending_open();
   const bool reset_for_focus=key_has_new_focused_document(ctx);
   if(reset_for_focus||engine->snapshot().composition.empty())reload_settings(false,ctx,operation);
  if(suppress_phonetic_confirmation_repeat(ctx,w,shift,control,alt)){*eaten=TRUE;return S_OK;}
  auto state=engine->snapshot();
  if(reset_for_focus){
   boshiamy::Engine neutral=*engine;
   state=neutral.key(boshiamy::Key::Escape);
  }
  observe_shift_down(ctx,w,flags,control,alt,!state.composition.empty());
  doctor_composing=!state.composition.empty();
  if(state.query_preview&&!control&&!alt&&(w==VK_TAB||(w>='0'&&w<='9')))return finish_query_preview(ctx,w==VK_TAB,operation);
  const std::optional<bool> predicted_english=reset_for_focus&&pending_open?
   std::optional<bool>(!*pending_open):std::nullopt;
  *eaten=handles_key(w,shift,control,alt,!state.composition.empty(),!state.candidates.empty(),&state,predicted_english);
  if(!*eaten){observe_callback_decline(!control&&!alt);dismiss_learning_hint();}
  return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnTestKeyDown(ITfContext* ctx,WPARAM w,LPARAM flags,BOOL* eaten) override {
  return test_key_down_for_state(ctx,w,flags,(GetKeyState(VK_SHIFT)&0x8000)!=0,(GetKeyState(VK_CONTROL)&0x8000)!=0,(GetKeyState(VK_MENU)&0x8000)!=0,eaten);
 }
 bool key_up_callback_available(ITfContext* ctx) const noexcept {
  return engine&&mgr&&ctx&&has_focus&&!candidate_ui_publishing;
 }
 HRESULT test_key_up_for_state(ITfContext* ctx,WPARAM w,LPARAM flags,bool control,bool alt,BOOL* eaten){
  if(!eaten)return E_POINTER;*eaten=FALSE;
  if(!key_up_callback_available(ctx)){reset_unavailable_key_up_state();return S_OK;}
  if(query_release_context&&!same_context(ctx,query_release_context))clear_query_releases();
  if(control||alt)forget_query_release(w);
  if(owns_query_release(ctx,w)){*eaten=TRUE;return S_OK;}
   if(owns_phonetic_confirmation_key(ctx,w)){*eaten=TRUE;return S_OK;}
  bool composing=!engine->snapshot().composition.empty();unsigned key=shift_key(w,flags);
  if(composing&&!control&&!alt&&(w==VK_SPACE||w==VK_BACK)){*eaten=TRUE;return S_OK;}
  if(same_context(ctx,shift_context)&&shift_toggle.would_toggle(key,control,alt,composing)){*eaten=TRUE;return S_OK;}
  // Unclaimed releases still update modifier tracking; they will not reach OnKeyUp.
  if(shift_context&&!same_context(ctx,shift_context))reset_shift_gesture();
  else {shift_toggle.key_up(key,control,alt,composing);if(!shift_toggle.pending())reset_shift_gesture();}
  return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnTestKeyUp(ITfContext* ctx,WPARAM w,LPARAM flags,BOOL* eaten) override {
   const bool shift=is_shift(w);
   if(shift&&!eaten)return E_POINTER;
   const bool observe_shift=shift&&key_up_callback_available(ctx);
   const auto started=boshiamy::doctor::monotonic_nanoseconds();
   const auto operation=observe_shift?begin_doctor_operation(ctx):0;
  HRESULT hr=test_key_up_for_state(ctx,w,flags,(GetKeyState(VK_CONTROL)&0x8000)!=0,(GetKeyState(VK_MENU)&0x8000)!=0,eaten);
   if(observe_shift)trace_operation(boshiamy::doctor::Event::ShiftTestUp,ctx,hr,S_FALSE,operation,eaten?*eaten:FALSE,doctor_elapsed_us(started));
   if(observe_shift&&SUCCEEDED(hr)&&eaten&&*eaten){doctor_pending_release_operation=operation;doctor_pending_release_context=operation?ctx:nullptr;}
  return hr;
 }
HRESULT key_down_for_state(ITfContext* ctx,WPARAM w,bool shift,bool control,bool alt,BOOL* eaten,bool caps=false,LPARAM flags=0,bool independent_operation=false){
  ServicePin pin(this);
  LIUKAI_COLD_START_DIAGNOSTIC(callback());
   const auto started=boshiamy::doctor::monotonic_nanoseconds();
   doctor_operation_id=0;
    std::uint64_t operation=0;
    HRESULT hr=key_down_impl(ctx,w,shift,control,alt,eaten,caps,flags,&operation,independent_operation);
    trace_operation(boshiamy::doctor::Event::KeyDown,ctx,hr,S_FALSE,operation,eaten?*eaten:FALSE,doctor_elapsed_us(started));
   return hr;
 }
 HRESULT key_down_impl(ITfContext* ctx,WPARAM w,bool shift,bool control,bool alt,BOOL* eaten,bool caps,LPARAM flags,std::uint64_t* operation_output=nullptr,bool independent_operation=false){
  if(!eaten)return E_POINTER;
  *eaten=FALSE;
  if(!engine||!mgr||!ctx||candidate_ui_publishing){observe_callback_decline();return S_OK;}
  if(boshiamy::tsf_activation::classify_context(boshiamy::tsf_activation::read_context_gates(ctx))==boshiamy::tsf_activation::ContextDisposition::Blocked){
   LIUKAI_COLD_START_DIAGNOSTIC(callback_disposition(
    boshiamy::tsf_activation::cold_start::CallbackDisposition::Gate));
   doctor_observe_blocked_context(ctx);return S_OK;
  }
  if(key_has_new_focused_document(ctx)){
   // The focus event may arrive after this key.  Reset now when TSF already
   // reports the new document as focused, then process this same key below.
   retire_composition(true);
   engine->key(boshiamy::Key::Escape);
   engine->clear_phonetic_confirmation_key();
   clear_composing_document();doctor_composing=false;
   clear_query_releases();reset_shift_gesture();
   related_focus_cleanup_pending=false;
   candidate_placement.valid=false;hide_candidate();end_candidate_ui();end_reading_ui();
  }else if(composition&&!composition_matches_context(ctx)){
   // WPF can replace an edit context while the focused document is unchanged.
   // Keep the roots and rebuild their TSF range for this key's context.
   retire_composition(true);
  }
  const auto operation=independent_operation?begin_doctor_operation(ctx):continue_doctor_operation(ctx,doctor_pending_test_operation,doctor_pending_test_context);
  if(operation_output)*operation_output=operation;
  apply_pending_open();
  if(engine->snapshot().composition.empty())reload_settings(false,ctx,operation);
  auto current=engine->snapshot();
  doctor_composing=!current.composition.empty();
  if(suppress_phonetic_confirmation_repeat(ctx,w,shift,control,alt)){*eaten=TRUE;return S_OK;}
  if(current.query_preview&&!control&&!alt&&(w==VK_TAB||(w>='0'&&w<='9')))return finish_query_preview(ctx,w==VK_TAB,operation);
  dismiss_learning_hint();
  observe_shift_down(ctx,w,flags,control,alt,!current.composition.empty());
  bool composing=!current.composition.empty(),hasCandidates=!current.candidates.empty();
  if(!handles_key(w,shift,control,alt,composing,hasCandidates,&current)){observe_callback_decline(!control&&!alt);return S_OK;}
  if(w==VK_LEFT&&current.query_preview){remember_query_release(ctx,w);*eaten=TRUE;return S_OK;}
  if(!composing&&w==VK_SPACE&&control&&!shift&&!alt){modes.toggle_english();sync_language_bar();*eaten=TRUE;return S_OK;}
  if(w==VK_SPACE&&shift&&!control&&!alt){modes.toggle_fullwidth();sync_language_bar();*eaten=TRUE;return S_OK;}
  char root=0,aux=0;bool mapped=root_key(w,root),extra=auxiliary_key(w,aux);
  const auto analysis_capture=begin_analysis_edit(ctx);
  const bool capture_no_match=analysis_capture.permit.valid();
  const auto engine_started=boshiamy::doctor::monotonic_nanoseconds();
  boshiamy::Engine trial=*engine;boshiamy::Outcome out;
  if(modes.english()){out=trial.snapshot();out.commit=boshiamy::fullwidth_utf8((int)w,shift,caps);}
  else if(shift&&w>='A'&&w<='Z'){
   out=trial.key(boshiamy::Key::Escape,false,capture_no_match);
   // Shift requests literal English in Chinese mode. CapsLock still controls
   // case; the explicit uppercase preference inverts that base consistently.
   const char literal=*boshiamy::printable_ascii(static_cast<int>(w),shift_uppercase,caps);
   if(composing&&!engine->is_phonetic_input()){out.commit=current.composition;for(char& letter:out.commit)if(letter>='a'&&letter<='z')letter=static_cast<char>(letter-'a'+'A');out.commit.push_back(literal);}
   else if(modes.fullwidth())out.commit=boshiamy::fullwidth_utf8(static_cast<int>(w),shift_uppercase,caps);
   else out.commit.assign(1,literal);
  }
  else if(w==VK_SPACE)out=trial.key(boshiamy::Key::Space,false,capture_no_match);
  else if(w==VK_RETURN)out=trial.key(boshiamy::Key::Enter,false,capture_no_match);
  else if(w==VK_BACK)out=trial.key(boshiamy::Key::Backspace,false,capture_no_match);
  else if(w==VK_ESCAPE)out=trial.key(boshiamy::Key::Escape,false,capture_no_match);
  else if(w==VK_PRIOR)out=trial.key(boshiamy::Key::PageUp,false,capture_no_match);
  else if(w==VK_NEXT)out=trial.key(boshiamy::Key::PageDown,false,capture_no_match);
  else if(w==VK_UP)out=trial.key(boshiamy::Key::Up,false,capture_no_match);
  else if(w==VK_DOWN)out=trial.key(boshiamy::Key::Down,false,capture_no_match);
  else if(w>=0x30&&w<=0x39)out=trial.key((char)w,shift,false,capture_no_match);
  else if(mapped)out=trial.key(root,shift,shift_lower_symbols,capture_no_match);
  else if(extra)out=trial.key(aux,false,false,capture_no_match);
  else {observe_callback_decline();return S_OK;}
  trace_operation(boshiamy::doctor::Event::EngineAction,ctx,S_OK,S_OK,operation,FALSE,doctor_elapsed_us(engine_started));
  auto* edit=new(std::nothrow) EditRequest(this,ctx,out,std::move(trial),operation,analysis_capture);
  if(!edit)return E_OUTOFMEMORY;
  HRESULT session=E_FAIL;
  HRESULT hr=request_doctor_edit(ctx,edit,TF_ES_SYNC|TF_ES_READWRITE,&session,operation);
  edit->Release();
  if(FAILED(hr)||FAILED(session))return S_OK;
  if(!mgr){*eaten=TRUE;return S_OK;}
  publish_candidate(ctx,operation);sync_language_bar();
  forget_query_release(w);if((w==VK_RETURN&&out.query_preview)||((w==VK_PRIOR||w==VK_NEXT||w==VK_UP||w==VK_DOWN)&&!out.composition.empty()))remember_query_release(ctx,w);
  *eaten=TRUE;
  return S_OK;
}
HRESULT STDMETHODCALLTYPE OnKeyDown(ITfContext* ctx,WPARAM w,LPARAM flags,BOOL* eaten) override {
  const bool shift=(GetKeyState(VK_SHIFT)&0x8000)!=0;
  const bool control=(GetKeyState(VK_CONTROL)&0x8000)!=0;
  const bool alt=(GetKeyState(VK_MENU)&0x8000)!=0;
  return key_down_for_state(ctx,w,shift,control,alt,eaten,(GetKeyState(VK_CAPITAL)&1)!=0,flags);
}
 HRESULT key_up_for_state(ITfContext* ctx,WPARAM w,LPARAM flags,bool control,bool alt,BOOL* eaten,std::uint64_t operation=0){
  ServicePin pin(this);
  if(!eaten)return E_POINTER;*eaten=FALSE;
  if(!key_up_callback_available(ctx)){
   reset_unavailable_key_up_state();return S_OK;
  }
  if(composition&&!composition_matches_context(ctx))retire_composition(true);
  if(query_release_context&&!same_context(ctx,query_release_context))clear_query_releases();
  if(control||alt)forget_query_release(w);
  if(owns_query_release(ctx,w)){forget_query_release(w);*eaten=TRUE;return S_OK;}
   if(owns_phonetic_confirmation_key(ctx,w)){
    engine->clear_phonetic_confirmation_key();*eaten=TRUE;return S_OK;
   }
  const auto state=engine->snapshot();
  const bool same=same_context(ctx,shift_context),composing=!state.composition.empty();
  if(composing&&!control&&!alt&&(w==VK_SPACE||w==VK_BACK)){*eaten=TRUE;return S_OK;}
  bool toggle=shift_toggle.key_up(shift_key(w,flags),control,alt,composing);
  if(!shift_toggle.pending())reset_shift_gesture();
  if(!same||!toggle)return S_OK;
  if(composing){
   const auto engine_started=boshiamy::doctor::monotonic_nanoseconds();
   // Only live Chinese roots use Enter's raw input. Never replay a retired
   // range, query marker, preview or selected character into the document.
   const bool commit_roots=composition&&!modes.english()&&state.mode!=boshiamy::Mode::Japanese&&
    state.query==boshiamy::QueryStage::None&&state.composition!="'"&&!state.query_preview&&!state.related_stage;
   boshiamy::Engine trial=*engine;
   auto out=trial.key(commit_roots?boshiamy::Key::Enter:boshiamy::Key::Escape);
   trace_operation(boshiamy::doctor::Event::EngineAction,ctx,S_OK,S_OK,operation,FALSE,doctor_elapsed_us(engine_started));
   auto* edit=new(std::nothrow)EditRequest(this,ctx,out,std::move(trial),operation);if(!edit)return E_OUTOFMEMORY;
   HRESULT session=E_FAIL;HRESULT h=request_doctor_edit(ctx,edit,TF_ES_SYNC|TF_ES_READWRITE,&session,operation);edit->Release();
   if(FAILED(h)||FAILED(session))return S_OK;
   publish_candidate(ctx,operation);
  }
  pending_open.reset();modes.toggle_english();sync_language_bar();*eaten=TRUE;return S_OK;
 }
 HRESULT STDMETHODCALLTYPE OnKeyUp(ITfContext* ctx,WPARAM w,LPARAM flags,BOOL* eaten) override {
   const bool shift=is_shift(w);
   if(shift&&!eaten)return E_POINTER;
   const bool observe_shift=shift&&key_up_callback_available(ctx);
   const auto started=boshiamy::doctor::monotonic_nanoseconds();
   const auto operation=observe_shift?continue_doctor_operation(ctx,doctor_pending_release_operation,doctor_pending_release_context):0;
  HRESULT hr=key_up_for_state(ctx,w,flags,(GetKeyState(VK_CONTROL)&0x8000)!=0,(GetKeyState(VK_MENU)&0x8000)!=0,eaten,operation);
   if(observe_shift)trace_operation(boshiamy::doctor::Event::ShiftUp,ctx,hr,S_FALSE,operation,eaten?*eaten:FALSE,doctor_elapsed_us(started));
  return hr;
 }
 HRESULT STDMETHODCALLTYPE OnPreservedKey(ITfContext* context,REFGUID command,BOOL* eaten) override {
  if(!eaten)return E_POINTER;*eaten=FALSE;if(!context||!has_focus)return S_OK;
  if(IsEqualGUID(command,boshiamy::preserved_keys::kLanguageToggleCommand))return key_down_for_state(context,VK_SPACE,false,true,false,eaten,false,0,true);
  if(IsEqualGUID(command,boshiamy::preserved_keys::kShapeToggleCommand))return key_down_for_state(context,VK_SPACE,true,false,false,eaten,false,0,true);
  return S_OK;
 }
};
CompositionSink::CompositionSink(Service* s):owner(s){owner->AddRef();}
CompositionSink::~CompositionSink(){owner->Release();}
HRESULT STDMETHODCALLTYPE CompositionSink::OnCompositionTerminated(TfEditCookie,ITfComposition* c){if(owner)owner->clear_composition(c);return S_OK;}
EditRequest::EditRequest(Service* s,ITfContext* c,const boshiamy::Outcome& o,boshiamy::Engine&& accepted,std::uint64_t operation,const AnalysisEditCapture& capture):owner(s),context(c),outcome(o),accepted_engine(std::move(accepted)),doctor_operation_id(operation),analysis_capture_(capture){owner->AddRef();context->AddRef();}
EditRequest::~EditRequest(){context->Release();owner->Release();}
HRESULT STDMETHODCALLTYPE EditRequest::QueryInterface(REFIID id,void** out){if(!out)return E_POINTER;*out=nullptr;if(IsEqualIID(id,IID_IUnknown)||IsEqualIID(id,IID_ITfEditSession))*out=this;else return E_NOINTERFACE;AddRef();return S_OK;}
HRESULT EditRequest::DoEditSession(TfEditCookie ec){const auto started=boshiamy::doctor::monotonic_nanoseconds();
#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
 EditStageDiagnostic diagnostic;BOOL in_write_session=FALSE;
 diagnostic.write_session_hresult=context->InWriteSession(owner->client,&in_write_session);
 diagnostic.in_write_session=in_write_session!=FALSE;
 HRESULT h=owner->apply_edit(context,ec,outcome,&diagnostic);
 diagnostic.result_hresult=h;
 if(FAILED(h)){
  diagnostic.process_id=GetCurrentProcessId();diagnostic.thread_id=GetCurrentThreadId();
  diagnostic.operation_id=doctor_operation_id;
  if(diagnostic.first_failed_stage==TsfEditStage::none)diagnostic.failure_hresult=h;
   write_edit_stage_diagnostic(diagnostic);
  if(owner->analysis_test_hooks.edit_stage_failure)owner->analysis_test_hooks.edit_stage_failure(diagnostic);
 }
#else
 HRESULT h=owner->apply_edit(context,ec,outcome);
#endif
 owner->doctor_composing=!outcome.composition.empty();owner->trace_operation(boshiamy::doctor::Event::EditApplied,context,h,S_OK,doctor_operation_id,SUCCEEDED(h),Service::doctor_elapsed_us(started));if(SUCCEEDED(h)){LIUKAI_COLD_START_DIAGNOSTIC(edit_applied());*owner->engine=std::move(accepted_engine);owner->adopt_composing_document(context,outcome);if(!analysis_offer_attempted.exchange(true))owner->offer_analysis_after_adoption(context,analysis_capture_,outcome);if(owner->mgr){if(!outcome.composition.empty()||!outcome.hint.empty())owner->watch_context(context);owner->update_candidate(context,ec,outcome,true,true,doctor_operation_id);}}return h;}
LayoutRefresh::LayoutRefresh(Service* s,ITfContext* c,std::size_t g):owner(s),context(c),generation(g){owner->AddRef();context->AddRef();}
LayoutRefresh::~LayoutRefresh(){context->Release();owner->Release();}
HRESULT LayoutRefresh::DoEditSession(TfEditCookie ec){return owner->refresh_candidate(context,ec,generation);}
class Factory final: public IClassFactory {std::atomic<ULONG> refs{1};public:Factory(){++objects;}~Factory(){--objects;}
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out)override{if(!out)return E_POINTER;*out=nullptr;if(IsEqualIID(id,IID_IUnknown)||IsEqualIID(id,IID_IClassFactory))*out=this;else return E_NOINTERFACE;AddRef();return S_OK;}
 ULONG STDMETHODCALLTYPE AddRef()override{return ++refs;}ULONG STDMETHODCALLTYPE Release()override{ULONG n=--refs;if(!n)delete this;return n;}
 HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer,REFIID id,void** out)override{if(!out)return E_POINTER;*out=nullptr;if(outer)return CLASS_E_NOAGGREGATION;try{auto*s=new(std::nothrow)Service(launch_tool_process,boshiamy::settings_file_path());if(!s)return E_OUTOFMEMORY;HRESULT hr=s->QueryInterface(id,out);s->Release();return hr;}catch(const std::bad_alloc&){return E_OUTOFMEMORY;}catch(...){return E_FAIL;}}
 HRESULT STDMETHODCALLTYPE LockServer(BOOL lock)override{if(lock){++locks;return S_OK;}long n=locks.load();while(n>0){if(locks.compare_exchange_weak(n,n-1))return S_OK;}return E_UNEXPECTED;}};
extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID id,REFIID iid,void** out){if(!out)return E_POINTER;*out=nullptr;if(!IsEqualCLSID(id,CLSID_BoshiamyTsf))return CLASS_E_CLASSNOTAVAILABLE;auto*f=new(std::nothrow)Factory;if(!f)return E_OUTOFMEMORY;HRESULT h=f->QueryInterface(iid,out);f->Release();return h;}
extern "C" __declspec(dllexport) HRESULT WINAPI DllCanUnloadNow(){return objects.load()==0&&locks.load()==0?S_OK:S_FALSE;}
extern "C" __declspec(dllexport) const CLSID* WINAPI BoshiamyTsf_GetClsid(){return &CLSID_BoshiamyTsf;}
extern "C" __declspec(dllexport) const GUID* WINAPI BoshiamyTsf_GetProfileGuid(){return &GUID_BoshiamyProfile;}
#undef LIUKAI_COLD_START_DIAGNOSTIC
