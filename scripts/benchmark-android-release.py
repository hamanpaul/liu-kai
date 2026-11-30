#!/usr/bin/env python3
"""Run one bounded release-type Android workload; never build, install or use run-as."""
from __future__ import annotations

import argparse
from dataclasses import dataclass, replace
from hashlib import sha256
import importlib.util
import io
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
sys.path.insert(0, str(ROOT / "testpilot"))
from liu_kai_testpilot.adb import Adb, AdbError, CompletedCall
from liu_kai_testpilot.criteria import evaluate
from liu_kai_testpilot.steps import DeviceConfig, StepExecutor


def _script(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), ROOT / "scripts" / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


RELEASE = _script("android-release")
ANALYZER = _script("analyze-input-performance")
SIGNER_SHA256 = RELEASE.SIGNER_SHA256
PACKAGE = "com.hamanpaul.liukai"
IME = PACKAGE + "/.ime.LiuKaiImeService"
COMPONENT = PACKAGE + ".test/com.hamanpaul.liukai.performance.PerformanceReleaseInstrumentation"
MODES = {"benchmark_off", "benchmark_on", "disabled"}
RUNNER_FAILURES = {"INVALID_ARGUMENT", "MAILBOX_IO", "RUN_EXISTS_OR_IO", "EXISTING_USER_PHRASES",
                   "BENCHMARK_REJECTED", "EXPORT", "EMPTY_MEASUREMENT", "LINKAGE", "SETUP_OR_IO",
                   "RESTORE", "INVALID_CONTROL", "DOCTOR_CONTROL", "WRITER_TIMEOUT", "DISABLED_NOT_QUIET", "DEADLINE"}
ANALYSIS_FAILURES = {"ANALYSIS_FIXTURE", "ANALYSIS_CONTROL", "ANALYSIS_WITNESS", "PERFORMANCE_FIXTURE"}
ANALYSIS_FIXTURE = "/data/local/tmp/liu-kai-analysis-service-fixture"
ANALYSIS_FIXTURE_TOKEN = "liu-kai-analysis-service-v1"
ANALYSIS_REPETITIONS = 32
CLEANUP_SECONDS = 15
MAX_ZIP = 16_777_216
LONG_MAX = (1 << 63) - 1
HEX64 = re.compile(r"[0-9a-f]{64}")


class HarnessError(RuntimeError):
    pass


def require(condition, code):
    if not condition:
        raise HarnessError(code)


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
        require(type(seconds) is int and 1 <= seconds <= 120, "INVALID_DEADLINE")
        self.clock, self._sleep = clock, sleep
        self.end = clock() + seconds
        self.cleanup_started = False

    def remaining(self):
        left = self.end - self.clock()
        require(left > 0, "DEADLINE")
        return left

    def sleep(self, seconds):
        left = self.remaining()
        self._sleep(min(seconds, left))
        require(seconds <= left, "DEADLINE")

    def begin_cleanup(self):
        if not self.cleanup_started:
            self.cleanup_started = True
            self.end = self.clock() + CLEANUP_SECONDS


def mailbox_dir(run_id):
    require(isinstance(run_id, str) and re.fullmatch(r"[0-9a-f]{32}", run_id), "INVALID_RUN_ID")
    return f"/sdcard/Android/data/{PACKAGE}/files/performance-harness/{run_id}"


def validate_config(config):
    mailbox_dir(config.run_id)
    require(isinstance(config.mode, str) and config.mode in MODES and isinstance(config.cohort, str) and
            config.cohort in {"cold", "warm"} and config.workload in ("chinese", "analysis-cost"), "INVALID_MODE_OR_WORKLOAD")
    require(type(config.deadline_seconds) is int and 1 <= config.deadline_seconds <= 120, "INVALID_DEADLINE")
    require(bool(config.adb) and re.fullmatch(r"[A-Za-z0-9_.:-]{1,128}", config.serial), "INVALID_DEVICE")
    if config.workload == "analysis-cost":
        require(config.analysis_mode in ("off", "on") and config.mode == "benchmark_off", "INVALID_ANALYSIS_MODE")
        require(re.fullmatch(r"emulator-[0-9]+", config.serial), "INVALID_ANALYSIS_FIXTURE")
    else:
        require(config.analysis_mode is None, "INVALID_ANALYSIS_MODE")


def verify_analysis_fixture(adb):
    marker = shlex.quote(ANALYSIS_FIXTURE)
    require(adb.shell("getprop ro.kernel.qemu").strip() == "1" and adb.shell("id -u").strip() == "2000" and
            adb.shell("am get-current-user").strip() == "0" and
            adb.shell(f'if [ ! -L {marker} ] && [ -f {marker} ] && [ "$(stat -c %u {marker})" = 2000 ] && '
                      f'[ "$(stat -c %s {marker})" = {len(ANALYSIS_FIXTURE_TOKEN) + 1} ]; then cat {marker}; fi') ==
            ANALYSIS_FIXTURE_TOKEN + "\n",
            "INVALID_ANALYSIS_FIXTURE")


def read_json(data, limit=4096):
    require(isinstance(data, bytes) and 0 < len(data) <= limit, "INVALID_JSON")
    try:
        value = json.loads(data.decode("utf-8"), object_pairs_hook=ANALYZER._unique_object,
                           parse_constant=ANALYZER._reject_constant)
        require(isinstance(value, dict), "INVALID_JSON")
        return value
    except (ValueError, UnicodeError, RecursionError):
        raise HarnessError("INVALID_JSON") from None


def fixed(value, fields):
    require(isinstance(value, dict) and value.keys() == fields, "INVALID_FIELDS")


def integer(value, minimum=0):
    require(type(value) is int and minimum <= value <= LONG_MAX, "INVALID_NUMBER")


def analysis_identity(config):
    return {"workload": config.workload, "analysisMode": config.analysis_mode} if config.analysis_mode is not None else {}


def identity(value, config):
    require(type(value["schemaVersion"]) is int and value["schemaVersion"] == 1 and
            value["runId"] == config.run_id and value["mode"] == config.mode and value["cohort"] == config.cohort and
            all(value[key] == expected for key, expected in analysis_identity(config).items()),
            "STALE_OR_WRONG_ROUND")


def validate_ready(value, config):
    fixed(value, {"schemaVersion", "runId", "mode", "cohort", "phase", "deadlineMs"} | analysis_identity(config).keys())
    identity(value, config)
    require(isinstance(value["phase"], str) and value["phase"] in {"warmup", "measuring"} and type(value["deadlineMs"]) is int and
            value["deadlineMs"] == config.deadline_seconds * 1000, "INVALID_READY")
    return value


def validate_analysis_cost(value, mode):
    fixed(value, {"baseline", "snapshot", "disabledGeneration", "clearedGeneration"})
    baseline, snapshot = value["baseline"], value["snapshot"]
    fixed(baseline, {"bytes", "sha256", "generation", "captureEnabled", "consentVersion"})
    fixed(snapshot, {"bytes", "sha256", "pairCount", "observationKeys", "dropped", "pruned", "clockRollback", "observation"})
    for item in (baseline, snapshot):
        integer(item["bytes"], 1)
        require(item["bytes"] <= 1_048_576 and isinstance(item["sha256"], str) and HEX64.fullmatch(item["sha256"]),
                "INVALID_ANALYSIS_SNAPSHOT")
    enabled = mode == "on"
    integer(baseline["consentVersion"])
    integer(baseline["generation"], 1)
    integer(value["disabledGeneration"], 1)
    integer(value["clearedGeneration"], 1)
    require(baseline["captureEnabled"] is enabled and baseline["consentVersion"] == int(enabled) and
            value["disabledGeneration"] == baseline["generation"] + 1 and
            value["clearedGeneration"] == value["disabledGeneration"] + 1, "INVALID_ANALYSIS_ACK")
    for name in ("pairCount", "observationKeys", "dropped", "pruned", "clockRollback"):
        integer(snapshot[name])
        require(snapshot[name] == (int(enabled) if name == "observationKeys" else 0), "INVALID_ANALYSIS_COUNTS")
    observation = snapshot["observation"]
    if enabled:
        key = {"kind": "NO_MATCH", "reason": "NO_MATCH_AT_CONFIRMATION", "codeKind": "LIU",
               "language": "TRADITIONAL", "codeSnapshot": "v", "unavailableReason": None}
        fixed(observation, key.keys() | {"count", "firstSeenUtcMs", "lastSeenUtcMs"})
        require(all(observation[name] == expected for name, expected in key.items()), "INVALID_ANALYSIS_KEY")
        integer(observation["count"], 1)
        integer(observation["firstSeenUtcMs"], 1)
        integer(observation["lastSeenUtcMs"], observation["firstSeenUtcMs"])
        require(observation["count"] == ANALYSIS_REPETITIONS and snapshot["sha256"] != baseline["sha256"], "INVALID_ANALYSIS_COUNTS")
    else:
        require(observation is None and all(snapshot[name] == baseline[name] for name in ("bytes", "sha256")),
                "ANALYSIS_OFF_CHANGED")


def validate_terminal(value, config):
    fields = {"schemaVersion", "runId", "mode", "cohort", "phase", "success", "failure",
              "zipFile", "zipBytes", "zipSha256", "disabledQuiet"}
    failures = RUNNER_FAILURES
    if config.analysis_mode is not None:
        fields |= analysis_identity(config).keys() | {"analysisCost", "analysisCleanup"}
        failures = failures | ANALYSIS_FAILURES
    fixed(value, fields)
    identity(value, config)
    require(value["phase"] == "done" and type(value["success"]) is bool, "INVALID_TERMINAL")
    if config.analysis_mode is not None:
        cleanup = value["analysisCleanup"]
        if value["success"]:
            require(cleanup == "cleared", "INVALID_ANALYSIS_CLEANUP")
            validate_analysis_cost(value["analysisCost"], config.analysis_mode)
        else:
            require(cleanup in ("untouched", "cleared", "unconfirmed") and value["analysisCost"] is None and
                    (cleanup != "unconfirmed" or value["failure"] == "RESTORE"), "INVALID_ANALYSIS_CLEANUP")
    if not value["success"]:
        require(isinstance(value["failure"], str) and value["failure"] in failures and
                all(value[k] is None for k in ("zipFile", "zipBytes", "zipSha256", "disabledQuiet")), "INVALID_TERMINAL")
        return value
    require(value["failure"] is None, "INVALID_TERMINAL")
    if config.mode == "disabled":
        require(value["disabledQuiet"] is True and all(value[k] is None for k in ("zipFile", "zipBytes", "zipSha256")), "INVALID_DISABLED_RESULT")
    else:
        integer(value["zipBytes"], 1)
        require(value["zipBytes"] <= MAX_ZIP and value["zipFile"] == "result.zip" and
                isinstance(value["zipSha256"], str) and HEX64.fullmatch(value["zipSha256"]) and value["disabledQuiet"] is None,
                "INVALID_ZIP_RESULT")
    return value


def validate_done(value, config):
    validate_terminal(value, config)
    require(value["success"], "RUNNER_FAILED")
    return value


def load_proof(config):
    proof = read_json(config.proof.read_bytes(), 16_384)
    fixed(proof, {"kind", "sourceInventorySha256", "metadataSourceCommit", "metadataSourceOrigin", "app", "test"})
    require(proof["kind"] == "dirty release-type local candidate, not a published release" and
            isinstance(proof["sourceInventorySha256"], str) and HEX64.fullmatch(proof["sourceInventorySha256"]) and
            isinstance(proof["metadataSourceCommit"], str) and re.fullmatch(r"[0-9a-f]{7,40}", proof["metadataSourceCommit"]) and
            proof["metadataSourceOrigin"] in {"gradle-property", "distribution-git-head"}, "INVALID_SOURCE_PROOF")
    for key, path in (("app", config.target_apk), ("test", config.test_apk)):
        item = proof[key]
        fixed(item, {"sha256", "bytes", "certificateSha256"})
        integer(item["bytes"], 1)
        require(item["bytes"] <= 67_108_864 and isinstance(item["sha256"], str) and HEX64.fullmatch(item["sha256"]), "INVALID_APK_PROOF")
        require(isinstance(item["certificateSha256"], str), "INVALID_CERTIFICATE")
        try:
            RELEASE.check_signer("Signer #1 certificate SHA-256 digest: " + item["certificateSha256"])
        except SystemExit:
            raise HarnessError("INVALID_CERTIFICATE") from None
        require(path.stat().st_size == item["bytes"] and sha256(path.read_bytes()).hexdigest() == item["sha256"], "LOCAL_APK_MISMATCH")
    return proof


def verify_installed(adb, proof):
    for package, key in ((PACKAGE, "app"), (PACKAGE + ".test", "test")):
        lines = adb.shell("pm path " + package).strip().splitlines()
        require(len(lines) == 1 and lines[0].startswith("package:"), "INSTALLED_APK_PATH")
        path = lines[0][len("package:"):]
        require(re.fullmatch(r"/data/app/[A-Za-z0-9_.~+=/-]+\.apk", path), "INSTALLED_APK_PATH")
        result = adb.shell("sha256sum " + shlex.quote(path)).strip().split()
        require(len(result) == 2 and result[1] == path and result[0] == proof[key]["sha256"], "INSTALLED_APK_MISMATCH")


@dataclass(frozen=True)
class Workload:
    steps: list
    criteria: list
    trace_not_applicable: list
    yaml_sha256: str
    input_sha256: str


def load_chinese_workload():
    import yaml
    data = (ROOT / "testpilot/liu_kai_testpilot/cases/soft-chinese-fast-order-control.yaml").read_bytes()
    value = yaml.safe_load(data)
    steps = [step for step in value["steps"] if step["action"] != "touch_trace"]
    require(all(s["action"] in {"ime_state", "rollover", "wait", "read_field"} for s in steps), "UNSUPPORTED_WORKLOAD_STEP")
    trace = [c for c in value["pass_criteria"] if c["field"].startswith("trace-")]
    criteria = [c for c in value["pass_criteria"] if not c["field"].startswith("trace-")]
    inputs = [{k: step[k] for k in ("id", "keys", "interval_ms", "hold_ms")} for step in steps if step["action"] == "rollover"]
    require([(s["interval_ms"], s["hold_ms"], len(s["keys"])) for s in inputs] == [(40, 50, 75), (80, 100, 75)], "WORKLOAD_CONTRACT_CHANGED")
    return Workload(steps, criteria, trace, sha256(data).hexdigest(),
                    sha256(json.dumps(inputs, sort_keys=True, separators=(",", ":")).encode()).hexdigest())


def load_analysis_cost_workload():
    import yaml
    data = (ROOT / "shared/testdata/performance/analysis-cost.yaml").read_bytes()
    value = yaml.safe_load(data)
    require(value == {"id": "analysis-cost", "sequence": ["v", "space", "q", "space"],
                      "repetitions": ANALYSIS_REPETITIONS, "interval_ms": 80, "hold_ms": 100} and
            all(type(value[key]) is int for key in ("repetitions", "interval_ms", "hold_ms")), "WORKLOAD_CONTRACT_CHANGED")
    keys = value["sequence"] * value["repetitions"]
    interval, hold = value["interval_ms"], value["hold_ms"]
    rollover = {"id": "type-analysis", "keys": keys, "interval_ms": interval, "hold_ms": hold}
    steps = [{"id": "before", "action": "ime_state"}, {"action": "rollover", **rollover},
             {"id": "wait-analysis", "action": "wait", "ms": 500},
             {"id": "read-analysis", "action": "read_field", "field": "plain"},
             {"id": "after", "action": "ime_state"}]
    # Independent text oracle: no-match v commits one space; q commits 中.
    expected = {"read-analysis.text": " 中" * ANALYSIS_REPETITIONS,
                "type-analysis.timing.requested_down_ms": list(range(0, 128 * 80, 80))}
    for endpoint in ("before", "after"):
        for field, result in {"mode": "CHINESE", "language": "TRADITIONAL", "composing": "",
                              "failure_hint": False, "doctor_input_scope": "ORDINARY"}.items():
            expected[f"{endpoint}.{field}"] = result
    criteria = [{"field": field, "operator": "equals", "value": result} for field, result in expected.items()]
    criteria.extend({"field": f"type-analysis.timing.{field}", "operator": "length", "value": length}
                    for field, length in (("host_down_ms", 128), ("host_down_intervals_ms", 127)))
    return Workload(steps, criteria, [], sha256(data).hexdigest(),
                    sha256(json.dumps([rollover], sort_keys=True, separators=(",", ":")).encode()).hexdigest())


def checked_step(executor, step, deadline, rows=None):
    deadline.remaining()
    result = executor.execute(step)
    if rows is not None:
        rows[step["id"]] = result
    deadline.remaining()
    require(isinstance(result, dict) and result.get("success") is True, "STEP_FAILED")
    return result


def execute_workload(executor, workload, deadline, report=None):
    report = {} if report is None else report
    rows = report["steps"] = {}
    for step in workload.steps:
        checked_step(executor, step, deadline, rows)
    passed, criteria = evaluate(workload.criteria, {"steps": rows})
    report["criteria"] = criteria
    require(passed, "ORACLE_FAILED")
    return report


def validate_zip(data, config):
    require(0 < len(data) <= MAX_ZIP, "ZIP_LIMIT")
    # Reuse the canonical export analyzer; no second Store/parser lives in the harness.
    try:
        with tempfile.TemporaryDirectory(prefix="liukai-release-analysis-") as directory:
            path = Path(directory) / "performance.zip"
            path.write_bytes(data)
            report = ANALYZER.analyze_zip(path)
        require(report["summary"]["sampleCount"] > 0, "EMPTY_OR_INVALID_CHAIN")
        phases = set()
        for run in report["runs"]:
            require(run["spans"]["mode"] == config.mode, "ZIP_MODE_MISMATCH")
            phases.update(phase for phase, counts in run["spans"]["phases"].items() if counts["eligibleCount"])
        require({"dispatch", "engine_handle", "commit_return", "action_return", "candidate_draw"} <= phases, "INCOMPLETE_CHAIN")
        if config.mode == "benchmark_on":
            with zipfile.ZipFile(io.BytesIO(data)) as archive:
                for name in archive.namelist():
                    if name.endswith("-spans.json"):
                        document = read_json(archive.read(name), 262_144)
                        require(all(sample["doctorLink"] is not None for sample in document["samples"]), "MISSING_ON_LINK")
        return report
    except (OSError, ValueError, RecursionError, zipfile.BadZipFile):
        raise HarnessError("INVALID_ZIP") from None


def _save(path, value):
    path.write_text(json.dumps(value, ensure_ascii=True, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def run_round(config, adb, executor, launch, deadline):
    validate_config(config)
    require(not config.result_dir.exists() or config.result_dir.is_dir() and not any(config.result_dir.iterdir()), "STALE_RESULT_DIR")
    config.result_dir.mkdir(parents=True, exist_ok=True)
    receipt = {"schemaVersion": 1, "runId": config.run_id, "mode": config.mode, "cohort": config.cohort,
               "workload": config.workload, "success": False, "failure": None,
               "traceOracle": "not_applicable_release_no_debug_trace", "originalDebugCasePassed": False,
               "hostClockDomain": "monotonic_seconds", "hostStarted": deadline.clock(),
               "measurementDeadlineSeconds": config.deadline_seconds,
               "hostHarnessSha256": sha256(Path(__file__).read_bytes()).hexdigest(),
               "hostAnalyzerSha256": sha256(Path(ANALYZER.__file__).read_bytes()).hexdigest()}
    receipt.update(analysis_identity(config))
    process = None
    completed = False
    runner_exited = False
    instrumentation_output = b""
    ime_changed = False
    phase = None
    rows = {"setup": [], "warmup": None, "measuring": None}
    mailbox = mailbox_dir(config.run_id)

    def read(name, limit=4096):
        deadline.remaining()
        command = f"if [ -f {shlex.quote(mailbox + '/' + name)} ]; then head -c {limit + 1} {shlex.quote(mailbox + '/' + name)}; fi"
        return adb.run(["exec-out", "sh", "-c", command], timeout=min(10, deadline.remaining())).stdout

    def signal(name, value):
        raw = json.dumps({"schemaVersion": 1, "runId": config.run_id, "mode": config.mode, "cohort": config.cohort,
                          "phase": value, **analysis_identity(config)}, separators=(",", ":")).encode()
        path = mailbox + "/" + name
        temporary = path + ".tmp"
        # adb push completes its file-transfer protocol; exec-in can return while remote cat
        # still waits for EOF, leaving the subsequent mv unexecuted. Never publish partial bytes.
        with tempfile.TemporaryDirectory(prefix="liukai-release-control-") as directory:
            local = Path(directory) / name
            local.write_bytes(raw)
            adb.run(["push", str(local), temporary], timeout=min(10, deadline.remaining()))
        require(adb.run(["exec-out", "head", "-c", "4097", temporary],
                        timeout=min(10, deadline.remaining())).stdout == raw, "CONTROL_TRANSFER_MISMATCH")
        adb.shell("mv " + shlex.quote(temporary) + " " + shlex.quote(path), timeout=min(10, deadline.remaining()))
        require(adb.run(["exec-out", "head", "-c", "4097", path],
                        timeout=min(10, deadline.remaining())).stdout == raw, "CONTROL_PUBLISH_MISMATCH")

    def ready(expected):
        while True:
            raw = read("ready.json")
            if raw:
                value = validate_ready(read_json(raw), config)
                if value["phase"] == expected:
                    return value
                require(expected == "measuring" and value["phase"] == "warmup", "STALE_PHASE")
            failure = read("done.json")
            if failure:
                validate_done(read_json(failure), config)
                raise HarnessError("EARLY_DONE")
            require(process.poll() is None, "RUNNER_EXITED")
            deadline.sleep(0.1)

    def setup():
        adb.shell("ime enable " + IME)
        adb.shell("ime set " + IME)
        adb.shell("settings put secure show_ime_with_hard_keyboard 1")
        values = []
        for action, extra in (("launch_host", {}), ("tap_field", {"field": "plain"}),
                              ("await_bound", {}), ("ime_window", {"expect": True}), ("ime_state", {})):
            result = checked_step(executor, {"id": "setup-" + action, "action": action, **extra}, deadline)
            values.append(result)
            if action == "ime_window":
                require(result["captured"].get("visible") is True, "IME_NOT_VISIBLE")
            if action == "ime_state":
                require(result["captured"].get("mode") == "CHINESE" and result["captured"].get("table_loaded") is True and
                        result["captured"].get("doctor_input_scope") == "ORDINARY", "UNSAFE_OR_WRONG_INPUT_SCOPE")
        return values

    try:
        proof = load_proof(config)
        receipt["releaseProof"] = proof
        verify_installed(adb, proof)
        if config.analysis_mode is not None:
            verify_analysis_fixture(adb)
        require(adb.shell(f"if [ -e {shlex.quote(mailbox)} ]; then printf EXISTS; else printf ABSENT; fi").strip() == "ABSENT", "STALE_MAILBOX")
        workload = load_chinese_workload() if config.analysis_mode is None else load_analysis_cost_workload()
        receipt.update(caseYamlSha256=workload.yaml_sha256, inputSequenceSha256=workload.input_sha256,
                       traceCriteriaNotApplicable=workload.trace_not_applicable,
                       cohortLimitation="process-start cohort; unsafe pre-EditorInfo table load is not an observed field span")
        adb.shell("ime disable " + IME)
        ime_changed = True
        command = [config.adb, "-s", config.serial, "shell", "am", "instrument", "-w", "-r",
                   "-e", "runId", config.run_id, "-e", "mode", config.mode, "-e", "cohort", config.cohort,
                   "-e", "deadlineMs", str(config.deadline_seconds * 1000)]
        for key, value in analysis_identity(config).items():
            command.extend(("-e", key, value))
        command.append(COMPONENT)
        deadline.remaining()
        process = launch(command)
        ready("warmup")
        phase = "warmup"
        rows["setup"].append(setup())
        if config.cohort == "warm":
            rows["warmup"] = {}
            execute_workload(executor, workload, deadline, rows["warmup"])
        # launch_host uses -S only for the testhost; never force-stop the measured IME.
        rows["setup"].append(setup())
        signal("warmup.done", "warmup_done")
        ready("measuring")
        phase = "measuring"
        deadline.sleep(1.0)
        rows["measuring"] = {}
        execute_workload(executor, workload, deadline, rows["measuring"])
        _save(config.result_dir / "step-results.json", rows)
        signal("finish.signal", "finish")
        while not (raw := read("done.json")):
            require(process.poll() is None, "RUNNER_EXITED")
            deadline.sleep(0.1)
        result = validate_done(read_json(raw), config)
        receipt["done"] = result
        if config.mode != "disabled":
            data = read("result.zip", MAX_ZIP)
            require(len(data) == result["zipBytes"] and sha256(data).hexdigest() == result["zipSha256"], "ZIP_HASH_MISMATCH")
            analysis = validate_zip(data, config)
            require(all(run["spans"]["build"]["sourceCommit"] == proof["metadataSourceCommit"] and
                        run["spans"]["build"]["sourceOrigin"] == proof["metadataSourceOrigin"] for run in analysis["runs"]), "ZIP_SOURCE_MISMATCH")
            (config.result_dir / "performance.zip").write_bytes(data)
        else:
            analysis = {"mode": "disabled", "disabledQuiet": True, "internalSpans": "not_collected"}
        _save(config.result_dir / "analysis.json", analysis)
        output, _ = process.communicate(timeout=deadline.remaining())
        runner_exited = True
        instrumentation_output = output
        require(len(output) <= 65_536, "INSTRUMENTATION_OUTPUT_LIMIT")
        (config.result_dir / "instrumentation.txt").write_bytes(output)
        require(process.returncode == 0 and b"RELEASE_HARNESS_COMPLETE" in output and
                re.findall(rb"(?m)^INSTRUMENTATION_CODE: (-?\d+)\r?$", output) == [b"-1"], "INSTRUMENTATION_FAILED")
        completed = True
        receipt["success"] = True
        return receipt
    except Exception as failure:
        receipt["failure"] = str(failure) if isinstance(failure, HarnessError) else "HOST_OPERATION_FAILED"
        raise
    finally:
        receipt["measurementFinished"] = deadline.clock()
        deadline.begin_cleanup()  # Separate, fixed restoration wait; never another input/measurement.
        cleanup = {"state": "unconfirmed", "deadlineSeconds": CLEANUP_SECONDS,
                   "runnerStarted": process is not None, "runnerExited": runner_exited,
                   "imeReloaded": False, "requiresActiveRunnerCheck": True}
        try:
            if process is not None:
                if not runner_exited:
                    if phase == "warmup":
                        signal("warmup.done", "warmup_done")
                    if phase is not None:
                        signal("finish.signal", "finish")
                    output, _ = process.communicate(timeout=deadline.remaining())
                    runner_exited = True
                    instrumentation_output = output
                    (config.result_dir / "instrumentation.txt").write_bytes(output[:65_536])
                cleanup["runnerExited"] = runner_exited
                terminal = validate_terminal(read_json(read("done.json")), config)
                receipt["done"] = terminal
                code = b"-1" if terminal["success"] else b"0"
                marker = b"RELEASE_HARNESS_COMPLETE" if terminal["success"] else b"RELEASE_HARNESS_FAILED"
                # done is published only after Runner finally. RESTORE explicitly denies that proof.
                require(terminal["failure"] != "RESTORE" and process.returncode == 0 and marker in instrumentation_output and
                        re.findall(rb"(?m)^INSTRUMENTATION_CODE: (-?\d+)\r?$", instrumentation_output) == [code], "CLEANUP_UNCONFIRMED")
            if ime_changed:
                for command in ("ime disable " + IME, "ime enable " + IME, "ime set " + IME):
                    deadline.remaining()
                    adb.shell(command)
                cleanup["imeReloaded"] = True
            cleanup["state"] = "confirmed"
            cleanup["requiresActiveRunnerCheck"] = False
        except Exception:
            # Do not kill the measured target or start a new trial while its restoration is unknown.
            cleanup["runnerExited"] = runner_exited
        receipt["cleanup"] = cleanup
        receipt["hostFinished"] = deadline.clock()
        if completed and cleanup["state"] != "confirmed":
            receipt["success"] = False
            receipt["failure"] = "CLEANUP_UNCONFIRMED"
        _save(config.result_dir / "step-results.json", rows)
        _save(config.result_dir / "receipt.json", receipt)
        if completed and cleanup["state"] != "confirmed":
            raise HarnessError("CLEANUP_UNCONFIRMED")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("adb", "serial", "mode", "cohort", "workload"):
        parser.add_argument("--" + name, required=True)
    for name in ("target-apk", "test-apk", "proof", "result-dir"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--run-id", default=None)
    parser.add_argument("--deadline-seconds", type=int, default=120)
    parser.add_argument("--analysis-mode", choices=("off", "on"))
    args = parser.parse_args(argv)
    try:
        config = Config(args.adb, args.serial, args.mode, args.cohort, args.workload, args.target_apk, args.test_apk,
                        args.proof, args.result_dir, args.run_id or uuid.uuid4().hex, args.deadline_seconds, args.analysis_mode)
        validate_config(config)
        deadline = Deadline(config.deadline_seconds)
        def runner(command, stdin, timeout):
            proc = subprocess.run(command, input=stdin, capture_output=True, timeout=min(timeout, deadline.remaining()))
            return CompletedCall(proc.returncode, proc.stdout, proc.stderr)
        adb = Adb(config.adb, config.serial, runner=runner, sleep=deadline.sleep)
        executor = StepExecutor(adb, DeviceConfig(repo_root=str(ROOT)), sleep=deadline.sleep)
        receipt = run_round(config, adb, executor,
                            lambda command: subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT), deadline)
        print(json.dumps({"runId": config.run_id, "success": receipt["success"]}))
        return 0
    except (HarnessError, AdbError, OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
        print("error: release round failed; inspect receipt.cleanup and retained evidence; do not retry while cleanup is unconfirmed", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
