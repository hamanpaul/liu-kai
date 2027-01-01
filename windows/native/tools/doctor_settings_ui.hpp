#ifndef BOSHIAMY_WINDOWS_DOCTOR_SETTINGS_UI_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_SETTINGS_UI_HPP
#include "../build_info.hpp"
#include "../doctor_host.hpp"
#include "../doctor_local_report.hpp"
#include "settings_host_page.hpp"
#include <vector>

namespace boshiamy {
enum class DoctorSettingsConfirmation { Enable, SaveExport, Clear, CreateReport };

struct DoctorPageHooks;

struct DoctorPageTraits : SettingsControls {
    using Request = doctor::DoctorHostRequest;
    using Result = doctor::DoctorHostClientResult;
    using Status = doctor::DoctorStoreState;
    using Hooks = DoctorPageHooks;
    using Consent = DoctorSettingsConfirmation;
    using Failure = doctor::DoctorStoreFailure;
    static constexpr UINT kCompletionMessage = WM_APP + 0x51;
    static constexpr Page kPage = Doctor;
    static constexpr int kTimer = ID_DOCTOR_STATUS_TIMER, kToggle = ID_DOCTOR_TOGGLE, kExport = ID_DOCTOR_EXPORT,
                         kPreview = ID_DOCTOR_PREVIEW;
    /** 詢問是否建立本機回報時附上的儲存失敗原因；只在設定視窗的執行緒使用。 */
    static inline std::wstring report_reason;
    /** 詢問時的問題名稱（與摘要的「錯誤說明」對應）；report_message 不為空時取代預設的詢問內容。 */
    static inline std::wstring report_subject = L"Doctor 匯出儲存失敗", report_message;
    static constexpr const wchar_t* kCannotStart = L"無法啟動背景 Doctor 作業，請稍後再試。";
    // 以 DoctorHostCommand 的數值為索引。
    static constexpr HostCommandText kCommands[] = {
        {},
        {ID_DOCTOR_TOGGLE, L"讀取 Doctor 狀態中…"},
        {ID_DOCTOR_TOGGLE, L"啟用 Doctor…", L"已同意 Doctor 資料收集。", L"啟用 Doctor 失敗："},
        {ID_DOCTOR_TOGGLE, L"停用 Doctor…", L"Doctor 已停用。", L"停用 Doctor 失敗："},
        {ID_DOCTOR_MARK, L"標記問題中…", L"", L"問題標記失敗："},
        {ID_DOCTOR_EXPORT, L"處理匯出中…", L"", L"建立固定匯出失敗："},
        {ID_DOCTOR_EXPORT, L"處理匯出中…", L"", L"讀取匯出預覽失敗："},
        {ID_DOCTOR_EXPORT, L"處理匯出中…", L"Doctor 匯出已儲存。", L"Doctor 匯出儲存失敗：",
         L" 預覽保留，可重試或明確取消。"},
        {ID_DOCTOR_EXPORT_CANCEL, L"取消預覽中…", L"已取消 Doctor 匯出預覽。", L"取消 Doctor 匯出失敗：",
         L" 預覽仍未確認清除。"},
        {ID_DOCTOR_CLEAR, L"清除資料中…", L"Doctor 資料已清除。", L"清除 Doctor 資料失敗："},
        {},  // StopForUpgrade：只給安裝程式使用。
        {},  // StopForRemoval
        {},  // ResumeForUpgrade
        {ID_DOCTOR_TOGGLE, L"讀取 Doctor 狀態中…"},  // TakeEditFailure：背景取回，不顯示結果。
    };
    static_assert(static_cast<int>(doctor::DoctorHostCommand::TakeEditFailure) + 1 == std::size(kCommands));
    // 以 DoctorSettingsConfirmation 的數值為索引。
    static constexpr HostQuestion kQuestions[] = {
        {L"嘸．改 Doctor",
         L"啟用後會在本機記錄一般欄位的輸入流程狀態與耗時，不記錄輸入文字、按鍵內容或座標。\n"
         L"敏感或無法辨識的欄位只保留健康與生命週期事件。\n"
         L"資料最多保留 32 MiB 或 7 天；此選擇會保留，下次登入時繼續收集。確定要啟用 Doctor 嗎？"},
        {L"嘸．改 Doctor", L"預覽已固定。要選擇位置並儲存這份 Doctor ZIP 嗎？"},
        {L"清除 Doctor 資料", L"確定要清除目前可用的 Doctor 資料嗎？\n此操作無法復原。"},
        {L"建立本機錯誤回報",
         L"要建立本機錯誤回報嗎？\n回報會先在畫面預覽固定內容，只會存到你選的位置，不會上傳。\n"
         L"選「否」則維持原狀，預覽保留，可重試或取消。"},
    };
    static constexpr const wchar_t *kSaveFilter = L"ZIP 壓縮檔 (*.zip)\0*.zip\0所有檔案 (*.*)\0*.*\0",
                                   *kSaveExtension = L"zip", *kSaveTitle = L"儲存 Doctor 匯出";

    static Result request(const Request& request) { return doctor::doctor_host::request(request, 4'000, true); }
    static bool succeeded(const doctor::DoctorHostReply& reply) {
        return reply.failure == Failure::None;
    }
    static bool expired(const doctor::DoctorHostReply& reply) {
        return reply.failure == Failure::ExportExpired ||
            reply.failure == Failure::EpochMismatch;
    }
    static bool valid(const doctor::DoctorHostSnapshot& snapshot) { return snapshot.handle != 0; }
};

/** 正式行為的預設值；測試可以逐項替換。 */
struct DoctorPageHooks : HostPageHooks<DoctorPageTraits> {
    /** 回報草稿的暫存目錄，放在目前使用者的 Doctor 資料夾下；無法決定時回傳空值。 */
    std::function<std::optional<std::filesystem::path>()> report_directory =
        []() -> std::optional<std::filesystem::path> {
        try {
            return doctor::doctor_directory() / L"report-draft";
        } catch (...) {
            return std::nullopt;
        }
    };

    /** 是否偵測收集中斷與文字寫入失敗並詢問建立回報；測試可關閉以固定要求次數。 */
    bool runtime_report_offers = true;

    DoctorPageHooks() {
        const auto generic = confirm;
        // 建立回報的詢問要說明這次儲存失敗的原因。
        confirm = [generic](HWND owner, DoctorSettingsConfirmation kind) {
            if (kind != DoctorSettingsConfirmation::CreateReport) return generic(owner, kind);
            const auto& [title, message] = DoctorPageTraits::kQuestions[static_cast<int>(kind)];
            const std::wstring text = join(DoctorPageTraits::report_subject, L"：", DoctorPageTraits::report_reason,
                                           L"。\n",
                                           DoctorPageTraits::report_message.empty() ? std::wstring(message)
                                                                                    : DoctorPageTraits::report_message);
            return MessageBoxW(owner, text.c_str(), title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
        };
    }
};

using DoctorSettingsUiHooks = DoctorPageHooks;

/** 「診斷」頁：同意收集、標記問題時間、匯出與清除 Doctor 資料。 */
class DoctorPage final : public HostPage<DoctorPageTraits> {
public:
    DoctorPage(HWND window, const DoctorSettingsUiHooks& hooks) : HostPage(window, hooks) {}

    /** 控制項建立後填入初始值。 */
    void initialize() {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        for (const int id : {ID_DOCTOR_ISSUE_DATE, ID_DOCTOR_ISSUE_TIME})
            send_message(control(id), DTM_SETSYSTEMTIME, GDT_VALID, &now);
        CheckDlgButton(window_, ID_DOCTOR_MARK_RECENT, BST_CHECKED);
        remove_leftover_draft();
    }
    /** 問題時間被改過，已標記的時間不能再沿用。 */
    void mark_changed() { mark_dirty_ = true; }

    void press(int id) override {
        switch (id) {
        case ID_DOCTOR_MARK_RECENT:
        case ID_DOCTOR_MARK_SPECIFIC: mark_changed(); break;
        case ID_DOCTOR_TOGGLE: toggle(L"未啟用 Doctor；尚未送出變更。"); break;
        case ID_DOCTOR_MARK: mark(false); break;
        case ID_DOCTOR_EXPORT:
            if (!has_preview_) mark(true);
            else if (preview_ready_) save_or_cancel();
            else send(Command::Preview);
            break;
        case ID_DOCTOR_EXPORT_CANCEL: send(Command::Cancel); break;
        case ID_DOCTOR_REPORT_SAVE: save_report(); break;
        case ID_DOCTOR_REPORT_DISCARD:
            discard_draft(L"已捨棄本機錯誤回報草稿；原始 Doctor 診斷仍保留。");
            update();
            break;
        case ID_DOCTOR_CLEAR:
            if (confirm(Consent::Clear)) send(Command::Clear);
            else show_result(L"已取消清除；Doctor 資料未變更。");
        }
    }

    void update() override {
        const bool ready = known_ && !busy_;
        const bool readable = known_ && status_.failure == Failure::None &&
            !status_.pending_clear && (status_.collecting || status_.has_retained_range || status_.raw_bytes);
        // 背景讀取狀態或取回文字寫入失敗時仍可編輯，否則每次輪詢都會打斷輸入。
        enable(readable && !has_preview_ && (!busy_ || command_ == Command::Status || command_ == Command::TakeEditFailure),
               {ID_DOCTOR_MARK_RECENT, ID_DOCTOR_MARK_SPECIFIC, ID_DOCTOR_ISSUE_DATE, ID_DOCTOR_ISSUE_TIME,
                ID_DOCTOR_BEFORE_SECONDS, ID_DOCTOR_AFTER_SECONDS});
        enable(ready, {ID_DOCTOR_TOGGLE});
        // 同時只有一份回報草稿；處理完（另存或捨棄）才能再匯出。
        enable(ready && readable && !has_preview_ && !draft_, {ID_DOCTOR_MARK});
        enable(ready && (readable || has_preview_) && !draft_, {ID_DOCTOR_EXPORT});
        enable(ready && draft_.has_value(), {ID_DOCTOR_REPORT_SAVE, ID_DOCTOR_REPORT_DISCARD});
        enable(ready && has_preview_, {ID_DOCTOR_EXPORT_CANCEL});
        enable(ready && !has_preview_, {ID_DOCTOR_CLEAR});
        update_buttons();
    }

private:
    doctor::DoctorHostMark mark_{};
    bool has_mark_ = false;     // mark_ 屬於目前的資料期次，可以直接匯出。
    struct SavedMark {          // 回報流程期間暫存的使用者標記，流程結束後還原。
        doctor::DoctorHostMark mark;
        bool valid = false;
    } saved_mark_;
    bool mark_recent_ = true;   // 標記時選的是「剛才」。
    bool mark_dirty_ = false;
    bool exporting_ = false;    // 標記成功後接著匯出。

    /** 已建立、等使用者另存或捨棄的本機回報；Doctor ZIP 在私有暫存檔，摘要與畫面相同。 */
    struct ReportDraft {
        std::filesystem::path file;
        std::string summary, sha256;
        std::uint64_t bytes = 0;
    };
    static constexpr const wchar_t* kDraftFileName = L"local-report-draft.zip";
    static constexpr const wchar_t* kNoDraftText = L"尚無本機錯誤回報草稿。";
    std::optional<ReportDraft> draft_;
    doctor::LocalReportFacts facts_;          // 詢問當下固定下來的摘要內容。
    std::filesystem::path pending_file_;      // 正在寫入的私有暫存檔。
    bool collecting_report_ = false;          // 目前的 Save 是為了建立回報。
    bool runtime_report_ = false;             // 目前的 Mark → Save 流程是為了收集中斷或文字寫入失敗的回報。
    bool interruption_asked_ = false;         // 這個設定視窗已經問過收集中斷。
    bool edit_take_unsupported_ = false;      // 舊收集程式不認得取回文字寫入失敗的命令。
    std::wstring runtime_notice_;             // 流程中止時要顯示的說明（例如選窗內沒有記錄）。
    doctor::DoctorExportPreview preview_info_{};

    void show_result(const std::wstring& text) override { set_text(ID_DOCTOR_RESULT, text); }

    // 勾選表示同意；收集程式停止時仍維持勾選，另以文字說明。
    std::wstring toggle_text() const override {
        if (!known_) return L"無法確認 Doctor 收集狀態";
        if (!status_.enabled || status_.collecting) return L"啟用 Doctor 資料收集";
        const std::wstring reason = failure_detail();
        return reason.empty() ? L"Doctor 已停止收集" : join(L"Doctor 已停止收集（", reason, L"）");
    }

    bool recent() const { return IsDlgButtonChecked(window_, ID_DOCTOR_MARK_RECENT) == BST_CHECKED; }
    std::optional<std::int64_t> issue_time_ms() const {
        FILETIME file_time{};
        if (recent()) {
            GetSystemTimeAsFileTime(&file_time);
        } else {
            SYSTEMTIME date{}, time{}, utc{};
            send_message(control(ID_DOCTOR_ISSUE_DATE), DTM_GETSYSTEMTIME, 0, &date);
            send_message(control(ID_DOCTOR_ISSUE_TIME), DTM_GETSYSTEMTIME, 0, &time);
            time.wYear = date.wYear;
            time.wMonth = date.wMonth;
            time.wDay = date.wDay;
            time.wDayOfWeek = 0;
            if (!TzSpecificLocalTimeToSystemTime(nullptr, &time, &utc) || !SystemTimeToFileTime(&utc, &file_time))
                return std::nullopt;
        }
        const ULARGE_INTEGER ticks{{file_time.dwLowDateTime, file_time.dwHighDateTime}};
        const auto since_epoch = static_cast<std::int64_t>(ticks.QuadPart) - kUnixEpochTicks;
        return since_epoch < 0 ? std::nullopt : std::optional(since_epoch / 10000);
    }
    std::optional<std::int64_t> milliseconds(int id) const {
        wchar_t text[64]{};
        GetDlgItemTextW(window_, id, text, std::size(text));
        wchar_t* end = nullptr;
        const long long seconds = std::wcstoll(text, &end, 10);
        if (end == text || *end || seconds < 0 || seconds > std::numeric_limits<std::int64_t>::max() / 1000)
            return std::nullopt;
        return seconds * 1000;
    }

    /** 標記畫面上的時間；匯出時若與已標記的相同，就直接沿用那個標記。 */
    void mark(bool exporting) {
        const bool unchanged = exporting && has_mark_ && mark_.epoch == status_.epoch && !mark_dirty_ &&
            recent() == mark_recent_;
        // 「剛才」指的是標記當下，匯出時不重新計時。
        const auto issue = unchanged && recent() ? mark_.selected_issue_time_ms : issue_time_ms();
        const auto before = milliseconds(ID_DOCTOR_BEFORE_SECONDS), after = milliseconds(ID_DOCTOR_AFTER_SECONDS);
        if (!issue || !before || !after) {
            show_result(L"請輸入有效的本機時間與前後秒數。");
            return;
        }
        exporting_ = exporting;
        if (unchanged && issue == mark_.selected_issue_time_ms && before == mark_.before_ms && after == mark_.after_ms)
            prepare();
        else
            send(Command::Mark, {{}, {0, 0, *issue, *before, *after}});
    }
    void prepare() { send(Command::Prepare, {{}, mark_}); }
    void save_or_cancel() {
        if (!confirm(Consent::SaveExport) || !save_preview()) send(Command::Cancel);
    }

    void finished(const Completion& completion) override {
        const Command command = completion.command;
        const bool succeeded = completion.succeeded;
        const auto& reply = completion.result.reply;
        // 取消失敗時不留下舊說明，之後使用者自己取消才會顯示正常訊息。
        if (command == Command::Cancel && !succeeded) runtime_notice_.clear();
        if (completion.released) clear_preview(L"尚未建立匯出預覽。");
        const bool collecting = command == Command::Save && std::exchange(collecting_report_, false);
        if (collecting) {
            runtime_report_ = false;
            collect_report(completion);
        } else if (command == Command::TakeEditFailure) {
            // 背景取回；舊收集程式會拒絕新命令，當成沒有資料，不顯示錯誤。
            if (!completion.replied && completion.result.failure == doctor::DoctorHostClientFailure::ProtocolRejected)
                edit_take_unsupported_ = true;
        } else if (command == Command::Status) {
            if (!succeeded) {
                requested_ = false;
                known_ = false;
                set_text(ID_DOCTOR_STATUS, L"無法確認 Doctor 狀態：" + error_text(completion));
            }
        } else if (succeeded && command == Command::Mark && runtime_report_) {
            // 回報流程自己的標記，不讓之後使用者的匯出沿用。
            mark_ = reply.mark;
            has_mark_ = false;
            return prepare();
        } else if (succeeded && command == Command::Mark) {
            mark_ = reply.mark;
            has_mark_ = mark_.epoch == status_.epoch && mark_.action_time_ms;
            mark_recent_ = recent();
            mark_dirty_ = false;
            if (exporting_) return prepare();
            show_result(join(L"已標記問題；實際操作時間：", format_epoch_ms(mark_.action_time_ms), L"。"));
        } else if (completion.prepared && reply.snapshot.epoch == mark_.epoch) {
            return preview(reply.snapshot);
        } else if (succeeded && command == Command::Preview && reply.preview.epoch == snapshot_.epoch) {
            preview_ready_ = true;
            preview_info_ = reply.preview;
            render_preview(reply.preview);
            if (runtime_report_ && !reply.preview.record_count) {
                // 選窗內沒有記錄：不產生空回報，放掉預覽並說明。
                runtime_report_ = false;
                runtime_notice_ = L"選取的時間範圍內沒有對應的診斷記錄，未產生本機錯誤回報。";
                restore_user_mark();
                // 送不出取消時不留下過時說明。
                if (!send(Command::Cancel)) runtime_notice_.clear();
                return;
            }
            return runtime_report_ ? store_report_draft() : save_or_cancel();
        } else if (succeeded && command == Command::Cancel && !runtime_notice_.empty()) {
            show_result(std::exchange(runtime_notice_, {}));
        } else if (succeeded && *text_for(command).done) {
            if (command == Command::Clear) {
                forget_mark();
                discard_draft(nullptr);
            }
            show_result(text_for(command).done);
        } else if (runtime_report_) {
            runtime_report_ = false;
            show_result(join(L"建立本機錯誤回報失敗：", succeeded ? L"預覽期次不一致" : error_text(completion),
                             has_preview_ ? L" 未產生回報；預覽保留，可重試或明確取消。" : L" 未產生回報。"));
        } else {
            show_result(join(command == Command::Mark && exporting_ ? L"建立匯出標記失敗：" : text_for(command).failed,
                             succeeded ? L"預覽期次不一致" : error_text(completion),
                             has_preview_ ? text_for(command).retained : L""));
        }
        // 標記與匯出的回覆不一定帶有狀態；期次不是 0 才算數。
        const bool carries_status = (command != Command::Mark && command != Command::Prepare &&
                                     command != Command::Preview) || reply.status.epoch;
        if (completion.replied && carries_status) {
            if (has_mark_ && mark_.epoch != reply.status.epoch) forget_mark();
            status_ = reply.status;
            known_ = true;
            render_status();
        }
        restore_user_mark();
        update();
        if (command == Command::Save && !collecting && !succeeded) offer_report(completion);
        if (command == Command::Status && completion.replied) offer_runtime_report();
        if (command == Command::TakeEditFailure && completion.succeeded && reply.mark.selected_issue_time_ms > 0)
            offer_edit_failure(reply.mark.selected_issue_time_ms, reply.platform_result_code);
    }

    /** 儲存失敗的原因，附上 HRESULT（沒有時省略）。 */
    static std::wstring failure_text(Failure failure, std::int32_t code) {
        std::wstring text = store_failure_text(failure);
        return code ? text + L" (" + doctor::format_result_code(code) + L")" : text;
    }
    static bool storage_failure(Failure failure) {
        return failure == Failure::DiskFull || failure == Failure::PermissionDenied || failure == Failure::IoError;
    }
    void report_failed(const std::wstring& why) {
        const bool kept = has_preview_ && DoctorPageTraits::valid(snapshot_);
        show_result(join(L"建立本機錯誤回報失敗：", why,
                         kept ? L" 未產生回報；預覽保留，可重試或明確取消。"
                              : L" 未產生回報；固定預覽已失效，請重新匯出。"));
        restore_user_mark();
        update();
    }

    /** 只在儲存失敗、且固定快照仍有效時詢問；選否就維持原狀。 */
    void offer_report(const Completion& completion) {
        const auto& reply = completion.result.reply;
        if (!completion.replied || !storage_failure(reply.failure) || completion.released || !has_preview_ ||
            !DoctorPageTraits::valid(snapshot_) || draft_)
            return;
        facts_ = {};
        facts_.reason = store_failure_text(reply.failure);
        facts_.result_code = reply.platform_result_code;
        DoctorPageTraits::report_reason = failure_text(reply.failure, reply.platform_result_code);
        DoctorPageTraits::report_subject = L"Doctor 匯出儲存失敗";
        DoctorPageTraits::report_message.clear();
        if (!confirm(Consent::CreateReport) || !has_preview_ || busy_) return;
        store_report_draft();
    }

    /** 固定欄位；問題時間、期次與選窗取自目前的標記與快照，筆數取自預覽。 */
    void fill_report_facts() {
        facts_.issue_time = format_epoch_ms(mark_.selected_issue_time_ms);
        facts_.epoch = snapshot_.epoch;
        facts_.product_version = win32::to_wide(build_info::product_version);
        facts_.build_id = win32::to_wide(build_info::source_commit);
        facts_.windows_version = doctor::windows_version_text();
        facts_.window = preview_window_text();
        facts_.record_count = preview_info_.record_count;
        facts_.sequence_gap = preview_info_.sequence_gap;
    }

    /** 收集中斷與文字寫入失敗都在背景偵測到，沒有預覽也沒有草稿時才詢問。 */
    bool can_offer_runtime_report() const {
        return hooks_.runtime_report_offers && known_ && !busy_ && !modal_ && !has_preview_ && !draft_ &&
            !runtime_report_ && !collecting_report_;
    }

    /** 最新狀態：已同意收集但因儲存問題中斷、且仍有可讀記錄時問一次；否則取回最近一次文字寫入失敗。 */
    void offer_runtime_report() {
        if (!can_offer_runtime_report()) return;
        const bool readable = status_.has_retained_range && !status_.pending_clear && status_.oldest_retained_ms >= 0 &&
            status_.newest_retained_ms >= status_.oldest_retained_ms;
        if (status_.enabled && storage_failure(status_.failure) && readable) {
            if (interruption_asked_) return;
            interruption_asked_ = true;
            facts_ = {};
            facts_.description = doctor::kLocalReportCollectionInterrupted;
            facts_.reason = store_failure_text(status_.failure);
            facts_.result_code = status_.platform_result_code;
            DoctorPageTraits::report_reason = failure_text(status_.failure, status_.platform_result_code);
            // 中斷的確切時間未知，以最後一筆可讀記錄的時間為問題時間。
            return begin_runtime_report(L"Doctor 診斷收集中斷", status_.newest_retained_ms);
        }
        if (status_.enabled && status_.collecting && !edit_take_unsupported_) send(Command::TakeEditFailure);
    }

    void offer_edit_failure(std::int64_t failure_time_ms, std::int32_t code) {
        if (!can_offer_runtime_report()) return;
        facts_ = {};
        facts_.description = doctor::kLocalReportEditFailure;
        facts_.reason = L"文字未能寫入輸入欄位";
        facts_.result_code = code;
        DoctorPageTraits::report_reason = code ? facts_.reason + L" (" + doctor::format_result_code(code) + L")"
                                               : facts_.reason;
        begin_runtime_report(L"文字寫入失敗", failure_time_ms);
    }

    /** 詢問；同意才以問題時間、前 300 秒後 0 秒走 Mark → Prepare → Preview → Save（私有暫存）。選否就不再問這一次。 */
    void begin_runtime_report(const wchar_t* subject, std::int64_t issue_time_ms) {
        DoctorPageTraits::report_subject = subject;
        DoctorPageTraits::report_message =
            L"要建立本機錯誤回報嗎？\n回報會先在畫面預覽固定內容，只會存到你選的位置，不會上傳。\n"
            L"選「否」則不再詢問這一次，Doctor 診斷資料保留。";
        const bool yes = confirm(Consent::CreateReport);
        DoctorPageTraits::report_subject = L"Doctor 匯出儲存失敗";
        DoctorPageTraits::report_message.clear();
        if (!yes || busy_ || has_preview_ || draft_) return;
        runtime_notice_.clear();
        runtime_report_ = true;
        exporting_ = false;
        // 回報流程會暫時換掉 mark_；先留下使用者的標記，流程結束後還原。
        saved_mark_ = {mark_, has_mark_};
        if (!send(Command::Mark, {{}, {0, 0, issue_time_ms, 300'000, 0}})) {
            runtime_report_ = false;
            saved_mark_ = {};
        }
    }

    /** 回報流程結束後還原使用者的標記；期次已改變就照既有規則忘記。固定預覽仍保留時先不還原，以免預覽與標記脫鉤。 */
    void restore_user_mark() {
        if (!saved_mark_.valid || runtime_report_ || collecting_report_ || has_preview_) return;
        const auto saved = std::exchange(saved_mark_, {});
        if (!saved.mark.epoch || saved.mark.epoch != status_.epoch) return forget_mark();
        mark_ = saved.mark;
        has_mark_ = true;
    }

    /** 以同一份固定快照存到私有暫存，再讀回；不增加協定命令。 */
    void store_report_draft() {
        // 已經同意並走到這裡；之後不論成敗都不得讓使用者自己的標記被當成回報流程。
        runtime_report_ = false;
        fill_report_facts();
        const auto directory = hooks_.report_directory();
        std::error_code error;
        if (!directory) return report_failed(L"無法決定暫存位置。");
        std::filesystem::create_directories(*directory, error);
        pending_file_ = *directory / kDraftFileName;
        std::filesystem::remove(pending_file_, error);
        if (error || std::filesystem::exists(pending_file_, error)) return report_failed(L"無法寫入私有暫存。");
        Request request;
        request.destination = pending_file_.wstring();
        collecting_report_ = true;
        if (!send(Command::Save, std::move(request))) {
            collecting_report_ = false;
            restore_user_mark();
        }
    }

    /** 暫存的 Save 回來後：成功就算大小與 SHA-256、顯示摘要；失敗不產生任何回報。 */
    void collect_report(const Completion& completion) {
        std::string bytes;
        std::optional<std::string> sha;
        const bool stored = completion.succeeded &&
            doctor::doctor_store_detail::read_file_bounded(pending_file_, doctor::DoctorStoreLimits{}.max_export_bytes,
                                                           &bytes) &&
            !bytes.empty() && (sha = doctor::sha256_hex(bytes));
        if (!stored) {
            remove_file(pending_file_);
            return report_failed(completion.succeeded ? L"暫存的 Doctor ZIP 無法讀取。" : error_text(completion));
        }
        facts_.archive_name = doctor::local_report_archive_name(*sha);
        facts_.archive_bytes = bytes.size();
        facts_.archive_sha256 = *sha;
        auto summary = doctor::build_local_report_summary(facts_);
        if (summary.empty()) {
            remove_file(pending_file_);
            return report_failed(L"無法建立回報摘要。");
        }
        set_text(ID_DOCTOR_REPORT_SUMMARY, win32::to_wide(summary));
        draft_ = ReportDraft{pending_file_, std::move(summary), *sha, bytes.size()};
        show_result(L"已建立本機錯誤回報草稿。請確認下方摘要，再按「另存回報」選擇位置，或按「捨棄回報」。");
    }

    /** 讀回暫存的 Doctor ZIP，確認與摘要記錄的完全相同。 */
    bool read_draft(std::string* bytes) const {
        return doctor::doctor_store_detail::read_file_bounded(draft_->file, doctor::DoctorStoreLimits{}.max_export_bytes,
                                                              bytes) &&
            bytes->size() == draft_->bytes && doctor::sha256_hex(*bytes) == draft_->sha256;
    }
    /** 取消或失敗時草稿與原始診斷都保留，可用同一份再存。 */
    void save_report() {
        if (!draft_ || busy_) return;
        modal_ = true;
        const auto destination = hooks_.pick_save_path(window_);
        modal_ = false;
        if (!destination) return show_result(L"已取消另存；本機錯誤回報草稿仍保留。");
        // 存成功後會刪除草稿暫存檔，選到同一個檔案等於把回報刪掉。
        if (std::error_code error; std::filesystem::equivalent(*destination, draft_->file, error))
            return show_result(L"這個檔案是草稿的暫存檔，請另選位置；草稿仍保留。");
        std::string doctor_zip;
        if (!read_draft(&doctor_zip)) {
            discard_draft(L"回報草稿的暫存檔已遺失或被更動，已清除草稿；原始 Doctor 診斷仍保留，請重新匯出。");
            return update();
        }
        const auto report = doctor::make_local_report_zip(draft_->summary, doctor::local_report_archive_name(draft_->sha256),
                                                          doctor_zip);
        const auto stored = report.empty()
            ? doctor::DoctorStoreActionResult{Failure::IoError, E_FAIL}
            : doctor::doctor_store_detail::replace_file_atomic(*destination, report);
        if (!stored)
            return show_result(join(L"另存本機錯誤回報失敗：", failure_text(stored.failure, stored.platform_result_code),
                                    L"。草稿仍保留，可另選位置重試。"));
        discard_draft(L"本機錯誤回報已另存；內容沒有上傳。");
        update();
    }
    /** 清掉草稿與暫存檔；text 不為空時顯示。 */
    void discard_draft(const wchar_t* text) {
        if (draft_) remove_file(draft_->file);
        remove_file(pending_file_);
        draft_.reset();
        set_text(ID_DOCTOR_REPORT_SUMMARY, kNoDraftText);
        if (text) show_result(text);
    }
    static void remove_file(const std::filesystem::path& file) {
        std::error_code error;
        if (!file.empty()) std::filesystem::remove(file, error);
    }
    /** 上次遺留的暫存檔（例如程序中途結束）在重新開啟設定時清掉。 */
    void remove_leftover_draft() const {
        const auto directory = hooks_.report_directory();
        if (!directory) return;
        remove_file(*directory / kDraftFileName);
        // 程式中途結束時，原子寫入留下的 local-report-draft.zip.doctor-*.tmp 也一併清掉；不遞迴。
        const std::wstring prefix = std::wstring(kDraftFileName) + L".doctor-", suffix = L".tmp";
        std::error_code error;
        std::vector<std::filesystem::path> stale;
        for (std::filesystem::directory_iterator it(*directory, error), end; !error && it != end; it.increment(error)) {
            const auto name = it->path().filename().wstring();
            std::error_code type_error;
            if (name.size() > prefix.size() + suffix.size() && name.compare(0, prefix.size(), prefix) == 0 &&
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0 &&
                it->is_regular_file(type_error) && !it->is_symlink(type_error))
                stale.push_back(it->path());
        }
        for (const auto& file : stale) remove_file(file);
    }
    void forget_mark() {
        saved_mark_ = {};
        has_mark_ = false;
        mark_ = {};
    }

    /** 匯出涵蓋的時間範圍（選窗）。 */
    std::wstring preview_window_text() const {
        const std::int64_t issue = mark_.selected_issue_time_ms;
        const std::int64_t room = std::numeric_limits<std::int64_t>::max() - issue;
        return join(format_epoch_ms(std::max<std::int64_t>(0, issue - mark_.before_ms)), L" 至 ",
                    format_epoch_ms(issue + std::min(mark_.after_ms, room)));
    }
    void render_preview(const doctor::DoctorExportPreview& preview) const {
        set_text(ID_DOCTOR_PREVIEW,
                 join(L"固定預覽：", preview.record_count, L" 筆；區間：", preview_window_text(), L"；前端缺少 ",
                      preview.missing_before_ms, L" ms；後端缺少 ", preview.missing_after_ms, L" ms；序列缺漏 ",
                      preview.sequence_gap, L"。"));
    }
    void render_status() const {
        const bool failed = status_.failure != Failure::None;
        const bool readable = status_.has_retained_range && !status_.pending_clear && !failed &&
            status_.oldest_retained_ms >= 0 && status_.newest_retained_ms >= status_.oldest_retained_ms;
        set_text(ID_DOCTOR_STATUS,
                 join(status_.enabled ? L"同意狀態：已開啟；" : L"同意狀態：已關閉；",
                      status_.collecting ? L"實際收集：進行中。 " : L"實際收集：未進行。 ",
                      failed ? L"狀態中斷：" + failure_detail() + L"。 " : L"",
                      status_.pending_clear ? L"清除未完成。 " : L"",
                      status_.producer_limit_reached ? L"部分應用程式目前暫未收集。 " : L"", L"序列缺漏 ",
                      status_.sequence_gap, L"；忽略行數 ", status_.ignored_lines, L"。 保留區間：",
                      readable ? join(format_epoch_ms(status_.oldest_retained_ms), L" 至 ",
                                      format_epoch_ms(status_.newest_retained_ms), L"。")
                               : L"目前沒有可讀資料。"));
    }

    static const wchar_t* store_failure_text(Failure failure) {
        static constexpr const wchar_t* texts[] = {
            L"",
            L"Doctor 未啟用",
            L"未符合隱私政策",
            L"資料狀態無效",
            L"資料尾端不完整",
            L"資料期次已變更，請重新建立預覽",
            L"新資料期次無法完成",
            L"資料清除未完成",
            L"磁碟空間不足",
            L"沒有存取檔案的權限",
            L"資料存取失敗",
            L"已有未完成的匯出預覽",
            L"匯出預覽已過期",
            L"匯出內容超出限制",
            L"Doctor 資料總量超出限制",
            L"單筆事件超出限制",
            L"Doctor 儲存發生未知錯誤",
        };
        return text_of(texts, failure);
    }
    static std::wstring error_text(const Completion& completion) {
        static constexpr const wchar_t* texts[] = {
            L"",
            L"Doctor 背景端點未就緒",
            L"無權存取 Doctor",
            L"Doctor 背景端點未受信任",
            L"Doctor 擁有者衝突",
            L"Doctor 回應逾時",
            L"Doctor 背景連線中斷",
            L"Doctor 通訊被拒絕",
            L"Doctor 要求無效",
            L"Doctor 背景程序無法啟動",
            L"Doctor 發生未知連線錯誤",
        };
        const auto failure = completion.result.failure;
        if (failure != doctor::DoctorHostClientFailure::None) return text_of(texts, failure);
        return completion.replied ? store_failure_text(completion.result.reply.failure) : L"Doctor 通訊格式無效";
    }
    std::wstring failure_detail() const {
        const auto code = static_cast<HRESULT>(status_.platform_result_code);
        std::wstring reason = store_failure_text(status_.failure);
        if (code == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION)) reason = L"檔案正被其他程序使用";
        if (!code) return reason;
        wchar_t hex[16]{};
        std::swprintf(hex, std::size(hex), L" (0x%08X)", static_cast<unsigned>(code));
        return reason + hex;
    }
};
} // namespace boshiamy
#endif
