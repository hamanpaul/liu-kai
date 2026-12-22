#ifndef BOSHIAMY_WINDOWS_ANALYSIS_SETTINGS_UI_HPP
#define BOSHIAMY_WINDOWS_ANALYSIS_SETTINGS_UI_HPP
#include "../analysis_codec.hpp"
#include "../doctor_host.hpp"
#include "settings_host_page.hpp"

#include <inputscope.h>

namespace boshiamy {
enum class AnalysisSettingsConfirmation { Enable, ConfirmPair, ClearAndDisable };

struct AnalysisSettingsUiHooks;

struct AnalysisPageTraits : SettingsControls {
    using Request = analysis::AnalysisHostRequest;
    using Result = analysis::AnalysisHostClientResult;
    using Status = analysis::AnalysisControllerStatus;
    using Hooks = AnalysisSettingsUiHooks;
    using Consent = AnalysisSettingsConfirmation;
    using Failure = analysis::AnalysisStoreFailure;
    static constexpr UINT kCompletionMessage = WM_APP + 0x52;
    static constexpr Page kPage = Analysis;
    static constexpr int kTimer = ID_ANALYSIS_STATUS_TIMER, kToggle = ID_ANALYSIS_TOGGLE,
                         kExport = ID_ANALYSIS_EXPORT, kPreview = ID_ANALYSIS_PREVIEW;
    static constexpr const wchar_t* kCannotStart = L"無法啟動背景輸入分析作業，請稍後再試。";
    static constexpr const wchar_t* kChangeFailed = L"輸入分析人工變更失敗：";
    // 以 AnalysisHostCommand 的數值為索引。
    static constexpr HostCommandText kCommands[] = {
        {},
        {ID_ANALYSIS_TOGGLE, L"讀取分析狀態中…"},
        {ID_ANALYSIS_TOGGLE, L"啟用分析中…", L"輸入分析已啟用。", L"啟用輸入分析失敗："},
        {ID_ANALYSIS_TOGGLE, L"停用分析中…", L"輸入分析已停用；本機資料保留。", L"停用輸入分析失敗："},
        {ID_ANALYSIS_CLEAR, L"清除並停用中…", L"輸入分析資料已清除並停用。", L"清除並停用輸入分析失敗："},
        {ID_ANALYSIS_CONFIRM, L"確認配對中…", L"已確認配對，筆數已由背景儲存更新。", kChangeFailed},
        {ID_ANALYSIS_CATEGORY_EDIT, L"更新分類中…", L"已變更分類；次數與最近確認時間不變。", kChangeFailed},
        {ID_ANALYSIS_PAIR_DELETE, L"刪除中…", L"已刪除選定配對。", kChangeFailed},
        {ID_ANALYSIS_OBSERVATION_DELETE, L"刪除中…", L"已刪除選定觀察。", kChangeFailed},
        {ID_ANALYSIS_EXPORT, L"處理匯出中…", L"", L"無法建立固定輸入分析預覽："},
        {ID_ANALYSIS_EXPORT, L"處理匯出中…", L"", L"讀取固定預覽失敗："},
        {ID_ANALYSIS_EXPORT, L"處理匯出中…", L"輸入分析固定預覽已儲存。", L"輸入分析儲存失敗：",
         L"；固定預覽與本機資料已保留，可重試或取消預覽。"},
        {ID_ANALYSIS_EXPORT_CANCEL, L"取消預覽中…", L"已取消固定預覽；本機分析資料保留。", L"取消固定預覽失敗：",
         L"；可再次嘗試取消。"},
    };
    static_assert(static_cast<int>(analysis::AnalysisHostCommand::Cancel) + 1 == std::size(kCommands));
    // 以 AnalysisSettingsConfirmation 的數值為索引。
    static constexpr HostQuestion kQuestions[] = {
        {L"嘸．改 輸入分析",
         L"啟用後只會在本機保存普通、未提升桌面應用程式中無對應候選的輸入碼，以及您明確確認的錯字→正字配對。"
         L"\n敏感或無法辨識的欄位不保存這些內容；未知狀態會停用收集。"
         L"\n資料可由設定頁刪除或匯出，不會自動上傳或自動修正。確定要啟用輸入分析嗎？"},
        {L"嘸．改 輸入分析",
         L"只會加入您明確確認的這一組錯字→正字配對，不會由周圍文字推論其他修正。確定新增嗎？"},
        {L"清除並停用輸入分析",
         L"確定要清除本機輸入分析文字與觀察資料，並停用後續收集嗎？\n此操作無法復原。"},
    };
    static constexpr const wchar_t *kSaveFilter = L"UTF-8 TSV (*.tsv)\0*.tsv\0所有檔案 (*.*)\0*.*\0",
                                   *kSaveExtension = L"tsv", *kSaveTitle = L"儲存輸入分析固定預覽";

    static Result request(const Request& request) {
        return doctor::doctor_host::analysis_request(request, 4'000, true);
    }
    static bool succeeded(const analysis::AnalysisHostReply& reply) {
        return reply.outcome == analysis::AnalysisControlOutcome::Ack &&
            reply.failure == Failure::None;
    }
    static bool expired(const analysis::AnalysisHostReply& reply) {
        return reply.outcome == analysis::AnalysisControlOutcome::Failure &&
            (reply.failure == Failure::GenerationMismatch ||
             reply.failure == Failure::InvalidSnapshot);
    }
    static bool valid(const analysis::AnalysisControllerSnapshot& snapshot) {
        return snapshot.generation > 0 && snapshot.handle != 0;
    }
};
struct AnalysisSettingsUiHooks : HostPageHooks<AnalysisPageTraits> {
    std::function<HRESULT(HWND, InputScope)> set_input_scope = SetInputScope;
};
namespace analysis_settings_ui_detail {
using AnalysisAsyncState = AsyncState<AnalysisPageTraits>;
}

/** 同一登入工作階段只允許一個設定視窗確認配對；從詢問使用者到背景程序回覆為止都持有，其他視窗取不到。 */
inline std::shared_ptr<void> acquire_confirm_gate() {
    const HANDLE semaphore = CreateSemaphoreW(nullptr, 1, 1, L"Local\\LiuKaiAnalysisPairConfirmPending");
    if (WaitForSingleObject(semaphore, 0) != WAIT_OBJECT_0) {
        CloseHandle(semaphore);
        return nullptr;
    }
    return {semaphore, [](HANDLE held) {
                ReleaseSemaphore(held, 1, nullptr);
                CloseHandle(held);
            }};
}

inline constexpr const wchar_t* kPairCategories[] = {L"UNKNOWN", L"錯字", L"候選選擇", L"漏輸入", L"UNKNOWN"};

/** 「輸入分析」頁：同意收集、管理錯字配對與輸入碼觀察、匯出與清除。 */
class AnalysisPage final : public HostPage<AnalysisPageTraits> {
public:
    AnalysisPage(HWND window, const AnalysisSettingsUiHooks& hooks) : HostPage(window, hooks) {}

    /** 控制項建立後填入初始值；標不成私密輸入範圍的話，會顯示內容的功能全部停用。 */
    void initialize() {
        add_columns(ID_ANALYSIS_PAIR_LIST,
                    {{L"錯字", 150}, {L"正字", 150}, {L"次數", 65}, {L"最近確認", 135}, {L"分類", 130}});
        add_columns(ID_ANALYSIS_OBSERVATION_LIST,
                    {{L"原碼／狀態", 170}, {L"原因", 155}, {L"語言", 90}, {L"碼型", 75}, {L"次數", 60},
                     {L"最近觀察", 100}});
        for (const int id : {ID_ANALYSIS_WRONG, ID_ANALYSIS_CORRECT, ID_ANALYSIS_PREVIEW}) {
            const HRESULT scoped = hooks_.set_input_scope(control(id), IS_PRIVATE);
            if (FAILED(scoped) && scope_error_.empty())
                scope_error_ = join(L"私密輸入範圍（IS_PRIVATE）設定失敗，系統碼 ", scoped,
                                    L"；人工配對、分類編輯、配對及觀察刪除、固定預覽與匯出已停用。");
        }
        if (scope_error_.empty()) return;
        render_status();
        set_text(ID_ANALYSIS_RESULT, scope_error_);
        set_text(ID_ANALYSIS_PREVIEW, scope_error_);
    }

    void show(bool visible) override {
        HostPage::show(visible);
        if (visible && known_ && !rows_known_ && !busy_ && !has_preview_) refresh();
    }

    void press(int id) override {
        Request request;
        request.generation = status_.generation;
        switch (id) {
        case ID_ANALYSIS_TOGGLE: toggle(L"未啟用輸入分析；尚未送出變更。"); break;
        case ID_ANALYSIS_CONFIRM: confirm_pair(std::move(request)); break;
        case ID_ANALYSIS_CATEGORY_EDIT:
            request.pair = selected_pair();
            request.category =
                static_cast<analysis::PairCategory>(send_message(control(ID_ANALYSIS_CATEGORY), CB_GETCURSEL));
            send(Command::EditCategory, std::move(request));
            break;
        case ID_ANALYSIS_PAIR_DELETE:
            request.pair = selected_pair();
            send(Command::DeletePair, std::move(request));
            break;
        case ID_ANALYSIS_OBSERVATION_DELETE:
            request.observation = rows_.observations[selected(ID_ANALYSIS_OBSERVATION_LIST)].key;
            send(Command::DeleteObservation, std::move(request));
            break;
        case ID_ANALYSIS_REFRESH: refresh(); break;
        case ID_ANALYSIS_EXPORT:
            if (!has_preview_) send(Command::Prepare);
            else if (!preview_ready_) send(Command::Preview);
            else if (!save_preview()) show_result(L"已取消選擇檔案；固定預覽與本機資料均保留，可再次重試。");
            break;
        case ID_ANALYSIS_EXPORT_CANCEL: send(Command::Cancel); break;
        case ID_ANALYSIS_CLEAR:
            if (confirm(Consent::ClearAndDisable)) send(Command::ClearAndDisable);
            else show_result(L"已取消清除；輸入分析資料未變更。");
        }
    }

    void update() override {
        const bool ready = known_ && !busy_, scoped = scope_error_.empty();
        const bool healthy = status_.failure == Failure::None;
        const bool editable = ready && healthy && !has_preview_ && scoped;
        enable(ready, {ID_ANALYSIS_TOGGLE});
        enable(editable, {ID_ANALYSIS_WRONG, ID_ANALYSIS_CORRECT, ID_ANALYSIS_CONFIRM});
        enable(rows_known_, {ID_ANALYSIS_PAIR_LIST, ID_ANALYSIS_OBSERVATION_LIST});
        enable(editable && selected(ID_ANALYSIS_PAIR_LIST) >= 0,
               {ID_ANALYSIS_CATEGORY, ID_ANALYSIS_CATEGORY_EDIT, ID_ANALYSIS_PAIR_DELETE});
        enable(editable && selected(ID_ANALYSIS_OBSERVATION_LIST) >= 0, {ID_ANALYSIS_OBSERVATION_DELETE});
        enable(ready && !has_preview_, {ID_ANALYSIS_REFRESH, ID_ANALYSIS_CLEAR});
        enable(ready && scoped && (has_preview_ ? export_preview_ && (preview_ready_ || healthy) : rows_known_),
               {ID_ANALYSIS_EXPORT});
        enable(ready && has_preview_, {ID_ANALYSIS_EXPORT_CANCEL});
        enable(scoped, {ID_ANALYSIS_PREVIEW});
        // 沒送出去的那一步不算；下一個命令不能被當成重新整理。
        refreshing_ = refreshing_ && busy_;
        if (refreshing_) set_text(ID_ANALYSIS_REFRESH, L"重新整理中…");
        else update_buttons();
    }

private:
    std::wstring scope_error_; // 空的表示輸入框與預覽都已標為私密。
    analysis::AnalysisSnapshot rows_{};
    bool rows_known_ = false;
    bool refreshing_ = false;      // 目前的命令是重新整理排行的一步。
    bool export_preview_ = false;  // 固定的快照是要匯出的，不是重新整理用的。
    std::wstring refresh_failure_;

    std::wstring toggle_text() const override { return L"啟用本機輸入分析"; }
    /** 私密範圍設定失敗時，每則訊息前都要保留警告。 */
    std::wstring with_warning(const std::wstring& text) const {
        return scope_error_.empty() ? text : scope_error_ + L" " + text;
    }
    void show_result(const std::wstring& text) override { set_text(ID_ANALYSIS_RESULT, with_warning(text)); }

    int selected(int list) const {
        return send_message(control(list), LVM_GETNEXTITEM, -1, LVNI_SELECTED);
    }
    const analysis::PairKey& selected_pair() const { return rows_.pairs[selected(ID_ANALYSIS_PAIR_LIST)].key; }

    void confirm_pair(Request request) {
        const std::wstring wrong = window_text(control(ID_ANALYSIS_WRONG));
        const std::wstring correct = window_text(control(ID_ANALYSIS_CORRECT));
        request.pair = {win32::to_utf8(wrong), win32::to_utf8(correct)};
        if (request.pair.wrong.empty() != wrong.empty() || request.pair.correct.empty() != correct.empty()) {
            show_result(L"人工配對包含無法轉換為 UTF-8 的文字；未送出變更。");
            return;
        }
        if (analysis::analysis_text_problem(request.pair.wrong) ||
            analysis::analysis_text_problem(request.pair.correct) || wrong == correct) {
            show_result(L"請輸入兩個不同、非空白且不超過 64 個 Unicode 字元的文字；未送出變更。");
            return;
        }
        auto gate = acquire_confirm_gate();
        if (!gate) show_result(L"另一個設定視窗正在確認配對；此視窗未重送。");
        else if (confirm(Consent::ConfirmPair))
            send(Command::ConfirmPair, std::move(request), std::move(gate));
        else show_result(L"已取消確認配對；筆數未變更。");
    }

    /** 排行取自背景程序的固定快照：建立、讀取，讀完立刻釋放。 */
    void refresh() {
        refreshing_ = true;
        send(Command::Prepare);
    }

    void finished(const Completion& completion) override {
        const Command command = completion.command;
        const bool succeeded = completion.succeeded, expired = completion.expired;
        const auto& reply = completion.result.reply;
        const bool refreshing = std::exchange(refreshing_, false);
        if (completion.replied && (reply.status.generation > 0 || command == Command::Status)) {
            status_ = reply.status;
            known_ = true;
            render_status();
        }
        if (completion.released)
            clear_preview(scope_error_.empty() ? L"尚未建立固定 TSV 預覽。" : scope_error_);

        if (command == Command::Status) {
            if (succeeded && visible_ && !rows_known_ && !has_preview_) return refresh();
            if (!succeeded) {
                requested_ = false;
                known_ = false;
                const std::wstring text = L"無法確認輸入分析狀態：" + error_text(completion);
                show_result(text);
                set_text(ID_ANALYSIS_STATUS, with_warning(text));
            }
        } else if (completion.prepared) {
            refreshing_ = refreshing;
            export_preview_ = !refreshing;
            return preview(reply.snapshot);
        } else if (command == Command::Preview && !expired) {
            const bool matches = succeeded && reply.snapshot.generation == snapshot_.generation &&
                reply.snapshot.handle == snapshot_.handle;
            if (refreshing) return use_ranking(matches, completion);
            show_export_preview(matches, completion);
        } else if (command == Command::Cancel && refreshing) {
            finish_refresh(completion);
        } else if (command == Command::Cancel && expired) {
            show_result(L"固定預覽已過期；本機分析資料保留。");
        } else if (succeeded && *text_for(command).done) {
            show_result(text_for(command).done);
            if (command == Command::ClearAndDisable) use_rows({});
            if (text_for(command).failed == AnalysisPageTraits::kChangeFailed) {
                if (command == Command::ConfirmPair) {
                    set_text(ID_ANALYSIS_WRONG, L"");
                    set_text(ID_ANALYSIS_CORRECT, L"");
                }
                return refresh();
            }
        } else {
            const wchar_t* failed = text_for(command).failed;
            if (command == Command::Preview) failed = refreshing ? L"排行預覽已過期：" : L"固定預覽已過期：";
            const wchar_t* advice = has_preview_ ? text_for(command).retained : L"";
            if (command == Command::Save && expired) advice = L"；請從新預覽。";
            if (command == Command::ClearAndDisable) advice = L"；收集仍保持撤銷狀態，可重試。";
            show_result(join(failed, error_text(completion), advice));
        }
        update();
    }

    /** 內容無法採用時沿用原有排行，但快照一樣要釋放。 */
    void use_ranking(bool matches, const Completion& completion) {
        refresh_failure_.clear();
        if (matches) {
            try {
                auto rows = analysis::AnalysisCodec::decode(completion.result.reply.preview_tsv);
                rank(rows.pairs, analysis::detail::pair_row);
                rank(rows.observations, analysis::detail::observation_row);
                use_rows(std::move(rows));
            } catch (...) {
                refresh_failure_ = L"背景預覽未通過嚴格 AnalysisCodec；未採用排行資料。";
            }
        } else {
            refresh_failure_ = L"讀取排行榜預覽失敗：" + error_text(completion);
        }
        refreshing_ = true;
        const bool releasing = send(Command::Cancel);
        if (!refresh_failure_.empty()) show_result(refresh_failure_);
        else if (releasing) show_result(L"已取得固定排行榜快照；正在釋放預覽。");
    }
    void finish_refresh(const Completion& completion) {
        const bool failed = !refresh_failure_.empty();
        show_result(has_preview_ ? join(refresh_failure_, failed ? L" 同時" : L"", L"無法釋放排行榜快照：",
                                        error_text(completion), failed ? L"。" : L"")
                    : failed               ? refresh_failure_
                    : completion.succeeded ? L"輸入分析排行已重新整理。"
                                           : L"排行快照已釋放，已採用取得的固定排行。");
    }
    void show_export_preview(bool matches, const Completion& completion) {
        if (!matches) {
            show_result(text_for(Command::Preview).failed + error_text(completion));
            return;
        }
        try {
            analysis::AnalysisCodec::decode(completion.result.reply.preview_tsv);
        } catch (...) {
            show_result(L"匯出預覽未通過嚴格 AnalysisCodec；不會重新序列化或儲存。");
            return;
        }
        preview_ready_ = true;
        set_text(ID_ANALYSIS_PREVIEW, win32::to_wide(completion.result.reply.preview_tsv));
        show_result(L"固定 TSV 預覽已建立；後續輸入不會改變這次 儲存內容。");
    }

    /** 次數多的在前，次數相同時最近出現的在前。 */
    template <class Row> static void rank(std::vector<Row>& rows, std::string (*text)(const Row&)) {
        std::sort(rows.begin(), rows.end(), [text](const Row& left, const Row& right) {
            if (left.count != right.count) return left.count > right.count;
            if (left.last_seen_utc_ms != right.last_seen_utc_ms) return left.last_seen_utc_ms > right.last_seen_utc_ms;
            return analysis::detail::utf16_less(text(left), text(right));
        });
    }

    void add_columns(int list, std::initializer_list<std::pair<const wchar_t*, int>> columns) const {
        send_message(control(list), LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
        int index = 0;
        for (const auto& [title, width] : columns) {
            LVCOLUMNW item{};
            item.mask = LVCF_TEXT | LVCF_WIDTH;
            item.pszText = const_cast<wchar_t*>(title);
            item.cx = width;
            send_message(control(list), LVM_INSERTCOLUMNW, index++, &item);
        }
    }
    void add_row(int list, std::initializer_list<std::wstring> cells) const {
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = send_message(control(list), LVM_GETITEMCOUNT);
        for (const std::wstring& cell : cells) {
            item.pszText = const_cast<wchar_t*>(cell.c_str());
            send_message(control(list), item.iSubItem ? LVM_SETITEMTEXTW : LVM_INSERTITEMW, item.iItem, &item);
            ++item.iSubItem;
        }
    }
    void use_rows(analysis::AnalysisSnapshot rows) {
        static constexpr const wchar_t* reasons[] = {
            L"UNKNOWN", L"Shift 英文字", L"非預期候選鍵", L"無效碼鍵", L"碼長上限",
            L"無效候選數字", L"無效注音鍵", L"確認時無對應", L"注音無對應", L"UNKNOWN",
        };
        static constexpr const wchar_t* languages[] = {L"繁體中文", L"簡體中文", L"繁簡模式", L"日文", L"UNKNOWN"};
        static constexpr const wchar_t* kinds[] = {L"嘸蝦米", L"萬用字元", L"同音", L"注音", L"UNKNOWN"};
        static constexpr const wchar_t* unavailable[] = {
            L"無法取得：空碼", L"無法取得：過長", L"無法取得：無效文字", L"無法取得：UNKNOWN",
        };
        rows_ = std::move(rows);
        rows_known_ = true;
        send_message(control(ID_ANALYSIS_PAIR_LIST), LVM_DELETEALLITEMS);
        send_message(control(ID_ANALYSIS_OBSERVATION_LIST), LVM_DELETEALLITEMS);
        for (const auto& [key, category, count, first_seen, last_seen] : rows_.pairs)
            add_row(ID_ANALYSIS_PAIR_LIST, {win32::to_wide(key.wrong), win32::to_wide(key.correct),
                                            std::to_wstring(count), format_epoch_ms(last_seen),
                                            text_of(kPairCategories, category)});
        for (const auto& [key, count, first_seen, last_seen] : rows_.observations) {
            const int missing = key.unavailable_reason ? static_cast<int>(*key.unavailable_reason) : -1;
            add_row(ID_ANALYSIS_OBSERVATION_LIST,
                    {key.code_snapshot ? win32::to_wide(*key.code_snapshot) : text_of(unavailable, missing),
                     text_of(reasons, key.reason), text_of(languages, key.language), text_of(kinds, key.code_kind),
                     std::to_wstring(count), format_epoch_ms(last_seen)});
        }
        render_status();
    }

    void render_status() const {
        std::wstring text = L"尚未確認輸入分析狀態。";
        if (known_) {
            text = join(status_.enabled ? L"分析同意：已開啟；" : L"分析同意：預設關閉；",
                        status_.collecting ? L"內容收集：進行中。 " : L"內容收集：未進行。 ", L"資料世代 ",
                        status_.generation, L"；連接程式 ", status_.attachment_count, L"；佇列 ", status_.queued,
                        L"；排隊丟失 ", status_.dropped, L"。 ");
            text += rows_known_
                ? join(L"配對 ", rows_.pairs.size(), L" 筆；觀察 ", rows_.observations.size(), L" 筆。資料已丟棄 ",
                       rows_.control.dropped, L" 筆；逾期清理 ", rows_.control.pruned, L" 筆。")
                : L"排行榜尚未讀取。";
            if (status_.failure != Failure::None)
                text += join(L" 狀態中斷：", store_failure_text(status_.failure), L"。");
        }
        if (!scope_error_.empty()) text += L" " + scope_error_;
        set_text(ID_ANALYSIS_STATUS, text);
    }

    static const wchar_t* store_failure_text(Failure failure) {
        static constexpr const wchar_t* texts[] = {
            L"",
            L"輸入分析未啟用",
            L"資料不存在",
            L"固定預覽已過期或資料世代已變更",
            L"預覽資料狀態無效",
            L"輸入文字不符合嚴格格式",
            L"資料狀態不完整",
            L"匯出路徑不安全",
            L"資料存取控制不安全",
            L"資料版本衝突",
            L"磁碟空間不足",
            L"沒有存取檔案的權限",
            L"資料存取失敗",
            L"輸入分析儲存發生未知錯誤",
        };
        return text_of(texts, failure);
    }
    static std::wstring error_text(const Completion& completion) {
        static constexpr const wchar_t* texts[] = {
            L"",
            L"輸入分析背景端點未就緒",
            L"無權存取輸入分析",
            L"輸入分析背景端點未受信任",
            L"輸入分析擁有者衝突",
            L"輸入分析背景回應逾時",
            L"輸入分析背景連線中斷",
            L"輸入分析通訊被拒絕",
            L"輸入分析要求無效",
            L"輸入分析背景程序無法啟動",
            L"輸入分析發生未知連線錯誤",
        };
        const auto failure = completion.result.failure;
        const auto& reply = completion.result.reply;
        if (failure != analysis::AnalysisHostClientFailure::None) return text_of(texts, failure);
        if (!completion.replied) return L"輸入分析通訊格式無效";
        if (reply.outcome == analysis::AnalysisControlOutcome::Busy)
            return L"固定預覽端點忙碌；另一個設定視窗或作業正在使用固定預覽；尚未送出新要求";
        if (reply.failure == Failure::None)
            return reply.outcome == analysis::AnalysisControlOutcome::Ack ? L"" : L"背景要求未完成";
        const std::wstring text = store_failure_text(reply.failure);
        return reply.platform_result_code ? join(text, L"（系統碼 ", reply.platform_result_code, L"）") : text;
    }
};
} // namespace boshiamy
#endif
