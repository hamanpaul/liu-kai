#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../tools/settings_window.hpp"

#include <atomic>
#include <iostream>
#include <sstream>

using namespace boshiamy;
using namespace boshiamy::analysis;
namespace fs = std::filesystem;

#define CHECK(...) do { \
    if (!(__VA_ARGS__)) { \
        std::cerr << #__VA_ARGS__ << " line " << __LINE__ << '\n'; \
        return false; \
    } \
} while (0)

namespace {

constexpr int kPairs = SettingsWindow::ID_ANALYSIS_PAIR_LIST;
constexpr int kObservations = SettingsWindow::ID_ANALYSIS_OBSERVATION_LIST;

AnalysisHints synthetic_hints() {
    CodeTable table;
    for (const auto& [code, text] : {std::pair{"qw", "甲"}, {"qw", "乙"}, {"asd", "丁"}, {"asdf", "戊"}})
        table.push(code, text);
    std::istringstream readings("甲\tㄐㄧㄚˇ\t1\n");
    return std::make_shared<HintTable>(LazyTable<CodeTable>(std::move(table)), Readings::parse(readings));
}

ConfirmedPair pair(std::string wrong, std::string correct, std::int64_t count,
    PairCategory category = PairCategory::UNKNOWN) {
    return {{std::move(wrong), std::move(correct)}, category, count, 100, 200};
}
EngineObservation no_match(std::string code, std::int64_t count, CodeKind kind = CodeKind::LIU) {
    return {{ObservationKind::NO_MATCH, kind == CodeKind::ZHUYIN ? ObservationReason::ZHUYIN_NO_MATCH
                                                                 : ObservationReason::NO_MATCH_AT_CONFIRMATION,
             kind, Language::TRADITIONAL, std::move(code), std::nullopt}, count, 100, 200};
}

/** 背景程序的替身：重新整理時一律回覆 rows。 */
struct Host {
    AnalysisSnapshot rows;
    std::atomic<int> requests{0}, loads{0}, released{0};
    std::atomic<DWORD> load_thread{0};
    std::function<AnalysisHints()> load = synthetic_hints;
    fs::path settings;

    Host() { rows.control = {true, 1, 7, 0, 0, 0}; }

    SettingsWindowOptions options() {
        SettingsWindowOptions options;
        options.initial_page = SettingsWindowPage::Analysis;
        options.doctor.request = [](const doctor::DoctorHostRequest&) {
            doctor::DoctorHostClientResult result;
            result.failure = doctor::DoctorHostClientFailure::InvalidRequest;
            return result;
        };
        options.analysis.set_input_scope = [](HWND, InputScope) { return S_OK; };
        options.analysis.confirm = [](HWND, AnalysisSettingsConfirmation) { return false; };
        options.analysis.request = [this](const AnalysisHostRequest& request) {
            ++requests;
            AnalysisHostClientResult result;
            result.reply.outcome = AnalysisControlOutcome::Ack;
            result.reply.status.enabled = result.reply.status.collecting = true;
            result.reply.status.generation = 7;
            if (request.command == AnalysisHostCommand::Prepare) result.reply.snapshot = {7, 5};
            if (request.command == AnalysisHostCommand::Preview) {
                result.reply.snapshot = {7, 5};
                result.reply.preview_tsv = AnalysisCodec::encode(rows);
            }
            if (request.command == AnalysisHostCommand::Cancel) ++released;
            return result;
        };
        options.analysis.load_hints = [this] {
            ++loads;
            load_thread = GetCurrentThreadId();
            return load();
        };
        return options;
    }
};

template <class Done> bool pump_until(Done done, DWORD timeout = 10'000) {
    const auto deadline = GetTickCount64() + timeout;
    for (;;) {
        for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&message);
        if (done()) return true;
        if (GetTickCount64() >= deadline) return false;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
}

struct Page {
    SettingsWindow window;
    Host& host;

    explicit Page(Host& host) : window(GetModuleHandleW(nullptr), host.settings, {}, host.options()), host(host) {}

    /** 等到第 refreshes 次重新整理完全結束。 */
    bool open() { return window.create() && refreshed(1); }
    bool refreshed(int refreshes) {
        const HWND refresh = window.control(SettingsWindow::ID_ANALYSIS_REFRESH);
        return pump_until([&] { return host.released == refreshes && IsWindowEnabled(refresh); });
    }
    std::wstring cell(int list, int row, int column) const {
        wchar_t text[512]{};
        LVITEMW item{};
        item.iSubItem = column;
        item.pszText = text;
        item.cchTextMax = static_cast<int>(std::size(text));
        SendMessageW(window.control(list), LVM_GETITEMTEXTW, row, reinterpret_cast<LPARAM>(&item));
        return text;
    }
    void select(int list, int row) const {
        ListView_SetItemState(window.control(list), row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    std::wstring result() const { return window_text(window.control(SettingsWindow::ID_ANALYSIS_RESULT)); }
};

bool test_hints_follow_the_original_text(Host& host) {
    const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    host.load = [release] {
        WaitForSingleObject(release, 10'000);
        return synthetic_hints();
    };
    host.rows.pairs = {pair("甲", "乙", 9), pair("丁", "戊", 8, PairCategory::TYPO), pair("天", "地", 7)};
    host.rows.observations = {no_match("ASDG", 9), no_match("asdg", 8, CodeKind::ZHUYIN), no_match("zzzz", 7)};
    Page page(host);
    CHECK(page.open());
    CHECK(host.requests == 4);

    // 字表還在讀：畫面照常顯示原文。
    CHECK(page.cell(kPairs, 0, 4) == L"UNKNOWN");
    CHECK(page.cell(kObservations, 0, 1) == L"確認時無對應");
    page.select(kPairs, 0);
    CHECK(page.result() == L"輸入分析排行已重新整理。");
    SetEvent(release);
    CHECK(pump_until([&] { return page.cell(kPairs, 0, 4) != L"UNKNOWN"; }));
    CloseHandle(release);

    CHECK(page.cell(kPairs, 0, 4) == L"UNKNOWN；推測：候選選擇（兩字同碼 qw）");
    CHECK(page.cell(kPairs, 1, 4) == L"錯字");
    CHECK(page.cell(kPairs, 2, 4) == L"UNKNOWN");
    CHECK(page.cell(kObservations, 0, 0) == L"ASDG");
    CHECK(page.cell(kObservations, 0, 1) == L"確認時無對應；推測想打：丁（asd）、戊（asdf）");
    CHECK(page.cell(kObservations, 1, 1) == L"注音無對應");
    CHECK(page.cell(kObservations, 2, 1) == L"確認時無對應");
    CHECK(host.loads == 1 && host.load_thread != GetCurrentThreadId());

    // 只是顯示：不多送命令、不改選取，也不預選分類。
    CHECK(host.requests == 4);
    CHECK(ListView_GetNextItem(page.window.control(kPairs), -1, LVNI_SELECTED) == 0);
    CHECK(SendMessageW(page.window.control(SettingsWindow::ID_ANALYSIS_CATEGORY), CB_GETCURSEL, 0, 0) == 0);
    return true;
}

bool test_selection_shows_the_whole_hint(Host& host) {
    host.rows.pairs = {pair("甲", "甲&", 9), pair("天", "地", 8)};
    host.rows.observations = {no_match("asdg", 9)};
    Page page(host);
    CHECK(page.open());
    CHECK(pump_until([&] { return page.cell(kPairs, 0, 4) != L"UNKNOWN"; }));
    page.select(kPairs, 0);
    CHECK(page.result() == L"推測：漏輸入（少了「&」）");
    const auto style = GetWindowLongPtrW(page.window.control(SettingsWindow::ID_ANALYSIS_RESULT), GWL_STYLE);
    CHECK(style & SS_NOPREFIX);
    page.select(kObservations, 0);
    CHECK(page.result() == L"推測想打：丁（asd）、戊（asdf）");
    page.select(kPairs, 1);
    CHECK(page.result().empty());

    // 其他訊息不是推測，選到沒有推測的列時要留著。
    SendMessageW(page.window.hwnd(), WM_COMMAND, SettingsWindow::ID_ANALYSIS_REFRESH, 0);
    CHECK(page.refreshed(2));
    CHECK(ListView_GetNextItem(page.window.control(kPairs), -1, LVNI_SELECTED) == -1);
    CHECK(!IsWindowEnabled(page.window.control(SettingsWindow::ID_ANALYSIS_PAIR_DELETE)));
    page.select(kPairs, 1);
    CHECK(page.result() == L"輸入分析排行已重新整理。");
    CHECK(IsWindowEnabled(page.window.control(SettingsWindow::ID_ANALYSIS_PAIR_DELETE)));
    CHECK(host.loads == 1);
    return true;
}

bool test_table_is_read_only_when_needed(Host& host) {
    host.rows.pairs = {pair("甲", "乙", 9, PairCategory::CANDIDATE_SELECTION)};
    host.rows.observations = {no_match("asdg", 9, CodeKind::ZHUYIN)};
    Page page(host);
    CHECK(page.open());
    CHECK(host.loads == 0);
    host.rows.observations.push_back(no_match("asdg", 8));
    SendMessageW(page.window.hwnd(), WM_COMMAND, SettingsWindow::ID_ANALYSIS_REFRESH, 0);
    CHECK(page.refreshed(2));
    CHECK(pump_until([&] { return page.cell(kObservations, 1, 1) != L"確認時無對應"; }));
    CHECK(host.loads == 1);
    return true;
}

bool test_missing_table_keeps_the_page_plain(Host& host, const fs::path& assets) {
    CHECK(!load_analysis_hints(host.settings.parent_path()));
    CHECK(!load_analysis_hints({}));
    const auto partial = host.settings.parent_path() / L"partial";
    fs::create_directories(partial);
    fs::copy_file(assets / L"dictionary.tsv", partial / L"dictionary.tsv");
    CHECK(!load_analysis_hints(partial));
    const auto installed = load_analysis_hints(assets);
    CHECK(installed && installed->longest_code() == 4 && installed->has("aaa"));

    host.load = [] { return AnalysisHints(); };
    host.rows.pairs = {pair("甲", "乙", 9)};
    host.rows.observations = {no_match("asdg", 9)};
    Page page(host);
    CHECK(page.open());
    CHECK(pump_until([&] { return host.loads == 1; }));
    CHECK(!pump_until([&] { return page.cell(kPairs, 0, 4) != L"UNKNOWN" || host.requests != 4; }, 200));
    CHECK(page.cell(kObservations, 0, 1) == L"確認時無對應");
    page.select(kPairs, 0);
    CHECK(page.result() == L"輸入分析排行已重新整理。");
    return true;
}

bool test_closing_does_not_wait_for_the_table(Host& host) {
    const std::shared_ptr<void> release(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    const std::shared_ptr<void> finished(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
    std::weak_ptr<const HintTable> loaded;
    host.load = [&, release, finished] {
        WaitForSingleObject(release.get(), 10'000);
        const auto hints = synthetic_hints();
        loaded = hints;
        SetEvent(finished.get());
        return hints;
    };
    host.rows.pairs = {pair("甲", "乙", 9)};
    auto page = std::make_unique<Page>(host);
    CHECK(page->open());
    CHECK(pump_until([&] { return host.loads == 1; }));
    const auto started = GetTickCount64();
    page.reset();
    CHECK(GetTickCount64() - started < 1'000);
    SetEvent(release.get());
    CHECK(WaitForSingleObject(finished.get(), 10'000) == WAIT_OBJECT_0);
    // 沒有視窗要用，讀好的字表隨即釋放。
    CHECK(pump_until([&] { return loaded.expired(); }));
    return true;
}

bool test_full_lists_and_type_ahead(Host& host) {
    for (std::size_t index = 0; index < kAnalysisMaxKeys; ++index)
        host.rows.observations.push_back(
            no_match("Code" + std::to_string(index), 5'000 - static_cast<std::int64_t>(index)));
    Page page(host);
    CHECK(page.open());
    const HWND list = page.window.control(kObservations);
    CHECK(ListView_GetItemCount(list) == static_cast<int>(kAnalysisMaxKeys));
    CHECK(page.cell(kObservations, 2047, 0) == L"Code2047");
    CHECK(page.cell(kObservations, 2047, 4) == L"2953");
    // 朗讀工具可能用過時的列號來問。
    CHECK(page.cell(kObservations, 2048, 0).empty() && page.cell(kObservations, -1, 0).empty());
    CHECK(page.cell(kPairs, 0, 0).empty());
    wchar_t text[] = L"cODE20";
    LVFINDINFOW wanted{};
    wanted.flags = LVFI_STRING | LVFI_PARTIAL | LVFI_WRAP;
    wanted.psz = text;
    const auto find = [&](int after) {
        return SendMessageW(list, LVM_FINDITEMW, after, reinterpret_cast<LPARAM>(&wanted));
    };
    CHECK(find(-1) == 20);
    CHECK(find(20) == 200);
    CHECK(find(2047) == 20);
    text[4] = L'x';
    CHECK(find(-1) == -1);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const fs::path work = fs::temp_directory_path() /
        (L"liu-kai-analysis-hints-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()));
    fs::create_directories(work);
    const auto run = [&](const char* name, auto test) {
        const auto host = std::make_unique<Host>();
        host->settings = work / L"settings.conf";
        const bool passed = test(*host);
        std::cout << (passed ? "PASS: " : "FAILED: ") << name << '\n';
        return passed;
    };
    const bool passed = run("original-text-then-hint", test_hints_follow_the_original_text) &&
        run("selection-shows-hint", test_selection_shows_the_whole_hint) &&
        run("table-only-when-needed", test_table_is_read_only_when_needed) &&
        run("missing-table", [&](Host& host) { return test_missing_table_keeps_the_page_plain(host, argv[1]); }) &&
        run("close-while-loading", test_closing_does_not_wait_for_the_table) &&
        run("full-lists-type-ahead", test_full_lists_and_type_ahead);
    std::error_code ignored;
    fs::remove_all(work, ignored);
    return passed ? 0 : 1;
}
