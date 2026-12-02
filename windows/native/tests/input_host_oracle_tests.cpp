#include "input_host_oracle.hpp"

#include <iostream>
#include <string>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::cerr << #condition << " line " << __LINE__ << '\n'; \
        return 1; \
    } \
} while (0)

int main() {
    using boshiamy::input_host_oracle::Identity;
    using boshiamy::input_host_oracle::accept_run;

    const std::wstring expected = L"\u5c0d\u5638\u4e2dabc";
    CHECK(expected == L"\u5c0d\u5638\u4e2dabc");
    const std::wstring dll_hash(64, L'a');
    Identity valid{
        dll_hash,
        dll_hash,
        L"{11111111-2222-3333-4444-555555555555}",
        L"{11111111-2222-3333-4444-555555555555}",
        L"{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",
        L"{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}",
        0x0404,
        0x0404,
        true,
        true,
        12,
        12
    };

    CHECK(!accept_run(expected, L"\u5c0d\u5638\u4e2dab", valid));
    CHECK(!accept_run(expected, L"\u5c0d\u5638\u4e2d\u4e2dabc", valid));
    CHECK(!accept_run(expected, L"\u5c0d\u4e2d\u5638abc", valid));

    Identity wrong_dll = valid;
    wrong_dll.actual_dll_sha256[0] = L'b';
    CHECK(!accept_run(expected, expected, wrong_dll));

    Identity wrong_service = valid;
    wrong_service.actual_service_clsid[1] = L'2';
    CHECK(!accept_run(expected, expected, wrong_service));

    Identity wrong_profile = valid;
    wrong_profile.actual_profile_guid[1] = L'b';
    CHECK(!accept_run(expected, expected, wrong_profile));

    Identity wrong_language = valid;
    wrong_language.actual_language = 0x0409;
    CHECK(!accept_run(expected, expected, wrong_language));

    Identity unfocused = valid;
    unfocused.editor_focused = false;
    CHECK(!accept_run(expected, expected, unfocused));

    Identity wrong_foreground = valid;
    wrong_foreground.foreground_is_editor = false;
    CHECK(!accept_run(expected, expected, wrong_foreground));

    Identity one_send_short = valid;
    --one_send_short.actual_send_count;
    CHECK(!accept_run(expected, expected, one_send_short));

    Identity no_sends = valid;
    no_sends.expected_send_count = 0;
    no_sends.actual_send_count = 0;
    CHECK(!accept_run(expected, expected, no_sends));

    Identity missing_hash = valid;
    missing_hash.actual_dll_sha256.clear();
    CHECK(!accept_run(expected, expected, missing_hash));

    Identity missing_profile = valid;
    missing_profile.actual_profile_guid.clear();
    CHECK(!accept_run(expected, expected, missing_profile));

    CHECK(!accept_run(L"", L"", valid));
    CHECK(!accept_run(L"", expected, valid));
    CHECK(!accept_run(expected, L"", valid));

    Identity empty_hash = valid;
    empty_hash.expected_dll_sha256.clear();
    empty_hash.actual_dll_sha256.clear();
    CHECK(!accept_run(expected, expected, empty_hash));

    Identity uppercase_hash = valid;
    uppercase_hash.expected_dll_sha256.assign(64, L'A');
    uppercase_hash.actual_dll_sha256 = uppercase_hash.expected_dll_sha256;
    CHECK(!accept_run(expected, expected, uppercase_hash));

    Identity short_hash = valid;
    short_hash.expected_dll_sha256.assign(63, L'a');
    short_hash.actual_dll_sha256 = short_hash.expected_dll_sha256;
    CHECK(!accept_run(expected, expected, short_hash));

    Identity nonhex_hash = valid;
    nonhex_hash.expected_dll_sha256.assign(64, L'a');
    nonhex_hash.expected_dll_sha256[31] = L'g';
    nonhex_hash.actual_dll_sha256 = nonhex_hash.expected_dll_sha256;
    CHECK(!accept_run(expected, expected, nonhex_hash));

    Identity empty_service = valid;
    empty_service.expected_service_clsid.clear();
    empty_service.actual_service_clsid.clear();
    CHECK(!accept_run(expected, expected, empty_service));

    Identity empty_profile = valid;
    empty_profile.expected_profile_guid.clear();
    empty_profile.actual_profile_guid.clear();
    CHECK(!accept_run(expected, expected, empty_profile));

    Identity uppercase_service = valid;
    uppercase_service.expected_service_clsid =
        L"{aaaaaaaa-BBBB-cccc-DDDD-eeeeeeeeeeee}";
    uppercase_service.actual_service_clsid =
        uppercase_service.expected_service_clsid;
    CHECK(!accept_run(expected, expected, uppercase_service));

    Identity uppercase_profile = valid;
    uppercase_profile.expected_profile_guid =
        L"{AAAAAAAA-bbbb-CCCC-dddd-EEEEEEEEEEEE}";
    uppercase_profile.actual_profile_guid =
        uppercase_profile.expected_profile_guid;
    CHECK(!accept_run(expected, expected, uppercase_profile));

    Identity malformed_service = valid;
    malformed_service.expected_service_clsid =
        L"{11111111-2222-3333-4444-55555555555}";
    malformed_service.actual_service_clsid =
        malformed_service.expected_service_clsid;
    CHECK(!accept_run(expected, expected, malformed_service));

    Identity malformed_profile = valid;
    malformed_profile.expected_profile_guid =
        L"{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeeg}";
    malformed_profile.actual_profile_guid =
        malformed_profile.expected_profile_guid;
    CHECK(!accept_run(expected, expected, malformed_profile));

    Identity zero_language = valid;
    zero_language.expected_language = 0;
    zero_language.actual_language = 0;
    CHECK(!accept_run(expected, expected, zero_language));

    Identity null_service = valid;
    null_service.expected_service_clsid =
        L"{00000000-0000-0000-0000-000000000000}";
    null_service.actual_service_clsid = null_service.expected_service_clsid;
    CHECK(!accept_run(expected, expected, null_service));

    Identity null_profile = valid;
    null_profile.expected_profile_guid =
        L"{00000000-0000-0000-0000-000000000000}";
    null_profile.actual_profile_guid = null_profile.expected_profile_guid;
    CHECK(!accept_run(expected, expected, null_profile));

    CHECK(accept_run(expected, expected, valid));
    std::cout << "input host oracle exact text and identity mutations rejected; control passed\n";
    return 0;
}
