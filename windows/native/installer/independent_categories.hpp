#pragma once
#include "../tsf/registration_support.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>

/** TSF 會在寫入端的行程裡快取設定檔與類別；安裝後的查驗一律由全新的子行程重新查詢。 */
namespace boshiamy::installer::independent_categories {
using namespace setup;

inline constexpr wchar_t child_argument[] = L"--liukai-internal-enum-categories";
inline constexpr wchar_t caps_argument[] = L"--liukai-internal-profile-caps";
inline constexpr wchar_t profile_argument[] = L"--liukai-internal-profile-present";
inline constexpr size_t kMaxChildCategories = 64;

// MSI custom actions run inside a Windows Installer host, not LiuKaiInstaller.
// Override per thread only after the caller has validated the helper's path
// and contents; ordinary CLI callers keep the existing self-executable path.
// Trivially destructible TLS is essential in MSI custom-action DLLs: a
// dynamically destroyed TLS string can re-enter MinGW's pthread cleanup while
// the loader is detaching the DLL.
inline thread_local const wchar_t* helper_executable_override = nullptr;
struct ScopedHelperExecutable {
    std::wstring value;
    const wchar_t* previous;
    explicit ScopedHelperExecutable(std::wstring validated)
        : value(std::move(validated)), previous(std::exchange(helper_executable_override, value.c_str())) {}
    ~ScopedHelperExecutable() { helper_executable_override = previous; }
    ScopedHelperExecutable(const ScopedHelperExecutable&) = delete;
    ScopedHelperExecutable& operator=(const ScopedHelperExecutable&) = delete;
};

inline HRESULT read_profile_present_local(bool* present) {
    if (!present) return E_POINTER;
    *present = false;
    ComPtr<ITfInputProcessorProfileMgr> manager;
    const HRESULT status = create_instance(CLSID_TF_InputProcessorProfiles, &manager);
    return status != S_OK ? status : find_profile(manager, present);
}
inline HRESULT read_profile_caps_local(DWORD* caps) {
    if (!caps) return E_POINTER;
    *caps = 0;
    ComPtr<ITfInputProcessorProfileMgr> manager;
    bool present = false;
    HRESULT status = create_instance(CLSID_TF_InputProcessorProfiles, &manager);
    // Match the normal status sequence and verify profile identity first.
    if (status == S_OK) status = find_profile(manager, &present);
    if (status != S_OK || !present) return status != S_OK ? status : S_FALSE;
    TF_INPUTPROCESSORPROFILE found{};
    status = manager->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR, kProfileLanguage, kServiceClsid, kProfileGuid,
        nullptr, &found);
    if (status != S_OK) return status;
    if (!own_profile(found)) return E_UNEXPECTED;
    *caps = found.dwCaps;
    return S_OK;
}
// Called only in a fresh child process, before it has observed or modified a
// category. TSF may retain an older category catalog inside a writer process.
inline HRESULT read_local(std::vector<GUID>* out) {
    if (!out) return E_POINTER;
    out->clear();
    ComPtr<ITfCategoryMgr> manager;
    const HRESULT status = create_instance(CLSID_TF_CategoryMgr, &manager);
    return status != S_OK ? status : read_categories(manager, kMaxChildCategories, out);
}

/** 設定檔查詢的回覆：API 的結果與一個數值。 */
struct ChildReply {
    HRESULT status;
    DWORD value;
};
/** 子行程端：把回覆寫到標準輸出；空的回覆代表查詢失敗。結束碼是協定的一部分。 */
template <class Query> int answer_parent(Query query) {
    const Apartment apartment;
    if (FAILED(apartment.status)) return 2;
    const std::string reply = query();
    return !reply.empty() && win32::write_all(GetStdHandle(STD_OUTPUT_HANDLE), reply) == ERROR_SUCCESS ? 0 : 1;
}
template <class Value> std::string wire_bytes(const Value* values, size_t count) {
    return {reinterpret_cast<const char*>(values), count * sizeof(Value)};
}
template <class Value> int answer_profile_query(HRESULT (*query)(Value*)) {
    return answer_parent([query] {
        Value value{};
        const HRESULT status = query(&value);
        const ChildReply reply{status, value};
        return wire_bytes(&reply, 1);
    });
}
inline int profile_child_main() { return answer_profile_query(read_profile_present_local); }
inline int caps_child_main() { return answer_profile_query(read_profile_caps_local); }
inline int child_main() {
    return answer_parent([] {
        std::vector<GUID> rows;
        if (read_local(&rows) != S_OK) return std::string();
        const auto count = static_cast<uint32_t>(rows.size());
        return wire_bytes(&count, 1) + wire_bytes(rows.data(), count);
    });
}

// The pipe carries at most 1028 bytes. Fail closed on process creation,
// timeout, malformed output, or enumeration error; no cached state is adopted.
inline HRESULT read_child_data(const wchar_t* argument, std::vector<BYTE>* output) {
    if (!argument || !output) return E_POINTER;
    std::wstring exe(32768, L'\0');
    if (helper_executable_override) {
        if (wcslen(helper_executable_override) >= exe.size()) return E_INVALIDARG;
        exe = helper_executable_override;
    } else {
        const DWORD length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (!length || length >= exe.size()) return win32::last_hresult(ERROR_INSUFFICIENT_BUFFER);
        exe.resize(length);
    }
    std::wstring command = L"\"" + exe + L"\" " + argument;
    Owned<HANDLE> reader, process, thread;
    {
        // 寫入端在等待前就要關閉，否則子行程結束後讀取端等不到結尾。
        Owned<HANDLE> writer;
        SECURITY_ATTRIBUTES inherited{sizeof(inherited), nullptr, TRUE};
        if (!CreatePipe(reader.put(), writer.put(), &inherited, 4096) ||
            !SetHandleInformation(reader.get(), HANDLE_FLAG_INHERIT, 0)) return win32::last_hresult();
        const auto null_io = win32::own(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr));
        if (!null_io) return win32::last_hresult();
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = startup.hStdError = null_io.get();
        startup.hStdOutput = writer.get();
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                &startup, &child)) return win32::last_hresult();
        *process.put() = child.hProcess;
        *thread.put() = child.hThread;
    }
    const DWORD waited = WaitForSingleObject(process.get(), 15000);
    if (waited != WAIT_OBJECT_0) {
        const HRESULT status = waited == WAIT_TIMEOUT ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : win32::last_hresult();
        TerminateProcess(process.get(), 1);
        WaitForSingleObject(process.get(), 1000);
        return status;
    }
    DWORD exit_code = 1;
    const BOOL got_exit = GetExitCodeProcess(process.get(), &exit_code);
    if (!got_exit || exit_code != 0) {
        std::fprintf(stderr, "Independent TSF query child failed: exit_code=%lu, exit_read=%u\n",
            static_cast<unsigned long>(exit_code), static_cast<unsigned>(got_exit));
        return got_exit ? HRESULT_FROM_WIN32(exit_code) : E_FAIL;
    }
    // 多留一個位元組，才分得出剛好滿與超過上限。
    output->resize(sizeof(uint32_t) + kMaxChildCategories * sizeof(GUID) + 1);
    DWORD total = 0, read = 0;
    while (total < output->size() && ReadFile(reader.get(), output->data() + total,
            static_cast<DWORD>(output->size() - total), &read, nullptr) && read) total += read;
    output->resize(total);
    return S_OK;
}
inline HRESULT read_fresh(std::vector<GUID>* out) {
    if (!out) return E_POINTER;
    out->clear();
    std::vector<BYTE> bytes;
    const HRESULT status = read_child_data(child_argument, &bytes);
    if (status != S_OK) return status;
    uint32_t count = 0;
    std::memcpy(&count, bytes.data(), std::min(bytes.size(), sizeof(count)));
    if (count > kMaxChildCategories || bytes.size() != sizeof(count) + count * sizeof(GUID)) return kInvalidData;
    out->resize(count);
    if (count) std::memcpy(out->data(), bytes.data() + sizeof(count), count * sizeof(GUID));
    return S_OK;
}
/** 子行程沒有正常回覆時傳回失敗；API 本身的結果放在 reply->status。 */
inline HRESULT read_child_reply(const wchar_t* argument, ChildReply* reply) {
    std::vector<BYTE> bytes;
    const HRESULT status = read_child_data(argument, &bytes);
    if (status != S_OK) return status;
    if (bytes.size() != sizeof(*reply)) return kInvalidData;
    std::memcpy(reply, bytes.data(), sizeof(*reply));
    return S_OK;
}
inline HRESULT read_profile_present_fresh(bool* present) {
    if (!present) return E_POINTER;
    *present = false;
    ChildReply reply{};
    HRESULT status = read_child_reply(profile_argument, &reply);
    if (status == S_OK) status = reply.status;
    if (status != S_OK) return status;
    if (reply.value > 1) return kInvalidData;
    *present = reply.value != 0;
    return S_OK;
}

/** 重複查詢，直到結果不再是 pending 或次數用完；out 是最後一次成功讀到的值。 */
template <class Value, class Query, class Delay, class Pending>
HRESULT poll(Query query, Delay delay, unsigned attempts, Value* out, Pending pending) {
    if (!out || !attempts) return E_INVALIDARG;
    *out = {};
    for (;;) {
        Value observed{};
        const HRESULT status = query(&observed);
        if (status == S_OK) *out = observed;
        if (!pending(status) || !--attempts) return status;
        delay();
    }
}
template <class Query, class Delay>
HRESULT retry_presence(Query query, Delay delay, bool expected, unsigned attempts, bool* present) {
    const auto mismatched = [&](HRESULT status) { return status == S_OK && *present != expected; };
    const HRESULT status = poll(query, delay, attempts, present, mismatched);
    // A mismatched observation is not evidence that the mutation settled.
    return mismatched(status) ? HRESULT_FROM_WIN32(ERROR_RETRY) : status;
}
template <class Query, class Delay>
HRESULT retry_profile_caps(Query query, Delay delay, DWORD required, unsigned attempts, DWORD* caps) {
    return poll(query, delay, attempts, caps, [&](HRESULT status) {
        return status == S_FALSE || (status == S_OK && (*caps & required) != required);
    });
}
inline HRESULT read_profile_caps_fresh(DWORD* caps, bool retry_missing = false, DWORD required = 0) {
    if (!caps) return E_POINTER;
    const auto query = [](DWORD* observed) {
        ChildReply reply{};
        const HRESULT status = read_child_reply(caps_argument, &reply);
        if (status != S_OK) return status;
        if (reply.status == S_OK) *observed = reply.value;
        else if (reply.status != S_FALSE)
            std::fprintf(stderr, "Independent TSF profile capability API returned %lu\n",
                static_cast<unsigned long>(reply.status));
        return reply.status;
    };
    return retry_profile_caps(query, [] { Sleep(250); }, required, retry_missing ? 40u : 1u, caps);
}

} // namespace boshiamy::installer::independent_categories
