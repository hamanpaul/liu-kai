#ifndef BOSHIAMY_SETTINGS_DOCTOR_PAGE_HPP
#define BOSHIAMY_SETTINGS_DOCTOR_PAGE_HPP
#include "doctor_settings_ui.hpp"
#include "settings_host_page.hpp"

namespace boshiamy {
struct DoctorPageTraits : SettingsControlIds {
    using Host = DoctorHost;
    using Hooks = DoctorSettingsUiHooks;
    using Status = doctor::DoctorStoreState;
    static constexpr auto kPage = SettingsWindowPage::Doctor;
    static constexpr int kTimer = ID_DOCTOR_STATUS_TIMER, kToggle = ID_DOCTOR_TOGGLE, kExport = ID_DOCTOR_EXPORT,
                         kPreview = ID_DOCTOR_PREVIEW;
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
    };
    static_assert(static_cast<int>(doctor::DoctorHostCommand::Clear) + 1 == std::size(kCommands));
};

/** 「診斷」頁：同意收集、標記問題時間、匯出與清除 Doctor 資料。 */
class DoctorPage : public HostPage<DoctorPageTraits> {
public:
    DoctorPage(HWND window, const DoctorSettingsUiHooks& hooks) : HostPage(window, hooks) {}

    /** 控制項建立後填入初始值。 */
    void initialize() {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        for (const int id : {ID_DOCTOR_ISSUE_DATE, ID_DOCTOR_ISSUE_TIME})
            send_control(id, DTM_SETSYSTEMTIME, GDT_VALID, &now);
        CheckDlgButton(window_, ID_DOCTOR_MARK_RECENT, BST_CHECKED);
    }
    /** 問題時間被改過，已標記的時間不能再沿用。 */
    void mark_changed() { mark_dirty_ = true; }

    void press(int id) override {
        switch (id) {
        case ID_DOCTOR_MARK_RECENT:
        case ID_DOCTOR_MARK_SPECIFIC: mark_changed(); break;
        case ID_DOCTOR_TOGGLE: toggle(DoctorSettingsConfirmation::Enable, L"未啟用 Doctor；尚未送出變更。"); break;
        case ID_DOCTOR_MARK: mark(false); break;
        case ID_DOCTOR_EXPORT:
            if (!has_preview_) mark(true);
            else if (preview_ready_) save_or_cancel();
            else send(Command::Preview);
            break;
        case ID_DOCTOR_EXPORT_CANCEL: send(Command::Cancel); break;
        case ID_DOCTOR_CLEAR:
            if (confirm(DoctorSettingsConfirmation::Clear)) send(Command::Clear);
            else show_result(L"已取消清除；Doctor 資料未變更。");
        }
    }

    void update() override {
        const bool ready = known_ && !busy_;
        const bool readable = known_ && status_.failure == doctor::DoctorStoreFailure::None &&
            !status_.pending_clear && (status_.collecting || status_.has_retained_range || status_.raw_bytes);
        // 背景讀取狀態時仍可編輯，否則每次輪詢都會打斷輸入。
        enable(readable && !has_preview_ && (!busy_ || command_ == Command::Status),
               {ID_DOCTOR_MARK_RECENT, ID_DOCTOR_MARK_SPECIFIC, ID_DOCTOR_ISSUE_DATE, ID_DOCTOR_ISSUE_TIME,
                ID_DOCTOR_BEFORE_SECONDS, ID_DOCTOR_AFTER_SECONDS});
        enable(ready, {ID_DOCTOR_TOGGLE});
        enable(ready && readable && !has_preview_, {ID_DOCTOR_MARK});
        enable(ready && (readable || has_preview_), {ID_DOCTOR_EXPORT});
        enable(ready && has_preview_, {ID_DOCTOR_EXPORT_CANCEL});
        enable(ready && !has_preview_, {ID_DOCTOR_CLEAR});
        update_buttons();
    }

private:
    doctor::DoctorHostMark mark_{};
    bool has_mark_ = false;     // mark_ 屬於目前的資料期次，可以直接匯出。
    bool mark_recent_ = true;   // 標記時選的是「剛才」。
    bool mark_dirty_ = false;
    bool exporting_ = false;    // 標記成功後接著匯出。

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
            if (send_control(ID_DOCTOR_ISSUE_DATE, DTM_GETSYSTEMTIME, 0, &date) != GDT_VALID ||
                send_control(ID_DOCTOR_ISSUE_TIME, DTM_GETSYSTEMTIME, 0, &time) != GDT_VALID)
                return std::nullopt;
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
        if (!confirm(DoctorSettingsConfirmation::SaveExport) || !save_preview()) send(Command::Cancel);
    }

    void finished(Command command, const Result& result) override {
        const auto& reply = result.reply;
        const bool succeeded = host_succeeded<Host>(result);
        if (host_released<Host>(command, result)) clear_preview(L"尚未建立匯出預覽。");
        if (command == Command::Status) {
            if (!succeeded) {
                requested_ = false;
                known_ = false;
                set_text(ID_DOCTOR_STATUS, L"無法確認 Doctor 狀態：" + error_text(result));
            }
        } else if (succeeded && command == Command::Mark) {
            mark_ = reply.mark;
            has_mark_ = mark_.epoch == status_.epoch && mark_.action_time_ms;
            mark_recent_ = recent();
            mark_dirty_ = false;
            if (exporting_) return prepare();
            show_result(join(L"已標記問題；實際操作時間：", format_epoch_ms(mark_.action_time_ms), L"。"));
        } else if (succeeded && command == Command::Prepare && Host::valid(reply.snapshot) &&
                   reply.snapshot.epoch == mark_.epoch) {
            return preview(reply.snapshot);
        } else if (succeeded && command == Command::Preview && reply.preview.epoch == snapshot_.epoch) {
            preview_ready_ = true;
            render_preview(reply.preview);
            return save_or_cancel();
        } else if (succeeded && *text_for(command).done) {
            if (command == Command::Clear) forget_mark();
            show_result(text_for(command).done);
        } else {
            show_result(join(command == Command::Mark && exporting_ ? L"建立匯出標記失敗：" : text_for(command).failed,
                             succeeded ? L"預覽期次不一致" : error_text(result),
                             has_preview_ ? text_for(command).retained : L""));
        }
        // 標記與匯出的回覆不一定帶有狀態；期次不是 0 才算數。
        const bool carries_status = (command != Command::Mark && command != Command::Prepare &&
                                     command != Command::Preview) || reply.status.epoch;
        if (host_replied(result) && carries_status) {
            if (has_mark_ && mark_.epoch != reply.status.epoch) forget_mark();
            status_ = reply.status;
            known_ = true;
            render_status();
        }
        update();
    }
    void forget_mark() {
        has_mark_ = false;
        mark_ = {};
    }

    void render_preview(const doctor::DoctorExportPreview& preview) const {
        const std::int64_t issue = mark_.selected_issue_time_ms;
        const std::int64_t room = std::numeric_limits<std::int64_t>::max() - issue;
        set_text(ID_DOCTOR_PREVIEW,
                 join(L"固定預覽：", preview.record_count, L" 筆；區間：",
                      format_epoch_ms(std::max<std::int64_t>(0, issue - mark_.before_ms)), L" 至 ",
                      format_epoch_ms(issue + std::min(mark_.after_ms, room)), L"；前端缺少 ",
                      preview.missing_before_ms, L" ms；後端缺少 ", preview.missing_after_ms, L" ms；序列缺漏 ",
                      preview.sequence_gap, L"。"));
    }
    void render_status() const {
        const bool failed = status_.failure != doctor::DoctorStoreFailure::None;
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

    static const wchar_t* store_failure_text(doctor::DoctorStoreFailure failure) {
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
    static std::wstring error_text(const Result& result) {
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
        if (result.failure != doctor::DoctorHostClientFailure::None) return text_of(texts, result.failure);
        return host_replied(result) ? store_failure_text(result.reply.failure) : L"Doctor 通訊格式無效";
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
