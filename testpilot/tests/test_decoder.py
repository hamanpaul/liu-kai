import json
import os
import runpy
import subprocess
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock

import click
import pytest
from click.testing import CliRunner
from testpilot.api import CaseValidationError, OutcomeUnknown

from liu_kai_testpilot import decoder, host_cli, plugin


# Independent of the plugin registry: a new reader needs an explicit review.
ENGINE_READERS = {"engine-pipeline", "engine-nonhan", "engine-traditional", "engine-simplified",
                  "engine-tw-simplified", "engine-japanese", "engine-release"}
BASE_INPUTS = ("inputs/Unihan.zip", "inputs/ids.txt")
HANT = "inputs/animcjk-5bcfade/graphicsZhHant.txt"
HANS = "inputs/graphics-bddc96d.txt"
JA = "inputs/animcjk-5bcfade/graphicsJa.txt"
ENGINE_FILES = {
    "engine-pipeline": BASE_INPUTS,
    "engine-compile": (),
    "engine-nonhan": (),
    "engine-full-rules": BASE_INPUTS + (HANT,),
    "engine-traditional": BASE_INPUTS + (HANT,),
    "engine-simplified": BASE_INPUTS + (HANS,),
    "engine-tw-simplified": BASE_INPUTS + (HANT, HANS),
    "engine-japanese": BASE_INPUTS + (JA,),
    "engine-release": BASE_INPUTS + (HANT, HANS, JA) + decoder.EXTENSION_FILES,
}


@pytest.fixture
def subject(tmp_path, monkeypatch):
    monkeypatch.delenv("LIUKAI_REPO", raising=False)
    p = decoder.Plugin()
    cases = p.discover_cases()
    assert (p.name, p.version, p.api_version) == ("liu_kai_decoder", "1.0.0", "2.0")
    assert {c["steps"][0]["action"] for c in cases} == set(decoder.REQUIREMENTS)
    for c in cases:
        p.validate_case(c)
    return p, {c["id"][8:]: dict(c, _artifact_dir=str(tmp_path), _attempt_index=1) for c in cases}


def test_validation(subject):
    p, cases = subject
    case = cases["contract"]
    step = case["steps"][0]
    for change in ({"action": "shell"}, {"command": "oops"}, {"timeout": False}, {"timeout": 0}):
        with pytest.raises(CaseValidationError):
            p.validate_case(dict(case, steps=[{**step, **change}]))
    with pytest.raises(CaseValidationError):
        p.validate_case(dict(case, pass_criteria=[{"metric": "hit", "equals": True}]))


def fake_inputs(tmp_path):
    for name in decoder.INPUT_FILES:
        path = tmp_path / name
        path.parent.mkdir(exist_ok=True)
        path.touch()


def test_environment(subject, monkeypatch, tmp_path):
    p, cases = subject
    monkeypatch.setenv("LIUKAI_REPO", str(tmp_path))
    assert not p.verify_env(cases["contract"], None)
    monkeypatch.delenv("LIUKAI_REPO")
    monkeypatch.delenv(decoder.DATA, raising=False)
    assert not p.verify_env(cases["b3-compare"], None)
    monkeypatch.setenv(decoder.DATA, str(tmp_path))
    monkeypatch.setenv(decoder.REFERENCE, str(tmp_path / "missing"))
    assert not p.verify_env(cases["b3-compare"], None)
    monkeypatch.setenv(decoder.REFERENCE, __file__)
    assert not p.verify_env(cases["b3-compare"], None)
    fake_inputs(tmp_path)
    assert not p.verify_env(cases["han-extensions"], None)
    for name in decoder.EXTENSION_FILES:
        path = tmp_path / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.touch()
    assert p.verify_env(cases["han-extensions"], None)
    assert p.verify_env(cases["b3-compare"], None)
    monkeypatch.delenv(decoder.APK, raising=False)
    assert not p.verify_env(cases["bundle-identity"], None)
    monkeypatch.setenv(decoder.APK, __file__)
    assert p.verify_env(cases["bundle-identity"], None)
    for name in ("JAVA_HOME", "ANDROID_HOME"):
        monkeypatch.setenv(name, str(tmp_path))
    monkeypatch.setenv("LIUKAI_EMULATOR", "physical-device")
    assert not p.verify_env(cases["android"], None)
    monkeypatch.setenv(decoder.RELEASE_APK, __file__)
    assert not p.verify_env(cases["android-upgrade"], None)
    assert not p.verify_env(cases["android-profile"], None)
    monkeypatch.setenv("LIUKAI_EMULATOR", "emulator-5554")
    assert p.verify_env(cases["android"], None)
    assert p.verify_env(cases["android-upgrade"], None)
    assert p.verify_env(cases["android-profile"], None)
    monkeypatch.setenv("LIUKAI_LAYER_INPUTS", str(tmp_path))
    assert p.verify_env(cases["android-layers"], None)
    monkeypatch.setattr(decoder.sys, "platform", "linux")
    assert not p.verify_env(cases["windows-profile"], None)
    assert not p.verify_env(cases["windows-layouts"], None)
    assert not p.verify_env(cases["windows-events"], None)
    monkeypatch.setattr(decoder.shutil, "which", lambda _: None)
    assert not p.verify_env(cases["contract"], None)


def test_keyboard_hook_needs_a_disposable_desktop(subject, monkeypatch, tmp_path):
    p, cases = subject
    case = cases["windows-portable-input"]
    monkeypatch.setattr(decoder.sys, "platform", "win32")
    monkeypatch.setenv("LIUKAI_WINDOWS_DIST", str(tmp_path))
    for name in ("GITHUB_ACTIONS", "LIUKAI_WSB"):
        monkeypatch.delenv(name, raising=False)
    assert not p.verify_env(case, None)
    monkeypatch.setenv("LIUKAI_WSB", str(tmp_path))
    assert not p.verify_env(case, None)
    monkeypatch.setenv("LIUKAI_WSB", __file__)
    assert p.verify_env(case, None)
    monkeypatch.delenv("LIUKAI_WSB")
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    assert p.verify_env(case, None)


@pytest.mark.parametrize("missing", [HANT, JA])
def test_regional_stroke_requirements(subject, monkeypatch, tmp_path, missing):
    p, cases = subject
    monkeypatch.setattr(decoder.sys, "platform", "win32")
    monkeypatch.setattr(decoder.shutil, "which", lambda _: "g++")
    fake_inputs(tmp_path)
    for name in decoder.EXTENSION_FILES + decoder.STROKE_FILES:
        path = tmp_path / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if name != missing:
            path.touch()
    workloads = {c["steps"][0]["action"]: c for c in cases.values()
                 if decoder.DATA in decoder.REQUIREMENTS[c["steps"][0]["action"]]}
    for action in workloads:
        for name in decoder.REQUIREMENTS[action]:
            monkeypatch.setenv(name, str(tmp_path))
    blocked = {action for action, case in workloads.items() if not p.verify_env(case, None)}
    affected = {action for action, files in ENGINE_FILES.items() if missing in files}
    assert blocked == {"rules", "rules-audit", "rules-compare", "a2-compat", "a2-rebuild"} | affected
    (tmp_path / missing).touch()
    assert all(p.verify_env(case, None) for case in workloads.values())


def test_engine_requirements(subject, monkeypatch, tmp_path):
    p, cases = subject
    assert {key for key in cases if key.startswith("engine-")} == set(ENGINE_FILES)
    monkeypatch.setattr(decoder.shutil, "which", lambda _: "g++")
    for name in (decoder.DATA, decoder.REFERENCE, "ANDROID_HOME"):
        monkeypatch.setenv(name, str(tmp_path))
    for action, files in ENGINE_FILES.items():
        case = cases[action]
        assert case["steps"][0]["action"] == action
        required = {decoder.DATA} if files else set()
        if action in ENGINE_READERS:
            required.add(decoder.REFERENCE)
        if action == "engine-compile":
            required.add("ANDROID_HOME")
        assert set(decoder.REQUIREMENTS[action]) == required
        root = tmp_path / action
        root.mkdir()
        monkeypatch.setenv(decoder.DATA, str(root))
        for name in files:
            path = root / name
            path.parent.mkdir(exist_ok=True, parents=True)
            path.touch()
        assert p.verify_env(case, None)
        for name in files:
            (root / name).unlink()
            assert not p.verify_env(case, None), (action, name)
            (root / name).touch()
    monkeypatch.setattr(decoder.shutil, "which", lambda _: None)
    assert not p.verify_env(cases["engine-compile"], None)


@pytest.mark.parametrize("action", ENGINE_FILES)
def test_engine_dispatch_and_isolation(action, monkeypatch, tmp_path):
    folder = Path(__file__).parents[1] / "workloads/decoder"
    main = runpy.run_path(str(folder / "run.py"))["main"]
    monkeypatch.setenv(decoder.REFERENCE, "private")

    def load(path):
        assert Path(path) == folder / (action.replace("-", "_") + ".py")
        assert Path(path).is_file()
        assert decoder.REFERENCE not in os.environ

        def run(scratch, output, **kwargs):
            assert scratch.is_dir() and scratch != output == tmp_path
            assert kwargs == ({"reference": Path("private")} if action in ENGINE_READERS else {})
            return {"dispatched": 1}

        return {"run": run}

    monkeypatch.setattr(runpy, "run_path", load)
    main(action, tmp_path)
    assert json.loads((tmp_path / "metrics.json").read_bytes()) == {"dispatched": 1}


def test_reference_boundaries(subject, monkeypatch, tmp_path):
    p, cases = subject
    for name in (decoder.DATA, decoder.REFERENCE, decoder.APK, decoder.RELEASE_APK, decoder.PATCH, decoder.BASE,
                 decoder.SETUP, "LIUKAI_LAYER_INPUTS"):
        monkeypatch.setenv(name, str(tmp_path / name))
    readers = {"b1-ranking", "b3-compare", "release-parity", "offline-control", "shortcuts", "rules-audit", "rules-compare",
               "bundle-identity", "windows-layouts", "b4-compare", "b4-release-parity", "a2-compat", "a2-product"} | ENGINE_READERS
    assert {key for key, case in cases.items()
            if decoder.REFERENCE in decoder.REQUIREMENTS[case["steps"][0]["action"]]} == readers
    worker = Mock(return_value=SimpleNamespace(returncode=2, stderr=b"private"))
    monkeypatch.setattr(subprocess, "run", worker)
    for key, case in cases.items():
        job = dict(case, _artifact_dir=str(tmp_path / key))
        response = p.execute_step(job, job["steps"][0], None)
        child = worker.call_args.kwargs["env"]
        assert (decoder.REFERENCE in child) == (key in readers)
        if key in ENGINE_FILES:
            assert (decoder.DATA in child) == bool(ENGINE_FILES[key])
        signed = key in ("android-release", "android-upgrade", "android-profile")
        assert (decoder.APK in child) == (key == "bundle-identity" or signed)
        assert (decoder.RELEASE_APK in child) == signed
        assert ("LIUKAI_LAYER_INPUTS" in child) == (key in ("android-layers", "windows-layers"))
        assert (decoder.SETUP in child) == (key == "windows-upgrade")
        assert (decoder.PATCH in child) == (key == "a2-rebuild")
        assert (decoder.BASE in child) == (key in ("a2-product", "android-package"))
        if key in readers or key == "a2-rebuild":
            assert "private" not in response["output"]
            assert "private" not in job["_last_failure"]["comment"]
            assert response["output"] in job["_last_failure"]["comment"]


@pytest.mark.parametrize("case", ["windows-sandbox", "windows-upgrade", "android-upgrade"])
def test_sandbox_install_is_not_retried(subject, monkeypatch, case):
    p, cases = subject
    job = dict(cases[case], _attempt_index=2)
    worker = Mock()
    monkeypatch.setattr(subprocess, "run", worker)
    result = p.execute_step(job, job["steps"][0], None)
    assert not result["success"] and "attempt-1" in result["output"]
    worker.assert_not_called()


def test_metrics_and_isolation(subject, monkeypatch, tmp_path):
    p, cases = subject
    fake_inputs(tmp_path)
    monkeypatch.setenv(decoder.DATA, str(tmp_path))
    monkeypatch.setenv(decoder.REFERENCE, "private")
    case = cases["b3-reproduce"]

    def worker(cmd, **kw):
        assert decoder.REFERENCE not in kw["env"]
        assert Path(kw["env"][decoder.DATA]).is_absolute()
        metrics = {"identical": 1, "pairs": 86151, "keys": 68926}
        (Path(cmd[-1]) / "metrics.json").write_text(json.dumps(metrics))
        return SimpleNamespace(returncode=0)

    monkeypatch.setattr(subprocess, "run", worker)
    result = p.execute_step(case, case["steps"][0], None)
    assert result["success"]
    attempt = dict(case, _artifact_dir=str(Path(case["_artifact_dir"]) / "pipeline"))
    assert p.run_pipeline(attempt, None)["verdict"]
    for metrics in ({"verified": 0}, {"verified": True}, {}):
        assert not p.evaluate(cases["contract"], {"steps": {"run": {"metrics": metrics}}})


def test_failed_or_uncertain(subject, monkeypatch):
    p, cases = subject
    case = cases["contract"]
    worker = Mock(return_value=SimpleNamespace(returncode=2, stderr=b"failed"))
    monkeypatch.setattr(subprocess, "run", worker)
    assert not p.execute_step(case, case["steps"][0], None)["success"]
    assert case["_last_failure"]["comment"] == "Decoder workload exited with code 2: failed"
    worker.return_value.stderr = b""
    case["_attempt_index"] += 1
    assert not p.execute_step(case, case["steps"][0], None)["success"]
    assert case["_last_failure"]["comment"] == "Decoder workload exited with code 2"
    for name in (decoder.DATA, decoder.REFERENCE):
        monkeypatch.setenv(name, "private")
    hidden = dict(cases["b3-compare"], _artifact_dir=str(Path(case["_artifact_dir"]) / "reference"))
    worker.return_value.stderr = b"private"
    assert "private" not in p.execute_step(hidden, hidden["steps"][0], None)["output"]
    worker.side_effect = subprocess.TimeoutExpired("test", 1)
    case["_attempt_index"] += 1
    with pytest.raises(OutcomeUnknown):
        p.execute_step(case, case["steps"][0], None)


def test_upgrade_requires_empty_offline_emulator(monkeypatch, tmp_path):
    workload = Path(__file__).parents[1] / "workloads/decoder/android_upgrade.py"
    upgrade = runpy.run_path(str(workload))["upgrade"]
    for key in (decoder.APK, decoder.RELEASE_APK):
        monkeypatch.setenv(key, str(tmp_path))
    host = tmp_path / "testhost/build/outputs/apk/debug/testhost-debug.apk"
    host.parent.mkdir(parents=True)
    host.touch()
    adb = Mock()
    monkeypatch.setitem(upgrade.__globals__, "Adb", lambda *_: adb)
    for replies, reason in ((["package:com.hamanpaul.liukai"], "empty"),
                            (["", "0"], "offline"), (["", "1", "1"], "offline")):
        adb.shell.side_effect = replies
        with pytest.raises(ValueError, match=reason):
            upgrade(["adb", "-s", "emulator-5554"], tmp_path, tmp_path)
        adb.install.assert_not_called()


@pytest.mark.parametrize("cls", [plugin.Plugin, decoder.Plugin])
def test_native_commands(cls, monkeypatch):
    group = click.Group()
    host = cls()
    host.register_cli(group)
    runner = CliRunner()
    orch = Mock()
    monkeypatch.setattr(host_cli, "get_orchestrator", lambda ctx, name: orch)
    result = dict(status="ok", overall="PASS", results=[{"result": "Pass"}],
                  unfinished_case_ids=[], artifact_dir="path")
    orch.run.return_value = result
    assert runner.invoke(group, [host.name, "--case", "abc", "--repeat", "2"]).exit_code == 0
    orch.run.assert_called_with(host.name, ["abc"], repeat=2)
    result.update(overall="FAIL", results=[
        {"result": "Pass", "case_id": "green"},
        {"result": "Fail", "case_id": "abc", "result_type": "FailTest", "comment": "first line\nsecond line"},
    ])
    failed = runner.invoke(group, [host.name])
    assert failed.exit_code == 1
    assert "abc: FailTest: first line second line" in failed.output
    assert "green" not in failed.output
    result.update(unfinished_case_ids=["abc"])
    assert runner.invoke(group, [host.name]).exit_code == 3
