import copy
from hashlib import sha256
import importlib.util
import io
import json
from pathlib import Path
import shlex
import sys
import subprocess
import tempfile
import unittest
import zipfile


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/benchmark-android-release.py"
spec = importlib.util.spec_from_file_location("benchmark_android_release", SCRIPT)
harness = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = harness
spec.loader.exec_module(harness)
RUN_ID = "a" * 32
ANALYSIS_KEYS = ["v", "space", "q", "space"] * 32
ANALYSIS_TEXT = " 中" * 32


def analysis_identity(config):
    mode = getattr(config, "analysis_mode", None)
    return {"workload": "analysis-cost", "analysisMode": mode} if mode is not None else {}


def analysis_cost(config):
    enabled = config.analysis_mode == "on"
    return {
        "baseline": {"bytes": 57, "sha256": "a" * 64, "generation": 10,
                     "captureEnabled": enabled, "consentVersion": int(enabled)},
        "snapshot": {"bytes": 152 if enabled else 57, "sha256": ("b" if enabled else "a") * 64,
                     "pairCount": 0, "observationKeys": int(enabled), "dropped": 0, "pruned": 0,
                     "clockRollback": 0,
                     "observation": {"kind": "NO_MATCH", "reason": "NO_MATCH_AT_CONFIRMATION", "codeKind": "LIU",
                                     "language": "TRADITIONAL", "codeSnapshot": "v", "unavailableReason": None,
                                     "count": 32, "firstSeenUtcMs": 123, "lastSeenUtcMs": 456} if enabled else None},
        "disabledGeneration": 11,
        "clearedGeneration": 12,
    }


def span_document(mode="benchmark_off"):
    phases = ("dispatch", "engine_handle", "commit_return", "action_return", "candidate_draw")
    return {"format": "liukai-android-performance", "schemaVersion": 1,
            "clockDomain": "elapsedRealtimeNanos", "mode": mode,
            "build": {"version": "0.0.0", "sourceCommit": "0000000", "sourceOrigin": "gradle-property"},
            "samples": [{"sequence": i, "actionSequence": 1, "doctorLink": None if mode == "benchmark_off" else
                         {"producerId": 1, "sessionId": 2, "epoch": 0, "operationId": 3},
                         "phase": phase, "startNs": 100, "durationNs": 1, "result": "ok"}
                        for i, phase in enumerate(phases, 1)], "dropped": 0}


def zip_fixture(mode="benchmark_off", mutate=None):
    base = "input-performance-" + "b" * 32
    spans = span_document(mode)
    context = {"format": "liukai-android-performance-context", "schemaVersion": 2,
               "createdUtcMs": 1, "storeRunId": "c" * 32, "generation": 1, "kind": "batch",
               "spanFile": base + "-spans.json", "dropped": 0, "droppedEpisodes": 0,
               "contendedDropped": 0, "episode": None, "resources": []}
    if mutate:
        mutate(spans, context)
    documents = {base + "-spans.json": json.dumps(spans).encode(),
                 base + "-context.json": json.dumps(context).encode()}
    summary = {"sampleCount": len(spans["samples"]), "episodeCount": 0, "dropped": 0,
               "droppedEpisodes": 0, "contendedDropped": 0,
               "rawBytes": sum(map(len, documents.values())), "fileCount": 2}
    manifest = {"format": "liukai-android-performance-export", "schemaVersion": 1,
                "files": [{"name": name, "sizeBytes": len(data), "sha256": sha256(data).hexdigest()}
                          for name, data in documents.items()], "summary": summary}
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as archive:
        for name, data in documents.items():
            archive.writestr(name, data)
        archive.writestr("manifest.json", json.dumps(manifest))
    return out.getvalue()


class Clock:
    def __init__(self):
        self.now = 0.0
        self.sleeps = []

    def __call__(self):
        return self.now

    def sleep(self, seconds):
        self.sleeps.append(seconds)
        self.now += seconds


class FakeProcess:
    output = b"INSTRUMENTATION_RESULT: stream=RELEASE_HARNESS_COMPLETE\nINSTRUMENTATION_CODE: -1\n"

    def poll(self):
        return None

    def communicate(self, timeout=None):
        return self.output, None

    returncode = 0

    def terminate(self):
        pass

    def kill(self):
        pass


class FakeAdb:
    def __init__(self, config, proof, zip_bytes):
        self.config, self.proof, self.zip_bytes = config, proof, zip_bytes
        self.events = []
        self.phase = "warmup"
        self.finished = False
        self.stale = False
        self.installed_bad = False
        self.files = {}
        self.uploads = []
        self.published = []
        self.transport_fault = None
        self.fixture_valid = True
        self.ready_changes = {}
        self.terminal_changes = {}

    def shell(self, command, timeout=60):
        self.events.append(command)
        if command == "getprop ro.kernel.qemu":
            return "1" if self.fixture_valid else "0"
        if command == "id -u":
            return "2000"
        if command == "am get-current-user":
            return "0"
        if "liu-kai-analysis-service-fixture" in command:
            return "liu-kai-analysis-service-v1\n"
        if command.startswith("pm path "):
            package = command.split()[-1]
            return f"package:/data/app/{package}/base.apk\n"
        if command.startswith("sha256sum "):
            key = "test" if ".liukai.test/" in command else "app"
            digest = "0" * 64 if self.installed_bad else self.proof[key]["sha256"]
            return digest + "  " + command.split(" ", 1)[1].strip("'") + "\n"
        if "ABSENT" in command:
            return "ABSENT"
        if command.startswith("mv "):
            _, temporary, final = shlex.split(command)
            if self.transport_fault == "publish":
                raise harness.AdbError("synthetic publish failure")
            raw = self.files.pop(temporary)
            self.files[final] = raw
            self.published.append((final, raw))
            control = json.loads(raw)
            if control["phase"] == "warmup_done":
                self.phase = "measuring"
            if control["phase"] == "finish":
                self.finished = True
            return ""
        return ""

    def run(self, args, stdin=None, timeout=60):
        self.events.append((args, stdin))
        command = args[-1]
        if args[0] == "push":
            self.assert_push_args(args, stdin, timeout)
            raw = Path(args[1]).read_bytes()
            self.uploads.append((args[2], raw))
            if self.transport_fault == "push":
                raise harness.AdbError("synthetic push failure")
            self.files[args[2]] = raw[:-1] if self.transport_fault == "partial_push" else raw
            return harness.CompletedCall(0, b"1 file pushed", b"")
        if args[:2] == ["exec-out", "head"]:
            raw = self.files.get(args[-1], b"")
            if self.transport_fault == "readback" and args[-1].endswith("warmup.done"):
                raw += b"\n"
            return harness.CompletedCall(0, raw, b"")
        if "ready.json" in command:
            value = {"schemaVersion": 1, "runId": "d" * 32 if self.stale else self.config.run_id,
                     "mode": self.config.mode, "cohort": self.config.cohort,
                     "phase": self.phase, "deadlineMs": self.config.deadline_seconds * 1000,
                     **analysis_identity(self.config), **self.ready_changes}
            return harness.CompletedCall(0, json.dumps(value).encode(), b"")
        if "done.json" in command:
            value = {**done(self.config, self.zip_bytes), **self.terminal_changes}
            return harness.CompletedCall(0, json.dumps(value).encode() if self.finished else b"", b"")
        if "result.zip" in command:
            return harness.CompletedCall(0, self.zip_bytes, b"")
        raise AssertionError("unexpected fake adb command")

    @staticmethod
    def assert_push_args(args, stdin, timeout):
        if len(args) != 3 or stdin is not None or not 0 < timeout <= 10:
            raise AssertionError("push must use one local file, fixed remote temporary path and bounded timeout")


class FakeExecutor:
    def __init__(self, adb):
        self.adb = adb
        self.fail = None
        self.wrong_text = False
        self.bad_analysis_state = {}
        self.analysis_down_count = 128

    def execute(self, step):
        self.adb.events.append(("step", step["id"], step["action"]))
        if step["id"] == self.fail:
            return {"success": False, "output": "synthetic failure", "captured": {}}
        captured = {}
        if step["action"] == "rollover":
            captured = {"timing": {"requested_down_ms": list(range(75)), "host_down_intervals_ms": [40] * 74}}
            if step["id"] == "type-analysis":
                captured["timing"] = {"requested_down_ms": list(range(0, 128 * 80, 80)),
                                      "host_down_ms": list(range(0, self.analysis_down_count * 80, 80)),
                                      "host_down_intervals_ms": [80] * (self.analysis_down_count - 1)}
        elif step["action"] == "ime_state":
            captured = {"mode": "CHINESE", "failure_hint": False, "doctor_input_scope": "ORDINARY", "table_loaded": True}
            captured.update(language="TRADITIONAL", composing="")
            if step["id"] == "after":
                captured.update(self.bad_analysis_state)
        elif step["action"] == "ime_window":
            captured = {"visible": True}
        elif step["action"] == "read_field":
            captured = {"text": "wrong" if self.wrong_text else "人日和雪忠人雨" * (3 if step["id"] == "read-40" else 6)}
            if step["id"] == "read-analysis":
                captured["text"] = ANALYSIS_TEXT[1:] if self.wrong_text else ANALYSIS_TEXT
        return {"success": True, "output": "synthetic fixture", "captured": captured}


def done(config, data):
    disabled = config.mode == "disabled"
    value = {"schemaVersion": 1, "runId": config.run_id, "mode": config.mode, "cohort": config.cohort,
             "phase": "done", "success": True, "failure": None,
             "zipFile": None if disabled else "result.zip", "zipBytes": None if disabled else len(data),
             "zipSha256": None if disabled else sha256(data).hexdigest(), "disabledQuiet": True if disabled else None}
    if identity := analysis_identity(config):
        value.update(identity, analysisCleanup="cleared", analysisCost=analysis_cost(config))
    return value


class HarnessTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        base = Path(self.temp.name)
        app, test = base / "target.apk", base / "test.apk"
        app.write_bytes(b"synthetic-target")
        test.write_bytes(b"synthetic-test")
        self.proof = {"kind": "dirty release-type local candidate, not a published release",
                      "sourceInventorySha256": "e" * 64, "metadataSourceCommit": "0000000",
                      "metadataSourceOrigin": "gradle-property"}
        for key, path in (("app", app), ("test", test)):
            self.proof[key] = {"sha256": sha256(path.read_bytes()).hexdigest(), "bytes": path.stat().st_size,
                               "certificateSha256": harness.SIGNER_SHA256}
        proof = base / "proof.json"
        proof.write_text(json.dumps(self.proof))
        self.config = harness.Config("adb", "emulator-5580", "benchmark_off", "cold", "chinese",
                                     app, test, proof, base / "result", RUN_ID, 120)
        self.clock = Clock()

    def cost_config(self, toggle="on", **changes):
        return harness.replace(self.config, **{"workload": "analysis-cost", "analysis_mode": toggle, **changes})

    def test_analysis_workload_requires_explicit_dimension_with_same_doctor_mode(self):
        for mode in ("off", "on"):
            harness.validate_config(self.cost_config(mode))

    def test_invalid_analysis_dimension_is_rejected_even_on_legacy_workload(self):
        for changes in ({"workload": "chinese"}, {"mode": "benchmark_on"}, {"mode": "disabled"},
                        {"analysis_mode": None}, {"analysis_mode": "auto"}, {"serial": "physical-device"}):
            with self.subTest(changes=changes), self.assertRaises(harness.HarnessError):
                harness.validate_config(self.cost_config(**changes))

    def test_analysis_protocol_requires_exact_same_dimension_in_ready_and_done(self):
        config = self.cost_config()
        ready = {"schemaVersion": 1, "runId": RUN_ID, "mode": "benchmark_off", "cohort": "cold",
                 "workload": "analysis-cost", "analysisMode": "on", "phase": "warmup", "deadlineMs": 120000}
        for validate, fixture in ((harness.validate_ready, ready), (harness.validate_done, done(config, zip_fixture()))):
            validate(fixture, config)
            for invalid in ({**fixture, "analysisMode": "off"}, {**fixture, "workload": "chinese"},
                            {key: val for key, val in fixture.items() if key != "analysisMode"}):
                with self.subTest(fixture=invalid), self.assertRaises(harness.HarnessError):
                    validate(invalid, config)

    def test_analysis_witness_rejects_wrong_key_count_loss_or_control_proof(self):
        for mode in ("on", "off"):
            config = self.cost_config(mode)
            value = done(config, zip_fixture())
            harness.validate_done(value, config)
            for key in ("disabledGeneration", "clearedGeneration"):
                altered = copy.deepcopy(value)
                altered["analysisCost"][key] += 1
                with self.subTest(mode=mode, key=key), self.assertRaises(harness.HarnessError):
                    harness.validate_done(altered, config)
            for section, key, invalid in (("baseline", "captureEnabled", mode == "off"),
                                          ("snapshot", "observationKeys", 2), ("snapshot", "pairCount", 1),
                                          ("snapshot", "dropped", 1), ("snapshot", "pruned", 1),
                                          ("snapshot", "clockRollback", 1), ("snapshot", "bytes", 1_048_577),
                                          ("snapshot" if mode == "off" else "observation",
                                           "sha256" if mode == "off" else "codeSnapshot", "f" * 64)):
                altered = copy.deepcopy(value)
                evidence = altered["analysisCost"]
                target = evidence["snapshot"]["observation"] if section == "observation" else evidence[section]
                target[key] = invalid
                with self.subTest(mode=mode, section=section, key=key), self.assertRaises(harness.HarnessError):
                    harness.validate_done(altered, config)
            if mode == "on":
                for key, invalid in (("count", 31), ("lastSeenUtcMs", 122), ("firstSeenUtcMs", 0), ("unavailableReason", "EMPTY")):
                    altered = copy.deepcopy(value)
                    altered["analysisCost"]["snapshot"]["observation"][key] = invalid
                    with self.subTest(key=key), self.assertRaises(harness.HarnessError):
                        harness.validate_done(altered, config)

    def test_analysis_workload_uses_exact_real_key_contract_and_full_text_oracle(self):
        workload = harness.load_analysis_cost_workload()
        rollover, = [step for step in workload.steps if step["action"] == "rollover"]
        self.assertEqual((rollover["keys"], rollover["interval_ms"], rollover["hold_ms"]), (ANALYSIS_KEYS, 80, 100))
        executor = FakeExecutor(FakeAdb(self.cost_config(), self.proof, b""))
        deadline = harness.Deadline(120, self.clock, self.clock.sleep)
        harness.execute_workload(executor, workload, deadline)
        for wrong_text, down_count, state in ((True, 128, {}), (False, 127, {}),
                                               (False, 128, {"composing": "v"}), (False, 128, {"failure_hint": True}),
                                               (False, 128, {"language": "SIMPLIFIED"})):
            executor.wrong_text, executor.analysis_down_count, executor.bad_analysis_state = wrong_text, down_count, state
            with self.subTest(wrong_text=wrong_text, down_count=down_count, state=state), self.assertRaisesRegex(harness.HarnessError, "ORACLE_FAILED"):
                harness.execute_workload(executor, workload, deadline)

    def test_analysis_round_attests_dimension_and_refuses_wrong_ready_before_input(self):
        for mode in ("on", "off", "mismatch"):
            config = self.cost_config("on" if mode == "mismatch" else mode, result_dir=Path(self.temp.name) / mode)
            adb = FakeAdb(config, self.proof, zip_fixture())
            if mode == "mismatch":
                adb.ready_changes["analysisMode"] = "off"
            launches = []
            def run():
                return harness.run_round(config, adb, FakeExecutor(adb), lambda args: launches.append(args) or FakeProcess(),
                                         harness.Deadline(120, self.clock, self.clock.sleep))
            if mode == "mismatch":
                with self.assertRaisesRegex(harness.HarnessError, "STALE_OR_WRONG_ROUND"):
                    run()
                self.assertFalse(any(isinstance(event, tuple) and event[:2] == ("step", "type-analysis") for event in adb.events))
            else:
                self.assertTrue(run()["success"])
                self.assertEqual([json.loads(raw)["analysisMode"] for _, raw in adb.uploads], [mode, mode])
                command, = launches
                self.assertEqual(command[command.index("analysisMode") + 1], mode)
                self.assertEqual(command[command.index("workload") + 1], "analysis-cost")
                self.assertEqual(command[command.index("mode") + 1], "benchmark_off")
                receipt = json.loads((config.result_dir / "receipt.json").read_text())
                self.assertEqual(receipt["analysisMode"], mode)
                self.assertEqual(receipt["done"]["analysisMode"], mode)
                self.assertEqual(receipt["done"]["analysisCost"], analysis_cost(config))

    def test_analysis_nonfixture_is_rejected_before_ime_or_instrumentation_changes(self):
        config = self.cost_config()
        adb = FakeAdb(config, self.proof, zip_fixture())
        adb.fixture_valid = False
        with self.assertRaisesRegex(harness.HarnessError, "INVALID_ANALYSIS_FIXTURE"):
            harness.run_round(config, adb, FakeExecutor(adb), lambda _: self.fail("unexpected launch"),
                              harness.Deadline(120, self.clock, self.clock.sleep))
        self.assertFalse(any(isinstance(event, str) and event.startswith("ime ") for event in adb.events))

    def test_analysis_failure_or_deadline_requires_both_cleanup_confirmations(self):
        for measurement_failure, analysis_cleanup in (("ANALYSIS_WITNESS", "cleared"), ("DEADLINE", "cleared"),
                                                      ("RESTORE", "unconfirmed"), ("RESTORE", "cleared")):
            seconds = 1 if measurement_failure == "DEADLINE" else 120
            config = self.cost_config(deadline_seconds=seconds,
                                      result_dir=Path(self.temp.name) / (measurement_failure + analysis_cleanup))
            adb = FakeAdb(config, self.proof, zip_fixture())
            adb.terminal_changes.update(success=False, failure=measurement_failure, zipFile=None, zipBytes=None,
                                        zipSha256=None, disabledQuiet=None, analysisCost=None, analysisCleanup=analysis_cleanup)
            process = FakeProcess()
            process.output = f"RELEASE_HARNESS_FAILED: {measurement_failure}\nINSTRUMENTATION_CODE: 0\n".encode()
            with self.assertRaises(harness.HarnessError):
                harness.run_round(config, adb, FakeExecutor(adb), lambda _: process,
                                  harness.Deadline(seconds, self.clock, self.clock.sleep))
            receipt = json.loads((config.result_dir / "receipt.json").read_text())
            self.assertFalse(receipt["success"])
            self.assertEqual(receipt["done"]["analysisCleanup"], analysis_cleanup)
            self.assertEqual(receipt["cleanup"]["state"], "unconfirmed" if measurement_failure == "RESTORE" else "confirmed")
            self.assertEqual(receipt["cleanup"]["imeReloaded"], measurement_failure != "RESTORE")
            sent = [json.loads(raw) for _, raw in adb.uploads]
            self.assertEqual([item["phase"] for item in sent[:2]], ["warmup_done", "finish"])
            self.assertTrue(all(item["analysisMode"] == "on" for item in sent))

    def test_run_ids_and_mailbox_paths_are_not_arbitrary(self):
        self.assertEqual(harness.mailbox_dir(RUN_ID), "/sdcard/Android/data/com.hamanpaul.liukai/files/performance-harness/" + RUN_ID)
        for value in ("", "A" * 32, "a" * 31, "../" + RUN_ID, RUN_ID + ";id", "/sdcard/" + RUN_ID):
            with self.subTest(value=value), self.assertRaises(harness.HarnessError):
                harness.mailbox_dir(value)

    def test_modes_deadlines_and_cohorts_are_bounded(self):
        for field, values in {"mode": ("doctor_on", "off", ""), "cohort": ("hot", ""),
                              "deadline_seconds": (0, 121, True), "workload": ("arbitrary",)}.items():
            for value in values:
                with self.subTest(field=field, value=value), self.assertRaises(harness.HarnessError):
                    harness.validate_config(harness.replace(self.config, **{field: value}))

    def test_ready_rejects_stale_wrong_mode_unknown_fields_and_partial_json(self):
        ready = {"schemaVersion": 1, "runId": RUN_ID, "mode": "benchmark_off", "cohort": "cold",
                 "phase": "warmup", "deadlineMs": 120000}
        self.assertEqual(harness.validate_ready(ready, self.config)["phase"], "warmup")
        for changed in ({"runId": "f" * 32}, {"mode": "benchmark_on"}, {"phase": "done"},
                        {"extra": 0}, {"schemaVersion": True}, {"deadlineMs": 119000}):
            with self.subTest(changed=changed), self.assertRaises(harness.HarnessError):
                harness.validate_ready({**ready, **changed}, self.config)
        for raw in (b'{"runId":', b'[]', b'{"x":1,"x":2}', b'\xff'):
            with self.assertRaises(harness.HarnessError):
                harness.read_json(raw)

    def test_done_requires_exact_complete_same_round_artifact(self):
        value = done(self.config, zip_fixture())
        harness.validate_done(value, self.config)
        for changed in ({"zipFile": "../result.zip"}, {"zipBytes": True}, {"zipSha256": "f" * 63},
                        {"disabledQuiet": True}, {"success": False, "failure": "IO"}, {"mode": "benchmark_on"}):
            with self.subTest(changed=changed), self.assertRaises(harness.HarnessError):
                harness.validate_done({**value, **changed}, self.config)
        del value["zipSha256"]
        with self.assertRaises(harness.HarnessError):
            harness.validate_done(value, self.config)

    def test_disabled_success_has_no_zip_or_internal_timing_claim(self):
        config = harness.replace(self.config, mode="disabled")
        harness.validate_done(done(config, b""), config)
        with self.assertRaises(harness.HarnessError):
            harness.validate_done({**done(config, b""), "disabledQuiet": False}, config)
        with self.assertRaises(harness.HarnessError):
            harness.validate_done({**done(config, b""), "zipFile": "result.zip"}, config)

    def test_proof_requires_local_apk_hash_size_and_historical_signer(self):
        self.assertEqual(harness.load_proof(self.config), self.proof)
        self.config.target_apk.write_bytes(b"changed")
        with self.assertRaises(harness.HarnessError):
            harness.load_proof(self.config)
        self.config.target_apk.write_bytes(b"synthetic-target")
        bad = copy.deepcopy(self.proof)
        bad["test"]["certificateSha256"] = "0" * 64
        self.config.proof.write_text(json.dumps(bad))
        with self.assertRaises(harness.HarnessError):
            harness.load_proof(self.config)

    def test_installed_apks_must_match_supplied_proof(self):
        adb = FakeAdb(self.config, self.proof, zip_fixture())
        harness.verify_installed(adb, self.proof)
        adb.installed_bad = True
        with self.assertRaises(harness.HarnessError):
            harness.verify_installed(adb, self.proof)

    def test_original_chinese_workload_and_only_trace_oracles_are_na(self):
        workload = harness.load_chinese_workload()
        rollovers = [step for step in workload.steps if step["action"] == "rollover"]
        self.assertEqual([(s["interval_ms"], s["hold_ms"], len(s["keys"])) for s in rollovers], [(40, 50, 75), (80, 100, 75)])
        self.assertEqual(rollovers[0]["keys"], rollovers[1]["keys"])
        self.assertTrue(all(c["field"].startswith("trace-") for c in workload.trace_not_applicable))
        self.assertFalse(any(s["action"] in ("touch_trace", "import_table", "pref") for s in workload.steps))
        text = [c["value"] for c in workload.criteria if c["field"].endswith(".text")]
        self.assertEqual(text, ["人日和雪忠人雨" * 3, "人日和雪忠人雨" * 6])

    def test_step_failure_and_text_oracle_mismatch_fail_the_round(self):
        workload = harness.load_chinese_workload()
        adb = FakeAdb(self.config, self.proof, zip_fixture())
        executor = FakeExecutor(adb)
        executor.fail = "type-40"
        with self.assertRaisesRegex(harness.HarnessError, "STEP_FAILED"):
            harness.execute_workload(executor, workload, harness.Deadline(120, self.clock, self.clock.sleep))
        executor.fail = None
        executor.wrong_text = True
        with self.assertRaisesRegex(harness.HarnessError, "ORACLE_FAILED"):
            harness.execute_workload(executor, workload, harness.Deadline(120, self.clock, self.clock.sleep))

    def test_zip_hash_manifest_schema_mode_and_real_spans_are_verified(self):
        analysis = harness.validate_zip(zip_fixture(), self.config)
        self.assertEqual(analysis["summary"]["sampleCount"], 5)
        for data in (b"not-zip", zip_fixture("benchmark_on"),
                     zip_fixture(mutate=lambda spans, context: context.update(hostname="rejected")),
                     zip_fixture(mutate=lambda spans, context: spans.update(samples=[]))):
            with self.assertRaises(harness.HarnessError):
                harness.validate_zip(data, self.config)

    def test_zip_entries_cannot_escape_or_duplicate(self):
        out = io.BytesIO()
        with zipfile.ZipFile(out, "w") as archive:
            archive.writestr("../outside", "bad")
        with self.assertRaises(harness.HarnessError):
            harness.validate_zip(out.getvalue(), self.config)

    def test_warm_round_orders_setup_warmup_clear_measure_baseline_finish(self):
        config = harness.replace(self.config, cohort="warm")
        adb = FakeAdb(config, self.proof, zip_fixture())
        process = FakeProcess()
        def launch(command):
            adb.events.append(("launch", command))
            return process
        receipt = harness.run_round(config, adb, FakeExecutor(adb), launch,
                                    harness.Deadline(120, self.clock, self.clock.sleep))
        self.assertTrue(receipt["success"])
        self.assertEqual(receipt["cleanup"]["state"], "confirmed")
        self.assertEqual(receipt["traceOracle"], "not_applicable_release_no_debug_trace")
        self.assertFalse(receipt["originalDebugCasePassed"])
        events = adb.events
        self.assertLess(events.index("ime disable com.hamanpaul.liukai/.ime.LiuKaiImeService"),
                        next(i for i, e in enumerate(events) if isinstance(e, tuple) and e[0] == "launch"))
        controls = [json.loads(raw)["phase"] for _, raw in adb.uploads]
        self.assertEqual(controls, ["warmup_done", "finish"])
        self.assertFalse(any(isinstance(e, tuple) and isinstance(e[0], list) and e[0][0] == "exec-in" for e in events))
        for (temporary, raw), (final, published) in zip(adb.uploads, adb.published):
            phase = json.loads(raw)["phase"]
            name = "warmup.done" if phase == "warmup_done" else "finish.signal"
            self.assertEqual(temporary, harness.mailbox_dir(config.run_id) + "/" + name + ".tmp")
            self.assertEqual(final, temporary[:-4])
            self.assertEqual(raw, published)
            self.assertEqual(raw, json.dumps({"schemaVersion": 1, "runId": config.run_id, "mode": config.mode,
                                             "cohort": config.cohort, "phase": phase}, separators=(",", ":")).encode())
            reads = [e[0][-1] for e in events if isinstance(e, tuple) and isinstance(e[0], list) and e[0][:2] == ["exec-out", "head"]]
            self.assertIn(temporary, reads)
            self.assertIn(final, reads)
        self.assertEqual(sum(isinstance(e, tuple) and e[:2] == ("step", "type-40") for e in events), 2)
        self.assertIn(1.0, self.clock.sleeps)
        self.assertTrue((config.result_dir / "performance.zip").is_file())
        self.assertTrue((config.result_dir / "analysis.json").is_file())
        self.assertEqual(adb.events[-3:], ["ime disable " + harness.IME, "ime enable " + harness.IME, "ime set " + harness.IME])

    def test_failed_partial_push_publish_or_wrong_ack_cannot_start_measurement(self):
        for fault in ("push", "partial_push", "publish", "readback"):
            with self.subTest(fault=fault):
                config = harness.replace(self.config, result_dir=Path(self.temp.name) / fault)
                adb = FakeAdb(config, self.proof, zip_fixture())
                adb.transport_fault = fault
                with self.assertRaises((harness.HarnessError, harness.AdbError)):
                    harness.run_round(config, adb, FakeExecutor(adb), lambda command: FakeProcess(),
                                      harness.Deadline(120, self.clock, self.clock.sleep))
                receipt = json.loads((config.result_dir / "receipt.json").read_text())
                self.assertFalse(receipt["success"])
                self.assertFalse(any(isinstance(e, tuple) and e[:2] == ("step", "type-40") for e in adb.events))
                if fault != "readback":
                    self.assertEqual(adb.published, [])
                    self.assertNotIn(harness.mailbox_dir(config.run_id) + "/warmup.done", adb.files)

    def test_receipt_identifies_actual_host_harness_and_analyzer_sources(self):
        adb = FakeAdb(self.config, self.proof, zip_fixture())
        receipt = harness.run_round(self.config, adb, FakeExecutor(adb), lambda command: FakeProcess(),
                                    harness.Deadline(120, self.clock, self.clock.sleep))
        self.assertEqual(receipt["hostHarnessSha256"], sha256(SCRIPT.read_bytes()).hexdigest())
        self.assertEqual(receipt["hostAnalyzerSha256"], sha256((ROOT / "scripts/analyze-input-performance.py").read_bytes()).hexdigest())

    def test_failed_workload_preserves_completed_and_failed_step_evidence(self):
        adb = FakeAdb(self.config, self.proof, zip_fixture())
        executor = FakeExecutor(adb)
        executor.fail = "type-40"
        with self.assertRaisesRegex(harness.HarnessError, "STEP_FAILED"):
            harness.run_round(self.config, adb, executor, lambda command: FakeProcess(),
                              harness.Deadline(120, self.clock, self.clock.sleep))
        rows = json.loads((self.config.result_dir / "step-results.json").read_text())
        self.assertTrue(rows["measuring"]["steps"]["before"]["success"])
        self.assertFalse(rows["measuring"]["steps"]["type-40"]["success"])
        self.assertEqual(rows["measuring"]["steps"]["type-40"]["output"], "synthetic failure")
        self.assertNotIn("type-80", rows["measuring"]["steps"])

    def test_cold_disabled_round_does_not_run_warmup_or_read_zip(self):
        config = harness.replace(self.config, mode="disabled")
        adb = FakeAdb(config, self.proof, b"")
        receipt = harness.run_round(config, adb, FakeExecutor(adb), lambda command: FakeProcess(),
                                    harness.Deadline(120, self.clock, self.clock.sleep))
        self.assertTrue(receipt["success"])
        self.assertTrue(receipt["done"]["disabledQuiet"])
        self.assertFalse((config.result_dir / "performance.zip").exists())
        self.assertEqual(sum(isinstance(e, tuple) and e[:2] == ("step", "type-40") for e in adb.events), 1)

    def test_stale_ready_and_finished_hash_mismatch_never_report_success(self):
        for stale in (True, False):
            config = harness.replace(self.config, result_dir=Path(self.temp.name) / str(stale))
            adb = FakeAdb(config, self.proof, zip_fixture())
            adb.stale = stale
            if not stale:
                original = adb.run
                def bad_done(args, stdin=None, timeout=60):
                    result = original(args, stdin, timeout)
                    if "done.json" in args[-1] and result.stdout:
                        value = json.loads(result.stdout)
                        value["zipSha256"] = "0" * 64
                        return harness.CompletedCall(0, json.dumps(value).encode(), b"")
                    return result
                adb.run = bad_done
            with self.assertRaises(harness.HarnessError):
                harness.run_round(config, adb, FakeExecutor(adb), lambda command: FakeProcess(),
                                  harness.Deadline(120, self.clock, self.clock.sleep))
            self.assertFalse(json.loads((config.result_dir / "receipt.json").read_text())["success"])

    def test_unchanged_warmup_ready_cannot_count_as_measuring(self):
        config = harness.replace(self.config, deadline_seconds=1)
        adb = FakeAdb(config, self.proof, zip_fixture())
        original = adb.run
        def no_transition(args, stdin=None, timeout=60):
            result = original(args, stdin, timeout)
            adb.phase = "warmup"
            return result
        adb.run = no_transition
        with self.assertRaises(harness.HarnessError):
            harness.run_round(config, adb, FakeExecutor(adb), lambda command: FakeProcess(),
                              harness.Deadline(1, self.clock, self.clock.sleep))
        self.assertLessEqual(self.clock.now, 1.0)

    def test_native_ok_without_dedicated_runner_marker_is_not_a_success(self):
        adb = FakeAdb(self.config, self.proof, zip_fixture())
        process = FakeProcess()
        process.output = b"INSTRUMENTATION_CODE: -1\n"
        with self.assertRaisesRegex(harness.HarnessError, "INSTRUMENTATION_FAILED"):
            harness.run_round(self.config, adb, FakeExecutor(adb), lambda command: process,
                              harness.Deadline(120, self.clock, self.clock.sleep))

    def test_expired_measurement_still_has_separate_confirmed_cleanup(self):
        config = harness.replace(self.config, deadline_seconds=1)
        adb = FakeAdb(config, self.proof, zip_fixture())
        process = FakeProcess()
        with self.assertRaisesRegex(harness.HarnessError, "DEADLINE"):
            harness.run_round(config, adb, FakeExecutor(adb), lambda command: process,
                              harness.Deadline(1, self.clock, self.clock.sleep))
        receipt = json.loads((config.result_dir / "receipt.json").read_text())
        self.assertFalse(receipt["success"])
        self.assertEqual(receipt["cleanup"]["state"], "confirmed")
        self.assertTrue(receipt["cleanup"]["runnerExited"])
        self.assertTrue(receipt["cleanup"]["imeReloaded"])
        self.assertFalse(receipt["cleanup"]["requiresActiveRunnerCheck"])
        self.assertLessEqual(self.clock.now, 16.0)

    def test_cleanup_timeout_is_unconfirmed_and_does_not_kill_target_or_retry(self):
        config = harness.replace(self.config, deadline_seconds=1)
        adb = FakeAdb(config, self.proof, zip_fixture())
        clock = self.clock
        class StillRunning(FakeProcess):
            terminated = False
            def communicate(self, timeout=None):
                clock.sleep(timeout)
                raise subprocess.TimeoutExpired("synthetic-adb-client", timeout)
            def terminate(self):
                self.terminated = True
            def kill(self):
                self.terminated = True
        process = StillRunning()
        launches = []
        with self.assertRaises(harness.HarnessError):
            harness.run_round(config, adb, FakeExecutor(adb), lambda command: launches.append(command) or process,
                              harness.Deadline(1, self.clock, self.clock.sleep))
        receipt = json.loads((config.result_dir / "receipt.json").read_text())
        self.assertEqual(receipt["cleanup"]["state"], "unconfirmed")
        self.assertTrue(receipt["cleanup"]["requiresActiveRunnerCheck"])
        self.assertFalse(receipt["cleanup"]["runnerExited"])
        self.assertFalse(process.terminated)
        self.assertEqual(len(launches), 1)
        self.assertFalse(any(isinstance(e, str) and "force-stop com.hamanpaul.liukai " in e for e in adb.events))
        self.assertLessEqual(clock.now, 16.0)

    def test_runner_restore_failure_is_not_confirmed_even_after_native_exit(self):
        adb = FakeAdb(self.config, self.proof, zip_fixture())
        original = adb.run
        def restore_failed(args, stdin=None, timeout=60):
            result = original(args, stdin, timeout)
            if "done.json" in args[-1] and result.stdout:
                value = json.loads(result.stdout)
                value.update(success=False, failure="RESTORE", zipFile=None, zipBytes=None, zipSha256=None, disabledQuiet=None)
                return harness.CompletedCall(0, json.dumps(value).encode(), b"")
            return result
        adb.run = restore_failed
        process = FakeProcess()
        process.output = b"RELEASE_HARNESS_FAILED: RESTORE\nINSTRUMENTATION_CODE: 0\n"
        with self.assertRaises(harness.HarnessError):
            harness.run_round(self.config, adb, FakeExecutor(adb), lambda command: process,
                              harness.Deadline(120, self.clock, self.clock.sleep))
        receipt = json.loads((self.config.result_dir / "receipt.json").read_text())
        self.assertEqual(receipt["cleanup"]["state"], "unconfirmed")
        self.assertTrue(receipt["cleanup"]["runnerExited"])
        self.assertFalse(receipt["cleanup"]["imeReloaded"])


if __name__ == "__main__":
    unittest.main()
