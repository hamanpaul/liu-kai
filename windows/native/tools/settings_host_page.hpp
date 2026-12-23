#ifndef BOSHIAMY_SETTINGS_HOST_PAGE_HPP
#define BOSHIAMY_SETTINGS_HOST_PAGE_HPP
#include "settings_async.hpp"
#include "settings_controls.hpp"

#include <commdlg.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <sstream>
#include <string>

namespace boshiamy {
template <class... Parts> std::wstring join(const Parts&... parts) {
    std::wostringstream text;
    (text << ... << parts);
    return text.str();
}

/** 以列舉值取文字；最後一項是未知值的文字。 */
template <std::size_t Count, class Value>
const wchar_t* text_of(const wchar_t* const (&texts)[Count], Value value) {
    return texts[std::min(static_cast<std::size_t>(value), Count - 1)];
}

inline constexpr std::int64_t kUnixEpochTicks = 116444736000000000;

inline std::wstring format_epoch_ms(std::int64_t value) {
    SYSTEMTIME utc{}, local{};
    if (value >= 0 && value <= (std::numeric_limits<std::int64_t>::max() - kUnixEpochTicks) / 10000) {
        const std::int64_t ticks = kUnixEpochTicks + value * 10000;
        const FILETIME file_time{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
        FileTimeToSystemTime(&file_time, &utc);
    }
    if (!utc.wYear || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return L"無效時間";
    wchar_t text[64];
    std::swprintf(text, std::size(text), L"%04u/%02u/%02u %02u:%02u:%02u", local.wYear, local.wMonth, local.wDay,
                  local.wHour, local.wMinute, local.wSecond);
    return text;
}

/** 一個背景命令的按鈕與訊息；retained 接在失敗訊息後，說明預覽仍在。 */
struct HostCommandText {
    int button = 0;
    const wchar_t *busy = L"", *done = L"", *failed = L"", *retained = L"";
};

struct HostQuestion { const wchar_t *title, *message; };

/** 頁面對外的動作；預設值是正式行為，測試可以逐項替換。 */
template <class Traits> struct HostPageHooks {
    std::function<typename Traits::Result(const typename Traits::Request&)> request = Traits::request;
    std::function<bool(HWND, typename Traits::Consent)> confirm = [](HWND owner, auto kind) {
        const auto& [title, message] = Traits::kQuestions[static_cast<int>(kind)];
        // 預設選「否」，按 Enter 不會誤答。
        return MessageBoxW(owner, message, title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
    };
    std::function<std::optional<std::filesystem::path>(HWND)> pick_save_path =
        [](HWND owner) -> std::optional<std::filesystem::path> {
        std::wstring destination(4096, L'\0');
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = owner;
        dialog.lpstrFilter = Traits::kSaveFilter;
        dialog.lpstrFile = destination.data();
        dialog.nMaxFile = destination.size();
        dialog.lpstrDefExt = Traits::kSaveExtension;
        dialog.lpstrTitle = Traits::kSaveTitle;
        dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameW(&dialog) || !destination[0]) return std::nullopt;
        return destination.c_str();
    };
};

/**
 * 「診斷」與「輸入分析」兩頁共用的部分：開關、狀態輪詢、固定預覽與按鈕文字。
 * Traits 提供背景協定、對外動作（Hooks）、狀態型別、文字與各控制項 ID。
 */
template <class Traits>
class HostPage : protected SettingsControls {
public:
    using Request = typename Traits::Request;
    using Completion = HostCompletion<Traits>;
    using Command = typename Completion::Command;
    using Consent = typename Traits::Consent;
    using Failure = typename Traits::Failure;

    /** 只有看得到的那一頁會輪詢狀態。 */
    virtual void show(bool visible) {
        visible_ = visible;
        if (!visible) {
            KillTimer(window_, Traits::kTimer);
            return;
        }
        SetTimer(window_, Traits::kTimer, 5'000, nullptr);
        if (!requested_) poll();
    }
    void tick(WPARAM timer) {
        if (timer == Traits::kTimer && visible_ && !IsIconic(window_)) poll();
    }
    void complete() {
        const auto completion = async_->take();
        if (!completion) return;
        busy_ = false;
        finished(*completion);
    }
    void close() { async_->close(); }
    /** 使用者按了本頁某個可用的控制項。 */
    virtual void press(int id) = 0;
    virtual void update() = 0;

protected:
    HostPage(HWND window, const typename Traits::Hooks& hooks)
        : window_(window), hooks_(hooks), async_(std::make_shared<AsyncState<Traits>>(window, hooks.request)) {}

    virtual void finished(const Completion& completion) = 0;
    virtual void show_result(const std::wstring& text) = 0;
    virtual std::wstring toggle_text() const = 0;

    HWND control(int id) const { return GetDlgItem(window_, id); }
    /** 每次更新都會走過所有按鈕；沒有變的文字不重設，免得整頁跟著重畫。 */
    void set_text(int id, const std::wstring& text) const {
        if (window_text(control(id)) != text) SetWindowTextW(control(id), text.c_str());
    }
    void enable(bool enabled, std::initializer_list<int> ids) const {
        for (const int id : ids) EnableWindow(control(id), enabled);
    }
    static const HostCommandText& text_for(Command command) {
        return Traits::kCommands[static_cast<std::size_t>(command)];
    }

    bool send(Command command, Request request = {}, std::shared_ptr<void> gate = {}) {
        request.command = command;
        if (command == Command::Preview || command == Command::Save || command == Command::Cancel)
            request.snapshot = snapshot_;
        busy_ = async_->begin(request, std::move(gate));
        if (busy_) command_ = command;
        else show_result(Traits::kCannotStart);
        update();
        return busy_;
    }
    /** 對話框開著時不輪詢，否則會占用唯一的要求名額，使用者確認後反而送不出去。 */
    void poll() {
        if (!busy_ && !modal_) requested_ = send(Command::Status);
    }
    bool confirm(Consent kind) {
        modal_ = true;
        const bool confirmed = hooks_.confirm(window_, kind);
        modal_ = false;
        return confirmed;
    }
    /** 取消選檔時不送出，回傳 false。 */
    bool save_preview() {
        modal_ = true;
        const auto destination = hooks_.pick_save_path(window_);
        modal_ = false;
        if (!destination) return false;
        Request request;
        request.destination = destination->wstring();
        send(Command::Save, std::move(request));
        return true;
    }
    void toggle(const wchar_t* declined) {
        const bool requested = IsDlgButtonChecked(window_, Traits::kToggle) == BST_CHECKED;
        if (requested == status_.enabled) return;
        if (!requested || confirm(Consent::Enable)) {
            send(requested ? Command::Enable : Command::Disable);
            return;
        }
        CheckDlgButton(window_, Traits::kToggle, BST_UNCHECKED);
        show_result(declined);
    }

    /** 記住背景程序固定好的快照，再取得它的預覽內容。 */
    void preview(const decltype(Request::snapshot)& snapshot) {
        snapshot_ = snapshot;
        has_preview_ = true;
        preview_ready_ = false;
        send(Command::Preview);
    }
    void clear_preview(const std::wstring& text) {
        has_preview_ = false;
        preview_ready_ = false;
        snapshot_ = {};
        set_text(Traits::kPreview, text);
    }

    /** 執行中只改發動的那個按鈕；閒置時全部還原。 */
    void update_buttons() {
        if (busy_) {
            set_text(text_for(command_).button, text_for(command_).busy);
            return;
        }
        for (const auto& control : kControls)
            if (control.page == Traits::kPage && &control.kind == &kButton)
                set_text(control.id, control.text);
        if (has_preview_) set_text(Traits::kExport, preview_ready_ ? L"儲存預覽" : L"重試預覽");
        set_text(Traits::kToggle, toggle_text());
        if (known_) CheckDlgButton(window_, Traits::kToggle, status_.enabled);
    }

    const HWND window_;
    const typename Traits::Hooks hooks_;
    const std::shared_ptr<AsyncState<Traits>> async_;
    typename Traits::Status status_{};
    decltype(Request::snapshot) snapshot_{};
    Command command_ = Command::Status;
    bool visible_ = false, modal_ = false;
    bool requested_ = false; // 已經問過狀態；問不到時會再問。
    bool known_ = false;     // status_ 是背景程序回報的狀態。
    bool busy_ = false;
    bool has_preview_ = false, preview_ready_ = false;
};
} // namespace boshiamy
#endif
