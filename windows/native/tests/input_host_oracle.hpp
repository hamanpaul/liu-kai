#ifndef LIUKAI_WINDOWS_INPUT_HOST_ORACLE_HPP
#define LIUKAI_WINDOWS_INPUT_HOST_ORACLE_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace boshiamy::input_host_oracle {

struct Identity {
    std::wstring expected_dll_sha256;
    std::wstring actual_dll_sha256;
    std::wstring expected_service_clsid;
    std::wstring actual_service_clsid;
    std::wstring expected_profile_guid;
    std::wstring actual_profile_guid;
    std::uint16_t expected_language = 0;
    std::uint16_t actual_language = 0;
    bool editor_focused = false;
    bool foreground_is_editor = false;
    std::size_t expected_send_count = 0;
    std::size_t actual_send_count = 0;
};

inline bool is_hex_lower(std::wstring_view value) {
    for (const wchar_t character : value) {
        if ((character < L'0' || character > L'9') &&
            (character < L'a' || character > L'f')) {
            return false;
        }
    }
    return !value.empty();
}

inline bool is_sha256(std::wstring_view value) {
    return value.size() == 64 && is_hex_lower(value);
}

inline bool is_guid(std::wstring_view value) {
    if (value.size() != 38 || value[0] != L'{' || value[37] != L'}' ||
        value[9] != L'-' || value[14] != L'-' ||
        value[19] != L'-' || value[24] != L'-') {
        return false;
    }
    bool has_nonzero_hex = false;
    for (std::size_t index = 1; index + 1 < value.size(); ++index) {
        if (index == 9 || index == 14 || index == 19 || index == 24) {
            continue;
        }
        const wchar_t character = value[index];
        if ((character < L'0' || character > L'9') &&
            (character < L'a' || character > L'f')) {
            return false;
        }
        has_nonzero_hex = has_nonzero_hex || character != L'0';
    }
    return has_nonzero_hex;
}

inline bool accept_run(
    std::wstring_view expected_text,
    std::wstring_view actual_text,
    const Identity& identity) {
    return !expected_text.empty() &&
           actual_text == expected_text &&
           is_sha256(identity.expected_dll_sha256) &&
           identity.actual_dll_sha256 == identity.expected_dll_sha256 &&
           is_guid(identity.expected_service_clsid) &&
           identity.actual_service_clsid == identity.expected_service_clsid &&
           is_guid(identity.expected_profile_guid) &&
           identity.actual_profile_guid == identity.expected_profile_guid &&
           identity.expected_language != 0 &&
           identity.actual_language == identity.expected_language &&
           identity.editor_focused &&
           identity.foreground_is_editor &&
           identity.expected_send_count != 0 &&
           identity.actual_send_count == identity.expected_send_count;
}

} // namespace boshiamy::input_host_oracle

#endif
