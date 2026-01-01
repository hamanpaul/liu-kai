// 以同一使用者的一般完整性等級（非提升、medium）執行命令並等待結束。
// Doctor 收集程式只接受這種身分，而 GitHub 代管執行機的預設身分是提升的管理員。
#include <windows.h>
#include <sddl.h>
#include <aclapi.h>
#include <cstdio>
#include <string>
#include <vector>

static int fail(const char* what) {
    std::printf("medium %s error=%lu\n", what, GetLastError());
    return 250;
}

int wmain(int argc, wchar_t** argv) {
    std::wstring command;
    for (int i = 1; i < argc; ++i) command += std::wstring(i > 1 ? L" " : L"") + argv[i];
    HANDLE own, token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &own)) return fail("open");
    if (!CreateRestrictedToken(own, LUA_TOKEN, 0, nullptr, 0, nullptr, 0, nullptr, &token)) return fail("restrict");
    PSID medium;
    if (!ConvertStringSidToSidW(L"S-1-16-8192", &medium)) return fail("sid");
    TOKEN_MANDATORY_LABEL label{{medium, SE_GROUP_INTEGRITY}};
    if (!SetTokenInformation(token, TokenIntegrityLevel, &label, sizeof(label) + GetLengthSid(medium)))
        return fail("label");
    DWORD size = 0;
    GetTokenInformation(own, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> user(size);
    if (!GetTokenInformation(own, TokenUser, user.data(), size, &size)) return fail("user");
    PSID sid = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
    TOKEN_OWNER owner{sid};
    if (!SetTokenInformation(token, TokenOwner, &owner, sizeof(owner))) return fail("owner");
    PSID system;
    if (!ConvertStringSidToSidW(L"S-1-5-18", &system)) return fail("system sid");
    EXPLICIT_ACCESSW access[2]{};
    for (int i = 0; i < 2; ++i) {
        access[i].grfAccessPermissions = GENERIC_ALL;
        access[i].grfAccessMode = SET_ACCESS;
        access[i].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access[i].Trustee.ptstrName = static_cast<LPWSTR>(i ? system : sid);
    }
    TOKEN_DEFAULT_DACL dacl{};
    if (SetEntriesInAclW(2, access, nullptr, &dacl.DefaultDacl)) return fail("acl");
    if (!SetTokenInformation(token, TokenDefaultDacl, &dacl, sizeof(dacl))) return fail("dacl");
    STARTUPINFOW start{sizeof(start)};
    PROCESS_INFORMATION process;
    if (!CreateProcessAsUserW(token, nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start,
                              &process))
        return fail("create");
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 251;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    return static_cast<int>(code);
}
