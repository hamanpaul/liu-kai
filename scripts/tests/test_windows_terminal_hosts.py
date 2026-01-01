import importlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
hosts = importlib.import_module("windows-terminal-hosts")

TEXT = "對嘸" * 10


def key_down(producer, sequence, duration):
    return {"producerId": producer, "sequence": sequence, "eventCode": 7, "durationUs": duration}


def clean_report(**overrides):
    events = {"N": 0, "sequenceGaps": 0, "declaredGapCount": 0, "dropCount": 0, "knownMissingCount": 0,
              "zipManifest": {"sequenceGap": 0, "ignoredLines": 0}}
    events.update(overrides)
    return {"events": events}


def run(**overrides):
    value = {"host": "wt-powershell", "interval_ms": 100, "expected": TEXT, "actual": TEXT,
             "latency": True, "min_keys": 20}
    value.update(overrides)
    return value


def keys(producer, count, first=100):
    return [key_down(producer, i + 1, first + i) for i in range(count)]


def write_doctor_zip(path, events):
    """寫出符合分析工具固定白名單的真實 Doctor ZIP，所有事件落在標記視窗內。"""
    full = [{
        "schemaVersion": 1, "version": "0.0.0-test", "sourceCommit": "abcdef0", "producerId": 1,
        "sessionId": 2, "epoch": 3, "operationId": e["sequence"], "sequence": e["sequence"],
        "monotonicNs": 1_000_000_000 + e["sequence"], "wallUtcMs": 1_700_000_000_500,
        "timezoneOffsetMinutes": 480, "eventCode": 7, "callbackSource": 1, "scope": 1, "mode": 1,
        "phase": 2, "focus": True, "handled": True, "resultCode": 1, "durationUs": e["durationUs"],
    } for e in events]
    manifest = {"schemaVersion": 1, "version": "0.0.0-test", "sourceCommit": "abcdef0", "epoch": 3,
                "createdAtMs": 1_700_000_000_999, "expiresAtMs": 1_700_000_100_999,
                "recordCount": len(full), "oldestRetainedMs": 1_700_000_000_500,
                "newestRetainedMs": 1_700_000_000_500, "ignoredLines": 0, "sequenceGap": 0}
    mark = {"schemaVersion": 1, "epoch": 3, "actionTimeMs": 1_700_000_000_500,
            "selectedIssueTimeMs": 1_700_000_000_500, "beforeMs": 250, "afterMs": 250}
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_STORED) as archive:
        archive.writestr("doctor/manifest-v1.json", json.dumps(manifest))
        archive.writestr("doctor/mark-v1.json", json.dumps(mark))
        archive.writestr("doctor/events-v1.jsonl", "".join(json.dumps(e) + "\n" for e in full))


class ShortRunTest(unittest.TestCase):
    def summarize(self, events, report=None, **overrides):
        return hosts.summarize_run(run(**overrides), report or clean_report(), events)

    def test_clean_run_passes_and_splits_startup_from_rest(self):
        durations = [26243, 554, 9650, 27314, 29056, 1, 2, 3, 4, 5] + list(range(1000, 1020))
        events = [key_down(1, i + 1, d) for i, d in enumerate(durations)]
        result = self.summarize(events)
        self.assertEqual(result["failures"], [])
        self.assertEqual([k["durationUs"] for k in result["startup"][0]["keys"]], durations[:10])
        rest = result["rest"]
        self.assertEqual((rest["N"], rest["max"], rest["p50"]), (20, 1019, 1009))

    def test_each_producer_has_its_own_startup_segment(self):
        events = keys(1, 15) + keys(2, 15, first=5000)
        result = self.summarize(events, min_keys=30)
        self.assertEqual([s["producerId"] for s in result["startup"]], [1, 2])
        self.assertTrue(all(len(s["keys"]) == 10 for s in result["startup"]))
        self.assertEqual(result["rest"]["N"], 10)

    def test_other_events_are_not_key_downs(self):
        events = keys(1, 20) + [{**key_down(1, 99, 1), "eventCode": 14}]
        self.assertEqual(self.summarize(events)["rest"]["N"], 10)

    def test_text_mismatch_fails(self):
        result = self.summarize(keys(1, 20), actual=TEXT[:-1] + "X")
        self.assertTrue(any("文字" in f for f in result["failures"]))

    def test_missing_text_fails(self):
        self.assertTrue(self.summarize(keys(1, 20), actual=None)["failures"])

    def test_no_key_down_is_not_zero_latency(self):
        result = self.summarize([])
        self.assertTrue(any("keyDown" in f for f in result["failures"]))
        self.assertIsNone(result["rest"]["p99"])

    def test_too_few_key_downs_fail(self):
        self.assertTrue(any("keyDown" in f for f in self.summarize(keys(1, 19))["failures"]))

    def test_sequence_gap_declared_gap_and_drop_fail(self):
        for field in ("sequenceGaps", "declaredGapCount", "dropCount", "knownMissingCount"):
            result = self.summarize(keys(1, 20), clean_report(**{field: 1}))
            self.assertTrue(any(field in f for f in result["failures"]), field)

    def test_manifest_sequence_gap_and_ignored_lines_fail(self):
        for field in ("sequenceGap", "ignoredLines"):
            report = clean_report()
            report["events"]["zipManifest"][field] = 3
            result = self.summarize(keys(1, 20), report)
            self.assertTrue(any(field in f for f in result["failures"]), field)

    def test_missing_manifest_fails(self):
        report = clean_report()
        del report["events"]["zipManifest"]
        self.assertTrue(any("manifest" in f for f in self.summarize(keys(1, 20), report)["failures"]))

    def test_doctor_unreadable_fails(self):
        result = hosts.summarize_run(run(), None, [])
        self.assertTrue(any("Doctor" in f for f in result["failures"]))

    def test_no_latency_host_checks_text_only_and_says_so(self):
        ok = self.summarize([], None, host="notepad", latency=False)
        self.assertEqual(ok["failures"], [])
        self.assertEqual(ok["latency"], "none")
        bad = self.summarize([], None, host="notepad", latency=False, actual="")
        self.assertTrue(bad["failures"])

    def test_summary_fails_when_any_run_fails(self):
        good = self.summarize(keys(1, 20))
        bad = self.summarize(keys(1, 20), actual="")
        self.assertEqual(hosts.summarize_all([good])["outcome"], "PASS")
        self.assertEqual(hosts.summarize_all([good, bad])["outcome"], "FAIL")
        self.assertEqual(hosts.summarize_all([])["outcome"], "FAIL")

    def test_summary_requires_every_host_and_both_intervals(self):
        full = [self.summarize(keys(1, 20), host=h, interval_ms=i)
                for h in hosts.HOSTS for i in hosts.INTERVALS_MS]
        self.assertEqual(hosts.summarize_all(full, require_all=True)["outcome"], "PASS")
        self.assertEqual(hosts.summarize_all(full[1:], require_all=True)["outcome"], "FAIL")


    def test_latency_thresholds_are_inclusive_for_rest_and_startup(self):
        events = [key_down(1, 1, 100_000)] + [key_down(1, i + 1, 500) for i in range(1, 10)]
        events += [key_down(1, i + 11, 10_000) for i in range(20)]
        result = self.summarize(events)
        self.assertEqual(result["failures"], [])
        self.assertEqual(result["thresholds"], {"restP99Us": 10_000, "startupMaxUs": 100_000})
        self.assertEqual(result["measured"], {"restP99Us": 10_000, "startupMaxUs": 100_000})

    def test_rest_p99_one_microsecond_over_fails_with_details(self):
        events = keys(1, 10, first=500) + [key_down(1, i + 11, 10_001) for i in range(20)]
        failures = self.summarize(events, host="wt-wsl", interval_ms=30)["failures"]
        self.assertEqual(len(failures), 1)
        for part in ("wt-wsl", "30", "10001", "10000", "p99"):
            self.assertIn(part, failures[0])

    def test_startup_one_microsecond_over_fails_with_details(self):
        events = [key_down(1, 1, 100_001)] + keys(1, 29, first=500)[1:]
        events = [key_down(1, i + 1, e["durationUs"]) for i, e in enumerate(events)]
        failures = self.summarize(events, host="textbox")["failures"]
        self.assertEqual(len(failures), 1)
        for part in ("textbox", "100", "100001", "100000", "啟動段"):
            self.assertIn(part, failures[0])

    def test_no_latency_host_is_not_judged_on_latency(self):
        result = self.summarize([], None, host="notepad", latency=False)
        self.assertEqual(result["failures"], [])
        self.assertNotIn("thresholds", result)

    def test_no_rest_samples_is_not_a_pass_even_with_small_min_keys(self):
        result = self.summarize(keys(1, 10), min_keys=5)
        self.assertTrue(any("啟動段以外" in f for f in result["failures"]))

    def test_every_key_slow_is_reported_as_latency_not_unreadable_doctor(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "slow.zip"
            write_doctor_zip(path, [key_down(1, i + 1, 12_000) for i in range(200)])
            report, events = hosts.read_key_downs(path)
        result = hosts.summarize_run(run(min_keys=20), report, events)
        self.assertTrue(any("p99" in f and "12000" in f for f in result["failures"]))
        self.assertFalse(any("無法讀取" in f for f in result["failures"]))


def rows(minutes, overrides=None):
    overrides = overrides or {}
    out = []
    for minute in range(minutes):
        for name, pid in (("WindowsTerminal", 10), ("ctfmon", 20), ("LiuKaiSettings", 30)):
            row = {"minute": minute, "process": name, "pid": pid, "present": 1,
                   "private_bytes": 1000 + minute, "handles": 200, "cpu_seconds": minute * 0.5}
            row.update(overrides.get((minute, name), {}))
            out.append(row)
    return out


class LongRunTest(unittest.TestCase):
    def test_normal_run_reports_first_and_last_ten_medians(self):
        result = hosts.check_long_run(rows(30), 30)
        self.assertEqual(result["failures"], [])
        wt = result["medians"]["WindowsTerminal"]["private_bytes"]
        self.assertEqual((wt["first"], wt["last"], wt["window"]), (1004.5, 1024.5, 10))

    def test_short_run_uses_half_window(self):
        result = hosts.check_long_run(rows(6), 6)
        self.assertEqual(result["medians"]["ctfmon"]["handles"]["window"], 3)

    def test_vanished_process_fails(self):
        result = hosts.check_long_run(rows(12, {(5, "ctfmon"): {"present": 0}}), 12)
        self.assertTrue(any("ctfmon" in f and "消失" in f for f in result["failures"]))

    def test_pid_change_fails(self):
        result = hosts.check_long_run(rows(12, {(7, "WindowsTerminal"): {"pid": 11}}), 12)
        self.assertTrue(any("pid" in f for f in result["failures"]))

    def test_missing_minutes_fail_instead_of_stitching(self):
        data = [r for r in rows(12) if r["minute"] != 6]
        self.assertTrue(any("連續" in f for f in hosts.check_long_run(data, 12)["failures"]))

    def test_short_of_requested_minutes_fails(self):
        self.assertTrue(hosts.check_long_run(rows(10), 12)["failures"])

    def test_missing_process_entirely_fails(self):
        data = [r for r in rows(12) if r["process"] != "ctfmon"]
        self.assertTrue(any("ctfmon" in f for f in hosts.check_long_run(data, 12)["failures"]))

    def test_batch_text_mismatch_fails(self):
        batches = [{"minute": 0, "expected": "abc", "actual": "abc"}, {"minute": 1, "expected": "abc", "actual": "abd"}]
        self.assertEqual(len(hosts.check_batches(batches, 2)), 1)
        self.assertEqual(hosts.check_batches(batches[:1], 2) != [], True)
        self.assertEqual(hosts.check_batches(batches[:1], 1), [])


def growth_rows(minutes, private=None, handles=None):
    """WindowsTerminal 依函式給值，其餘程序持平。"""
    data = rows(minutes)
    for row in data:
        if row["process"] == "WindowsTerminal":
            row["private_bytes"] = private(row["minute"]) if private else 5000
            row["handles"] = handles(row["minute"]) if handles else 200
        else:
            row["private_bytes"], row["handles"] = 5000, 200
    return data


class GrowthTest(unittest.TestCase):
    MIB = 1_048_576

    def check(self, data, minutes=None):
        return hosts.check_long_run(data, minutes or len(data) // 3)

    def test_steady_private_bytes_leak_fails_naming_process_and_metric(self):
        result = self.check(growth_rows(180, private=lambda m: 5000 + m * 100_000))
        self.assertTrue(any("WindowsTerminal" in f and "private_bytes" in f for f in result["failures"]))
        self.assertFalse(any("handles" in f for f in result["failures"]))
        growth = result["growth"]["WindowsTerminal"]["private_bytes"]
        self.assertEqual(growth["status"], "evaluated")
        self.assertEqual(growth["thresholdPerHour"], self.MIB)
        self.assertAlmostEqual(growth["perHour"], 6_000_000)

    def test_steady_handle_leak_fails_naming_process_and_metric(self):
        result = self.check(growth_rows(180, handles=lambda m: 200 + m))
        self.assertTrue(any("WindowsTerminal" in f and "handles" in f for f in result["failures"]))
        self.assertFalse(any("private_bytes" in f for f in result["failures"]))
        self.assertEqual(result["growth"]["WindowsTerminal"]["handles"]["thresholdPerHour"], 20)

    def test_warmup_only_rise_passes(self):
        result = self.check(growth_rows(
            180, private=lambda m: 5000 + min(m, 60) * 10_000_000, handles=lambda m: 200 + min(m, 60) * 50))
        self.assertEqual(result["failures"], [])
        self.assertEqual(result["growth"]["WindowsTerminal"]["private_bytes"]["perHour"], 0)

    def test_exactly_at_threshold_passes_and_over_fails(self):
        # T=140：後半段分母恰為 60 分鐘，即一小時。
        def ramp(limit):
            return lambda m: 5000 + (limit if m >= 130 else 0)
        ok = self.check(growth_rows(140, private=ramp(self.MIB), handles=ramp(20)))
        self.assertEqual(ok["failures"], [])
        bad = self.check(growth_rows(140, private=ramp(self.MIB + 1), handles=ramp(21)))
        self.assertEqual(len(bad["failures"]), 2)

    def test_decrease_is_not_a_failure(self):
        result = self.check(growth_rows(180, private=lambda m: 10**9 - m * 10**6, handles=lambda m: 900 - m))
        self.assertEqual(result["failures"], [])

    def test_119_minutes_not_evaluated_and_120_evaluated(self):
        short = self.check(growth_rows(119, private=lambda m: 5000 + m * 10**7))
        self.assertEqual(short["failures"], [])
        state = short["growth"]["WindowsTerminal"]["private_bytes"]
        self.assertEqual(state["status"], "notEvaluated")
        self.assertIn("120", state["reason"])
        self.assertNotIn("perHour", state)
        full = self.check(growth_rows(120, private=lambda m: 5000 + m * 10**7))
        self.assertEqual(full["growth"]["WindowsTerminal"]["private_bytes"]["status"], "evaluated")
        self.assertTrue(any("private_bytes" in f for f in full["failures"]))

    def test_broken_sampling_is_not_evaluated_and_keeps_existing_failures(self):
        data = growth_rows(180, private=lambda m: 5000 + m * 10**7)
        data = [r for r in data if not (r["minute"] == 100 and r["process"] == "WindowsTerminal")]
        result = self.check(data, 180)
        self.assertTrue(any("連續" in f for f in result["failures"]))
        self.assertEqual(result["growth"]["WindowsTerminal"]["private_bytes"]["status"], "notEvaluated")
        self.assertFalse(any("每小時" in f for f in result["failures"]))

    def test_pid_change_is_not_evaluated(self):
        data = growth_rows(180, private=lambda m: 5000 + m * 10**7)
        for row in data:
            if row["process"] == "WindowsTerminal" and row["minute"] > 90:
                row["pid"] = 11
        result = self.check(data, 180)
        self.assertTrue(any("pid" in f for f in result["failures"]))
        self.assertEqual(result["growth"]["WindowsTerminal"]["handles"]["status"], "notEvaluated")

    def test_cpu_seconds_is_not_judged(self):
        data = growth_rows(180)
        for row in data:
            row["cpu_seconds"] = row["minute"] * 1000.0
        self.assertEqual(self.check(data)["failures"], [])
        self.assertNotIn("cpu_seconds", self.check(data)["growth"]["WindowsTerminal"])


if __name__ == "__main__":
    unittest.main()
