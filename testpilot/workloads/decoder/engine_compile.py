"""用 MinGW GCC 與 NDK clang 建置共用拆字引擎的 C++17 程式。"""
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


def compile_platform(command, pattern, sources, cwd):
    cwd.mkdir()
    target = subprocess.run([*command, "-dumpmachine"], cwd=cwd, capture_output=True,
                            encoding="utf-8", errors="replace", check=True).stdout.strip()
    if not re.fullmatch(pattern, target):
        return {"target": target, "target_ok": 0, "files": {}, "ok": 0}
    flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-pedantic-errors", "-I", ENGINE]
    files = {}
    for source in sources:
        result = subprocess.run([*command, *flags, source, "-o", cwd / source.stem],
                                cwd=cwd, capture_output=True, encoding="utf-8", errors="replace")
        files[source.name] = {"compile_exit": result.returncode, "diagnostics": result.stderr}
    return {"target": target, "target_ok": 1, "files": files,
            "ok": int(all(report["compile_exit"] == 0 for report in files.values()))}


def run(tmp, output):
    probe = tmp / "compile_probe.cpp"
    probe.write_text(PROBE, encoding="utf-8", newline="\n")
    sources = (probe, ENGINE / "gen.cpp", ENGINE / "order.cpp")
    reports = {
        "mingw": compile_platform([os.environ.get("CXX", "g++")], r"[^\s]+-w64-mingw32", sources, tmp / "mingw"),
        "ndk_clang": compile_platform([ndk_clang(), f"--target={ANDROID_TARGET}"],
                                      r"aarch64-(?:[^\s-]+-)?linux-android30", sources, tmp / "ndk-clang"),
    }
    (output / "compile-report.json").write_text(
        json.dumps(reports, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    return {f"{name}_ok": report["ok"] for name, report in reports.items()}
