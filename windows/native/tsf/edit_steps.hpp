#ifndef LIUKAI_TSF_EDIT_STEPS_HPP
#define LIUKAI_TSF_EDIT_STEPS_HPP
#include "../win32.hpp"
#include "com_support.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>

/** edit session 內的文件操作；LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS 組建另外把失敗的步驟寫進暫存目錄的記錄檔。 */
namespace boshiamy::text_service {

#ifdef LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS
inline constexpr bool kTraceEditStages = true;
#else
inline constexpr bool kTraceEditStages = false;
#endif

// 兩個列舉的數值會寫進記錄檔，順序不可更動。
enum class EditRoute {
    none, committed_prefix, commit_existing, commit_direct, clear_existing, update_existing, start_composition, no_op
};
enum class EditStage {
    none, get_selection, query_context_composition, start_composition, composition_get_range, set_text, clone_range,
    collapse, set_selection, end_composition, create_range_backup, get_text, shift_range_start,
    shift_composition_start, validate_length, no_composition
};

// 記錄檔一行的欄位，依輸出順序。identity：0 未知、1 相同、2 不同；relation：0 未知、1 舊、2 新、3 其他。
inline constexpr std::string_view kEditFields[] = {
    "pid", "tid", "operation", "write_hr", "write", "route", "stage", "failure_hr", "result_hr", "range_context_hr",
    "range_identity", "old_doc_hr", "new_doc_hr", "doc_identity", "focus_doc_hr", "focus_doc_relation",
    "focus_top_hr", "focus_top_relation", "old_view_hr", "new_view_hr", "old_window_hr", "new_window_hr",
    "window_identity"};
inline constexpr bool is_hresult_field(std::string_view name) { return name.substr(name.size() - 3) == "_hr"; }

inline void append_edit_log(const std::string& line) {
    wchar_t folder[MAX_PATH + 1]{};
    const DWORD length = GetTempPathW(MAX_PATH + 1, folder);
    if (length < 3 || length > MAX_PATH || folder[1] != L':' || folder[2] != L'\\' || folder[length - 1] != L'\\' ||
        !win32::plain_directory(folder))
        return;
    const auto path = folder + (L"LiuKaiTsfEditStage-" + std::to_wstring(GetCurrentProcessId())) + L".log";
    const DWORD existing = GetFileAttributesW(path.c_str());
    if (existing != INVALID_FILE_ATTRIBUTES && (existing & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    const auto file = win32::open_file(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT);
    if (file) win32::write_all(file.get(), line);
}

inline HRESULT write_text(ITfRange* range, TfEditCookie cookie, const std::wstring& text) {
    return range->SetText(cookie, 0, text.data(), static_cast<LONG>(text.size()));
}

inline HRESULT read_selection(ITfContext* context, TfEditCookie cookie, TF_SELECTION& selection,
                              com::Ref<ITfRange>& range) {
    ULONG fetched = 0;
    const HRESULT hr = context->GetSelection(cookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched);
    range = com::adopt(selection.range);
    return FAILED(hr) || (fetched && range) ? hr : E_FAIL;
}

/** 一次 edit session 的步驟；每步回報是否成功，result 是最後一步的結果。 */
class EditSteps {
    std::array<std::uint64_t, kTraceEditStages ? std::size(kEditFields) : 0> fields_{};

public:
    ITfContext* const context;
    const TfEditCookie cookie;
    HRESULT result = S_OK;

    EditSteps(ITfContext* target, TfEditCookie edit_cookie, TfClientId client) : context(target), cookie(edit_cookie) {
        if constexpr (kTraceEditStages) {
            for (const auto name : kEditFields)
                if (is_hresult_field(name)) observe(name, E_PENDING);
            BOOL writing = FALSE;
            observe("write_hr", context->InWriteSession(client, &writing));
            observe("write", writing != FALSE);
        }
    }

    void observe(std::string_view name, std::uint64_t value) {
        if constexpr (kTraceEditStages)
            fields_[std::find(std::begin(kEditFields), std::end(kEditFields), name) - kEditFields] = value;
    }
    /** 記錄組字範圍屬於哪個 context、文件與視窗，並與這次 session 的 context 及焦點比較。 */
    void observe_owner(ITfThreadMgr* manager, ITfRange* range) {
        if constexpr (kTraceEditStages) {
            const auto identity = [](IUnknown* left, IUnknown* right) {
                return !left || !right ? 0 : com::same_object(left, right) ? 1 : 2;
            };
            const auto relation = [identity](IUnknown* focus, IUnknown* old, IUnknown* next) {
                if (!focus || identity(old, next) != 2) return 0;
                return com::same_object(focus, old) ? 1 : com::same_object(focus, next) ? 2 : 3;
            };
            com::Ref<ITfContext> actual, focus_top;
            com::Ref<ITfDocumentMgr> focus, old_document, new_document;
            com::Ref<ITfContextView> old_view, new_view;
            HWND old_window = nullptr, new_window = nullptr;
            observe("range_context_hr", range->GetContext(actual.out()));
            observe("range_identity", identity(context, actual));
            if (identity(context, actual) != 2) return;
            if (manager) observe("focus_doc_hr", manager->GetFocus(focus.out()));
            if (focus) observe("focus_top_hr", focus->GetTop(focus_top.out()));
            observe("focus_top_relation", relation(focus_top, actual, context));
            observe("old_doc_hr", actual->GetDocumentMgr(old_document.out()));
            observe("new_doc_hr", context->GetDocumentMgr(new_document.out()));
            observe("doc_identity", identity(old_document, new_document));
            observe("focus_doc_relation", relation(focus, old_document, new_document));
            observe("old_view_hr", actual->GetActiveView(old_view.out()));
            observe("new_view_hr", context->GetActiveView(new_view.out()));
            if (!old_view || !new_view) return;
            observe("old_window_hr", old_view->GetWnd(&old_window));
            observe("new_window_hr", new_view->GetWnd(&new_window));
            if (old_window && new_window) observe("window_identity", old_window == new_window ? 1 : 2);
        }
    }
    /** 失敗的 session 寫一行記錄；returned 是交還給主機的結果。 */
    void finish(HRESULT returned, std::uint64_t operation) {
        if constexpr (kTraceEditStages) {
            if (SUCCEEDED(returned)) return;
            observe("pid", GetCurrentProcessId());
            observe("tid", GetCurrentThreadId());
            observe("operation", operation);
            observe("failure_hr", FAILED(result) ? result : returned);
            observe("result_hr", returned);
            std::string line;
            for (std::size_t index = 0; index < fields_.size(); ++index) {
                const bool hex = is_hresult_field(kEditFields[index]);
                const unsigned long long value = hex ? static_cast<std::uint32_t>(fields_[index]) : fields_[index];
                char text[24]{};
                std::snprintf(text, sizeof(text), hex ? "=0x%08llX" : "=%llu", value);
                line.append(line.empty() ? "" : " ").append(kEditFields[index]).append(text);
            }
            append_edit_log(line + "\n");
        }
    }

    bool ok(EditStage stage, HRESULT hr) {
        result = hr;
        if (FAILED(hr)) observe("stage", static_cast<std::uint64_t>(stage));
        return SUCCEEDED(hr);
    }
    bool get_selection(TF_SELECTION& selection, com::Ref<ITfRange>& range) {
        return ok(EditStage::get_selection, read_selection(context, cookie, selection, range));
    }
    bool set_text(ITfRange* range, const std::wstring& text) {
        return ok(EditStage::set_text, write_text(range, cookie, text));
    }
    /** 把範圍收合到結尾並設為選取。 */
    bool select_end(ITfRange* range) {
        const TF_SELECTION selection{range, {TF_AE_NONE, FALSE}};
        return ok(EditStage::collapse, range->Collapse(cookie, TF_ANCHOR_END)) &&
            ok(EditStage::set_selection, context->SetSelection(cookie, 1, &selection));
    }
    /** 游標移到範圍結尾，範圍本身不變。 */
    bool place_caret_after(ITfRange* range) {
        com::Ref<ITfRange> caret;
        return ok(EditStage::clone_range, range->Clone(caret.out())) && select_end(caret);
    }
};

} // namespace boshiamy::text_service
#endif
