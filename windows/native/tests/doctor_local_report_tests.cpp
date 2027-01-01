// 本機錯誤回報的純函式：SHA-256、摘要與兩項 ZIP。
#include "doctor_store_fixture.hpp"

#include "../doctor_local_report.hpp"

namespace {

using namespace doctor_fixture;
namespace win32 = boshiamy::win32;

LocalReportFacts sample_facts() {
    LocalReportFacts facts;
    facts.reason = L"磁碟空間不足";
    facts.result_code = static_cast<std::int32_t>(0x80070070);
    facts.issue_time = L"2026/12/31 10:20:30";
    facts.epoch = 42;
    facts.product_version = L"1.2.3";
    facts.build_id = L"abcdef0";
    facts.windows_version = L"Windows 11（組建 26100）";
    facts.window = L"2026/12/31 10:15:30 至 2026/12/31 10:21:00";
    facts.record_count = 12;
    facts.sequence_gap = 3;
    facts.archive_name = "doctor-report-x.zip";
    facts.archive_bytes = 4096;
    facts.archive_sha256 = "x";
    return facts;
}

int test_sha256_known_vectors() {
    CHECK(sha256_hex("abc") == std::optional<std::string>(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(sha256_hex("") == std::optional<std::string>(
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    // 跨過一次雜湊的區塊大小。
    const std::string big((1U << 20) + 5, 'a');
    CHECK(sha256_hex(big) && sha256_hex(big)->size() == 64);
    return 0;
}

int test_summary_has_fixed_fields_in_order() {
    const auto summary = win32::to_wide(build_local_report_summary(sample_facts()));
    CHECK(!summary.empty());
    std::size_t at = 0;
    for (const wchar_t *label :
         {L"嘸．改 本機錯誤回報", L"錯誤說明：匯出儲存失敗", L"原因與 HRESULT：磁碟空間不足 (0x80070070)",
          L"問題時間：2026/12/31 10:20:30", L"資料期次：42", L"產品版本與建置識別：1.2.3（abcdef0）",
          L"Windows 版本：Windows 11（組建 26100）", L"選窗：", L"筆數：12", L"序列缺漏：3",
          L"診斷檔名：doctor-report-x.zip", L"大小：4096 bytes", L"SHA-256：x"}) {
        const auto found = summary.find(label, at);
        CHECK(found != std::wstring::npos);
        at = found;
    }
    CHECK(summary.find(L'\\') == std::wstring::npos);
    // 沒有 HRESULT 時不顯示括號。
    auto facts = sample_facts();
    facts.result_code = 0;
    CHECK(win32::to_wide(build_local_report_summary(facts)).find(L"(0x") == std::wstring::npos);
    // 錯誤說明可帶入三種；沒有帶入時維持匯出儲存失敗。
    for (const auto *description :
         {kLocalReportExportFailure, kLocalReportCollectionInterrupted, kLocalReportEditFailure}) {
        facts.description = description;
        CHECK(win32::to_wide(build_local_report_summary(facts)).find(std::wstring(L"錯誤說明：") + description + L"\r\n") !=
            std::wstring::npos);
    }
    facts = sample_facts();
    CHECK(facts.description == kLocalReportExportFailure);
    // 超過 16 KiB 不產生摘要。
    facts.reason.assign(kLocalReportMaximumSummaryBytes, L'x');
    CHECK(build_local_report_summary(facts).empty());
    return 0;
}

int test_report_zip_has_exactly_two_entries() {
    const std::string doctor_zip = files::make_zip({{"a", "1"}, {"b", "2"}, {"c", std::string("\0\xff", 2)}});
    const auto sha = *sha256_hex(doctor_zip);
    const auto name = local_report_archive_name(sha);
    CHECK(name == "doctor-report-" + sha + ".zip");
    const auto summary = build_local_report_summary(sample_facts());
    const auto report = make_local_report_zip(summary, name, doctor_zip);
    CHECK(!report.empty());
    std::map<std::string, std::string> entries;
    CHECK(read_local_report_zip(report, &entries));
    CHECK(entries.size() == 2);
    CHECK(entries.at("summary.txt") == summary);
    CHECK(entries.at("doctor/" + name) == doctor_zip);
    CHECK(sha256_hex(entries.at("doctor/" + name)) == std::optional<std::string>(sha));
    // Doctor 匯出本身仍須至少三項；回報的兩項 ZIP 不能冒充。
    std::map<std::string, std::string> doctor_entries;
    CHECK(!files::read_zip(report, &doctor_entries));
    CHECK(files::read_zip(doctor_zip, &doctor_entries));
    // 三項的 ZIP 不是回報。
    CHECK(!read_local_report_zip(doctor_zip, &entries));
    // 缺摘要或缺診斷檔時不產生回報。
    CHECK(make_local_report_zip("", name, doctor_zip).empty());
    CHECK(make_local_report_zip(summary, name, "").empty());
    CHECK(make_local_report_zip(std::string(kLocalReportMaximumSummaryBytes + 1, 'x'), name, doctor_zip).empty());
    return 0;
}

constexpr TestCase kTests[] = {
    {"sha256-known-vectors", test_sha256_known_vectors},
    {"summary-has-fixed-fields-in-order", test_summary_has_fixed_fields_in_order},
    {"report-zip-has-exactly-two-entries", test_report_zip_has_exactly_two_entries},
};

} // namespace

int main() { return run_tests(kTests); }
