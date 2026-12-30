"""驗證平台編譯結果會傳到正式測例的判定。"""
import json
from pathlib import Path
import runpy
from types import SimpleNamespace

import pytest

from liu_kai_testpilot.decoder import Plugin


WORKLOAD = Path(__file__).resolve().parents[1] / "workloads/decoder/engine_compile.py"


@pytest.mark.parametrize("failure", [
    None,
    pytest.param(("mingw", "gen.cpp"), id="mingw-gen"),
    pytest.param(("mingw", "order.cpp"), id="mingw-order"),
    pytest.param(("ndk_clang", "gen.cpp"), id="ndk-gen"),
    pytest.param(("ndk_clang", "order.cpp"), id="ndk-order"),
])
def test_engine_compile_evaluates_each_translation_unit(tmp_path, monkeypatch, failure):
    run = runpy.run_path(str(WORKLOAD))["run"]
    workload = run.__globals__
    engine = workload["ENGINE"]
    targets = {"mingw": "x86_64-w64-mingw32", "ndk_clang": "aarch64-unknown-linux-android30"}
    commands = {"mingw": ["mingw-g++"], "ndk_clang": ["ndk-clang++", "--target=aarch64-linux-android30"]}
    flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-pedantic-errors", "-I", engine]
    compiled = {platform: [] for platform in targets}

    def compiler(command, **kwargs):
        platform = next(name for name, args in commands.items() if command[0] == args[0])
        args = command[len(commands[platform]):]
        assert command[:len(commands[platform])] == commands[platform]
        if args == ["-dumpmachine"]:
            return SimpleNamespace(stdout=targets[platform] + "\n")
        assert args[:-3] == flags and args[-2] == "-o"
        source = Path(args[-3])
        if source.name in {"gen.cpp", "order.cpp"}:
            assert source == engine / source.name
        compiled[platform].append(source.name)
        failed = (platform, source.name) == failure
        return SimpleNamespace(returncode=int(failed), stderr="synthetic compile error\n" if failed else "")

    monkeypatch.setenv("CXX", "mingw-g++")
    monkeypatch.delenv("LIUKAI_BENCH_DATA", raising=False)
    monkeypatch.delenv("LIUKAI_REFERENCE_TSV", raising=False)
    monkeypatch.setitem(workload, "ndk_clang", lambda: "ndk-clang++")
    scratch = tmp_path / "build"
    scratch.mkdir()
    with monkeypatch.context() as patch:
        patch.setattr(workload["subprocess"], "run", compiler)
        metrics = run(scratch, tmp_path)

    expected = dict.fromkeys(("mingw_ok", "ndk_clang_ok"), 1)
    if failure:
        expected[f"{failure[0]}_ok"] = 0
    assert metrics == expected
    plugin = Plugin()
    case = next(case for case in plugin.discover_cases() if case["id"] == "decoder-engine-compile")
    assert plugin.evaluate(case, {"steps": {"run": {"metrics": metrics}}}) is (failure is None)

    sources = ["compile_probe.cpp", "gen.cpp", "order.cpp"]
    report = json.loads((tmp_path / "compile-report.json").read_bytes())
    for platform, target in targets.items():
        assert compiled[platform] == sources
        platform_report = report[platform]
        assert platform_report["target"] == target
        assert platform_report["target_ok"] == 1
        assert platform_report["ok"] == expected[f"{platform}_ok"]
        assert set(platform_report["files"]) == set(sources)
        for source in sources:
            failed = (platform, source) == failure
            assert platform_report["files"][source] == {
                "compile_exit": int(failed), "diagnostics": "synthetic compile error\n" if failed else "",
            }
