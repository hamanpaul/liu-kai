#pragma once

// Test-only real process-token proof. No injectable identity/storage overloads.
#include "../analysis_store.hpp"
#include <aclapi.h>
#include <sddl.h>
#include <tlhelp32.h>
#include <userenv.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace analysis_os_test {
namespace fs = std::filesystem;
using namespace boshiamy::analysis;
constexpr int not_covered = 77;
constexpr DWORD timeout_ms = 10000;

struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE raw = nullptr) : value(raw) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

static std::string facts_json(const AnalysisIdentityFacts& f) {
    std::ostringstream s;
    s << "{\"pid\":" << f.process_id << ",\"creation\":" << f.process_creation
      << ",\"session\":" << f.session_id << ",\"integrity_rid\":" << f.integrity_rid
      << ",\"elevated\":" << (f.elevated ? "true" : "false")
      << ",\"app_container\":" << (f.app_container ? "true" : "false")
      << ",\"token_hr\":" << f.token_result_hr << ",\"user_sid\":\""
      << std::string(f.user_sid.begin(), f.user_sid.end()) << "\"}";
    return s.str();
}

static bool write_text(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
    return out.good();
}

static std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

static int finish(const fs::path& root, const std::string& mode,
                  int code, const char* stage, const AnalysisIdentityFacts& facts,
                  const std::string& details = "{}") {
    const auto outcome = code == 0 ? "PASS" : code == not_covered ? "NOT_COVERED" : "FAIL";
    const auto json = std::string("{\"schema\":\"liukai-analysis-os-proof-v1\",\"case\":\"") +
        mode + "\",\"outcome\":\"" + outcome + "\",\"stage\":\"" + stage +
        "\",\"facts\":" + facts_json(facts) + ",\"details\":" + details + "}\n";
    if (!write_text(root / "proof.json", json)) {
        std::cerr << "FAIL stage=proof-write win32=" << GetLastError() << '\n';
        return 1;
    }
    std::cout << json;
    return code;
}

static bool normal_medium(const AnalysisIdentityFacts& f) {
    return f.token_result_hr == S_OK && AnalysisIdentityPolicy::qualified(f, f);
}

static DWORD mapping_probe(const AnalysisIdentityFacts& facts) {
    SetLastError(ERROR_SUCCESS);
    Handle mapping(OpenFileMappingW(FILE_MAP_READ, FALSE,
        analysis_mapping_name(facts.process_id, facts.process_creation).c_str()));
    return mapping.value ? ERROR_ALREADY_EXISTS : GetLastError();
}

static ObservationKey synthetic_observation() {
    return {ObservationKind::NO_MATCH, ObservationReason::NO_MATCH_AT_CONFIRMATION,
        CodeKind::LIU, Language::TRADITIONAL, "os-qualification-synthetic", std::nullopt};
}

static DWORD lower_own_process() {
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_DEFAULT,
                          &token.value)) return GetLastError();
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-16-4096", &sid)) return GetLastError();
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    label.Label.Sid = sid;
    const BOOL lowered = SetTokenInformation(token.value, TokenIntegrityLevel, &label,
        static_cast<DWORD>(sizeof(label) + GetLengthSid(sid)));
    const DWORD error = lowered ? ERROR_SUCCESS : GetLastError();
    LocalFree(sid);
    return error;
}

static bool wait_file(const fs::path& path) {
    const auto deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        if (fs::is_regular_file(path)) return true;
        Sleep(10);
    }
    return false;
}

struct Clock final : AnalysisClock {
    std::int64_t wall_utc_ms() const override { return 1000; }
};

static int child_proof(const std::string& mode, const fs::path& root) {
    if (mode == "low") {
        const auto error = lower_own_process();
        if (error != ERROR_SUCCESS) return finish(root, mode, not_covered,
            "lower-token", analysis_own_identity(), "{\"win32\":" + std::to_string(error) + "}");
    }
    const auto facts = analysis_own_identity();
    const bool eligible = mode == "medium" || mode == "other-session";
    const bool target = eligible ? normal_medium(facts) :
        facts.token_result_hr == S_OK && facts.session_id != 0 &&
        ((mode == "low" && facts.integrity_rid == SECURITY_MANDATORY_LOW_RID &&
          !facts.elevated && !facts.app_container) ||
         (mode == "elevated" && facts.elevated && !facts.app_container) ||
         (mode == "appcontainer" && facts.app_container));
    if (!target) return finish(root, mode, not_covered, "target-token-not-established", facts);
    if (!write_text(root / "identity.json", facts_json(facts)))
        return finish(root, mode, 1, "identity-proof-write", facts);

    const auto before = mapping_probe(facts);
    if (before != ERROR_FILE_NOT_FOUND) return finish(root, mode, not_covered,
        "initial-mapping-absence-unobservable", facts, "{\"probe\":" + std::to_string(before) + "}");
    AnalysisProducer producer;
    const bool ensured = producer.ensure(); // Always the production OS/token overload.
    const auto ensure_hr = producer.last_hr();
    const auto key = synthetic_observation();
    if (!eligible) {
        const bool capture_valid = producer.capture().valid();
        const auto offered = producer.offer(producer.capture(), key);
        const auto after = mapping_probe(facts); // Child's own namespace, including AppContainer.
        const std::string detail = "{\"ensure\":" + std::string(ensured ? "true" : "false") +
            ",\"qualified\":" + (producer.qualified() ? "true" : "false") +
            ",\"ensure_hr\":" + std::to_string(static_cast<long>(ensure_hr)) +
            ",\"capture_valid\":" + (capture_valid ? "true" : "false") +
            ",\"offer\":" + std::to_string(static_cast<unsigned>(offered)) +
            ",\"mapping_probe\":" + std::to_string(after) + "}";
        if (ensured || producer.qualified() || ensure_hr != E_ACCESSDENIED ||
            capture_valid || offered != AnalysisWriteResult::Disabled)
            return finish(root, mode, 1, "producer-did-not-reject", facts, detail);
        return finish(root, mode, after == ERROR_FILE_NOT_FOUND ? 0 : not_covered,
            after == ERROR_FILE_NOT_FOUND ? "rejected-before-mapping" : "mapping-absence-unobservable",
            facts, detail);
    }
    if (!ensured || !producer.qualified())
        return finish(root, mode, 1, "qualified-producer-ensure", facts,
            "{\"ensure_hr\":" + std::to_string(static_cast<long>(ensure_hr)) + "}");
    boshiamy::doctor::ScopeObservation scope{};
    scope.context_available = true;
    scope.query_result = S_OK;
    scope.token_count = 1;
    scope.tokens[0] = boshiamy::doctor::ScopeToken::Default;
    if (!producer.publish_scope(scope) || !producer.publish_focus(true))
        return finish(root, mode, 1, "ordinary-focus", facts);

    AnalysisCollectorView own_collector(facts.process_id, facts.process_creation);
    if (!own_collector.open()) return finish(root, mode, 1, "own-collector-open", facts);
    if (mode == "other-session") {
        if (!write_text(root / "ready.json", facts_json(facts)) || !wait_file(root / "release"))
            return finish(root, mode, 1, "cross-session-handshake", facts);
        const auto context = producer.capture();
        const bool empty = !context.valid() &&
            producer.offer(context, key) == AnalysisWriteResult::Disabled && own_collector.queued() == 0;
        return finish(root, mode, empty ? 0 : 1, "cross-session-no-permit", facts);
    }
    if (!own_collector.publish_permit(1, true, GetTickCount64()))
        return finish(root, mode, 1, "positive-permit", facts);
    const auto context = producer.capture();
    if (!context.valid() || producer.offer(context, key) != AnalysisWriteResult::Written)
        return finish(root, mode, 1, "positive-offer", facts);
    AnalysisQueuedObservation queued{};
    ObservationKey decoded;
    if (own_collector.read(&queued, GetTickCount64()) != AnalysisReadResult::Read ||
        !decode_analysis_observation(queued, &decoded) || !(decoded == key) || own_collector.queued() != 0)
        return finish(root, mode, 1, "positive-read", facts);
    Clock clock;
    auto store = AnalysisStore::open(root / "store", clock);
    if (!store || !store->enable().ok() ||
        !store->observe(store->status().generation, decoded, 1000).ok())
        return finish(root, mode, 1, "positive-store", facts);
    const auto snapshot = store->snapshot();
    store.reset();
    auto reopened = AnalysisStore::open(root / "store", clock);
    const bool saved = snapshot.observations.size() == 1 && snapshot.observations[0].count == 1 &&
        reopened && reopened->status().failure == AnalysisStoreFailure::None &&
        reopened->snapshot() == snapshot && fs::is_regular_file(root / "store" / "snapshot.tsv");
    return finish(root, mode, saved ? 0 : 1, "positive-real-store-reopen", facts,
        "{\"accepted_observations\":1,\"cross_process_control\":false}");
}

static DWORD grant_path(const fs::path& path, PSID sid, DWORD access, DWORD inheritance) {
    PACL old_acl = nullptr, new_acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    DWORD error = GetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_acl, nullptr, &descriptor);
    if (error != ERROR_SUCCESS) return error;
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = access;
    entry.grfAccessMode = GRANT_ACCESS;
    entry.grfInheritance = inheritance;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
    entry.Trustee.ptstrName = static_cast<LPWSTR>(sid);
    error = SetEntriesInAclW(1, &entry, old_acl, &new_acl);
    if (error == ERROR_SUCCESS) error = SetNamedSecurityInfoW(
        const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
        nullptr, nullptr, new_acl, nullptr);
    if (new_acl) LocalFree(new_acl);
    LocalFree(descriptor);
    return error;
}

static DWORD low_label(const fs::path& path) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"S:(ML;OICI;NW;;;LW)",
        SDDL_REVISION_1, &descriptor, nullptr)) return GetLastError();
    PACL sacl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    DWORD error = ERROR_INVALID_SECURITY_DESCR;
    if (GetSecurityDescriptorSacl(descriptor, &present, &sacl, &defaulted) && present)
        error = SetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT,
            LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, sacl);
    LocalFree(descriptor);
    return error;
}

static fs::path self_executable() {
    std::wstring text(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, text.data(), static_cast<DWORD>(text.size()));
    if (count == 0 || count >= text.size()) return {};
    text.resize(count);
    return fs::path(text);
}

static int wait_child(PROCESS_INFORMATION& process, const fs::path& root,
                      const std::string& mode, const AnalysisIdentityFacts& launcher,
                      bool cross_session = false) {
    Handle child(process.hProcess), thread(process.hThread);
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
        &limits, sizeof(limits)) || !AssignProcessToJobObject(job.value, child.value)) {
        const auto error = GetLastError();
        TerminateProcess(child.value, 1);
        WaitForSingleObject(child.value, timeout_ms);
        return finish(root, mode, 1, "child-job", launcher,
            "{\"win32\":" + std::to_string(error) + "}");
    }
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1))
        return finish(root, mode, 1, "resume-child", launcher);
    if (cross_session) {
        if (!wait_file(root / "child" / "ready.json"))
            return finish(root, mode, 1, "cross-session-ready", launcher);
        const auto target = boshiamy::analysis::analysis_transport_detail::process_identity(process.dwProcessId);
        const bool real_target = normal_medium(target) && target.session_id != launcher.session_id &&
            AnalysisIdentityPolicy::same_sid(target.user_sid, launcher.user_sid);
        AnalysisCollectorView collector(target.process_id, target.process_creation);
        const bool rejected = real_target && !collector.open() && collector.last_hr() == E_ACCESSDENIED;
        if (!write_text(root / "child" / "release", "release\n") || !rejected)
            return finish(root, mode, 1, "cross-session-collector-rejection", launcher,
                "{\"target\":" + facts_json(target) + "}");
    }
    if (WaitForSingleObject(child.value, timeout_ms) != WAIT_OBJECT_0)
        return finish(root, mode, 1, "child-timeout", launcher);
    DWORD exit = 1;
    if (!GetExitCodeProcess(child.value, &exit)) return finish(root, mode, 1, "child-exit", launcher);
    const auto proof = read_text(root / "child" / "proof.json");
    if (proof.empty()) return finish(root, mode,
        fs::is_regular_file(root / "child" / "identity.json") ? 1 : not_covered,
        "child-proof-missing", launcher, "{\"child_exit\":" + std::to_string(exit) + "}");
    return finish(root, mode, exit == 0 ? 0 : exit == not_covered ? not_covered : 1,
        "child-completed", launcher, "{\"child_exit\":" + std::to_string(exit) + ",\"child\":" + proof + "}");
}

static int launch_appcontainer(const fs::path& root) {
    const auto launcher = analysis_own_identity();
    if (!normal_medium(launcher)) return finish(root, "appcontainer", not_covered, "launcher-not-medium", launcher);
    const auto name = L"LiuKaiAnalysisQualification-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64());
    PSID sid = nullptr;
    const HRESULT created = CreateAppContainerProfile(name.c_str(), name.c_str(),
        L"Temporary analysis token qualification fixture", nullptr, 0, &sid);
    if (FAILED(created)) return finish(root, "appcontainer", not_covered, "appcontainer-profile", launcher,
        "{\"hr\":" + std::to_string(static_cast<long>(created)) + "}");
    struct Profile {
        std::wstring name;
        PSID sid;
        fs::path root;
        ~Profile() {
            const auto result = DeleteAppContainerProfile(name.c_str());
            write_text(root / "profile-cleanup.json", "{\"delete_profile_hr\":" +
                std::to_string(static_cast<long>(result)) + "}\n");
            FreeSid(sid);
        }
    } profile{name, sid, root};
    const auto payload = root / "payload";
    const auto report = root / "child";
    fs::create_directories(payload);
    fs::create_directories(report);
    const auto executable = payload / "proof.exe";
    fs::copy_file(self_executable(), executable, fs::copy_options::none);
    DWORD error = grant_path(root, sid, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE, NO_INHERITANCE);
    if (!error) error = grant_path(payload, sid, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE,
        SUB_CONTAINERS_AND_OBJECTS_INHERIT);
    if (!error) error = grant_path(executable, sid, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE, NO_INHERITANCE);
    if (!error) error = grant_path(report, sid, FILE_ALL_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT);
    if (!error) error = low_label(report);
    if (error) return finish(root, "appcontainer", not_covered, "appcontainer-fixture-access", launcher,
        "{\"win32\":" + std::to_string(error) + "}");
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> memory(bytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
        return finish(root, "appcontainer", not_covered, "attribute-list", launcher);
    struct Attributes {
        LPPROC_THREAD_ATTRIBUTE_LIST value;
        ~Attributes() { DeleteProcThreadAttributeList(value); }
    } cleanup{attributes};
    SECURITY_CAPABILITIES capabilities{};
    capabilities.AppContainerSid = sid;
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
        &capabilities, sizeof(capabilities), nullptr, nullptr))
        return finish(root, "appcontainer", not_covered, "security-capabilities", launcher);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attributes;
    auto command = L"\"" + executable.wstring() + L"\" --os-proof appcontainer \"" + report.wstring() + L"\"";
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
        payload.c_str(), &startup.StartupInfo, &process))
        return finish(root, "appcontainer", not_covered, "appcontainer-create-process", launcher,
            "{\"win32\":" + std::to_string(GetLastError()) + "}");
    return wait_child(process, root, "appcontainer", launcher);
}

static int other_session(const fs::path& root) {
    const auto launcher = analysis_own_identity();
    if (!normal_medium(launcher)) return finish(root, "other-session", not_covered, "launcher-not-medium", launcher);
    Handle processes(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (processes.value == INVALID_HANDLE_VALUE)
        return finish(root, "other-session", not_covered, "enumerate-processes", launcher);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD candidate_count = 0, last_error = ERROR_NOT_FOUND;
    std::size_t scanned = 0;
    for (BOOL more = Process32FirstW(processes.value, &entry); more && scanned++ < 4096;
         more = Process32NextW(processes.value, &entry)) {
        const auto target = analysis_transport_detail::process_identity(entry.th32ProcessID);
        if (!normal_medium(target) || target.session_id == launcher.session_id ||
            !AnalysisIdentityPolicy::same_sid(target.user_sid, launcher.user_sid)) continue;
        ++candidate_count;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target.process_id));
        Handle token, duplicate;
        if (!process.value || !OpenProcessToken(process.value, TOKEN_QUERY | TOKEN_DUPLICATE, &token.value) ||
            !DuplicateTokenEx(token.value, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY,
                nullptr, SecurityImpersonation, TokenPrimary, &duplicate.value)) {
            last_error = GetLastError();
            continue;
        }
        fs::create_directories(root / "child");
        const auto executable = self_executable();
        auto command = L"\"" + executable.wstring() + L"\" --os-proof other-session \"" +
            (root / "child").wstring() + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        // Reuse an existing qualifying session token; never set TokenSessionId or grant privileges.
        if (!CreateProcessAsUserW(duplicate.value, executable.c_str(), command.data(), nullptr, nullptr,
            FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, root.c_str(), &startup, &child)) {
            last_error = GetLastError();
            continue;
        }
        return wait_child(child, root, "other-session", launcher, true);
    }
    return finish(root, "other-session", not_covered, "qualifying-session-token-unavailable", launcher,
        "{\"scanned\":" + std::to_string(scanned) + ",\"candidates\":" + std::to_string(candidate_count) +
        ",\"last_win32\":" + std::to_string(last_error) + "}");
}

static int run(int argc, char** argv) {
    if (argc != 4) return 2;
    const std::string action = argv[1], mode = argv[2];
    const fs::path root = fs::absolute(argv[3]);
    try {
        if (!fs::is_directory(root)) return 2; // Launcher must own and prepare all output paths.
        if (action == "--os-proof" && (mode == "medium" || mode == "low" ||
            mode == "elevated" || mode == "appcontainer" || mode == "other-session"))
            return child_proof(mode, root);
        if (action == "--os-launch" && mode == "appcontainer") return launch_appcontainer(root);
        if (action == "--os-launch" && mode == "other-session") return other_session(root);
        return 2;
    } catch (const std::exception& failure) {
        std::cerr << "FAIL stage=fixture-exception detail=" << failure.what() << '\n';
        return finish(root, mode, 1, "fixture-exception", analysis_own_identity());
    }
}
} // namespace analysis_os_test
