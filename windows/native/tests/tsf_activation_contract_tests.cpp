#include "../tsf/service.cpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

static int failures = 0;
static void check(bool ok, const std::string &name) {
 std::printf("%s %s\n", ok ? "PASS" : "FAIL", name.c_str());
 if (!ok) ++failures;
}

class FakeThreadMgr final : public ITfThreadMgr, public ITfKeystrokeMgr, public ITfSource {
public:
 volatile LONG refs = 1;
 HRESULT advice_result = S_OK;
 unsigned advice_calls = 0, unadvice_calls = 0;
 unsigned key_advice_calls = 0, key_unadvice_calls = 0;
 IUnknown *thread_sink = nullptr;
 ITfKeyEventSink *key_sink = nullptr;
 TfClientId key_client = 0;
 explicit FakeThreadMgr(HRESULT hr = S_OK) : advice_result(hr) {}
 ~FakeThreadMgr() { force_clear(); }
 FakeThreadMgr(const FakeThreadMgr &) = delete;
 FakeThreadMgr &operator=(const FakeThreadMgr &) = delete;
 void force_clear() {
  IUnknown *thread = thread_sink; ITfKeyEventSink *key = key_sink;
  thread_sink = nullptr; key_sink = nullptr;
  if (thread) thread->Release(); if (key) key->Release();
 }
 HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
  if (!out) return E_POINTER; *out = nullptr;
  if (IsEqualIID(id, IID_IUnknown)) *out = static_cast<IUnknown *>(static_cast<ITfThreadMgr *>(this));
  else if (IsEqualIID(id, IID_ITfThreadMgr)) *out = static_cast<ITfThreadMgr *>(this);
  else if (IsEqualIID(id, IID_ITfKeystrokeMgr)) *out = static_cast<ITfKeystrokeMgr *>(this);
  else if (IsEqualIID(id, IID_ITfSource)) *out = static_cast<ITfSource *>(this);
  else return E_NOINTERFACE;
  AddRef(); return S_OK;
 }
 ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
 ULONG STDMETHODCALLTYPE Release() override { LONG n = InterlockedDecrement(&refs); return n > 0 ? static_cast<ULONG>(n) : 0; }
 HRESULT STDMETHODCALLTYPE Activate(TfClientId *tid) override { if (tid) *tid = 0; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE Deactivate() override { return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE CreateDocumentMgr(ITfDocumentMgr **out) override { if (out) *out = nullptr; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE EnumDocumentMgrs(IEnumTfDocumentMgrs **out) override { if (out) *out = nullptr; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE GetFocus(ITfDocumentMgr **out) override { if (out) *out = nullptr; return S_OK; }
 HRESULT STDMETHODCALLTYPE SetFocus(ITfDocumentMgr *) override { return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE AssociateFocus(HWND, ITfDocumentMgr *, ITfDocumentMgr **out) override { if (out) *out = nullptr; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE IsThreadFocus(WINBOOL *out) override { if (out) *out = FALSE; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE GetFunctionProvider(REFCLSID, ITfFunctionProvider **out) override { if (out) *out = nullptr; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE EnumFunctionProviders(IEnumTfFunctionProviders **out) override { if (out) *out = nullptr; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE GetGlobalCompartment(ITfCompartmentMgr **out) override { if (out) *out = nullptr; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE AdviseSink(REFIID id, IUnknown *sink, DWORD *cookie) override {
  ++advice_calls; if (cookie) *cookie = 0;
  if (!IsEqualIID(id, IID_ITfThreadMgrEventSink) || !sink || !cookie) return E_INVALIDARG;
  if (thread_sink) return CONNECT_E_ADVISELIMIT;
  sink->AddRef(); thread_sink = sink; *cookie = 1; return S_OK;
 }
 HRESULT STDMETHODCALLTYPE UnadviseSink(DWORD cookie) override {
  ++unadvice_calls; if (cookie != 1 || !thread_sink) return E_INVALIDARG;
  IUnknown *sink = thread_sink; thread_sink = nullptr; sink->Release(); return S_OK;
 }
 HRESULT STDMETHODCALLTYPE AdviseKeyEventSink(TfClientId tid, ITfKeyEventSink *sink, WINBOOL) override {
  ++key_advice_calls; if (!sink) return E_INVALIDARG;
  if (FAILED(advice_result)) return advice_result;
  if (key_sink) return CONNECT_E_ADVISELIMIT;
  sink->AddRef(); key_sink = sink; key_client = tid; return S_OK;
 }
 HRESULT STDMETHODCALLTYPE UnadviseKeyEventSink(TfClientId tid) override {
  ++key_unadvice_calls; if (!key_sink || tid != key_client) return E_INVALIDARG;
  ITfKeyEventSink *sink = key_sink; key_sink = nullptr; key_client = 0; sink->Release(); return S_OK;
 }
 HRESULT STDMETHODCALLTYPE GetForeground(CLSID *id) override { if (id) *id = GUID_NULL; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE TestKeyDown(WPARAM, LPARAM, WINBOOL *eaten) override { if (eaten) *eaten = FALSE; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE TestKeyUp(WPARAM, LPARAM, WINBOOL *eaten) override { if (eaten) *eaten = FALSE; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE KeyDown(WPARAM, LPARAM, WINBOOL *eaten) override { if (eaten) *eaten = FALSE; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE KeyUp(WPARAM, LPARAM, WINBOOL *eaten) override { if (eaten) *eaten = FALSE; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE GetPreservedKey(ITfContext *, const TF_PRESERVEDKEY *, GUID *id) override { if (id) *id = GUID_NULL; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE IsPreservedKey(REFGUID, const TF_PRESERVEDKEY *, WINBOOL *registered) override { if (registered) *registered = FALSE; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE PreserveKey(TfClientId, REFGUID, const TF_PRESERVEDKEY *, const WCHAR *, ULONG cchDesc) override { (void)cchDesc; return S_OK; }
 HRESULT STDMETHODCALLTYPE UnpreserveKey(REFGUID, const TF_PRESERVEDKEY *) override { return S_OK; }
 HRESULT STDMETHODCALLTYPE SetPreservedKeyDescription(REFGUID, const WCHAR *, ULONG cchDesc) override { (void)cchDesc; return S_OK; }
 HRESULT STDMETHODCALLTYPE GetPreservedKeyDescription(REFGUID, BSTR *text) override { if (text) *text = nullptr; return E_NOTIMPL; }
 HRESULT STDMETHODCALLTYPE SimulatePreservedKey(ITfContext *, REFGUID, WINBOOL *eaten) override { if (eaten) *eaten = FALSE; return E_NOTIMPL; }
};

struct ServiceLease {
 Service *value = new Service;
 bool closed = false;
 ~ServiceLease() { if (value) { if (!closed) value->Deactivate(); value->Release(); } }
 HRESULT close() { closed = true; return value->Deactivate(); }
 void release() { Service *p = value; value = nullptr; p->Release(); }
};
static constexpr TfClientId kClient = 0x5a5a;
static HRESULT activate(Service *service, FakeThreadMgr &manager, bool extended) {
 return extended ? service->ActivateEx(&manager, kClient, TF_TMAE_UIELEMENTENABLEDONLY)
                 : service->Activate(&manager, kClient);
}

static void failure_case(const char *entry, bool extended, const char *error_name, HRESULT error) {
 const std::string name = std::string(entry) + "." + error_name;
 FakeThreadMgr manager(error);
 ServiceLease service;
 check(activate(service.value, manager, extended) == error, name + ".return-original");
 check(manager.advice_calls == 1, name + ".thread-advice-once");
 check(manager.unadvice_calls == 1, name + ".failed-thread-cleanup");
 check(manager.key_advice_calls == 1, name + ".key-advice-once");
 check(manager.key_unadvice_calls == 0, name + ".no-failed-key-unadvice");
 check(!manager.thread_sink, name + ".no-thread-subscription");
 check(!manager.key_sink, name + ".no-key-subscription");
 check(manager.refs == 1, name + ".no-manager-ref-leak");
 manager.advice_result = S_OK;
 check(SUCCEEDED(activate(service.value, manager, extended)), name + ".retry-success");
 check(manager.advice_calls == 2, name + ".retry-thread-advice-again");
 check(manager.key_advice_calls == 2, name + ".retry-key-advice-again");
 check(manager.thread_sink != nullptr, name + ".retry-thread-live");
 check(manager.key_sink != nullptr, name + ".retry-key-live");
 check(SUCCEEDED(service.close()), name + ".deactivate-success");
 check(manager.unadvice_calls == 2, name + ".deactivate-thread-twice");
 check(manager.key_unadvice_calls == 1, name + ".deactivate-key-once");
 check(!manager.thread_sink && !manager.key_sink, name + ".deactivate-cleared");
 check(manager.refs == 1, name + ".deactivate-manager-refs");
 service.release(); manager.force_clear();
 check(DllCanUnloadNow() == S_OK, name + ".can-unload");
}

static void repeat_case(const char *entry, bool extended) {
 const std::string name = std::string(entry) + ".success-repeat";
 FakeThreadMgr manager;
 ServiceLease service;
 check(SUCCEEDED(activate(service.value, manager, extended)), name + ".initial-success");
 check(manager.advice_calls == 1, name + ".initial-advice-once");
 check(manager.thread_sink && manager.key_sink, name + ".subscriptions-live");
 const LONG active_refs = manager.refs;
 check(SUCCEEDED(activate(service.value, manager, extended)), name + ".repeat-success");
 check(manager.advice_calls == 1, name + ".repeat-no-advice");
 check(manager.key_advice_calls == 1, name + ".repeat-no-key-advice");
 check(manager.refs == active_refs, name + ".repeat-no-extra-refs");
 check(SUCCEEDED(service.close()), name + ".deactivate-success");
 check(manager.unadvice_calls == 1 && manager.key_unadvice_calls == 1, name + ".cleanup-once");
 check(!manager.thread_sink && !manager.key_sink, name + ".cleanup-cleared");
 check(manager.refs == 1, name + ".cleanup-manager-refs");
 service.release(); manager.force_clear();
 check(DllCanUnloadNow() == S_OK, name + ".can-unload");
}

struct OwnedPath {
 fs::path path; bool directory = false, owned = false;
 bool cleanup() {
  if (!owned) return true; std::error_code ec; bool ok;
  if (directory) { fs::remove_all(path, ec); ok = !ec; }
  else ok = fs::remove(path, ec) && !ec;
  if (ok) owned = false; return ok;
 }
 ~OwnedPath() { cleanup(); }
};
struct EnvGuard {
 std::wstring old; bool had = false, changed = false;
 explicit EnvGuard(const fs::path &value) {
  DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  if (size) { old.resize(size); DWORD got = GetEnvironmentVariableW(L"LOCALAPPDATA", old.data(), size); old.resize(got); had = true; }
  changed = SetEnvironmentVariableW(L"LOCALAPPDATA", value.c_str()) != 0;
 }
 bool restore() {
  if (!changed) return true;
  bool ok = SetEnvironmentVariableW(L"LOCALAPPDATA", had ? old.c_str() : nullptr) != 0;
  if (ok) changed = false; return ok;
 }
 ~EnvGuard() { restore(); }
};
struct ComGuard { bool active; ~ComGuard() { if (active) CoUninitialize(); } };

int wmain(int argc, wchar_t **argv) {
 if (argc != 2) { check(false, "fixture.one-workdir-argument"); return 1; }
 std::error_code ec; fs::path work = fs::absolute(argv[1], ec).lexically_normal();
 wchar_t image[32768]; DWORD image_size = GetModuleFileNameW(nullptr, image, 32768);
 fs::path exe = image_size && image_size < 32768 ? fs::path(std::wstring(image, image_size)) : fs::path();
 bool right_parent = !ec && fs::equivalent(work, exe.parent_path(), ec) && !ec;
 bool right_leaf = exe.filename().wstring().rfind(L"tsf-contract-fixture-", 0) == 0;
 check(right_parent, "fixture.workdir"); check(right_leaf, "fixture.exe-name");
 if (!right_parent || !right_leaf) return 1;
 HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
 ComGuard com{SUCCEEDED(co)}; check(com.active, "fixture.initialize-sta");
 if (!com.active) return 1;
 OwnedPath local{work / L"local-app-data", true, false};
 bool local_absent = !fs::exists(local.path, ec) && !ec;
 check(local_absent, "fixture.local-app-data-absent"); if (!local_absent) return 1;
 local.owned = fs::create_directories(local.path, ec) && !ec;
 check(local.owned, "fixture.local-app-data-created"); if (!local.owned) return 1;
 EnvGuard environment(local.path);
 check(environment.changed, "fixture.local-app-data-selected"); if (!environment.changed) return 1;
 OwnedPath dictionary{exe.parent_path() / L"dictionary.tsv", false, false};
 bool dictionary_absent = !fs::exists(dictionary.path, ec) && !ec;
 check(dictionary_absent, "fixture.dictionary-absent"); if (!dictionary_absent) return 1;
 std::ofstream output(dictionary.path, std::ios::binary | std::ios::trunc);
 dictionary.owned = output.is_open();
 const char data[] = "section\tcode\ttext\tfreq\torder\nTRADITIONAL\ta\t\xe5\xb0\x8d\t100\t0\n";
 output.write(data, sizeof(data) - 1); output.close();
 check(dictionary.owned && !output.fail(), "fixture.dictionary-written");
 if (!dictionary.owned || output.fail()) return 1;
 const struct { const char *name; bool extended; } entries[] = {{ "Activate", false }, { "ActivateEx", true }};
 const struct { const char *name; HRESULT value; } errors[] = {{ "E_INVALIDARG", E_INVALIDARG }, { "E_FAIL", E_FAIL }, { "CONNECT_E_ADVISELIMIT", CONNECT_E_ADVISELIMIT }};
 for (const auto &entry : entries) {
  for (const auto &error : errors) failure_case(entry.name, entry.extended, error.name, error.value);
  repeat_case(entry.name, entry.extended);
 }
 check(dictionary.cleanup(), "fixture.dictionary-cleanup");
 check(local.cleanup(), "fixture.local-app-data-cleanup");
 check(environment.restore(), "fixture.local-app-data-restored");
 return failures ? 1 : 0;
}
