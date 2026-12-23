#ifndef BOSHIAMY_TSF_DOCTOR_SCOPE_HPP
#define BOSHIAMY_TSF_DOCTOR_SCOPE_HPP

#include "doctor_transport.hpp"
#include <inputscope.h>
#include <msctf.h>
#include "activation_diagnostics.hpp"
#include <objbase.h>

#include <atomic>
#include <functional>
#include <memory>
#include <utility>

namespace boshiamy::doctor {

// Keep the input-scope GUID local to this header. Including initguid.h here
// changes DEFINE_GUID for every Windows header included by our callers.
inline constexpr GUID kInputScopeProperty = {
    0x1713dd5a, 0x68e7, 0x4a5b, {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

struct ComReleaser {
    void operator()(IUnknown *object) const noexcept { object->Release(); }
};
template <typename T> using ComOwner = std::unique_ptr<T, ComReleaser>;

inline ScopeToken normalize_input_scope(InputScope value) noexcept {
    switch (value) {
    case IS_DEFAULT:
        return ScopeToken::Default;
    case IS_PRIVATE:
        return ScopeToken::Private;
    case IS_PASSWORD:
    case IS_NUMERIC_PASSWORD:
        return ScopeToken::Password;
    case IS_NUMERIC_PIN:
    case IS_ALPHANUMERIC_PIN:
    case IS_ALPHANUMERIC_PIN_SET:
        return ScopeToken::Pin;
    case IS_CURRENCY_AMOUNTANDSYMBOL:
    case IS_CURRENCY_AMOUNT:
    case IS_DATE_FULLDATE:
    case IS_DATE_MONTH:
    case IS_DATE_DAY:
    case IS_DATE_YEAR:
    case IS_DIGITS:
    case IS_NUMBER:
    case IS_NUMBER_FULLWIDTH:
    case IS_CURRENCY_CHINESE:
    case IS_FORMULA:
    case IS_FORMULA_NUMBER:
        return ScopeToken::Number;
    default:
        return value > IS_DEFAULT && value <= IS_CHAT_WITHOUT_EMOJI ? ScopeToken::Text : ScopeToken::Unsupported;
    }
}

inline HRESULT unpack_input_scope(const VARIANT &value, InputScope **scopes, UINT *count) noexcept {
    if (!scopes || !count) return E_POINTER;
    if (value.vt == VT_EMPTY) return S_FALSE;
    IUnknown *unknown = value.vt == VT_UNKNOWN ? value.punkVal : value.vt == VT_DISPATCH ? value.pdispVal : nullptr;
    if (!unknown) return E_NOINTERFACE;
    ITfInputScope *input_scope = nullptr;
    HRESULT result = unknown->QueryInterface(__uuidof(ITfInputScope), reinterpret_cast<void **>(&input_scope));
    if (FAILED(result) || !input_scope) return FAILED(result) ? result : E_NOINTERFACE;
    result = input_scope->GetInputScopes(scopes, count);
    input_scope->Release();
    if (SUCCEEDED(result) && *scopes && *count) return S_OK;
    CoTaskMemFree(*scopes);
    *scopes = nullptr;
    *count = 0;
    return FAILED(result) ? result : S_FALSE;
}

/** 在編輯工作內讀取目前選取位置的輸入欄位範圍；查詢停在哪一步由各個 _hr 欄位表示。 */
inline ScopeObservation read_input_scope_with_cookie(ITfContext *context, TfEditCookie cookie) noexcept {
    ScopeObservation result;
    result.request_outer_hr = result.request_inner_hr = S_OK;
    const auto finish = [&result](HRESULT code) {
        result.query_result = code;
        return result;
    };
    result.context_available = context != nullptr;
    if (!context) return finish(E_INVALIDARG);
    result.context_disabled = tsf_activation::classify_context(tsf_activation::read_context_gates(context)) ==
        tsf_activation::ContextDisposition::Blocked;
    if (result.context_disabled) return finish(S_OK);

    ITfReadOnlyProperty *found = nullptr;
    result.app_property_hr = context->GetAppProperty(kInputScopeProperty, &found);
    const ComOwner<ITfReadOnlyProperty> property(found);
    if (FAILED(result.app_property_hr)) return finish(result.app_property_hr);
    if (!property) return finish(E_NOINTERFACE);

    TF_SELECTION selection{};
    ULONG fetched = 0;
    HRESULT located = context->GetSelection(cookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched);
    ComOwner<ITfRange> range(selection.range);
    if (FAILED(located) || !fetched || !range) {
        ITfRange *start = nullptr;
        located = context->GetStart(cookie, &start);
        range.reset(start);
    }
    result.range_hr = FAILED(located) ? located : range ? S_OK : S_FALSE;
    if (result.range_hr != S_OK) return finish(result.range_hr);

    VARIANT value;
    VariantInit(&value);
    result.property_value_hr = result.query_result = property->GetValue(cookie, range.get(), &value);
    result.variant_type = value.vt;
    if (SUCCEEDED(result.property_value_hr)) {
        InputScope *scopes = nullptr;
        result.unpack_hr = result.query_result = unpack_input_scope(value, &scopes, &result.token_count);
        result.truncated = result.token_count > kScopeTokenCapacity;
        for (std::size_t i = 0; i < std::min<std::size_t>(result.token_count, kScopeTokenCapacity); ++i) {
            result.raw_tokens[i] = scopes[i];
            result.tokens[i] = normalize_input_scope(scopes[i]);
        }
        CoTaskMemFree(scopes);
    }
    VariantClear(&value);
    return result;
}

using ScopeReadCompletion = std::function<void(ITfContext *, std::uint64_t, const ScopeObservation &)>;

struct ScopeRequestResult {
    HRESULT outer = E_PENDING;
    HRESULT inner = E_PENDING;
};

class ScopeReadSession final : public ITfEditSession {
public:
    ScopeReadSession(ITfContext *context, std::uint64_t generation, ScopeObservation *synchronous_result,
                     ScopeReadCompletion completion = {}, std::shared_ptr<void> lifetime = {})
        : generation_(generation), synchronous_result_(synchronous_result), completion_(std::move(completion)),
          lifetime_(std::move(lifetime)), context_(context) {
        context->AddRef();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
        if (!out) return E_POINTER;
        const bool supported = IsEqualIID(id, IID_IUnknown) || IsEqualIID(id, IID_ITfEditSession);
        *out = supported ? static_cast<ITfEditSession *>(this) : nullptr;
        if (!supported) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto value = --refs_;
        if (!value) delete this;
        return value;
    }
    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
        const auto result = read_input_scope_with_cookie(context_.get(), cookie);
        if (synchronous_result_) *synchronous_result_ = result;
        if (completion_) completion_(context_.get(), generation_, result);
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
    std::uint64_t generation_;
    ScopeObservation *synchronous_result_;
    ScopeReadCompletion completion_;
    std::shared_ptr<void> lifetime_;
    // 最後宣告才會最先釋放：lifetime_ 可能是讓服務繼續存在的最後一個參考。
    ComOwner<ITfContext> context_;
};

/** 建立並送出一次唯讀編輯工作；context 是空的或配置失敗時 outer 直接是原因，unset 是應用程式沒填 inner 時的值。 */
template <typename... Arguments>
ScopeRequestResult request_scope_read(TfClientId client_id, ITfContext *context, DWORD mode, HRESULT unset,
                                      Arguments &&...arguments) noexcept {
    if (!context) return {E_INVALIDARG};
    const ComOwner<ScopeReadSession> session(
        new (std::nothrow) ScopeReadSession(context, std::forward<Arguments>(arguments)...));
    if (!session) return {E_OUTOFMEMORY};
    ScopeRequestResult result{E_PENDING, unset};
    result.outer = context->RequestEditSession(client_id, session.get(), mode | TF_ES_READ, &result.inner);
    return result;
}

inline ScopeObservation read_input_scope(TfClientId client_id, ITfContext *context) noexcept {
    ScopeObservation result;
    result.context_available = context != nullptr;
    const auto request = request_scope_read(client_id, context, TF_ES_SYNC, E_UNEXPECTED, 0, &result);
    if (context) result.request_outer_hr = request.outer;
    if (SUCCEEDED(request.outer)) result.request_inner_hr = request.inner;
    const HRESULT failure = FAILED(request.outer) ? request.outer : request.inner;
    if (FAILED(failure)) result.query_result = failure;
    return result;
}

inline HRESULT request_input_scope(TfClientId client_id, ITfContext *context, std::uint64_t generation,
                                   ScopeReadCompletion completion, ScopeRequestResult *status = nullptr,
                                   std::shared_ptr<void> lifetime = {}) noexcept {
    const auto request = request_scope_read(
        client_id, context, TF_ES_ASYNC, E_PENDING, generation, nullptr, std::move(completion), std::move(lifetime));
    if (status) *status = request;
    if (FAILED(request.outer)) return request.outer;
    return FAILED(request.inner) && request.inner != E_PENDING ? request.inner : S_OK;
}

inline ITfContext *document_context(ITfDocumentMgr *document) noexcept {
    ITfContext *top = nullptr;
    const HRESULT result = document ? document->GetTop(&top) : E_INVALIDARG;
    ComOwner<ITfContext> context(top);
    return SUCCEEDED(result) ? context.release() : nullptr;
}

inline ITfContext *focused_context(ITfThreadMgr *manager) noexcept {
    ITfDocumentMgr *focus = nullptr;
    if (!manager || FAILED(manager->GetFocus(&focus))) return nullptr;
    const ComOwner<ITfDocumentMgr> document(focus);
    return document_context(focus);
}

inline bool input_scope_property_changed(ITfEditRecord *record) noexcept {
    const GUID *properties[] = {&kInputScopeProperty};
    IEnumTfRanges *updates = nullptr;
    if (!record) return false;
    const HRESULT query = record->GetTextAndPropertyUpdates(0, properties, 1, &updates);
    const ComOwner<IEnumTfRanges> ranges(updates);
    if (FAILED(query) || !ranges) return false;
    ITfRange *first = nullptr;
    ULONG fetched = 0;
    const HRESULT next = ranges->Next(1, &first, &fetched);
    const ComOwner<ITfRange> range(first);
    return SUCCEEDED(next) && fetched;
}

class ContextScopeCache final {
public:
    std::uint64_t invalidate(ITfContext *context) noexcept {
        if (context) context->AddRef();
        context_.reset(context);
        observation_ = {};
        observation_.context_available = context != nullptr;
        observation_.query_result = E_PENDING;
        return ++generation_;
    }

    void replace(ITfContext *context, const ScopeObservation &observation) noexcept {
        invalidate(context);
        observation_ = observation;
    }

    bool complete(ITfContext *context, std::uint64_t generation, const ScopeObservation &observation) noexcept {
        if (generation != generation_ || !is_context(context)) return false;
        observation_ = observation;
        return true;
    }

    void clear() noexcept { replace(nullptr, {}); }

    bool is_context(ITfContext *context) const noexcept { return context_ && context == context_.get(); }

    bool needs_refresh(ITfContext *context) const noexcept {
        return !is_context(context) || observation_.query_result == E_PENDING ||
            observation_.query_result == E_UNEXPECTED;
    }

    ScopeClass classify(ITfContext *context) const noexcept {
        return context && !is_context(context) ? ScopeClass::Unknown : classify_scope(observation_);
    }

    const ScopeObservation &observation() const noexcept { return observation_; }
    std::uint64_t generation() const noexcept { return generation_; }

private:
    ComOwner<ITfContext> context_;
    ScopeObservation observation_{};
    std::uint64_t generation_ = 0;
};

} // namespace boshiamy::doctor

#endif
