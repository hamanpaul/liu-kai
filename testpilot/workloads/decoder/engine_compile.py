"""用 MinGW GCC 與 NDK clang 編譯同一份 C++17 規則測試。"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys


ENGINE = Path(__file__).resolve().parents[3] / "shared/decoder/engine"
NDK_VERSION = "27.0.12077973"
ANDROID_TARGET = "aarch64-linux-android30"
PROBE = r"""
#include "nonhan.hpp"
#include "scope.hpp"

#if __cplusplus != 201703L || !defined(__STRICT_ANSI__)
#error 編譯探針須使用 ISO C++17
#endif
#if defined(__ANDROID__)
#if !defined(__clang__) || !defined(__aarch64__) || __ANDROID_API__ != 30
#error Android 探針須使用 NDK clang 的 AArch64 API 30 目標
#endif
#elif !defined(__MINGW32__) || !defined(__GNUC__) || defined(__clang__)
#error Windows 探針須使用 MinGW GCC
#endif

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const auto scope = liukai::engine::load_scope(argv[1]);
    return liukai::engine::generate_nonhan(scope).empty() ? 1 : 0;
}
"""


def ndk_clang():
    host = {"win32": "windows-x86_64", "linux": "linux-x86_64", "darwin": "darwin-x86_64"}[sys.platform]
    compiler = "clang++.exe" if sys.platform == "win32" else "clang++"
    ndk = Path(os.environ["ANDROID_HOME"]) / "ndk" / NDK_VERSION
    return ndk / "toolchains/llvm/prebuilt" / host / "bin" / compiler


def probe(command, pattern, source, output, cwd):
    target = subprocess.run([*command, "-dumpmachine"], cwd=cwd, capture_output=True,
                            encoding="utf-8", errors="replace", check=True).stdout.strip()
    if not re.fullmatch(pattern, target):
        return {"target": target, "target_ok": 0, "compile_exit": None, "ok": 0}
    result = subprocess.run([*command, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pedantic-errors",
                             "-I", ENGINE, source, "-o", output],
                            cwd=cwd, capture_output=True, encoding="utf-8", errors="replace")
    return {"target": target, "target_ok": 1, "compile_exit": result.returncode,
            "diagnostics": result.stderr, "ok": int(result.returncode == 0)}


def run(tmp, output):
    source = tmp / "compile_probe.cpp"
    source.write_text(PROBE, encoding="utf-8", newline="\n")
    reports = {
        "mingw": probe([os.environ.get("CXX", "g++")], r"[^\s]+-w64-mingw32",
                       source, tmp / "probe.exe", tmp),
        "ndk_clang": probe([ndk_clang(), f"--target={ANDROID_TARGET}"], r"aarch64-(?:[^\s-]+-)?linux-android30",
                           source, tmp / "probe-android", tmp),
    }
    (output / "compile-report.json").write_text(
        json.dumps(reports, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    return {f"{name}_ok": report["ok"] for name, report in reports.items()}
