#!/usr/bin/env python3
"""Run one bounded release-type Android workload; never build, install or use run-as."""
from __future__ import annotations

import argparse
from dataclasses import dataclass, replace
from hashlib import sha256
import importlib
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import time
import uuid
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "testpilot"), str(ROOT / "scripts")]
from liu_kai_testpilot.adb import Adb, AdbError, CompletedCall
from liu_kai_testpilot.criteria import evaluate
from liu_kai_testpilot.steps import DeviceConfig, StepExecutor

RELEASE = importlib.import_module("android-release")
ANALYZER = importlib.import_module("analyze-input-performance")
SIGNER_SHA256 = RELEASE.SIGNER_SHA256
PACKAGE = "com.hamanpaul.liukai"
IME = PACKAGE + "/.ime.LiuKaiImeService"
COMPONENT = PACKAGE + ".test/com.hamanpaul.liukai.performance.PerformanceReleaseInstrumentation"
RUNNER_FAILURES = ("INVALID_ARGUMENT", "MAILBOX_IO", "RUN_EXISTS_OR_IO", "EXISTING_USER_PHRASES",
                   "BENCHMARK_REJECTED", "EXPORT", "EMPTY_MEASUREMENT", "LINKAGE", "SETUP_OR_IO",
                   "RESTORE", "INVALID_CONTROL", "DOCTOR_CONTROL", "WRITER_TIMEOUT", "DISABLED_NOT_QUIET", "DEADLINE")
ANALYSIS_FAILURES = ("ANALYSIS_FIXTURE", "ANALYSIS_CONTROL", "ANALYSIS_WITNESS", "PERFORMANCE_FIXTURE")
ANALYSIS_FIXTURE = "/data/local/tmp/liu-kai-analysis-service-fixture"
ANALYSIS_FIXTURE_TOKEN = "liu-kai-analysis-service-v1"
ANALYSIS_REPETITIONS = 32
CLEANUP_SECONDS = 15
MAX_ZIP = 16_777_216
HEX64 = "[0-9a-f]{64}"
ZIP_FIELDS = ("zipFile", "zipBytes", "zipSha256")


class HarnessError(RuntimeError):
    pass


def require(condition, code):
    if not condition:
        raise HarnessError(code)


def digest(data):
    return sha256(data).hexdigest()


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode()


@dataclass(frozen=True)
class Config:
    adb: str
    serial: str
    mode: str
    cohort: str
    workload: str
    target_apk: Path
    test_apk: Path
    proof: Path
    result_dir: Path
    run_id: str
    deadline_seconds: int = 120
    analysis_mode: str | None = None


class Deadline:
    def __init__(self, seconds, clock=time.monotonic, sleep=time.sleep):
        self.clock, self._sleep = clock, sleep
        self.end = clock() + seconds

    def remaining(self):
        left = self.end - self.clock()
        require(left > 0, "DEADLINE")
        return left

    def sleep(self, seconds):
        left = self.remaining()
        self._sleep(min(seconds, left))
        require(seconds <= left, "DEADLINE")


def matches(pattern, value):
    return isinstance(value, str) and re.fullmatch(pattern, value)


def mailbox_dir(run_id):
    require(matches("[0-9a-f]{32}", run_id), "INVALID_RUN_ID")
    return f"/sdcard/Android/data/{PACKAGE}/files/performance-harness/{run_id}"


def validate_config(config):
    mailbox_dir(config.run_id)
    require(config.mode in ("benchmark_off", "benchmark_on", "disabled") and config.cohort in ("cold", "warm")
            and config.workload in ("chinese", "analysis-cost"), "INVALID_MODE_OR_WORKLOAD")
    require(type(config.deadline_seconds) is int and 1 <= config.deadline_seconds <= 120, "INVALID_DEADLINE")
    require(config.adb and matches("[A-Za-z0-9_.:-]{1,128}", config.serial), "INVALID_DEVICE")
    if config.workload == "chinese":
        require(config.analysis_mode is None, "INVALID_ANALYSIS_MODE")
        return
    require(config.analysis_mode in ("off", "on") and config.mode == "benchmark_off", "INVALID_ANALYSIS_MODE")
    require(matches("emulator-[0-9]+", config.serial), "INVALID_ANALYSIS_FIXTURE")


def verify_analysis_fixture(adb):
    marker = ANALYSIS_FIXTURE
    device = {"getprop ro.kernel.qemu": "1", "id -u": "2000", "am get-current-user": "0"}
    require(all(adb.shell(command).strip() == value for command, value in device.items()) and adb.shell(
        f'if [ ! -L {marker} ] && [ -f {marker} ] && [ "$(stat -c %u {marker})" = 2000 ] && '
        f'[ "$(stat -c %s {marker})" = {len(ANALYSIS_FIXTURE_TOKEN) + 1} ]; then cat {marker}; fi')
        == ANALYSIS_FIXTURE_TOKEN + "\n", "INVALID_ANALYSIS_FIXTURE")


def read_json(data, limit=4096):
    require(0 < len(data) <= limit, "INVALID_JSON")
    try:
        return ANALYZER.json_object(data)
    except (ValueError, RecursionError):
        raise HarnessError("INVALID_JSON") from None


def fixed(value, *fields):
    require(isinstance(value, dict) and value.keys() == set(fields), "INVALID_FIELDS")


def integer(value, minimum=0):
    require(type(value) is int and minimum <= value <= ANALYZER.LONG_MAX, "INVALID_NUMBER")


def sized(value, limit, code):
    integer(value["bytes"], 1)
    require(value["bytes"] <= limit and matches(HEX64, value["sha256"]), code)


def identity(config, **details):
    """本輪身分；控制檔、收據與手機端回報都帶同一組欄位。"""
    value = {"schemaVersion": 1, "runId": config.run_id, "mode": config.mode, "cohort": config.cohort, **details}
    if config.analysis_mode is not None:
        value.update(workload=config.workload, analysisMode=config.analysis_mode)
    return value


def validate_round(value, config, *fields):
    expected = identity(config)
    fixed(value, *expected, "phase", *fields)
    require(type(value["schemaVersion"]) is int and expected.items() <= value.items(), "STALE_OR_WRONG_ROUND")


def validate_ready(value, config):
    validate_round(value, config, "deadlineMs")
    require(value["phase"] in ("warmup", "measuring") and type(value["deadlineMs"]) is int
            and value["deadlineMs"] == config.deadline_seconds * 1000, "INVALID_READY")
    return value


def validate_analysis_cost(value, mode):
    enabled = mode == "on"
    fixed(value, "baseline", "snapshot", "disabledGeneration", "clearedGeneration")
    baseline, snapshot = value["baseline"], value["snapshot"]
    counts = {"pairCount": 0, "observationKeys": int(enabled), "dropped": 0, "pruned": 0, "clockRollback": 0}
    fixed(baseline, "bytes", "sha256", "generation", "captureEnabled", "consentVersion")
    fixed(snapshot, "bytes", "sha256", *counts, "observation")
    for item in (baseline, snapshot):
        sized(item, 1_048_576, "INVALID_ANALYSIS_SNAPSHOT")
    generation = baseline["generation"]
    integer(baseline["consentVersion"])
    for number in (generation, value["disabledGeneration"], value["clearedGeneration"]):
        integer(number, 1)
    require(baseline["captureEnabled"] is enabled and baseline["consentVersion"] == enabled
            and value["disabledGeneration"] == generation + 1 and value["clearedGeneration"] == generation + 2,
            "INVALID_ANALYSIS_ACK")
    for name, count in counts.items():
        integer(snapshot[name])
        require(snapshot[name] == count, "INVALID_ANALYSIS_COUNTS")
    observation = snapshot["observation"]
    if not enabled:
        require(observation is None and all(snapshot[name] == baseline[name] for name in ("bytes", "sha256")),
                "ANALYSIS_OFF_CHANGED")
        return
    key = {"kind": "NO_MATCH", "reason": "NO_MATCH_AT_CONFIRMATION", "codeKind": "LIU",
           "language": "TRADITIONAL", "codeSnapshot": "v", "unavailableReason": None}
    fixed(observation, *key, "count", "firstSeenUtcMs", "lastSeenUtcMs")
    require(key.items() <= observation.items(), "INVALID_ANALYSIS_KEY")
    integer(observation["count"], 1)
    integer(observation["firstSeenUtcMs"], 1)
    integer(observation["lastSeenUtcMs"], observation["firstSeenUtcMs"])
    require(observation["count"] == ANALYSIS_REPETITIONS and snapshot["sha256"] != baseline["sha256"],
            "INVALID_ANALYSIS_COUNTS")


def validate_terminal(value, config):
    analysis = config.analysis_mode is not None
    validate_round(value, config, "success", "failure", *ZIP_FIELDS, "disabledQuiet",
                   *(("analysisCost", "analysisCleanup") if analysis else ()))
    success, failure = value["success"], value["failure"]
    require(value["phase"] == "done" and type(success) is bool, "INVALID_TERMINAL")
    if analysis:
        cleanup = value["analysisCleanup"]
        require(cleanup == "cleared" or not success and (
            cleanup == "untouched" or cleanup == "unconfirmed" and failure == "RESTORE"), "INVALID_ANALYSIS_CLEANUP")
        if success:
            validate_analysis_cost(value["analysisCost"], config.analysis_mode)
        else:
            require(value["analysisCost"] is None, "INVALID_ANALYSIS_CLEANUP")
    without_zip = all(value[field] is None for field in ZIP_FIELDS)
    if not success:
        failures = RUNNER_FAILURES + ANALYSIS_FAILURES if analysis else RUNNER_FAILURES
        require(failure in failures and without_zip and value["disabledQuiet"] is None, "INVALID_TERMINAL")
        return value
    require(failure is None, "INVALID_TERMINAL")
    if config.mode == "disabled":
        require(value["disabledQuiet"] is True and without_zip, "INVALID_DISABLED_RESULT")
        return value
    integer(value["zipBytes"], 1)
    require(value["zipBytes"] <= MAX_ZIP and value["zipFile"] == "result.zip" and matches(HEX64, value["zipSha256"])
            and value["disabledQuiet"] is None, "INVALID_ZIP_RESULT")
    return value


def validate_done(value, config):
    require(validate_terminal(value, config)["success"], "RUNNER_FAILED")
    return value


def load_proof(config):
    proof = read_json(config.proof.read_bytes(), 16_384)
    fixed(proof, "kind", "sourceInventorySha256", "metadataSourceCommit", "metadataSourceOrigin", "app", "test")
    require(proof["kind"] == "dirty release-type local candidate, not a published release"
            and matches(HEX64, proof["sourceInventorySha256"])
            and matches("[0-9a-f]{7,40}", proof["metadataSourceCommit"])
            and proof["metadataSourceOrigin"] in {"gradle-property", "distribution-git-head"}, "INVALID_SOURCE_PROOF")
    for item, path in ((proof["app"], config.target_apk), (proof["test"], config.test_apk)):
        fixed(item, "sha256", "bytes", "certificateSha256")
        sized(item, 67_108_864, "INVALID_APK_PROOF")
        require(isinstance(item["certificateSha256"], str), "INVALID_CERTIFICATE")
        try:
            RELEASE.check_signer("Signer #1 certificate SHA-256 digest: " + item["certificateSha256"])
        except SystemExit:
            raise HarnessError("INVALID_CERTIFICATE") from None
        require(path.stat().st_size == item["bytes"] and digest(path.read_bytes()) == item["sha256"],
                "LOCAL_APK_MISMATCH")
    return proof


def verify_installed(adb, proof):
    for package, key in ((PACKAGE, "app"), (PACKAGE + ".test", "test")):
        installed = re.fullmatch(r"package:(/data/app/[A-Za-z0-9_.~+=/-]+\.apk)",
                                 adb.shell("pm path " + package).strip())
        require(installed, "INSTALLED_APK_PATH")
        require(adb.shell("sha256sum " + shlex.quote(installed[1])).split() == [proof[key]["sha256"], installed[1]],
                "INSTALLED_APK_MISMATCH")


@dataclass(frozen=True)
class Workload:
    steps: list
    criteria: list
    trace_not_applicable: list
    yaml_sha256: str
    input_sha256: str


def _load_yaml(path):
    import yaml
    data = (ROOT / path).read_bytes()
    return yaml.safe_load(data), digest(data)


def _rollovers(steps):
    return [ANALYZER.pick(step, "id", "keys", "interval_ms", "hold_ms")
            for step in steps if step["action"] == "rollover"]


def load_chinese_workload():
    value, yaml_sha256 = _load_yaml("testpilot/liu_kai_testpilot/cases/soft-chinese-fast-order-control.yaml")
    steps = [step for step in value["steps"] if step["action"] != "touch_trace"]
    require(all(step["action"] in ("ime_state", "rollover", "wait", "read_field") for step in steps),
            "UNSUPPORTED_WORKLOAD_STEP")
    inputs = _rollovers(steps)
    require([(step["interval_ms"], step["hold_ms"], len(step["keys"])) for step in inputs]
            == [(40, 50, 75), (80, 100, 75)], "WORKLOAD_CONTRACT_CHANGED")
    trace = [criterion for criterion in value["pass_criteria"] if criterion["field"].startswith("trace-")]
    criteria = [criterion for criterion in value["pass_criteria"] if criterion not in trace]
    return Workload(steps, criteria, trace, yaml_sha256, digest(canonical(inputs)))


def load_analysis_cost_workload():
    value, yaml_sha256 = _load_yaml("shared/testdata/performance/analysis-cost.yaml")
    sequence, timing = ["v", "space", "q", "space"], {"interval_ms": 80, "hold_ms": 100}
    contract = {"id": "analysis-cost", "sequence": sequence, "repetitions": ANALYSIS_REPETITIONS, **timing}
    require(canonical(value) == canonical(contract), "WORKLOAD_CONTRACT_CHANGED")
    steps = [{"id": "before", "action": "ime_state"},
             {"id": "type-analysis", "action": "rollover", "keys": sequence * ANALYSIS_REPETITIONS, **timing},
             {"id": "wait-analysis", "action": "wait", "ms": 500},
             {"id": "read-analysis", "action": "read_field", "field": "plain"},
             {"id": "after", "action": "ime_state"}]
    state = {"mode": "CHINESE", "language": "TRADITIONAL", "composing": "",
             "failure_hint": False, "doctor_input_scope": "ORDINARY"}
    # Independent text oracle: no-match v commits one space; q commits 中.
    criteria = [{"field": field, "operator": operator, "value": expected} for field, operator, expected in (
        ("read-analysis.text", "equals", " 中" * ANALYSIS_REPETITIONS),
        ("type-analysis.timing.requested_down_ms", "equals", list(range(0, 128 * 80, 80))),
        *((f"{endpoint}.{field}", "equals", result)
          for endpoint in ("before", "after") for field, result in state.items()),
        ("type-analysis.timing.host_down_ms", "length", 128),
        ("type-analysis.timing.host_down_intervals_ms", "length", 127))]
    return Workload(steps, criteria, [], yaml_sha256, digest(canonical(_rollovers(steps))))


def checked_step(executor, step, deadline, rows):
    deadline.remaining()
    result = rows[step["id"]] = executor.execute(step)
    deadline.remaining()
    require(isinstance(result, dict) and result.get("success") is True, "STEP_FAILED")
    return result


def execute_workload(executor, workload, deadline, report=None):
    report = {} if report is None else report
    rows = report["steps"] = {}
    for step in workload.steps:
        checked_step(executor, step, deadline, rows)
    passed, report["criteria"] = evaluate(workload.criteria, report)
    require(passed, "ORACLE_FAILED")


def validate_zip(data, config):
    require(0 < len(data) <= MAX_ZIP, "ZIP_LIMIT")
    # Reuse the canonical export analyzer; no second Store/parser lives in the harness.
    try:
        with tempfile.TemporaryDirectory(prefix="liukai-release-analysis-") as directory:
            path = Path(directory) / "performance.zip"
            path.write_bytes(data)
            report = ANALYZER.analyze_zip(path)
            require(report["summary"]["sampleCount"] > 0, "EMPTY_OR_INVALID_CHAIN")
            runs = [run["spans"] for run in report["runs"]]
            require(all(spans["mode"] == config.mode for spans in runs), "ZIP_MODE_MISMATCH")
            phases = {phase for spans in runs for phase, counts in spans["phases"].items() if counts["eligibleCount"]}
            require({"dispatch", "engine_handle", "commit_return", "action_return", "candidate_draw"} <= phases,
                    "INCOMPLETE_CHAIN")
            if config.mode == "benchmark_on":
                with zipfile.ZipFile(path) as archive:
                    require(all(sample["doctorLink"] for name in archive.namelist() if name.endswith("-spans.json")
                                for sample in read_json(archive.read(name), 262_144)["samples"]), "MISSING_ON_LINK")
        return report
    except (OSError, ValueError, RecursionError, zipfile.BadZipFile):
        raise HarnessError("INVALID_ZIP") from None


def run_round(config, adb, executor, launch, deadline):
    validate_config(config)
    results = config.result_dir
    require(not results.exists() or results.is_dir() and not any(results.iterdir()), "STALE_RESULT_DIR")
    results.mkdir(parents=True, exist_ok=True)
    receipt = identity(
        config, workload=config.workload, success=False, failure=None,
        traceOracle="not_applicable_release_no_debug_trace", originalDebugCasePassed=False,
        hostClockDomain="monotonic_seconds", hostStarted=deadline.clock(),
        measurementDeadlineSeconds=config.deadline_seconds,
        hostHarnessSha256=digest(Path(__file__).read_bytes()),
        hostAnalyzerSha256=digest(Path(ANALYZER.__file__).read_bytes()))
    rows = {"setup": [], "warmup": None, "measuring": None}
    mailbox = mailbox_dir(config.run_id)
    process = output = phase = None
    ime_changed = confirmed = False

    def save(name, value):
        (results / name).write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf-8")

    def transfer(*args):
        return adb.run(list(args), timeout=min(10, deadline.remaining())).stdout

    def read(name, limit=4096):
        path = shlex.quote(f"{mailbox}/{name}")
        return transfer("exec-out", "sh", "-c", f"if [ -f {path} ]; then head -c {limit + 1} {path}; fi")

    def signal(name, value):
        raw = json.dumps(identity(config, phase=value), separators=(",", ":")).encode()
        path = f"{mailbox}/{name}"
        temporary = path + ".tmp"
        # adb push completes its file-transfer protocol; exec-in can return while remote cat
        # still waits for EOF, leaving the subsequent mv unexecuted. Never publish partial bytes.
        with tempfile.TemporaryDirectory(prefix="liukai-release-control-") as directory:
            local = Path(directory) / name
            local.write_bytes(raw)
            transfer("push", str(local), temporary)
        require(transfer("exec-out", "head", "-c", "4097", temporary) == raw, "CONTROL_TRANSFER_MISMATCH")
        adb.shell(f"mv {shlex.quote(temporary)} {shlex.quote(path)}", timeout=min(10, deadline.remaining()))
        require(transfer("exec-out", "head", "-c", "4097", path) == raw, "CONTROL_PUBLISH_MISMATCH")

    def poll():
        require(process.poll() is None, "RUNNER_EXITED")
        deadline.sleep(0.1)

    def await_ready(expected):
        while True:
            if raw := read("ready.json"):
                reached = validate_ready(read_json(raw), config)["phase"]
                if reached == expected:
                    return reached
                require(reached == "warmup", "STALE_PHASE")
            if raw := read("done.json"):
                validate_done(read_json(raw), config)
                raise HarnessError("EARLY_DONE")
            poll()

    def setup():
        for command in (f"ime enable {IME}", f"ime set {IME}", "settings put secure show_ime_with_hard_keyboard 1"):
            adb.shell(command)
        steps = {}
        for action, extra in (("launch_host", {}), ("tap_field", {"field": "plain"}),
                              ("await_bound", {}), ("ime_window", {"expect": True}), ("ime_state", {})):
            step = {"id": "setup-" + action, "action": action, **extra}
            captured = checked_step(executor, step, deadline, steps)["captured"]
            require(action != "ime_window" or captured.get("visible") is True, "IME_NOT_VISIBLE")
        require(captured.get("mode") == "CHINESE" and captured.get("table_loaded") is True
                and captured.get("doctor_input_scope") == "ORDINARY", "UNSAFE_OR_WRONG_INPUT_SCOPE")
        rows["setup"].append(list(steps.values()))

    def reported(success):
        marker, code = (b"RELEASE_HARNESS_COMPLETE", b"-1") if success else (b"RELEASE_HARNESS_FAILED", b"0")
        return (process.returncode == 0 and marker in output
                and re.findall(rb"(?m)^INSTRUMENTATION_CODE: (-?\d+)\r?$", output) == [code])

    try:
        proof = receipt["releaseProof"] = load_proof(config)
        verify_installed(adb, proof)
        load_workload = load_chinese_workload
        if config.analysis_mode is not None:
            verify_analysis_fixture(adb)
            load_workload = load_analysis_cost_workload
        require(adb.shell(f"if [ -e {shlex.quote(mailbox)} ]; then printf EXISTS; else printf ABSENT; fi").strip()
                == "ABSENT", "STALE_MAILBOX")
        workload = load_workload()
        receipt.update(
            caseYamlSha256=workload.yaml_sha256, inputSequenceSha256=workload.input_sha256,
            traceCriteriaNotApplicable=workload.trace_not_applicable,
            cohortLimitation="process-start cohort; unsafe pre-EditorInfo table load is not an observed field span")
        adb.shell("ime disable " + IME)
        ime_changed = True
        arguments = identity(config, deadlineMs=str(config.deadline_seconds * 1000))
        del arguments["schemaVersion"]
        deadline.remaining()
        process = launch([config.adb, "-s", config.serial, "shell", "am", "instrument", "-w", "-r", *(
            word for name, value in arguments.items() for word in ("-e", name, value)), COMPONENT])
        phase = await_ready("warmup")
        setup()
        if config.cohort == "warm":
            rows["warmup"] = {}
            execute_workload(executor, workload, deadline, rows["warmup"])
        # launch_host uses -S only for the testhost; never force-stop the measured IME.
        setup()
        signal("warmup.done", "warmup_done")
        phase = await_ready("measuring")
        deadline.sleep(1.0)
        rows["measuring"] = {}
        execute_workload(executor, workload, deadline, rows["measuring"])
        save("step-results.json", rows)
        signal("finish.signal", "finish")
        while not (raw := read("done.json")):
            poll()
        done = receipt["done"] = validate_done(read_json(raw), config)
        analysis = {"mode": "disabled", "disabledQuiet": True, "internalSpans": "not_collected"}
        if config.mode != "disabled":
            data = read("result.zip", MAX_ZIP)
            require([len(data), digest(data)] == [done["zipBytes"], done["zipSha256"]], "ZIP_HASH_MISMATCH")
            analysis = validate_zip(data, config)
            builds = [run["spans"]["build"] for run in analysis["runs"]]
            require(all(build["sourceCommit"] == proof["metadataSourceCommit"]
                        and build["sourceOrigin"] == proof["metadataSourceOrigin"] for build in builds),
                    "ZIP_SOURCE_MISMATCH")
            (results / "performance.zip").write_bytes(data)
        save("analysis.json", analysis)
        output, _ = process.communicate(timeout=deadline.remaining())
        require(len(output) <= 65_536, "INSTRUMENTATION_OUTPUT_LIMIT")
        (results / "instrumentation.txt").write_bytes(output)
        require(reported(True), "INSTRUMENTATION_FAILED")
        receipt["success"] = True
        return receipt
    except Exception as failure:
        receipt["failure"] = str(failure) if isinstance(failure, HarnessError) else "HOST_OPERATION_FAILED"
        raise
    finally:
        receipt["measurementFinished"] = deadline.clock()
        # Separate, fixed restoration wait; never another input/measurement.
        deadline.end = deadline.clock() + CLEANUP_SECONDS
        try:
            if process is not None:
                if output is None:
                    if phase == "warmup":
                        signal("warmup.done", "warmup_done")
                    if phase is not None:
                        signal("finish.signal", "finish")
                    output, _ = process.communicate(timeout=deadline.remaining())
                    (results / "instrumentation.txt").write_bytes(output[:65_536])
                done = receipt["done"] = validate_terminal(read_json(read("done.json")), config)
                # done is published only after Runner finally. RESTORE explicitly denies that proof.
                require(done["failure"] != "RESTORE" and reported(done["success"]), "CLEANUP_UNCONFIRMED")
            if ime_changed:
                for action in ("disable", "enable", "set"):
                    deadline.remaining()
                    adb.shell(f"ime {action} {IME}")
            confirmed = True
        except Exception:
            # Do not kill the measured target or start a new trial while its restoration is unknown.
            pass
        receipt["cleanup"] = {
            "state": "confirmed" if confirmed else "unconfirmed", "deadlineSeconds": CLEANUP_SECONDS,
            "runnerStarted": process is not None, "runnerExited": output is not None,
            "imeReloaded": confirmed and ime_changed, "requiresActiveRunnerCheck": not confirmed}
        receipt["hostFinished"] = deadline.clock()
        unproven = receipt["success"] and not confirmed
        if unproven:
            receipt.update(success=False, failure="CLEANUP_UNCONFIRMED")
        save("step-results.json", rows)
        save("receipt.json", receipt)
        require(not unproven, "CLEANUP_UNCONFIRMED")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("adb", "serial", "mode", "cohort", "workload"):
        parser.add_argument("--" + name, required=True)
    for name in ("target-apk", "test-apk", "proof", "result-dir"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--run-id")
    parser.add_argument("--deadline-seconds", type=int, default=120)
    parser.add_argument("--analysis-mode", choices=("off", "on"))
    args = parser.parse_args()
    args.run_id = args.run_id or uuid.uuid4().hex
    config = Config(**vars(args))
    try:
        validate_config(config)
        deadline = Deadline(config.deadline_seconds)

        def runner(command, stdin, timeout):
            done = subprocess.run(command, input=stdin, capture_output=True, timeout=min(timeout, deadline.remaining()))
            return CompletedCall(done.returncode, done.stdout, done.stderr)

        def launch(command):
            return subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

        adb = Adb(config.adb, config.serial, runner=runner, sleep=deadline.sleep)
        executor = StepExecutor(adb, DeviceConfig(repo_root=str(ROOT)), sleep=deadline.sleep)
        receipt = run_round(config, adb, executor, launch, deadline)
    except (HarnessError, AdbError, OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
        raise SystemExit("error: release round failed; inspect receipt.cleanup and retained evidence; "
                         "do not retry while cleanup is unconfirmed")
    print(json.dumps({"runId": config.run_id, "success": receipt["success"]}))


if __name__ == "__main__":
    main()
