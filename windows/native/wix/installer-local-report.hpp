#ifndef LIUKAI_WINDOWS_INSTALLER_LOCAL_REPORT_HPP
#define LIUKAI_WINDOWS_INSTALLER_LOCAL_REPORT_HPP

// 安裝失敗的本機回報：詢問、打包、寫出 ZIP。完全不連網，也不會自行上傳。
//
// 這個標頭在安裝程式程序內的 BAFunctions DLL 使用，所以刻意不引用 doctor_store.hpp
// （相依 win32.hpp、Doctor 事件等，與安裝程式無關）；ZIP、SHA-256 與原子寫入各自寫最小版本，
// 系統 DLL 只多用 bcrypt 與 comdlg32。
//
// 引用前必須先引入 WiX 官方的 BootstrapperApplicationTypes.h 與 IBootstrapperEngine.h。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace liukai::installer::report {

inline constexpr std::uint64_t kMaximumLogBytes = 32ULL * 1024 * 1024;
inline constexpr wchar_t kBundleLogVariable[] = L"WixBundleLog";
inline constexpr wchar_t kMsiLogVariable[] = L"WixBundleLog_LiuKaiMsi";
inline constexpr wchar_t kActionVariable[] = L"WixBundleAction";
inline constexpr wchar_t kVersionVariable[] = L"WixBundleVersion";

/** 一個記錄檔的快照：詢問時顯示的大小、SHA-256 與打包的位元組都來自同一份資料。 */
struct LogSnapshot {
    std::wstring variable;   // 來源 Burn 變數。
    std::wstring name;       // 檔名（不含資料夾）。
    bool present = false;
    std::string bytes;
    std::string sha256;
    std::string entry;       // ZIP 內路徑（UTF-8）。
};

struct Facts {
    HRESULT status = S_OK;
    std::wstring action;
    std::wstring product_version;
    std::wstring issue_time;
    std::wstring windows_version;
    std::vector<LogSnapshot> logs;
};

/** 詢問與選檔的介面；正式版用系統對話框，測試換成假的。 */
class Ui {
public:
    virtual ~Ui() = default;
    /** 列出將打包的內容並詢問；是才回傳 true。 */
    virtual bool ConfirmReport(const std::wstring& text) = 0;
    /** 由使用者選 ZIP 的存放位置；取消回傳 false。 */
    virtual bool PickPath(std::wstring* path) = 0;
    /** 單純告知（成功或無法繼續）。 */
    virtual void Tell(const std::wstring& text, bool error) = 0;
    /** 寫入失敗後詢問是否另選位置重試。 */
    virtual bool ConfirmRetry(const std::wstring& reason) = 0;
};

/** 可替換的 Burn 變數讀取；正式版包裝 IBootstrapperEngine。 */
class Variables {
public:
    virtual ~Variables() = default;
    /** 讀不到或不存在回傳 false。 */
    virtual bool Get(const wchar_t* name, std::wstring* value) = 0;
};

/** 不是失敗的結果：使用者自行取消與需要重新啟動。 */
inline bool IsFailure(HRESULT status) noexcept {
    if (SUCCEEDED(status)) return false;
    constexpr HRESULT kCancelled = HRESULT_FROM_WIN32(ERROR_INSTALL_USEREXIT);
    constexpr HRESULT kRebootRequired = HRESULT_FROM_WIN32(ERROR_SUCCESS_REBOOT_REQUIRED);
    constexpr HRESULT kRebootInitiated = HRESULT_FROM_WIN32(ERROR_SUCCESS_REBOOT_INITIATED);
    // 原始的 3010、1641 是正值，上面的 SUCCEEDED 已排除。
    return status != kCancelled && status != kRebootRequired && status != kRebootInitiated;
}

inline const wchar_t* ActionText(BOOTSTRAPPER_ACTION action) noexcept {
    switch (action) {
    case BOOTSTRAPPER_ACTION_INSTALL: return L"安裝";
    case BOOTSTRAPPER_ACTION_MODIFY: return L"修改";
    case BOOTSTRAPPER_ACTION_REPAIR: return L"修復";
    case BOOTSTRAPPER_ACTION_UNINSTALL: return L"解除安裝";
    default: return nullptr;
    }
}

inline std::string ToUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                                         nullptr);
    if (size <= 0) return {};
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), size, nullptr,
                            nullptr) != size)
        return {};
    return bytes;
}

inline std::string Sha256Hex(const std::string& bytes) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string text;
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
                for (const UCHAR byte : digest) text += {kDigits[byte >> 4], kDigits[byte & 15]};
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    return text;
}

inline std::wstring Hex(HRESULT value) {
    wchar_t text[16]{};
    std::swprintf(text, std::size(text), L"0x%08lX", static_cast<unsigned long>(value));
    return text;
}

inline std::wstring BaseName(const std::wstring& path) {
    const auto at = path.find_last_of(L"\\/");
    return at == std::wstring::npos ? path : path.substr(at + 1);
}

inline std::wstring WindowsVersionText() {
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

inline std::wstring LocalTimeText() {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t text[32]{};
    std::swprintf(text, std::size(text), L"%04u-%02u-%02u %02u:%02u:%02u", time.wYear, time.wMonth, time.wDay,
                  time.wHour, time.wMinute, time.wSecond);
    return text;
}

enum class ReadOutcome { Missing, Read, Failed, TooLarge };

/** 允許 Burn 仍開著檔案（共用讀寫刪除）；累計超過上限時停止，不截斷。 */
inline ReadOutcome ReadLog(const std::wstring& path, std::uint64_t* budget, std::string* bytes, DWORD* error) {
    bytes->clear();
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        *error = GetLastError();
        return *error == ERROR_FILE_NOT_FOUND || *error == ERROR_PATH_NOT_FOUND ? ReadOutcome::Missing
                                                                                  : ReadOutcome::Failed;
    }
    ReadOutcome outcome = ReadOutcome::Read;
    std::vector<char> chunk(64 * 1024);
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(file, chunk.data(), static_cast<DWORD>(chunk.size()), &got, nullptr)) {
            *error = GetLastError();
            outcome = ReadOutcome::Failed;
            break;
        }
        if (got == 0) break;
        if (got > *budget) {
            outcome = ReadOutcome::TooLarge;
            break;
        }
        *budget -= got;
        bytes->append(chunk.data(), got);
    }
    CloseHandle(file);
    return outcome;
}

/** 螢幕與 summary.txt 共用的欄位；螢幕版不含 SHA-256、時間與 Windows 版本。 */
inline std::wstring FieldLines(const Facts& facts, bool full) {
    std::wstring text;
    const auto line = [&text](const std::wstring& label, const std::wstring& value) {
        text += label + L"：" + value + L"\r\n";
    };
    line(L"錯誤碼", Hex(facts.status));
    line(L"動作", facts.action);
    line(L"產品版本", facts.product_version);
    for (std::size_t at = 0; at < facts.logs.size(); ++at) {
        const auto& log = facts.logs[at];
        const std::wstring label = L"記錄檔 " + std::to_wstring(at + 1);
        if (!log.present) {
            line(label, L"沒有（這個階段沒有執行到，或未產生記錄檔）");
            continue;
        }
        std::wstring value = log.name + L"（" + std::to_wstring(log.bytes.size()) + L" bytes）";
        if (full) value += L"，SHA-256 " + std::wstring(log.sha256.begin(), log.sha256.end());
        line(label, value);
    }
    if (full) {
        line(L"時間", facts.issue_time);
        line(L"Windows 版本", facts.windows_version);
    }
    return text;
}

inline std::wstring ScreenText(const Facts& facts) {
    return L"安裝未能完成。是否把這次的安裝記錄存成一個本機回報檔（ZIP）？\r\n\r\n" + FieldLines(facts, false) +
        L"\r\n安裝記錄可能含有帳號名稱與資料夾路徑；只會存到你選的位置，不會上傳。\r\n"
        L"選「否」不會寫入任何檔案，原記錄檔照舊保留。";
}

/** summary.txt：UTF-8、CRLF。 */
inline std::string SummaryBytes(const Facts& facts) {
    return ToUtf8(L"嘸．改 安裝記錄本機回報\r\n" + FieldLines(facts, true));
}

// ---- ZIP（只用「存放」，不壓縮） ----

inline std::uint32_t Crc32(const std::string& bytes) noexcept {
    static const auto table = [] {
        std::vector<std::uint32_t> values(256);
        for (std::uint32_t at = 0; at < 256; ++at) {
            std::uint32_t crc = at;
            for (int bit = 0; bit < 8; ++bit) crc = crc & 1 ? 0xEDB88320U ^ (crc >> 1) : crc >> 1;
            values[at] = crc;
        }
        return values;
    }();
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char byte : bytes) crc = table[(crc ^ static_cast<unsigned char>(byte)) & 0xFFU] ^ (crc >> 8);
    return ~crc;
}

inline void Put16(std::string* out, std::uint16_t value) {
    out->push_back(static_cast<char>(value & 0xFF));
    out->push_back(static_cast<char>(value >> 8));
}

inline void Put32(std::string* out, std::uint32_t value) {
    Put16(out, static_cast<std::uint16_t>(value & 0xFFFF));
    Put16(out, static_cast<std::uint16_t>(value >> 16));
}

struct ZipItem {
    std::string name;
    const std::string* bytes;
};

/** 失敗（大小超過 32 位元、名稱過長）回傳空字串。 */
inline std::string MakeZip(const std::vector<ZipItem>& items) {
    std::string archive;
    std::string directory;
    for (const auto& item : items) {
        if (item.name.size() > 0xFFFF || item.bytes->size() > 0xFFFFFFFFULL || archive.size() > 0xFFFFFFFFULL)
            return {};
        const auto crc = Crc32(*item.bytes);
        const auto size = static_cast<std::uint32_t>(item.bytes->size());
        const auto offset = static_cast<std::uint32_t>(archive.size());
        // 時間固定為 1980-01-01 00:00，相同內容得到相同位元組；旗標 0x0800 表示名稱是 UTF-8。
        Put32(&archive, 0x04034B50U);
        Put16(&archive, 20);
        Put16(&archive, 0x0800);
        Put16(&archive, 0);
        Put16(&archive, 0);
        Put16(&archive, 0x0021);
        Put32(&archive, crc);
        Put32(&archive, size);
        Put32(&archive, size);
        Put16(&archive, static_cast<std::uint16_t>(item.name.size()));
        Put16(&archive, 0);
        archive += item.name;
        archive += *item.bytes;
        Put32(&directory, 0x02014B50U);
        Put16(&directory, 20);
        Put16(&directory, 20);
        Put16(&directory, 0x0800);
        Put16(&directory, 0);
        Put16(&directory, 0);
        Put16(&directory, 0x0021);
        Put32(&directory, crc);
        Put32(&directory, size);
        Put32(&directory, size);
        Put16(&directory, static_cast<std::uint16_t>(item.name.size()));
        Put16(&directory, 0);
        Put16(&directory, 0);
        Put16(&directory, 0);
        Put16(&directory, 0);
        Put32(&directory, 0);
        Put32(&directory, offset);
        directory += item.name;
    }
    if (archive.size() + directory.size() + 22 > 0xFFFFFFFFULL || items.size() > 0xFFFF) return {};
    const auto central_offset = static_cast<std::uint32_t>(archive.size());
    archive += directory;
    Put32(&archive, 0x06054B50U);
    Put16(&archive, 0);
    Put16(&archive, 0);
    Put16(&archive, static_cast<std::uint16_t>(items.size()));
    Put16(&archive, static_cast<std::uint16_t>(items.size()));
    Put32(&archive, static_cast<std::uint32_t>(directory.size()));
    Put32(&archive, central_offset);
    Put16(&archive, 0);
    return archive;
}

/** 先寫同資料夾的暫存檔再換名；任何一步失敗都刪掉暫存檔，不留半成品。成功回傳 ERROR_SUCCESS。 */
inline DWORD WriteFileAtomic(const std::wstring& path, const std::string& bytes) {
    static LONG sequence = 0;
    const std::wstring stage = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(InterlockedIncrement(&sequence)) + L".tmp";
    const HANDLE file = CreateFileW(stage.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD error = ERROR_SUCCESS;
    for (std::size_t at = 0; error == ERROR_SUCCESS && at < bytes.size();) {
        DWORD wrote = 0;
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - at, 1U << 20));
        if (!WriteFile(file, bytes.data() + at, chunk, &wrote, nullptr) || wrote == 0)
            error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
        at += wrote;
    }
    if (error == ERROR_SUCCESS && !FlushFileBuffers(file)) error = GetLastError();
    if (!CloseHandle(file) && error == ERROR_SUCCESS) error = GetLastError();
    if (error == ERROR_SUCCESS &&
        !MoveFileExW(stage.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        error = GetLastError();
    if (error != ERROR_SUCCESS) DeleteFileW(stage.c_str());
    return error;
}

inline std::wstring ErrorText(DWORD error) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                            FORMAT_MESSAGE_IGNORE_INSERTS,
                                        nullptr, error, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text = length && buffer ? std::wstring(buffer, length) : std::wstring();
    if (buffer) LocalFree(buffer);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) text.pop_back();
    return (text.empty() ? std::wstring(L"未知錯誤") : text) + L"（Win32 " + std::to_wstring(error) + L"）";
}

/** 收集記錄檔快照。回傳 false 表示已告知使用者並停止（過大或讀取失敗）。 */
inline bool Collect(Variables* variables, Ui* ui, Facts* facts) {
    std::uint64_t budget = kMaximumLogBytes;
    for (const wchar_t* variable : {kBundleLogVariable, kMsiLogVariable}) {
        LogSnapshot log;
        log.variable = variable;
        std::wstring path;
        if (variables->Get(variable, &path) && !path.empty()) {
            DWORD error = ERROR_SUCCESS;
            switch (ReadLog(path, &budget, &log.bytes, &error)) {
            case ReadOutcome::Read:
                log.present = true;
                log.name = BaseName(path);
                log.sha256 = Sha256Hex(log.bytes);
                if (log.sha256.empty()) {
                    ui->Tell(L"無法計算記錄檔的 SHA-256，未建立回報。原記錄檔保留在原處：\r\n" + path, true);
                    return false;
                }
                break;
            case ReadOutcome::Missing: break;
            case ReadOutcome::TooLarge:
                ui->Tell(L"安裝記錄合計超過 32 MiB 的上限，為避免只存一部分，未建立回報。\r\n"
                         L"原記錄檔保留在原處：\r\n" + path,
                         true);
                return false;
            case ReadOutcome::Failed:
                ui->Tell(L"無法讀取安裝記錄，未建立回報：" + ErrorText(error) + L"\r\n原記錄檔：\r\n" + path, true);
                return false;
            }
        }
        facts->logs.push_back(std::move(log));
    }
    return true;
}

/** 詢問、選位置、寫出；寫入失敗時可另選位置重試。所有例外都在呼叫端攔下。 */
inline void Run(Facts facts, Variables* variables, Ui* ui) {
    if (!Collect(variables, ui, &facts)) return;
    if (!ui->ConfirmReport(ScreenText(facts))) return;

    std::vector<std::pair<std::string, std::string>> owned;
    const std::string summary = SummaryBytes(facts);
    owned.emplace_back("summary.txt", summary);
    for (auto& log : facts.logs) {
        if (!log.present) continue;
        log.entry = "logs/" + ToUtf8(log.name);
        // 兩個記錄檔同名時加上來源變數，避免 ZIP 內重複項目。
        for (const auto& item : owned)
            if (item.first == log.entry) log.entry = "logs/" + ToUtf8(log.variable) + "-" + ToUtf8(log.name);
        owned.emplace_back(log.entry, log.bytes);
    }
    std::vector<ZipItem> items;
    for (const auto& item : owned) items.push_back({item.first, &item.second});
    const std::string archive = summary.empty() ? std::string() : MakeZip(items);
    if (archive.empty()) {
        ui->Tell(L"無法組出回報檔，未建立回報。原記錄檔保留在原處。", true);
        return;
    }
    for (;;) {
        std::wstring path;
        if (!ui->PickPath(&path) || path.empty()) return;
        const DWORD error = WriteFileAtomic(path, archive);
        if (error == ERROR_SUCCESS) {
            ui->Tell(L"已存成本機回報：\r\n" + path + L"\r\n內容沒有上傳到任何地方。", false);
            return;
        }
        if (!ui->ConfirmRetry(L"無法寫入回報檔：" + ErrorText(error) + L"\r\n沒有留下任何檔案。是否另選位置重試？"))
            return;
    }
}

/**
 * OnApplyComplete 的處理。只有完整介面、真正失敗的安裝／修改／修復／解除安裝才會詢問；
 * 不論回報流程出什麼錯，都不影響呼叫端的回傳值、重新啟動要求與安裝保護。
 */
inline void HandleApplyComplete(HRESULT status, BOOTSTRAPPER_ACTION action, BOOTSTRAPPER_DISPLAY display,
                                const std::wstring& product_version, Variables* variables, Ui* ui) noexcept {
    try {
        if (display != BOOTSTRAPPER_DISPLAY_FULL || !IsFailure(status)) return;
        // 維護頁讓使用者在啟動後才選修復或解除安裝，command 的動作可能已過時；
        // 以規劃時設定的 WixBundleAction 為準，讀不到或不是已知動作才退回建立時的動作。
        std::wstring planned;
        if (variables && variables->Get(kActionVariable, &planned) && !planned.empty() && planned.size() <= 3 &&
            planned.find_first_not_of(L"0123456789") == std::wstring::npos) {
            const auto candidate = static_cast<BOOTSTRAPPER_ACTION>(std::stoi(planned));
            if (ActionText(candidate)) action = candidate;
        }
        const wchar_t* action_text = ActionText(action);
        if (!action_text) return;
        Facts facts;
        facts.status = status;
        facts.action = action_text;
        facts.product_version = product_version.empty() ? L"未知" : product_version;
        facts.issue_time = LocalTimeText();
        facts.windows_version = WindowsVersionText();
        Run(std::move(facts), variables, ui);
    } catch (...) {
    }
}

// ---- 正式版的介面 ----

class SystemUi final : public Ui {
public:
    bool ConfirmReport(const std::wstring& text) override {
        return MessageBoxW(nullptr, text.c_str(), L"嘸．改安裝程式",
                           MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
    }
    bool PickPath(std::wstring* path) override {
        std::vector<wchar_t> buffer(32768, L'\0');
        std::wstring name = L"liukai-installer-report-" + LocalTimeText() + L".zip";
        for (auto& ch : name)
            if (ch == L':' || ch == L' ') ch = ch == L':' ? L'-' : L'_';
        std::copy(name.begin(), name.end(), buffer.begin());
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.lpstrFilter = L"ZIP 檔 (*.zip)\0*.zip\0\0";
        dialog.lpstrFile = buffer.data();
        dialog.nMaxFile = static_cast<DWORD>(buffer.size());
        dialog.lpstrDefExt = L"zip";
        dialog.lpstrTitle = L"儲存安裝記錄回報";
        dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
        if (!GetSaveFileNameW(&dialog) || !buffer[0]) return false;
        *path = buffer.data();
        return true;
    }
    void Tell(const std::wstring& text, bool error) override {
        MessageBoxW(nullptr, text.c_str(), L"嘸．改安裝程式",
                    MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION) | MB_SETFOREGROUND);
    }
    bool ConfirmRetry(const std::wstring& reason) override {
        return MessageBoxW(nullptr, reason.c_str(), L"嘸．改安裝程式",
                           MB_YESNO | MB_ICONERROR | MB_SETFOREGROUND) == IDYES;
    }
};

class EngineVariables final : public Variables {
public:
    explicit EngineVariables(IBootstrapperEngine* engine) noexcept : engine_(engine) {}
    bool Get(const wchar_t* name, std::wstring* value) override {
        value->clear();
        if (!engine_) return false;
        std::vector<wchar_t> buffer(512);
        for (int attempt = 0; attempt < 2; ++attempt) {
            SIZE_T size = buffer.size();
            const HRESULT hr = engine_->GetVariableString(name, buffer.data(), &size);
            if (hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA) && size >= buffer.size()) {
                buffer.assign(size + 1, L'\0');
                continue;
            }
            if (FAILED(hr)) break;
            buffer.back() = L'\0';
            *value = buffer.data();
            return true;
        }
        // 版本型變數在部分引擎版本需用 GetVariableVersion。
        buffer.assign(512, L'\0');
        SIZE_T size = buffer.size();
        if (FAILED(engine_->GetVariableVersion(name, buffer.data(), &size))) return false;
        buffer.back() = L'\0';
        *value = buffer.data();
        return true;
    }

private:
    IBootstrapperEngine* engine_;
};

} // namespace liukai::installer::report
#endif
