#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>
#include "../tsf/doctor_transport.hpp"
#include "../doctor_runtime.hpp"
using namespace boshiamy::doctor;
namespace {
struct HandleGuard {
    HANDLE value = nullptr;
    ~HandleGuard() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
static void fail(const char *message, HRESULT hr = S_OK) {
    std::cerr << "  " << message;
    if (FAILED(hr))
        std::cerr << " hr=0x" << std::hex << static_cast<std::uint32_t>(hr) << std::dec;
    std::cerr << '\n';
}
static HRESULT own_user_sid(std::vector<unsigned char> *sid) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return detail::hresult_from_last_error();
    HandleGuard close_token{token};
    return detail::token_sid_copy(token, sid);
}
static bool same_sid(const std::vector<unsigned char> &copy, PSID sid) {
    return !copy.empty() && sid && IsValidSid(sid) &&
        EqualSid(const_cast<unsigned char *>(copy.data()), sid);
}
static bool unchanged_mapping_dacl(PSECURITY_DESCRIPTOR descriptor,
    const std::vector<unsigned char> &user_sid) {
    wchar_t *user_text_raw = nullptr;
    if (!ConvertSidToStringSidW(
            const_cast<unsigned char *>(user_sid.data()), &user_text_raw) ||
        !user_text_raw) {
        fail("cannot stringify TokenUser", detail::hresult_from_last_error());
        return false;
    }
    const std::wstring user_text(user_text_raw);
    LocalFree(user_text_raw);
    std::wstring package_text;
    detail::own_app_container_sid(&package_text);
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorControl(descriptor, &control, &revision) ||
        (control & SE_DACL_PROTECTED) == 0 ||
        !GetSecurityDescriptorDacl(descriptor, &present, &dacl, &defaulted) ||
        !present || !dacl) {
        fail("mapping DACL is not present and protected");
        return false;
    }
    const DWORD expected_aces = package_text.empty() ? 1 : 2;
    bool exact = dacl->AceCount == expected_aces && !defaulted;
    unsigned user_aces = 0, package_aces = 0;
    for (DWORD index = 0; index < dacl->AceCount; ++index) {
        void *raw = nullptr;
        if (!GetAce(dacl, index, &raw) || !raw) {
            exact = false;
            continue;
        }
        const auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(raw);
        wchar_t *principal_raw = nullptr;
        if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
            ace->Header.AceFlags != 0 ||
            !ConvertSidToStringSidW(
                const_cast<DWORD *>(&ace->SidStart), &principal_raw) ||
            !principal_raw) {
            exact = false;
            continue;
        }
        const std::wstring principal(principal_raw);
        LocalFree(principal_raw);
        if (principal == user_text &&
            ace->Mask == (FILE_MAP_READ | FILE_MAP_WRITE)) {
            ++user_aces;
        } else if (!package_text.empty() && principal == package_text &&
            ace->Mask == (FILE_MAP_READ | FILE_MAP_WRITE | READ_CONTROL)) {
            ++package_aces;
        } else {
            exact = false;
        }
    }
    exact = exact && user_aces == 1 &&
        package_aces == (package_text.empty() ? 0U : 1U);
    if (!exact) fail("mapping DACL changed from the exact user/package grant");
    return exact;
}
static bool descriptor_owner_and_dacl_contract() {
    auto security = UserSecurity::create_mapping();
    if (FAILED(security.result)) {
        fail("UserSecurity::create_mapping failed", security.result);
        return false;
    }
    std::vector<unsigned char> user_sid;
    const HRESULT sid_hr = own_user_sid(&user_sid);
    if (FAILED(sid_hr)) {
        fail("TokenUser capture failed", sid_hr);
        return false;
    }
    bool ok = true;
    PSID owner = nullptr;
    BOOL owner_defaulted = FALSE;
    if (!GetSecurityDescriptorOwner(security.descriptor, &owner, &owner_defaulted)) {
        fail("GetSecurityDescriptorOwner failed",
            detail::hresult_from_last_error());
        ok = false;
    } else if (!owner) {
        fail("mapping descriptor has no explicit owner");
        ok = false;
    } else if (owner_defaulted || !same_sid(user_sid, owner)) {
        fail("mapping descriptor owner is not explicit TokenUser");
        ok = false;
    }
    const bool dacl_ok = unchanged_mapping_dacl(security.descriptor, user_sid);
    return ok && dacl_ok;
}
static bool created_mapping_owner_contract() {
    std::vector<unsigned char> user_sid;
    const HRESULT sid_hr = own_user_sid(&user_sid);
    if (FAILED(sid_hr)) {
        fail("TokenUser capture failed", sid_hr);
        return false;
    }
    auto security = UserSecurity::create_mapping();
    if (FAILED(security.result)) {
        fail("UserSecurity::create_mapping failed", security.result);
        return false;
    }
    const std::wstring name = L"Local\\LiuKaiDoctorOwnerContract-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    SetLastError(ERROR_SUCCESS);
    HANDLE raw_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE,
        &security.attributes, PAGE_READWRITE, 0, 4096, name.c_str());
    const DWORD create_error = GetLastError();
    HandleGuard mapping{raw_mapping};
    if (!raw_mapping) {
        fail("CreateFileMappingW failed", detail::hresult_from_last_error());
        return false;
    }
    if (create_error == ERROR_ALREADY_EXISTS) {
        fail("unique contract mapping unexpectedly already existed");
        return false;
    }
    std::vector<unsigned char> owner_sid;
    const HRESULT owner_hr =
        detail::kernel_object_owner_sid(raw_mapping, &owner_sid);
    if (FAILED(owner_hr)) {
        fail("actual mapping owner readback failed", owner_hr);
        return false;
    }
    if (!same_sid(user_sid, owner_sid.data())) {
        fail("actual mapping owner is not TokenUser");
        return false;
    }
    return true;
}
static bool producer_and_collector_contract() {
    ProcessProducer producer;
    if (!producer.ensure()) {
        fail("ProcessProducer::ensure failed", producer.last_hr());
        return false;
    }
    const auto producer_id = producer.producer_id();
    const auto creation = producer.process_creation();
    bool ok = true;
    if (!producer.ensure()) {
        fail("repeat ProcessProducer::ensure failed", producer.last_hr());
        ok = false;
    }
    if (producer.producer_id() != producer_id ||
        producer.process_creation() != creation) {
        fail("repeat ensure changed producer identity");
        ok = false;
    }
    ProcessCollectorView collector(GetCurrentProcessId(), creation);
    if (!collector.open()) {
        fail("ProcessCollectorView::open failed", collector.last_hr());
        ok = false;
    }
    return ok;
}
static bool mutex_descriptor_owner_and_dacl_contract() {
    auto security = UserSecurity::create_mutex();
    if (FAILED(security.result)) {
        fail("UserSecurity::create_mutex failed", security.result);
        return false;
    }
    std::vector<unsigned char> user_sid;
    const HRESULT sid_hr = own_user_sid(&user_sid);
    if (FAILED(sid_hr)) {
        fail("TokenUser capture failed", sid_hr);
        return false;
    }
    bool ok = true;
    PSID owner = nullptr;
    BOOL owner_defaulted = FALSE;
    if (!GetSecurityDescriptorOwner(security.descriptor, &owner, &owner_defaulted)) {
        fail("GetSecurityDescriptorOwner failed", detail::hresult_from_last_error());
        ok = false;
    } else if (!owner) {
        fail("mutex descriptor has no explicit owner");
        ok = false;
    } else if (owner_defaulted || !same_sid(user_sid, owner)) {
        fail("mutex descriptor owner is not explicit TokenUser");
        ok = false;
    }
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    BOOL present = FALSE, dacl_defaulted = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorControl(security.descriptor, &control, &revision) ||
        (control & SE_DACL_PROTECTED) == 0 ||
        !GetSecurityDescriptorDacl(security.descriptor, &present, &dacl, &dacl_defaulted) ||
        !present || !dacl || dacl_defaulted || dacl->AceCount != 1) {
        fail("mutex DACL is not protected with exactly one ACE");
        ok = false;
    } else {
        void *raw = nullptr;
        if (!GetAce(dacl, 0, &raw) || !raw) {
            fail("mutex DACL ACE read failed");
            ok = false;
        } else {
            const auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(raw);
            if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
                ace->Header.AceFlags != 0 || ace->Mask != 0x1f0001 ||
                !same_sid(user_sid, const_cast<DWORD *>(&ace->SidStart))) {
                fail("mutex DACL grant changed from exact owner-only access");
                ok = false;
            }
        }
    }
    return ok;
}
static bool runtime_ownership_contract() {
    const std::wstring scope = L"owner-contract-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    DoctorRuntimeOwnership ownership;
    if (!ownership.try_acquire(scope)) {
        fail("DoctorRuntimeOwnership::try_acquire failed", ownership.result());
        return false;
    }
    return true;
}
} // namespace
int main() {
    struct TestCase { const char *name; bool (*run)(); };
    const TestCase cases[] = {
        {"descriptor explicit owner and unchanged DACL",
            descriptor_owner_and_dacl_contract},
        {"created mapping owner readback", created_mapping_owner_contract},
        {"producer repeat identity and collector open",
            producer_and_collector_contract},
        {"mutex descriptor explicit owner and exact DACL",
            mutex_descriptor_owner_and_dacl_contract},
        {"runtime ownership acquire", runtime_ownership_contract},
    };
    unsigned failures = 0;
    for (const auto &test : cases) {
        const bool passed = test.run();
        std::cout << (passed ? "PASS " : "FAIL ") << test.name << '\n';
        if (!passed) ++failures;
    }
    std::cout << "FAILURES " << failures << '\n';
    return failures ? 1 : 0;
}
