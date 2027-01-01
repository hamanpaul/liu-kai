import importlib
from pathlib import Path
import sys
import unittest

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


if __name__ == "__main__":
    unittest.main()
