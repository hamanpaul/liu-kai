#define WIN32_LEAN_AND_MEAN
#define BOSHIAMY_DOCTOR_HOST_TESTING 1
#include <windows.h>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wparentheses"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wreorder"
#pragma GCC diagnostic ignored "-Wclass-memaccess"
#endif
#include "../doctor_host.hpp"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include "../analysis_host.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace boshiamy::analysis;
using namespace boshiamy::doctor;

namespace {

constexpr DWORD kHostTimeoutMs = 5000;
const DoctorBuildMetadata kBuild{
    "0.1.0-analysis-host-test",
    "0123456789abcdef0123456789abcdef01234567",
};

class OwnedTempDirectory {
public:
    OwnedTempDirectory(std::string_view name) {
        path_ = fs::weakly_canonical(
                fs::temp_directory_path()) /
            (L"liu-kai-analysis-host-" +
             std::to_wstring(
                 static_cast<unsigned long>(
                     GetCurrentProcessId())) +
             L"-" + std::to_wstring(GetTickCount64()) +
             L"-" +
             std::wstring(name.begin(), name.end()));
        if (!fs::create_directories(path_)) {
            throw std::runtime_error(
                "Cannot create analysis host test directory");
        }
    }

    ~OwnedTempDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

class TemporaryRegistryKey {
public:
    TemporaryRegistryKey() {
        path_ =
            L"Software\\LiuKaiAnalysisHostTests\\" +
            std::to_wstring(
                static_cast<unsigned long>(
                    GetCurrentProcessId())) +
            L"-" + std::to_wstring(GetTickCount64()) +
            L"-" + std::to_wstring(counter());
        HKEY key = nullptr;
        const LSTATUS created =
            RegCreateKeyExW(
                HKEY_CURRENT_USER,
                path_.c_str(),
                0,
                nullptr,
                REG_OPTION_NON_VOLATILE,
                KEY_READ | KEY_WRITE,
                nullptr,
                &key,
                nullptr);
        if (key) RegCloseKey(key);
        if (created != ERROR_SUCCESS) {
            throw std::runtime_error(
                "Cannot create synthetic registry key");
        }
    }

    ~TemporaryRegistryKey() {
        if (value_write_denied_) {
            restore_value_write();
        }
        RegDeleteTreeW(
            HKEY_CURRENT_USER, path_.c_str());
    }

    const std::wstring& path() const noexcept {
        return path_;
    }

    bool has(const std::wstring& name) const {
        HKEY key = nullptr;
        if (RegOpenKeyExW(
                HKEY_CURRENT_USER,
                path_.c_str(),
                0,
                KEY_QUERY_VALUE,
                &key) != ERROR_SUCCESS) {
            return false;
        }
        const LSTATUS result =
            RegQueryValueExW(
                key,
                name.c_str(),
                nullptr,
                nullptr,
                nullptr,
                nullptr);
        RegCloseKey(key);
        return result == ERROR_SUCCESS;
    }

    bool deny_value_write() {
        if (!set_owner_dacl(0x60001UL)) return false;
        value_write_denied_ = true;
        return true;
    }

    bool restore_value_write() {
        if (!set_owner_dacl(0xf003fUL)) return false;
        value_write_denied_ = false;
        return true;
    }

private:
    static std::uint64_t counter() {
        static volatile LONG64 value = 0;
        return static_cast<std::uint64_t>(
            InterlockedIncrement64(&value));
    }

    bool set_owner_dacl(DWORD mask) const {
        std::wstring user_sid;
        if (!boshiamy::doctor::detail::own_user_sid(
                &user_sid)) {
            return false;
        }
        wchar_t access[24]{};
        const int access_length =
            std::swprintf(
                access,
                std::size(access),
                L"0x%lx",
                static_cast<unsigned long>(mask));
        if (access_length <= 0) return false;
        const std::wstring sddl =
            L"D:P(A;;" +
            std::wstring(
                access,
                static_cast<std::size_t>(
                    access_length)) +
            L";;;" + user_sid + L")";
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(),
                SDDL_REVISION_1,
                &descriptor,
                nullptr)) {
            return false;
        }
        HKEY key = nullptr;
        const LSTATUS opened =
            RegOpenKeyExW(
                HKEY_CURRENT_USER,
                path_.c_str(),
                0,
                READ_CONTROL | WRITE_DAC,
                &key);
        const LSTATUS changed =
            opened == ERROR_SUCCESS
                ? RegSetKeySecurity(
                    key,
                    DACL_SECURITY_INFORMATION,
                    descriptor)
                : opened;
        if (key) RegCloseKey(key);
        LocalFree(descriptor);
        return changed == ERROR_SUCCESS;
    }

    std::wstring path_;
    bool value_write_denied_ = false;
};

class ChildProcess {
public:
    ChildProcess(
        const fs::path& executable,
        const std::wstring& arguments) {
        std::wstring command =
            L"\"" + executable.wstring() +
            L"\" " + arguments;
        std::vector<wchar_t> mutable_command(
            command.begin(), command.end());
        mutable_command.push_back(L'\0');
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_HIDE;
        created_ = CreateProcessW(
            executable.c_str(),
            mutable_command.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NEW_PROCESS_GROUP,
            nullptr,
            nullptr,
            &startup,
            &process_) != FALSE;
    }

    ~ChildProcess() {
        if (created_ && process_.hProcess) {
            DWORD exit = 0;
            if (!GetExitCodeProcess(
                    process_.hProcess, &exit) ||
                exit == STILL_ACTIVE) {
                TerminateProcess(
                    process_.hProcess,
                    0xfeedc0deUL);
                WaitForSingleObject(
                    process_.hProcess, 3000);
            }
        }
        if (process_.hThread) {
            CloseHandle(process_.hThread);
        }
        if (process_.hProcess) {
            CloseHandle(process_.hProcess);
        }
    }

    bool created() const noexcept { return created_; }
    DWORD pid() const noexcept {
        return created_ ? process_.dwProcessId : 0;
    }

    bool running() const {
        DWORD exit = 0;
        return created_ &&
            GetExitCodeProcess(
                process_.hProcess, &exit) &&
            exit == STILL_ACTIVE;
    }

    bool wait(DWORD timeout) const {
        return created_ &&
            WaitForSingleObject(
                process_.hProcess, timeout) ==
                WAIT_OBJECT_0;
    }

    DWORD exit_code() const {
        DWORD exit = 0xffffffffUL;
        if (created_) {
            GetExitCodeProcess(
                process_.hProcess, &exit);
        }
        return exit;
    }

    bool terminate() {
        return created_ &&
            TerminateProcess(
                process_.hProcess,
                0xfeedcafeUL) != FALSE &&
            WaitForSingleObject(
                process_.hProcess,
                3'000) == WAIT_OBJECT_0;
    }

private:
    bool created_ = false;
    PROCESS_INFORMATION process_{};
};

class OwnedFileLock {
public:
    explicit OwnedFileLock(const fs::path& path)
        : file_(CreateFileW(
            path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr)) {}

    OwnedFileLock(const OwnedFileLock&) = delete;
    OwnedFileLock& operator=(
        const OwnedFileLock&) = delete;

    ~OwnedFileLock() {
        if (file_ &&
            file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
        }
    }

    bool valid() const noexcept {
        return file_ &&
            file_ != INVALID_HANDLE_VALUE;
    }

    void release() noexcept {
        if (file_ &&
            file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
        }
        file_ = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
};

fs::path self_executable() {
    wchar_t buffer[32768]{};
    const DWORD length =
        GetModuleFileNameW(
            nullptr,
            buffer,
            static_cast<DWORD>(
                std::size(buffer)));
    if (length == 0 ||
        length >= std::size(buffer)) {
        throw std::runtime_error(
            "Cannot resolve test executable");
    }
    return fs::path(
        std::wstring(buffer, length));
}

std::wstring quote(
    const std::wstring& value) {
    return L"\"" + value + L"\"";
}

bool write_text(
    const fs::path& path,
    const std::string& text) {
    std::ofstream output(
        path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(
        text.data(),
        static_cast<std::streamsize>(
            text.size()));
    return static_cast<bool>(output);
}

std::string read_text(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

bool wait_file(const fs::path& path) {
    const auto deadline =
        GetTickCount64() + kHostTimeoutMs;
    do {
        std::error_code ignored;
        if (fs::exists(path, ignored)) {
            return true;
        }
        Sleep(20);
    } while (GetTickCount64() < deadline);
    return false;
}

bool directory_has_regular_file(
    const fs::path& path) {
    std::error_code error;
    if (!fs::exists(path, error)) return false;
    fs::directory_iterator current(path, error);
    const fs::directory_iterator end;
    while (!error && current != end) {
        if (current->is_regular_file(error) &&
            !error) {
            return true;
        }
        current.increment(error);
    }
    return false;
}

doctor_host_test::Options host_options(
    const OwnedTempDirectory& temporary,
    const TemporaryRegistryKey& registry) {
    doctor_host_test::Options options;
    options.root =
        temporary.path() / "doctor";
    options.build = kBuild;
    options.settings_exe_path =
        self_executable();
    options.run_key_path = registry.path();
    options.idle_timeout_ms = 30'000;
    options.endpoint_scope =
        L"analysis-host-" +
        std::to_wstring(
            static_cast<unsigned long>(
                GetCurrentProcessId())) +
        L"-" + std::to_wstring(
            GetTickCount64());
    return options;
}

std::wstring owner_arguments(
    const doctor_host_test::Options& options) {
    std::wstring result =
        L"--analysis-test-owner " +
        quote(options.root.wstring()) +
        L" " +
        quote(options.run_key_path) +
        L" " +
        quote(options.endpoint_scope) +
        L" " +
        std::to_wstring(
            options.idle_timeout_ms);
    for (const auto& producer :
            options.producer_attachments) {
        result +=
            L" " +
            std::to_wstring(producer.process_id) +
            L" " +
            std::to_wstring(
                static_cast<unsigned long long>(
                    producer.process_creation));
    }
    return result;
}

AnalysisHostRequest analysis_command(
    AnalysisHostCommand command) {
    AnalysisHostRequest result;
    result.command = command;
    return result;
}

AnalysisHostClientResult analysis_send(
    const doctor_host_test::Options& options,
    const AnalysisHostRequest& request,
    bool auto_start = false) {
    return doctor_host_test::analysis_request(
        options,
        request,
        kHostTimeoutMs,
        auto_start);
}

bool analysis_ack(
    const AnalysisHostClientResult& result) {
    return result.failure ==
            AnalysisHostClientFailure::None &&
        result.reply.outcome ==
            AnalysisControlOutcome::Ack &&
        result.reply.failure ==
            AnalysisStoreFailure::None;
}

bool wait_analysis_owner(
    const doctor_host_test::Options& options) {
    const auto deadline =
        GetTickCount64() + kHostTimeoutMs;
    AnalysisHostClientResult last{};
    do {
        last = analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Status));
        if (analysis_ack(last)) {
            return true;
        }
        Sleep(20);
    } while (GetTickCount64() < deadline);
    std::cerr
        << "analysis endpoint failure="
        << static_cast<std::uint32_t>(
            last.failure)
        << " platform="
        << last.platform_result_code
        << " protocol="
        << static_cast<std::uint32_t>(
            last.reply.protocol_failure)
        << " store="
        << static_cast<std::uint32_t>(
            last.reply.failure)
        << '\n';
    return false;
}

doctor_host_test::Options options_from_owner_args(
    char** argv) {
    doctor_host_test::Options result;
    result.root = fs::path(argv[2]);
    result.run_key_path =
        std::wstring(
            argv[3], argv[3] + std::strlen(argv[3]));
    result.endpoint_scope =
        std::wstring(
            argv[4], argv[4] + std::strlen(argv[4]));
    result.settings_exe_path =
        self_executable();
    result.build = kBuild;
    result.idle_timeout_ms =
        static_cast<std::uint32_t>(
            std::stoul(argv[5]));
    return result;
}

static int owner_helper(int argc, char** argv) {
    if (argc < 6) return 2;
    auto options = options_from_owner_args(argv);
    for (int index = 6;
            index + 1 < argc;
            index += 2) {
        options.producer_attachments.push_back(
            DoctorHostTestProducer{
                static_cast<DWORD>(
                    std::strtoul(
                        argv[index],
                        nullptr,
                        10)),
                std::strtoull(
                    argv[index + 1],
                    nullptr,
                    10),
            });
    }
    return doctor_host_test::run_once(options);
}

static int producer_helper(int argc, char** argv) {
    if (argc != 4) return 2;
    const fs::path ready = argv[2];
    const std::string code = argv[3];
    AnalysisProducer producer;
    if (!producer.ensure()) {
        CHECK(write_text(
            ready,
            "NOT_COVERED_REAL_QUALIFICATION " +
            std::to_string(
                static_cast<long long>(
                    producer.last_hr()))));
        return 77;
    }
    ScopeObservation scope{};
    scope.context_available = true;
    scope.query_result = S_OK;
    scope.token_count = 1;
    scope.tokens[0] = ScopeToken::Default;
    CHECK(producer.publish_scope(scope));
    CHECK(producer.publish_focus(true));
    CHECK(write_text(
        ready,
        std::to_string(
            static_cast<unsigned long long>(
                producer.process_creation()))));
    const auto deadline =
        GetTickCount64() + kHostTimeoutMs;
    do {
        const auto capture =
            producer.capture();
        if (capture.valid()) {
            CHECK(producer.offer(
                    capture,
                    ObservationKey{
                        ObservationKind::NO_MATCH,
                        ObservationReason::
                            NO_MATCH_AT_CONFIRMATION,
                        CodeKind::LIU,
                        Language::TRADITIONAL,
                        code,
                        std::nullopt,
                    }) ==
                AnalysisWriteResult::Written);
            Sleep(INFINITE);
        }
        Sleep(10);
    } while (GetTickCount64() < deadline);
    return 78;
}

static int prepare_client_helper(
    int argc,
    char** argv) {
    if (argc != 7) return 2;
    auto options =
        options_from_owner_args(argv);
    const fs::path ready = argv[6];
    const auto prepared =
        doctor_host_test::analysis_request(
            options,
            AnalysisHostRequest{
                AnalysisHostCommand::Prepare,
                0,
                {},
                PairCategory::UNKNOWN,
                {},
                {},
                {},
            },
            kHostTimeoutMs,
            false);
    if (!analysis_ack(prepared)) {
        return 3;
    }
    CHECK(write_text(
        ready, "prepared\n"));
    Sleep(INFINITE);
    return 4;
}

static int test_analysis_only_lifecycle_and_maintenance() {
    OwnedTempDirectory temporary("lifecycle");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    if (!wait_analysis_owner(options)) {
        std::cerr
            << "owner running="
            << (owner.running() ? 1 : 0)
            << " exit="
            << owner.exit_code()
            << '\n';
        return 1;
    }

    const auto enabled = analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable));
    CHECK(analysis_ack(enabled));
    CHECK(enabled.reply.status.enabled);
    CHECK(enabled.reply.status.collecting);
    CHECK(registry.has(
        kDoctorHostRunValueName));

    const auto doctor_status =
        doctor_host_test::request(
            options,
            DoctorHostRequest{
                DoctorHostCommand::Status,
                {},
                {},
                {},
            },
            kHostTimeoutMs,
            false);
    CHECK(doctor_status.failure ==
        DoctorHostClientFailure::None);
    CHECK(!doctor_status.reply.status.enabled);
    CHECK(owner.running());

    const auto doctor_disabled =
        doctor_host_test::request(
            options,
            DoctorHostRequest{
                DoctorHostCommand::Disable,
                {},
                {},
                {},
            },
            kHostTimeoutMs,
            false);
    CHECK(doctor_disabled.failure ==
        DoctorHostClientFailure::None);
    CHECK(doctor_disabled.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(owner.running());
    CHECK(registry.has(
        kDoctorHostRunValueName));

    const auto stopped =
        doctor_host_test::maintenance_request(
            options,
            DoctorHostMaintenanceAction::StopForUpgrade,
            kHostTimeoutMs);
    CHECK(stopped.failure ==
        DoctorHostClientFailure::None);
    CHECK(stopped.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(owner.wait(kHostTimeoutMs));
    CHECK(!registry.has(
        kDoctorHostRunValueName));

    const auto resumed =
        doctor_host_test::maintenance_request(
            options,
            DoctorHostMaintenanceAction::ResumeAfterUpgrade,
            kHostTimeoutMs);
    CHECK(resumed.failure ==
        DoctorHostClientFailure::None);
    CHECK(resumed.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(registry.has(
        kDoctorHostRunValueName));
    CHECK(wait_analysis_owner(options));
    const auto resumed_status = analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Status));
    CHECK(analysis_ack(resumed_status));
    CHECK(resumed_status.reply.status.enabled);

    const auto disabled = analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable));
    CHECK(analysis_ack(disabled));
    CHECK(!disabled.reply.status.enabled);
    CHECK(!disabled.reply.status.collecting);
    CHECK(!registry.has(
        kDoctorHostRunValueName));
    return 0;
}

static bool decode_preview(
    const std::string& bytes,
    AnalysisSnapshot* snapshot) {
    if (!snapshot || bytes.empty()) return false;
    try {
        *snapshot =
            AnalysisCodec::decode(bytes);
        return true;
    } catch (...) {
        return false;
    }
}

static int test_two_real_producers_share_one_store() {
    OwnedTempDirectory temporary("merge");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    const fs::path first_ready =
        temporary.path() / "producer-first.ready";
    const fs::path second_ready =
        temporary.path() / "producer-second.ready";
    ChildProcess first(
        self_executable(),
        L"--analysis-test-producer " +
            quote(first_ready.wstring()) +
            L" \"synthetic-code-first\"");
    ChildProcess second(
        self_executable(),
        L"--analysis-test-producer " +
            quote(second_ready.wstring()) +
            L" \"synthetic-code-second\"");
    CHECK(first.created() && second.created());
    CHECK(wait_file(first_ready));
    CHECK(wait_file(second_ready));
    const auto first_marker =
        read_text(first_ready);
    const auto second_marker =
        read_text(second_ready);
    if (first_marker.rfind(
            "NOT_COVERED_REAL_QUALIFICATION", 0) ==
                0 ||
        second_marker.rfind(
            "NOT_COVERED_REAL_QUALIFICATION", 0) ==
                0) {
        std::cout
            << "analysis_host_tests"
               "[real-two-producer]"
               "=NOT_COVERED_REAL_QUALIFICATION\n";
        return 0;
    }
    const auto first_creation =
        std::strtoull(
            first_marker.c_str(), nullptr, 10);
    const auto second_creation =
        std::strtoull(
            second_marker.c_str(), nullptr, 10);
    CHECK(first_creation != 0);
    CHECK(second_creation != 0);
    options.producer_attachments.push_back(
        DoctorHostTestProducer{
            first.pid(), first_creation});
    options.producer_attachments.push_back(
        DoctorHostTestProducer{
            second.pid(), second_creation});

    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));
    const auto enabled = analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable));
    CHECK(analysis_ack(enabled));

    bool merged = false;
    AnalysisSnapshot snapshot;
    const auto deadline =
        GetTickCount64() + kHostTimeoutMs * 2;
    do {
        Sleep(300);
        const auto prepared = analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
        if (prepared.reply.outcome ==
                AnalysisControlOutcome::Ack) {
            auto preview =
                analysis_command(
                    AnalysisHostCommand::Preview);
            preview.snapshot =
                prepared.reply.snapshot;
            const auto bytes = analysis_send(
                options, preview);
            CHECK(analysis_ack(bytes));
            CHECK(decode_preview(
                bytes.reply.preview_tsv,
                &snapshot));
            merged =
                snapshot.observations.size() >= 2;
            auto cancel =
                analysis_command(
                    AnalysisHostCommand::Cancel);
            cancel.snapshot =
                prepared.reply.snapshot;
            CHECK(analysis_ack(
                analysis_send(
                    options, cancel)));
        }
    } while (!merged &&
        GetTickCount64() < deadline);
    CHECK(merged);
    CHECK(std::any_of(
        snapshot.observations.begin(),
        snapshot.observations.end(),
        [](const EngineObservation& value) {
            return value.key.code_snapshot &&
                *value.key.code_snapshot ==
                    "synthetic-code-first";
        }));
    CHECK(std::any_of(
        snapshot.observations.begin(),
        snapshot.observations.end(),
        [](const EngineObservation& value) {
            return value.key.code_snapshot &&
                *value.key.code_snapshot ==
                    "synthetic-code-second";
        }));

    const auto doctor_records =
        options.root / "records";
    CHECK(!directory_has_regular_file(
        doctor_records));
    const auto disabled = analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable));
    CHECK(analysis_ack(disabled));
    CHECK(owner.wait(kHostTimeoutMs));
    return 0;
}

static int test_manual_save_cancel_is_typed_and_bounded() {
    OwnedTempDirectory temporary("controls");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable))));

    auto confirm =
        analysis_command(
            AnalysisHostCommand::ConfirmPair);
    confirm.generation = 1;
    confirm.pair = PairKey{
        "synthetic-wrong",
        "synthetic-correct",
    };
    const auto confirmed =
        analysis_send(options, confirm);
    CHECK(analysis_ack(confirmed));

    const auto prepared =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(analysis_ack(prepared));
    const auto busy =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(busy.failure ==
        AnalysisHostClientFailure::None);
    CHECK(busy.reply.outcome ==
        AnalysisControlOutcome::Busy);
    auto save =
        analysis_command(
            AnalysisHostCommand::Save);
    save.snapshot = prepared.reply.snapshot;
    save.destination =
        (temporary.path() /
            "fixed.tsv").wstring();
    CHECK(analysis_ack(
        analysis_send(options, save)));
    CHECK(read_text(save.destination)
        .find("synthetic-wrong") !=
        std::string::npos);
    CHECK(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable))
        .reply.failure ==
            AnalysisStoreFailure::None);
    CHECK(owner.wait(kHostTimeoutMs));
    return 0;
}

static int test_independent_on_off_switches() {
    OwnedTempDirectory temporary("switches");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));

    const auto doctor_enabled =
        doctor_host_test::request(
            options,
            DoctorHostRequest{
                DoctorHostCommand::Enable,
                {},
                {},
                {},
            },
            kHostTimeoutMs,
            false);
    CHECK(doctor_enabled.failure ==
        DoctorHostClientFailure::None);
    CHECK(doctor_enabled.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(owner.running());

    auto rejected =
        analysis_command(
            AnalysisHostCommand::ConfirmPair);
    rejected.generation = 1;
    rejected.pair = PairKey{
        "independent-synthetic-wrong",
        "independent-synthetic-right",
    };
    const auto disabled_rejection =
        analysis_send(options, rejected);
    CHECK(disabled_rejection.failure ==
        AnalysisHostClientFailure::None);
    CHECK(disabled_rejection.reply.outcome ==
        AnalysisControlOutcome::Failure);
    CHECK(disabled_rejection.reply.failure ==
        AnalysisStoreFailure::Disabled);

    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable))));
    const auto accepted =
        analysis_send(options, rejected);
    CHECK(analysis_ack(accepted));

    const auto doctor_disabled =
        doctor_host_test::request(
            options,
            DoctorHostRequest{
                DoctorHostCommand::Disable,
                {},
                {},
                {},
            },
            kHostTimeoutMs,
            false);
    CHECK(doctor_disabled.failure ==
        DoctorHostClientFailure::None);
    CHECK(doctor_disabled.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(owner.running());
    CHECK(registry.has(
        kDoctorHostRunValueName));
    const auto analysis_status =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Status));
    CHECK(analysis_ack(analysis_status));
    CHECK(analysis_status.reply.status.enabled);
    CHECK(!directory_has_regular_file(
        options.root / "records"));

    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable))));
    CHECK(!registry.has(
        kDoctorHostRunValueName));
    CHECK(owner.wait(kHostTimeoutMs));
    return 0;
}

static int test_absent_analysis_endpoint_returns_promptly() {
    OwnedTempDirectory temporary("absent-endpoint");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    constexpr DWORD timeout_ms = 2'000;
    const auto start = GetTickCount64();
    const auto result =
        doctor_host_test::analysis_request(
            options,
            analysis_command(
                AnalysisHostCommand::Status),
            timeout_ms,
            false);
    const auto elapsed =
        GetTickCount64() - start;
    CHECK(result.failure ==
        AnalysisHostClientFailure::
            EndpointUnavailable);
    CHECK(elapsed < 1'000);
    CHECK(result.platform_result_code != 0);
    return 0;
}

static int test_both_off_resume_does_not_probe_until_timeout() {
    OwnedTempDirectory temporary(
        "both-off-resume");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));

    const auto stopped =
        doctor_host_test::maintenance_request(
            options,
            DoctorHostMaintenanceAction::StopForUpgrade,
            kHostTimeoutMs);
    CHECK(stopped.failure ==
        DoctorHostClientFailure::None);
    CHECK(stopped.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(owner.wait(kHostTimeoutMs));
    CHECK(!registry.has(
        kDoctorHostRunValueName));

    constexpr DWORD resume_timeout_ms = 3'000;
    const auto start = GetTickCount64();
    const auto resumed =
        doctor_host_test::maintenance_request(
            options,
            DoctorHostMaintenanceAction::ResumeAfterUpgrade,
            resume_timeout_ms);
    const auto elapsed =
        GetTickCount64() - start;
    CHECK(resumed.failure ==
        DoctorHostClientFailure::None);
    CHECK(resumed.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(!resumed.reply.status.enabled);
    CHECK(elapsed < 2'000);
    CHECK(!registry.has(
        kDoctorHostRunValueName));
    const auto absent =
        doctor_host_test::analysis_request(
            options,
            analysis_command(
                AnalysisHostCommand::Status),
            250,
            false);
    CHECK(absent.failure ==
        AnalysisHostClientFailure::
            EndpointUnavailable);
    return 0;
}

static int test_failed_disable_and_clear_keep_owner_retryable() {
    for (const auto stop_command : {
            AnalysisHostCommand::Disable,
            AnalysisHostCommand::ClearAndDisable}) {
        OwnedTempDirectory temporary(
            stop_command ==
                    AnalysisHostCommand::Disable
                ? "failed-disable"
                : "failed-clear");
        TemporaryRegistryKey registry;
        auto options =
            host_options(temporary, registry);
        options.idle_timeout_ms = 150;
        ChildProcess owner(
            self_executable(),
            owner_arguments(options));
        CHECK(owner.created());
        CHECK(wait_analysis_owner(options));
        CHECK(analysis_ack(analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Enable))));
        const auto snapshot =
            temporary.path() /
                "analysis" /
                "snapshot.tsv";
        std::error_code ignored;
        CHECK(fs::exists(snapshot, ignored));

        OwnedFileLock lock(snapshot);
        CHECK(lock.valid());
        const auto failed =
            analysis_send(
                options,
                analysis_command(stop_command));
        CHECK(failed.failure ==
            AnalysisHostClientFailure::None);
        CHECK(failed.reply.outcome ==
            AnalysisControlOutcome::Failure);
        CHECK(failed.reply.failure !=
            AnalysisStoreFailure::None);
        CHECK(!failed.reply.status.collecting);
        CHECK(registry.has(
            kDoctorHostRunValueName));
        Sleep(500);
        CHECK(owner.running());
        const auto readable =
            analysis_send(
                options,
                analysis_command(
                    AnalysisHostCommand::Status));
        CHECK(readable.failure ==
            AnalysisHostClientFailure::None);
        CHECK(readable.reply.outcome ==
            AnalysisControlOutcome::Ack);
        CHECK(readable.reply.status.failure ==
            failed.reply.failure);
        CHECK(!readable.reply.status.collecting);
        lock.release();
        const auto retried =
            analysis_send(
                options,
                analysis_command(stop_command));
        CHECK(analysis_ack(retried));
        CHECK(!retried.reply.status.enabled);
        CHECK(!retried.reply.status.collecting);
        CHECK(!registry.has(
            kDoctorHostRunValueName));
        CHECK(owner.wait(kHostTimeoutMs));
    }
    return 0;
}

static int test_clear_run_failure_releases_snapshot_lease() {
    OwnedTempDirectory temporary(
        "clear-run-failure-lease");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    options.idle_timeout_ms = 250;
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable))));
    CHECK(registry.has(
        kDoctorHostRunValueName));

    auto confirm =
        analysis_command(
            AnalysisHostCommand::ConfirmPair);
    confirm.generation = 1;
    confirm.pair = PairKey{
        "clear-lease-wrong",
        "clear-lease-correct",
    };
    CHECK(analysis_ack(
        analysis_send(options, confirm)));
    const auto prepared =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(analysis_ack(prepared));
    CHECK(prepared.reply.snapshot.handle != 0);
    CHECK(registry.deny_value_write());

    const auto cleared =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::
                    ClearAndDisable));
    CHECK(cleared.failure ==
        AnalysisHostClientFailure::None);
    CHECK(cleared.reply.outcome ==
        AnalysisControlOutcome::Failure);
    CHECK(cleared.reply.failure ==
        AnalysisStoreFailure::PermissionDenied);
    CHECK(!cleared.reply.status.enabled);
    CHECK(!cleared.reply.status.collecting);
    CHECK(registry.has(
        kDoctorHostRunValueName));

    AnalysisSnapshot persisted;
    const auto snapshot_path =
        options.root.parent_path() /
        "analysis" /
        "snapshot.tsv";
    CHECK(decode_preview(
        read_text(snapshot_path),
        &persisted));
    CHECK(persisted.pairs.empty());
    CHECK(persisted.observations.empty());
    CHECK(!persisted.control.enabled);
    Sleep(600);
    CHECK(owner.running());

    CHECK(registry.restore_value_write());
    const auto stopped =
        doctor_host_test::maintenance_request(
            options,
            DoctorHostMaintenanceAction::
                StopForUpgrade,
            kHostTimeoutMs);
    CHECK(stopped.failure ==
        DoctorHostClientFailure::None);
    CHECK(stopped.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(owner.wait(kHostTimeoutMs));
    CHECK(!registry.has(
        kDoctorHostRunValueName));
    return 0;
}

static int test_detached_snapshot_survives_disable_and_idle() {
    OwnedTempDirectory temporary(
        "snapshot-idle");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    options.idle_timeout_ms = 100;
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable))));
    const auto prepared =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(analysis_ack(prepared));
    CHECK(prepared.reply.snapshot.handle != 0);
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable))));
    Sleep(500);
    CHECK(owner.running());
    CHECK(!registry.has(
        kDoctorHostRunValueName));

    auto preview =
        analysis_command(
            AnalysisHostCommand::Preview);
    preview.snapshot = prepared.reply.snapshot;
    const auto fixed =
        analysis_send(options, preview);
    CHECK(analysis_ack(fixed));
    CHECK(!fixed.reply.preview_tsv.empty());

    auto save =
        analysis_command(
            AnalysisHostCommand::Save);
    save.snapshot = prepared.reply.snapshot;
    save.destination =
        (temporary.path() /
            "detached-after-disable.tsv")
            .wstring();
    CHECK(analysis_ack(
        analysis_send(options, save)));
    CHECK(read_text(save.destination) ==
        fixed.reply.preview_tsv);
    CHECK(owner.wait(kHostTimeoutMs));
    return 0;
}

static int test_orphaned_snapshot_is_cancelled() {
    OwnedTempDirectory temporary(
        "orphan-snapshot");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable))));

    const fs::path ready =
        temporary.path() /
            "orphan-prepare-ready.txt";
    ChildProcess client(
        self_executable(),
        L"--analysis-test-prepare-client " +
            quote(options.root.wstring()) +
        L" " +
            quote(options.run_key_path) +
        L" " +
            quote(options.endpoint_scope) +
        L" " +
            std::to_wstring(
                options.idle_timeout_ms) +
        L" " +
            quote(ready.wstring()));
    CHECK(client.created());
    CHECK(wait_file(ready));
    CHECK(client.running());

    const auto busy =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(busy.failure ==
        AnalysisHostClientFailure::None);
    CHECK(busy.reply.outcome ==
        AnalysisControlOutcome::Busy);
    CHECK(client.terminate());

    bool recovered = false;
    AnalysisControllerSnapshot recovered_snapshot{};
    const auto deadline =
        GetTickCount64() + kHostTimeoutMs;
    do {
        const auto retry =
            analysis_send(
                options,
                analysis_command(
                    AnalysisHostCommand::Prepare));
        if (analysis_ack(retry)) {
            recovered = true;
            recovered_snapshot =
                retry.reply.snapshot;
            break;
        }
        CHECK(retry.failure ==
            AnalysisHostClientFailure::None);
        CHECK(retry.reply.outcome ==
            AnalysisControlOutcome::Busy);
        Sleep(25);
    } while (GetTickCount64() < deadline);
    CHECK(recovered);
    auto cancel =
        analysis_command(
            AnalysisHostCommand::Cancel);
    cancel.snapshot = recovered_snapshot;
    CHECK(analysis_ack(
        analysis_send(options, cancel)));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable))));
    CHECK(owner.wait(kHostTimeoutMs));
    return 0;
}

static int test_maintenance_cancels_analysis_snapshot() {
    OwnedTempDirectory temporary(
        "maintenance-snapshot");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable))));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Prepare))));

    const auto stopped =
        doctor_host_test::maintenance_request(
            options,
            DoctorHostMaintenanceAction::StopForUpgrade,
            kHostTimeoutMs);
    CHECK(stopped.failure ==
        DoctorHostClientFailure::None);
    CHECK(stopped.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(owner.wait(kHostTimeoutMs));
    CHECK(!registry.has(
        kDoctorHostRunValueName));

    const auto resumed =
        doctor_host_test::maintenance_request(
            options,
            DoctorHostMaintenanceAction::ResumeAfterUpgrade,
            kHostTimeoutMs);
    CHECK(resumed.failure ==
        DoctorHostClientFailure::None);
    CHECK(resumed.reply.failure ==
        DoctorStoreFailure::None);
    CHECK(wait_analysis_owner(options));
    const auto prepared =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(analysis_ack(prepared));
    auto cancel =
        analysis_command(
            AnalysisHostCommand::Cancel);
    cancel.snapshot = prepared.reply.snapshot;
    CHECK(analysis_ack(
        analysis_send(options, cancel)));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable))));
    return 0;
}

static int test_control_interleavings_preserve_run_state() {
    for (int iteration = 0;
            iteration != 4;
            ++iteration) {
        OwnedTempDirectory temporary(
            "controls-race-" +
            std::to_string(iteration));
        TemporaryRegistryKey registry;
        auto options =
            host_options(temporary, registry);
        ChildProcess owner(
            self_executable(),
            owner_arguments(options));
        CHECK(owner.created());
        CHECK(wait_analysis_owner(options));
        CHECK(doctor_host_test::request(
            options,
            DoctorHostRequest{
                DoctorHostCommand::Enable,
                {},
                {},
                {},
            },
            kHostTimeoutMs,
            false).reply.failure ==
                DoctorStoreFailure::None);

        DoctorHostClientResult doctor_result{};
        AnalysisHostClientResult analysis_result{};
        HANDLE start =
            CreateEventW(
                nullptr, TRUE, FALSE, nullptr);
        CHECK(start);
        std::thread doctor_thread([&] {
            WaitForSingleObject(
                start, INFINITE);
            doctor_result =
                doctor_host_test::request(
                    options,
                    DoctorHostRequest{
                        DoctorHostCommand::Disable,
                        {},
                        {},
                        {},
                    },
                    kHostTimeoutMs,
                    false);
        });
        std::thread analysis_thread([&] {
            WaitForSingleObject(
                start, INFINITE);
            analysis_result =
                analysis_send(
                    options,
                    analysis_command(
                        AnalysisHostCommand::Enable));
        });
        CHECK(SetEvent(start));
        doctor_thread.join();
        analysis_thread.join();
        CloseHandle(start);
        CHECK(doctor_result.failure ==
            DoctorHostClientFailure::None);
        CHECK(doctor_result.reply.failure ==
            DoctorStoreFailure::None);
        if (analysis_result.failure ==
                AnalysisHostClientFailure::None &&
            analysis_result.reply.outcome ==
                AnalysisControlOutcome::Ack) {
            CHECK(registry.has(
                kDoctorHostRunValueName));
            const auto status =
                analysis_send(
                    options,
                    analysis_command(
                        AnalysisHostCommand::Status));
            CHECK(analysis_ack(status));
            CHECK(status.reply.status.enabled);
            CHECK(analysis_ack(analysis_send(
                options,
                analysis_command(
                    AnalysisHostCommand::Disable))));
        } else {
            CHECK(!registry.has(
                kDoctorHostRunValueName));
        }
        owner.wait(kHostTimeoutMs);
    }
    return 0;
}

static int test_maintenance_enable_interleaving_has_no_stale_run() {
    for (int iteration = 0;
            iteration != 4;
            ++iteration) {
        OwnedTempDirectory temporary(
            "maintenance-race-" +
            std::to_string(iteration));
        TemporaryRegistryKey registry;
        auto options =
            host_options(temporary, registry);
        ChildProcess owner(
            self_executable(),
            owner_arguments(options));
        CHECK(owner.created());
        CHECK(wait_analysis_owner(options));

        DoctorHostClientResult maintenance_result{};
        AnalysisHostClientResult analysis_result{};
        HANDLE start =
            CreateEventW(
                nullptr, TRUE, FALSE, nullptr);
        CHECK(start);
        std::thread maintenance_thread([&] {
            WaitForSingleObject(
                start, INFINITE);
            maintenance_result =
                doctor_host_test::maintenance_request(
                    options,
                    DoctorHostMaintenanceAction::
                        StopForUpgrade,
                    kHostTimeoutMs);
        });
        std::thread analysis_thread([&] {
            WaitForSingleObject(
                start, INFINITE);
            analysis_result =
                analysis_send(
                    options,
                    analysis_command(
                        AnalysisHostCommand::Enable));
        });
        CHECK(SetEvent(start));
        maintenance_thread.join();
        analysis_thread.join();
        CloseHandle(start);
        CHECK(maintenance_result.failure ==
            DoctorHostClientFailure::None);
        CHECK(maintenance_result.reply.failure ==
            DoctorStoreFailure::None);
        CHECK(owner.wait(kHostTimeoutMs));
        CHECK(!registry.has(
            kDoctorHostRunValueName));

        const bool analysis_acknowledged =
            analysis_result.failure ==
                AnalysisHostClientFailure::None &&
            analysis_result.reply.outcome ==
                AnalysisControlOutcome::Ack;
        const auto resumed =
            doctor_host_test::maintenance_request(
                options,
                DoctorHostMaintenanceAction::
                    ResumeAfterUpgrade,
                kHostTimeoutMs);
        CHECK(resumed.failure ==
            DoctorHostClientFailure::None);
        CHECK(resumed.reply.failure ==
            DoctorStoreFailure::None);
        if (analysis_acknowledged) {
            CHECK(registry.has(
                kDoctorHostRunValueName));
            CHECK(wait_analysis_owner(options));
            CHECK(analysis_ack(analysis_send(
                options,
                analysis_command(
                    AnalysisHostCommand::Disable))));
        } else {
            CHECK(!registry.has(
                kDoctorHostRunValueName));
            const auto absent =
                doctor_host_test::analysis_request(
                    options,
                    analysis_command(
                        AnalysisHostCommand::Status),
                    250,
                    false);
            CHECK(absent.failure ==
                AnalysisHostClientFailure::
                    EndpointUnavailable);
        }
    }
    return 0;
}

static int test_clear_releases_snapshot_lifetime() {
    OwnedTempDirectory temporary(
        "clear-snapshot");
    TemporaryRegistryKey registry;
    auto options =
        host_options(temporary, registry);
    ChildProcess owner(
        self_executable(),
        owner_arguments(options));
    CHECK(owner.created());
    CHECK(wait_analysis_owner(options));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Enable))));
    const auto prepared =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(analysis_ack(prepared));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::
                ClearAndDisable))));
    CHECK(owner.wait(kHostTimeoutMs));
    CHECK(!registry.has(
        kDoctorHostRunValueName));

    const auto reopened =
        doctor_host_test::analysis_request(
            options,
            analysis_command(
                AnalysisHostCommand::Status),
            kHostTimeoutMs,
            true);
    CHECK(analysis_ack(reopened));
    CHECK(!reopened.reply.status.enabled);
    const auto fresh =
        analysis_send(
            options,
            analysis_command(
                AnalysisHostCommand::Prepare));
    CHECK(analysis_ack(fresh));
    auto cancel =
        analysis_command(
            AnalysisHostCommand::Cancel);
    cancel.snapshot = fresh.reply.snapshot;
    CHECK(analysis_ack(
        analysis_send(options, cancel)));
    CHECK(analysis_ack(analysis_send(
        options,
        analysis_command(
            AnalysisHostCommand::Disable))));
    return 0;
}

struct TestCase {
    const char* name;
    int (*run)();
};

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2) {
        const std::string mode = argv[1];
        if (mode == "--analysis-test-owner") {
            return owner_helper(argc, argv);
        }
        if (mode == "--analysis-test-producer") {
            return producer_helper(argc, argv);
        }
        if (mode ==
            "--analysis-test-prepare-client") {
            return prepare_client_helper(
                argc, argv);
        }
        if (mode == "--doctor-once") {
            return doctor_host_test::
                run_once_from_environment();
        }
    }
    constexpr std::array<TestCase, 14> tests{{
        {"analysis-only-maintenance", test_analysis_only_lifecycle_and_maintenance},
        {"two-real-producers", test_two_real_producers_share_one_store},
        {"typed-manual-controls", test_manual_save_cancel_is_typed_and_bounded},
        {"independent-switches", test_independent_on_off_switches},
        {"absent-endpoint-prompt", test_absent_analysis_endpoint_returns_promptly},
        {"both-off-resume", test_both_off_resume_does_not_probe_until_timeout},
        {"failed-control-retryable", test_failed_disable_and_clear_keep_owner_retryable},
        {"snapshot-survives-idle", test_detached_snapshot_survives_disable_and_idle},
        {"orphan-snapshot", test_orphaned_snapshot_is_cancelled},
        {"maintenance-snapshot", test_maintenance_cancels_analysis_snapshot},
        {"control-interleavings", test_control_interleavings_preserve_run_state},
        {"maintenance-interleaving", test_maintenance_enable_interleaving_has_no_stale_run},
        {"clear-snapshot-release", test_clear_releases_snapshot_lifetime},
        {"clear-run-failure-lease", test_clear_run_failure_releases_snapshot_lease},
    }};
    const std::string selected =
        argc == 2 ? argv[1] : std::string();
    std::size_t passed = 0;
    for (const auto& test : tests) {
        if (!selected.empty() &&
            selected != test.name) {
            continue;
        }
        const int result = test.run();
        if (result != 0) return result;
        std::cout << "analysis_host_integration_tests["
            << test.name << "]=passed\n";
        ++passed;
    }
    if (passed == 0) {
        std::cerr
            << "Unknown analysis integration case: "
            << selected << '\n';
        return 2;
    }
    std::cout << "analysis_host_integration_tests="
        << passed << " passed\n";
    return 0;
}
