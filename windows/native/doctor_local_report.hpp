#ifndef BOSHIAMY_WINDOWS_DOCTOR_LOCAL_REPORT_HPP
#define BOSHIAMY_WINDOWS_DOCTOR_LOCAL_REPORT_HPP

// 本機錯誤回報（Windows）：摘要、SHA-256 與兩項 ZIP 的純函式。不做網路存取。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#include "doctor_store.hpp"

#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace boshiamy::doctor {

inline constexpr std::size_t kLocalReportMaximumSummaryBytes = 16 * 1024;
inline constexpr char kLocalReportSummaryEntry[] = "summary.txt";

inline constexpr const wchar_t kLocalReportExportFailure[] = L"匯出儲存失敗";
inline constexpr const wchar_t kLocalReportCollectionInterrupted[] = L"診斷收集中斷";
inline constexpr const wchar_t kLocalReportEditFailure[] = L"文字寫入失敗";

/** 摘要的內容；全是固定欄位，不含輸入文字、字碼、候選字、座標或任何路徑。 */
struct LocalReportFacts {
    // 錯誤說明：匯出儲存失敗、診斷收集中斷、文字寫入失敗三選一。
    std::wstring description = kLocalReportExportFailure;
    std::wstring reason;            // 失敗的原因說明。
    std::int32_t result_code = 0;   // 原因的 HRESULT；0 表示沒有。
    std::wstring issue_time;        // 問題時間（本機時間）。
    std::int64_t epoch = 0;         // 資料期次。
    std::wstring product_version;
    std::wstring build_id;
    std::wstring windows_version;
    std::wstring window;            // 選窗：匯出涵蓋的時間範圍。
    std::uint64_t record_count = 0;
    std::uint64_t sequence_gap = 0;
    std::string archive_name;       // doctor-report-<SHA-256>.zip
    std::uint64_t archive_bytes = 0;
    std::string archive_sha256;
};

/** SHA-256 的小寫十六進位字串；系統無法計算時回傳空值。 */
inline std::optional<std::string> sha256_hex(std::string_view bytes) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::optional<std::string> result;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
        if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
            bool hashed = true;
            for (std::size_t at = 0; hashed && at < bytes.size();) {
                const auto chunk = std::min<std::size_t>(bytes.size() - at, 1U << 20);
                hashed = BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data() + at)),
                                        static_cast<ULONG>(chunk), 0) >= 0;
                at += chunk;
            }
            UCHAR digest[32]{};
            if (hashed && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0) {
                static constexpr char kDigits[] = "0123456789abcdef";
                std::string text;
                for (const UCHAR byte : digest) text += {kDigits[byte >> 4], kDigits[byte & 15]};
                result = std::move(text);
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    return result;
}

inline std::string local_report_archive_name(std::string_view sha256) {
    return "doctor-report-" + std::string(sha256) + ".zip";
}

/** ZIP 內 Doctor 診斷檔的項目名稱。 */
inline std::string local_report_archive_entry(std::string_view archive_name) {
    return "doctor/" + std::string(archive_name);
}

inline std::wstring format_result_code(std::int32_t code) {
    wchar_t text[16]{};
    std::swprintf(text, std::size(text), L"0x%08X", static_cast<unsigned>(code));
    return text;
}

/** 目前系統的版本與組建號；讀不到的部分省略。 */
inline std::wstring windows_version_text() {
    const auto read = [](const wchar_t* name) {
        wchar_t value[64]{};
        DWORD size = sizeof(value) - sizeof(wchar_t);
        return RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name,
                            RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS
            ? std::wstring(value)
            : std::wstring();
    };
    std::wstring text = L"Windows";
    if (const auto display = read(L"DisplayVersion"); !display.empty()) text += L" " + display;
    if (const auto build = read(L"CurrentBuildNumber"); !build.empty()) text += L"（組建 " + build + L"）";
    return text;
}

/** 畫面預覽與 summary.txt 用同一份文字（換行一律 CRLF）。超過上限時回傳空字串。 */
inline std::string build_local_report_summary(const LocalReportFacts& facts) {
    const std::wstring reason = facts.result_code
        ? facts.reason + L" (" + format_result_code(facts.result_code) + L")"
        : facts.reason;
    std::wstring text;
    const auto line = [&text](const std::wstring& label, const std::wstring& value) {
        text += label + L"：" + value + L"\r\n";
    };
    text += L"嘸．改 本機錯誤回報\r\n";
    line(L"錯誤說明", facts.description);
    line(L"原因與 HRESULT", reason);
    line(L"問題時間", facts.issue_time);
    line(L"資料期次", std::to_wstring(facts.epoch));
    line(L"產品版本與建置識別", facts.product_version + L"（" + facts.build_id + L"）");
    line(L"Windows 版本", facts.windows_version);
    line(L"選窗", facts.window);
    line(L"筆數", std::to_wstring(facts.record_count));
    line(L"序列缺漏", std::to_wstring(facts.sequence_gap));
    line(L"診斷檔名", win32::to_wide(facts.archive_name));
    line(L"大小", std::to_wstring(facts.archive_bytes) + L" bytes");
    line(L"SHA-256", win32::to_wide(facts.archive_sha256));
    auto bytes = win32::to_utf8(text);
    return bytes.empty() || bytes.size() > kLocalReportMaximumSummaryBytes ? std::string() : bytes;
}

/** 剛好兩項：summary.txt 與原 Doctor ZIP（bytes 不變）。失敗時回傳空字串。 */
inline std::string make_local_report_zip(std::string_view summary, std::string_view archive_name,
                                         std::string_view doctor_zip) {
    if (summary.empty() || summary.size() > kLocalReportMaximumSummaryBytes || doctor_zip.empty()) return {};
    return doctor_store_detail::make_zip({{kLocalReportSummaryEntry, std::string(summary)},
                                          {local_report_archive_entry(archive_name), std::string(doctor_zip)}});
}

/** 只接受剛好兩項的回報 ZIP；用來驗證與測試。 */
inline bool read_local_report_zip(std::string_view archive, std::map<std::string, std::string>* entries) {
    entries->clear();
    return doctor_store_detail::read_zip(archive, entries, 2) && entries->size() == 2 &&
        entries->count(kLocalReportSummaryEntry) == 1;
}

} // namespace boshiamy::doctor
#endif
