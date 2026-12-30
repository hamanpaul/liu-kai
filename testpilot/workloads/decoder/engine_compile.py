"""用 MinGW GCC 與 NDK clang 編譯同一份 C++17 規則測試。"""


def run(tmp, output):
    return {
        "mingw_ok": -1,
        "ndk_clang_ok": -1,
    }
