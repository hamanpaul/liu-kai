import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile


PYTHON = Path(sys.executable)
SCRIPT = Path(__file__).resolve().parents[1] / "analyze-windows-input-performance.py"
ZIP_RESOURCE_NAME = "doctor/performance-v1.jsonl"
EVENTS_NAME = "doctor/events-v1.jsonl"
MANIFEST_NAME = "doctor/manifest-v1.json"
MARK_NAME = "doctor/mark-v1.json"


def event(**overrides):
    value = {
        "schemaVersion": 1,
        "version": "0.0.0-test",
        "sourceCommit": "abcdef0",
        "producerId": 1,
        "sessionId": 2,
        "epoch": 3,
        "operationId": 40,
        "sequence": 1,
        "monotonicNs": 1_000_000_000,
        "wallUtcMs": 1_700_000_000_500,
        "timezoneOffsetMinutes": 480,
        "eventCode": 14,
        "callbackSource": 1,
        "scope": 1,
        "mode": 1,
        "phase": 2,
        "focus": True,
        "handled": True,
        "resultCode": 1,
        "durationUs": 10,
    }
    value.update(overrides)
    return value


def resource(**overrides):
    value = {
        "schemaVersion": 1,
        "producerId": 1,
        "sessionId": 2,
        "epoch": 3,
        "sequence": 1,
        "monotonicStartNs": 900_000_000,
        "monotonicEndNs": 1_100_000_000,
        "wallUtcMs": 1_700_000_000_000,
        "cpuDelta100ns": 500_000,
        "privateBytes": 10_000,
        "workingSetBytes": 20_000,
        "missingMask": 0,
    }
    value.update(overrides)
    return value


def jsonl(values):
    return "".join(json.dumps(value, separators=(",", ":")) + "\n" for value in values)


def run_cli(args):
    return subprocess.run(
        [str(PYTHON), str(SCRIPT), *map(str, args)],
        check=False,
        capture_output=True,
        text=True,
    )


class PerformanceAnalysisTest(unittest.TestCase):
    def analyze_raw(self, events=(), resources=None, *extra_args):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            events_path = root / "events.jsonl"
            events_path.write_text(
                jsonl(events) if not isinstance(events, str) else events,
                encoding="utf-8",
                newline="\n",
            )
            args = [events_path]
            if resources is not None:
                resources_path = root / "performance.jsonl"
                resources_path.write_text(
                    jsonl(resources) if not isinstance(resources, str) else resources,
                    encoding="utf-8",
                    newline="\n",
                )
                args.extend(["--performance", resources_path])
            result = run_cli([*args, *extra_args])
            if result.returncode != 0:
                self.fail(
                    f"analyzer failed ({result.returncode}):\n"
                    f"stdout={result.stdout}\nstderr={result.stderr}"
                )
            return json.loads(result.stdout)

    def assert_rejected_raw(self, events, resources=None, *extra_args):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            events_path = root / "events.jsonl"
            events_path.write_text(
                jsonl(events) if not isinstance(events, str) else events,
                encoding="utf-8",
                newline="\n",
            )
            args = [events_path]
            if resources is not None:
                resources_path = root / "performance.jsonl"
                resources_path.write_text(
                    jsonl(resources) if not isinstance(resources, str) else resources,
                    encoding="utf-8",
                    newline="\n",
                )
                args.extend(["--performance", resources_path])
            result = run_cli([*args, *extra_args])
            self.assertNotEqual(result.returncode, 0, result.stdout)
            self.assertTrue(result.stderr.startswith("error: "), result.stderr)
            self.assertEqual(result.stdout, "")
            return result

    def test_zero_samples_are_unmeasured_not_zero_latency(self):
        report = self.analyze_raw([])
        self.assertEqual(report["events"]["N"], 0)
        self.assertEqual(report["phases"]["engineAction"]["N"], 0)
        self.assertIsNone(report["phases"]["engineAction"]["p50"])
        self.assertFalse(report["resources"]["measured"])
        self.assertIn("not measured", report["resources"]["reason"].lower())
        self.assertEqual(report["measurement"]["textReadable"], "notMeasured")
        self.assertEqual(report["measurement"]["paint"], "notMeasured")

    def test_one_sample_nearest_rank_and_operation_correlation(self):
        report = self.analyze_raw([event()])
        phase = report["phases"]["engineAction"]
        self.assertEqual(
            {key: phase[key] for key in ("N", "p50", "p95", "p99", "max")},
            {"N": 1, "p50": 10, "p95": 10, "p99": 10, "max": 10},
        )
        self.assertEqual(phase["results"]["Ok"], 1)
        self.assertEqual(
            phase["operationIdCorrelation"]["correlatedEventCount"], 1
        )
        correlation = phase["operationIdCorrelation"]["operations"]
        self.assertEqual(correlation[0]["producerId"], 1)
        self.assertEqual(correlation[0]["sessionId"], 2)
        self.assertEqual(correlation[0]["epoch"], 3)
        self.assertEqual(correlation[0]["operationId"], 40)

    def test_many_samples_are_sorted_with_exact_nearest_rank(self):
        durations = [99, 1, 40, 5, 2, 80, 3, 50, 20, 10]
        events = [
            event(
                sequence=index + 1,
                operationId=100 + index,
                monotonicNs=1_000_000_000 + index * 2_000_000,
                durationUs=duration,
            )
            for index, duration in enumerate(durations)
        ]
        phase = self.analyze_raw(events)["phases"]["engineAction"]
        self.assertEqual(phase["N"], 10)
        self.assertEqual(phase["p50"], 10)
        self.assertEqual(phase["p95"], 99)
        self.assertEqual(phase["p99"], 99)
        self.assertEqual(phase["max"], 99)

    def test_nested_phase_distributions_are_not_added(self):
        parent = event(eventCode=14, durationUs=100, operationId=9)
        child = event(
            eventCode=15,
            sequence=2,
            monotonicNs=1_001_000_000,
            durationUs=60,
            operationId=9,
        )
        report = self.analyze_raw([parent, child])
        self.assertEqual(report["phases"]["engineAction"]["p99"], 100)
        self.assertEqual(report["phases"]["candidateUpdate"]["p99"], 60)
        self.assertIn("not add", report["measurementNotes"]["nestedDurations"].lower())
        operation = report["operations"][0]
        self.assertEqual(operation["eventCount"], 2)
        self.assertEqual(operation["phaseNames"], ["engineAction", "candidateUpdate"])

    def test_all_provisional_phase_codes_are_known_but_unknown_is_rejected(self):
        events = [
            event(
                eventCode=14 + index,
                sequence=index + 1,
                monotonicNs=1_000_000_000 + index * 1_000_000,
            )
            for index in range(5)
        ]
        report = self.analyze_raw(events)
        for name in (
            "engineAction",
            "candidateUpdate",
            "candidatePublish",
            "settingsReload",
            "dictionaryLoad",
        ):
            self.assertEqual(report["phases"][name]["N"], 1)
        self.assert_rejected_raw([event(eventCode=19)])

    def test_multiple_producers_sessions_and_epochs_are_never_joined(self):
        events = [
            event(
                producerId=1,
                sessionId=2,
                epoch=3,
                operationId=1,
                sequence=1,
                monotonicNs=1_000_000_000,
                durationUs=20_000,
            ),
            event(
                producerId=9,
                sessionId=2,
                epoch=3,
                operationId=1,
                sequence=1,
                monotonicNs=1_001_000_000,
                durationUs=1,
            ),
            event(
                producerId=1,
                sessionId=8,
                epoch=3,
                operationId=1,
                sequence=1,
                monotonicNs=1_002_000_000,
                durationUs=1,
            ),
            event(
                producerId=1,
                sessionId=2,
                epoch=4,
                operationId=1,
                sequence=1,
                monotonicNs=1_003_000_000,
                durationUs=1,
            ),
        ]
        report = self.analyze_raw(
            events, None, "--slow-threshold-us", "10000"
        )
        self.assertEqual(report["events"]["sequenceGaps"], 0)
        self.assertEqual(len(report["slowEvents"]), 1)
        slow = report["slowEvents"][0]
        self.assertEqual(
            [
                (item["producerId"], item["sessionId"], item["epoch"])
                for item in slow["events"]
            ],
            [(1, 2, 3)],
        )

    def test_slow_window_marks_gap_focus_scope_and_drop_boundaries(self):
        events = [
            event(
                sequence=1,
                monotonicNs=900_000_000,
                durationUs=1,
                focus=True,
                scope=1,
            ),
            event(
                sequence=3,
                monotonicNs=1_000_000_000,
                durationUs=20_000,
                focus=True,
                scope=1,
            ),
            event(
                sequence=4,
                monotonicNs=1_100_000_000,
                durationUs=1,
                focus=False,
                scope=1,
                dropCount=2,
            ),
            event(
                sequence=5,
                monotonicNs=1_200_000_000,
                durationUs=1,
                focus=True,
                scope=2,
                eventCode=65,
                callbackSource=0,
                operationId=0,
                phase=5,
            ),
        ]
        report = self.analyze_raw(
            events, None, "--slow-threshold-us", "10000"
        )
        slow = report["slowEvents"][0]
        self.assertFalse(slow["complete"])
        self.assertEqual([item["sequence"] for item in slow["events"]], [3])
        self.assertIn("sequenceGapBefore", slow["boundaries"])
        self.assertIn("focusChange", slow["boundaries"])
        self.assertIn("scopeChange", slow["boundaries"])
        self.assertGreater(report["events"]["dropCount"], 0)

    def test_gap_from_sequence_is_a_coordinate_not_a_missing_count(self):
        report = self.analyze_raw(
            [
                event(
                    sequence=5_000,
                    gapFromSequence=4_998,
                    durationUs=20_000,
                )
            ]
        )
        self.assertEqual(report["events"]["declaredGapCount"], 1)
        self.assertEqual(report["events"]["knownMissingCount"], 0)
        self.assertTrue(report["events"]["unknownDeclaredGapExtent"])
        phase = report["phases"]["engineAction"]
        self.assertEqual(phase["missing"], 1)
        self.assertIn("coordinate", phase["missingMeaning"].lower())

        zero = self.analyze_raw(
            [
                event(
                    sequence=1,
                    gapFromSequence=0,
                    durationUs=20_000,
                )
            ]
        )
        self.assertEqual(zero["events"]["declaredGapCount"], 1)
        self.assertIn("declaredGap", zero["slowEvents"][0]["boundaries"])

    def test_slow_window_does_not_cross_prior_focus_or_scope_boundary(self):
        events = [
            event(
                sequence=1,
                monotonicNs=900_000_000,
                durationUs=1,
                focus=False,
                scope=2,
                eventCode=65,
                operationId=0,
                callbackSource=0,
                phase=5,
            ),
            event(
                sequence=2,
                monotonicNs=1_000_000_000,
                durationUs=20_000,
                focus=True,
                scope=1,
            ),
        ]
        report = self.analyze_raw(
            events, None, "--slow-threshold-us", "10000"
        )
        slow = report["slowEvents"][0]
        self.assertEqual([item["sequence"] for item in slow["events"]], [2])
        self.assertIn("focusChange", slow["boundaries"])
        self.assertIn("scopeChange", slow["boundaries"])

    def test_slow_window_marks_anchor_declared_gap_and_drop(self):
        report = self.analyze_raw(
            [
                event(
                    durationUs=20_000,
                    gapFromSequence=2,
                    dropCount=3,
                )
            ],
            None,
            "--slow-threshold-us",
            "10000",
        )
        slow = report["slowEvents"][0]
        self.assertFalse(slow["complete"])
        self.assertIn("declaredGap", slow["boundaries"])
        self.assertIn("drop", slow["boundaries"])

    def test_slow_window_keeps_earlier_nested_interval_after_short_event(self):
        events = [
            event(
                sequence=1,
                monotonicNs=600_000_000,
                durationUs=300_000,
            ),
            event(
                sequence=2,
                monotonicNs=700_000_000,
                durationUs=1,
            ),
            event(
                sequence=3,
                monotonicNs=1_000_000_000,
                durationUs=20_000,
            ),
        ]
        report = self.analyze_raw(
            events, None, "--slow-threshold-us", "10000"
        )
        slow = next(
            item
            for item in report["slowEvents"]
            if item["anchor"]["sequence"] == 3
        )
        self.assertEqual(
            [item["sequence"] for item in slow["events"]],
            [1, 3],
        )

    def test_slow_window_checks_edges_outside_window_before_breaking(self):
        def restricted(sequence, timestamp):
            return event(
                sequence=sequence,
                monotonicNs=timestamp,
                operationId=0,
                eventCode=5,
                callbackSource=0,
                scope=2,
                mode=0,
                phase=6,
                focus=False,
                handled=False,
                durationUs=0,
            )

        events = [
            restricted(1, 500_000_000),
            event(sequence=5, durationUs=20_000),
            restricted(9, 1_500_000_000),
        ]
        resources = [
            resource(
                sequence=1,
                monotonicStartNs=760_000_000,
                monotonicEndNs=950_000_000,
            ),
            resource(
                sequence=2,
                monotonicStartNs=1_050_000_000,
                monotonicEndNs=1_250_000_000,
            ),
        ]
        report = self.analyze_raw(
            events,
            resources,
            "--slow-threshold-us",
            "10000",
        )
        slow = report["slowEvents"][0]
        self.assertEqual([item["sequence"] for item in slow["events"]], [5])
        self.assertIn("sequenceGapBefore", slow["boundaries"])
        self.assertIn("sequenceGapAfter", slow["boundaries"])
        self.assertIn("focusChange", slow["boundaries"])
        self.assertIn("scopeChange", slow["boundaries"])
        self.assertEqual(slow["resources"], [])
        self.assertEqual(slow["excludedCrossBoundaryResourceSamples"], 2)

    def test_left_window_ignores_edges_entirely_before_start(self):
        def restricted(sequence, timestamp):
            return event(
                sequence=sequence,
                monotonicNs=timestamp,
                operationId=0,
                eventCode=5,
                callbackSource=0,
                scope=2,
                mode=0,
                phase=6,
                focus=False,
                handled=False,
                durationUs=10,
            )

        report = self.analyze_raw(
            [
                restricted(1, 100_000_000),
                event(sequence=2, monotonicNs=500_000_000),
                event(sequence=3, monotonicNs=800_000_000),
                event(sequence=4, durationUs=20_000),
                event(sequence=5, monotonicNs=1_300_000_000),
            ],
            None,
            "--slow-threshold-us",
            "10000",
        )
        slow = next(
            item for item in report["slowEvents"]
            if item["anchor"]["sequence"] == 4
        )
        self.assertTrue(slow["complete"])
        self.assertEqual(slow["boundaries"], [])
        self.assertEqual(
            [item["sequence"] for item in slow["events"]],
            [3, 4],
        )

    def test_leftmost_retained_loss_at_window_start_is_incomplete(self):
        report = self.analyze_raw(
            [
                event(
                    sequence=1,
                    monotonicNs=750_000_000,
                    gapFromSequence=0,
                    dropCount=5,
                ),
                event(sequence=2, durationUs=20_000),
                event(sequence=3, monotonicNs=1_300_000_000),
            ],
            None,
            "--slow-threshold-us",
            "10000",
        )
        slow = next(
            item for item in report["slowEvents"]
            if item["anchor"]["sequence"] == 2
        )
        self.assertFalse(slow["complete"])
        self.assertIn("declaredGap", slow["boundaries"])
        self.assertIn("drop", slow["boundaries"])

    def test_leftmost_retained_loss_excludes_earlier_resource(self):
        report = self.analyze_raw(
            [
                event(
                    sequence=1,
                    monotonicNs=900_000_000,
                    gapFromSequence=0,
                    dropCount=5,
                ),
                event(sequence=2, durationUs=20_000),
                event(sequence=3, monotonicNs=1_300_000_000),
            ],
            [
                resource(
                    monotonicStartNs=800_000_000,
                    monotonicEndNs=950_000_000,
                )
            ],
            "--slow-threshold-us",
            "10000",
        )
        slow = next(
            item for item in report["slowEvents"]
            if item["anchor"]["sequence"] == 2
        )
        self.assertIn("declaredGap", slow["boundaries"])
        self.assertIn("drop", slow["boundaries"])
        self.assertEqual(slow["resources"], [])
        self.assertEqual(slow["excludedCrossBoundaryResourceSamples"], 1)

    def test_right_gap_ends_safe_resource_range_at_previous_event_end(self):
        events = [
            event(sequence=2, monotonicNs=900_000_000),
            event(sequence=3, durationUs=20_000),
            event(sequence=5, monotonicNs=1_200_000_000),
        ]
        resources = [
            resource(
                monotonicStartNs=1_050_000_000,
                monotonicEndNs=1_150_000_000,
            )
        ]
        report = self.analyze_raw(
            events,
            resources,
            "--slow-threshold-us",
            "10000",
        )
        slow = report["slowEvents"][0]
        self.assertIn("sequenceGapAfter", slow["boundaries"])
        self.assertEqual(slow["resources"], [])
        self.assertEqual(slow["excludedCrossBoundaryResourceSamples"], 1)

    def test_anchor_gap_or_drop_blocks_only_prior_events_and_resources(self):
        resources = [
            resource(
                monotonicStartNs=900_000_000,
                monotonicEndNs=950_000_000,
            )
        ]
        for marker in ({"dropCount": 1}, {"gapFromSequence": 0}):
            with self.subTest(marker=marker):
                events = [
                    event(sequence=1, monotonicNs=900_000_000),
                    event(
                        sequence=2,
                        durationUs=20_000,
                        **marker,
                    ),
                    event(sequence=3, monotonicNs=1_050_000_000),
                ]
                report = self.analyze_raw(
                    events,
                    resources,
                    "--slow-threshold-us",
                    "10000",
                )
                slow = report["slowEvents"][0]
                self.assertEqual(
                    [item["sequence"] for item in slow["events"]],
                    [2, 3],
                )
                self.assertEqual(slow["resources"], [])
                self.assertEqual(
                    slow["excludedCrossBoundaryResourceSamples"],
                    1,
                )

    def test_slow_window_uses_full_boundary_safe_resource_interval(self):
        report = self.analyze_raw(
            [event(durationUs=20_000)],
            [
                resource(
                    monotonicStartNs=900_000_000,
                    monotonicEndNs=1_100_000_000,
                )
            ],
            "--slow-threshold-us",
            "10000",
        )
        slow = report["slowEvents"][0]
        self.assertEqual([item["sequence"] for item in slow["resources"]], [1])
        self.assertEqual(slow["excludedCrossBoundaryResourceSamples"], 0)

    def test_dense_slow_windows_are_rejected_before_unbounded_expansion(self):
        events = [
            event(
                sequence=index + 1,
                operationId=index + 1,
                monotonicNs=1_000_000_000 + index * 100_000,
                durationUs=20_000,
            )
            for index in range(129)
        ]
        self.assert_rejected_raw(
            events, None, "--slow-threshold-us", "10000"
        )

    def test_slow_window_end_overflow_is_rejected(self):
        self.assert_rejected_raw(
            [event(monotonicNs=(1 << 63) - 1, durationUs=0)],
            None,
            "--slow-threshold-us",
            "0",
        )

    def test_resource_missing_masks_are_not_treated_as_zero(self):
        values = [
            resource(),
            resource(
                sequence=3,
                monotonicStartNs=1_100_000_000,
                monotonicEndNs=1_300_000_000,
                wallUtcMs=1_700_000_000_200,
                cpuDelta100ns=0,
                privateBytes=0,
                workingSetBytes=30_000,
                missingMask=3,
            ),
        ]
        report = self.analyze_raw([event()], values)
        cpu = report["resources"]["metrics"]["cpuDelta100ns"]
        self.assertTrue(report["resources"]["measured"])
        self.assertEqual(report["resources"]["sampleCount"], 2)
        self.assertEqual(report["resources"]["sequenceGaps"], 1)
        self.assertEqual(cpu["N"], 1)
        self.assertEqual(cpu["missingCount"], 1)
        self.assertEqual(cpu["p50"], 500_000)
        self.assertNotIn(0, cpu["knownValues"])
        memory = report["resources"]["metrics"]["privateBytes"]
        self.assertEqual(memory["N"], 1)
        self.assertEqual(memory["missingCount"], 1)

    def test_all_missing_resources_are_present_but_unmeasured(self):
        report = self.analyze_raw(
            [event()],
            [
                resource(
                    cpuDelta100ns=0,
                    privateBytes=0,
                    workingSetBytes=0,
                    missingMask=7,
                )
            ],
        )
        resources = report["resources"]
        self.assertTrue(resources["provided"])
        self.assertEqual(resources["sampleCount"], 1)
        self.assertFalse(resources["measured"])
        self.assertIn("all resource metrics are missing", resources["reason"])
        for metric in resources["metrics"].values():
            self.assertEqual(metric["N"], 0)

    def test_resource_streams_are_independent_by_producer_session_and_epoch(self):
        values = [
            resource(),
            resource(producerId=2),
            resource(sessionId=8),
            resource(epoch=4),
        ]
        report = self.analyze_raw([event()], values)
        self.assertEqual(report["resources"]["sampleCount"], 4)
        self.assertEqual(report["resources"]["streamCount"], 4)
        self.assertEqual(report["resources"]["sequenceGaps"], 0)

    def test_raw_complete_last_line_accepts_no_lf_and_crlf_legacy_jsonl(self):
        compact = json.dumps(event(), separators=(",", ":"))
        no_lf = self.analyze_raw(compact)
        self.assertEqual(no_lf["events"]["N"], 1)
        crlf = self.analyze_raw(compact + "\r\n")
        self.assertEqual(crlf["events"]["N"], 1)

    def test_old_doctor_format_has_resource_and_visuals_not_measured(self):
        report = self.analyze_raw([event(eventCode=7, phase=2)])
        self.assertFalse(report["resources"]["measured"])
        self.assertEqual(report["phases"]["keyDown"]["N"], 1)
        self.assertIn("performance.jsonl", report["resources"]["reason"])
        self.assertEqual(report["measurement"]["textReadable"], "notMeasured")
        self.assertEqual(report["measurement"]["paint"], "notMeasured")

    def test_raw_unknown_schema_duplicate_truncation_and_overflow_are_rejected(self):
        valid = event()
        cases = {
            "unknown-schema": [dict(valid, schemaVersion=2)],
            "duplicate-field": (
                json.dumps(valid, separators=(",", ":"))[:-1]
                + ',"sequence":1}\n'
            ),
            "truncated": json.dumps(valid, separators=(",", ":"))[:-1],
            "overflow": [dict(valid, durationUs=1 << 63)],
        }
        for name, value in cases.items():
            with self.subTest(name=name):
                self.assert_rejected_raw(value)

    def test_resource_interval_mask_type_and_overflow_are_rejected(self):
        cases = {
            "empty-interval": resource(monotonicEndNs=900_000_000),
            "invalid-mask": resource(missingMask=8),
            "masked-nonzero": resource(cpuDelta100ns=1, missingMask=1),
            "type": resource(privateBytes="100"),
            "overflow": resource(workingSetBytes=1 << 63),
        }
        for name, value in cases.items():
            with self.subTest(name=name):
                self.assert_rejected_raw([event()], [value])

    def _write_zip(
        self,
        path,
        events,
        resources=None,
        extra=None,
        manifest_overrides=None,
        mark_overrides=None,
    ):
        events_bytes = jsonl(events).encode()
        event_times = [item["wallUtcMs"] for item in events]
        manifest = {
            "schemaVersion": 1,
            "version": "0.0.0-test",
            "sourceCommit": "abcdef0",
            "epoch": 3,
            "createdAtMs": 1_700_000_000_999,
            "expiresAtMs": 1_700_000_100_999,
            "recordCount": len(events),
            "oldestRetainedMs": min(event_times) if event_times else 0,
            "newestRetainedMs": max(event_times) if event_times else 0,
            "ignoredLines": 0,
            "sequenceGap": 0,
        }
        mark = {
            "schemaVersion": 1,
            "epoch": 3,
            "actionTimeMs": 1_700_000_000_500,
            "selectedIssueTimeMs": 1_700_000_000_500,
            "beforeMs": 250,
            "afterMs": 250,
        }
        if manifest_overrides:
            manifest.update(manifest_overrides)
        if mark_overrides:
            mark.update(mark_overrides)
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_STORED) as archive:
                archive.writestr(
                    MANIFEST_NAME,
                    json.dumps(manifest, separators=(",", ":")),
                )
                archive.writestr(MARK_NAME, json.dumps(mark, separators=(",", ":")))
                archive.writestr(EVENTS_NAME, events_bytes)
                if resources is not None:
                    archive.writestr(ZIP_RESOURCE_NAME, jsonl(resources))
                for name, value in extra or []:
                    archive.writestr(name, value)

    def test_zip_accepts_exact_product_whitelist_and_optional_resource(self):
        with tempfile.TemporaryDirectory() as temporary:
            events_only = Path(temporary) / "events-only.zip"
            self._write_zip(events_only, [event()])
            events_only_result = run_cli([events_only])
            self.assertEqual(events_only_result.returncode, 0, events_only_result.stderr)
            self.assertFalse(
                json.loads(events_only_result.stdout)["resources"]["measured"]
            )

            performance = Path(temporary) / "performance.zip"
            self._write_zip(performance, [event()], [resource()])
            performance_result = run_cli([performance])
            self.assertEqual(
                performance_result.returncode, 0, performance_result.stderr
            )
            self.assertTrue(
                json.loads(performance_result.stdout)["resources"]["measured"]
            )

    def test_zip_accepts_exported_performance_v1_member(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "exported.zip"
            self._write_zip(path, [event()])
            with zipfile.ZipFile(
                path, "a", compression=zipfile.ZIP_STORED
            ) as archive:
                archive.writestr(
                    "doctor/performance-v1.jsonl",
                    jsonl([resource()]),
                )

            result = run_cli([path])

            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertTrue(json.loads(result.stdout)["resources"]["measured"])

    def test_zip_rejects_extra_and_duplicate_names(self):
        with tempfile.TemporaryDirectory() as temporary:
            extra = Path(temporary) / "extra.zip"
            self._write_zip(extra, [event()], extra=[("doctor/unknown.bin", b"x")])
            self.assertNotEqual(run_cli([extra]).returncode, 0)

            duplicate = Path(temporary) / "duplicate.zip"
            self._write_zip(
                duplicate,
                [event()],
                extra=[(EVENTS_NAME, jsonl([event()]).encode())],
            )
            self.assertNotEqual(run_cli([duplicate]).returncode, 0)

    def test_zip_rejects_non_store_missing_entries_and_unknown_schemas(self):
        with tempfile.TemporaryDirectory() as temporary:
            original = Path(temporary) / "original.zip"
            self._write_zip(original, [event()], [resource()])
            with zipfile.ZipFile(original) as source:
                members = [(info.filename, source.read(info)) for info in source.infolist()]

            deflated = Path(temporary) / "deflated.zip"
            with zipfile.ZipFile(
                deflated, "w", compression=zipfile.ZIP_DEFLATED
            ) as archive:
                for name, payload in members:
                    archive.writestr(name, payload)
            self.assertNotEqual(run_cli([deflated]).returncode, 0)

            missing = Path(temporary) / "missing.zip"
            with zipfile.ZipFile(
                missing, "w", compression=zipfile.ZIP_STORED
            ) as archive:
                for name, payload in members:
                    if name != MARK_NAME:
                        archive.writestr(name, payload)
            self.assertNotEqual(run_cli([missing]).returncode, 0)

            schema_cases = (
                ("manifest", self._write_zip, {"manifest_overrides": {"schemaVersion": 2}}),
                ("mark", self._write_zip, {"mark_overrides": {"schemaVersion": 2}}),
            )
            for name, writer, kwargs in schema_cases:
                with self.subTest(schema=name):
                    path = Path(temporary) / f"{name}.zip"
                    writer(path, [event()], [resource()], **kwargs)
                    self.assertNotEqual(run_cli([path]).returncode, 0)

            performance_schema = Path(temporary) / "performance-schema.zip"
            self._write_zip(
                performance_schema,
                [event()],
                [resource(schemaVersion=2)],
            )
            self.assertNotEqual(run_cli([performance_schema]).returncode, 0)

    def test_zip_rejects_event_epoch_and_mark_window_mismatches(self):
        with tempfile.TemporaryDirectory() as temporary:
            epoch = Path(temporary) / "epoch.zip"
            self._write_zip(epoch, [event(epoch=4)])
            self.assertNotEqual(run_cli([epoch]).returncode, 0)

            outside = Path(temporary) / "outside-window.zip"
            self._write_zip(
                outside,
                [
                    event(
                        wallUtcMs=1_700_000_001_000
                    )
                ],
            )
            self.assertNotEqual(run_cli([outside]).returncode, 0)

    def test_zip_rejects_archive_and_member_comments(self):
        with tempfile.TemporaryDirectory() as temporary:
            archive_comment = Path(temporary) / "archive-comment.zip"
            self._write_zip(archive_comment, [event()])
            with zipfile.ZipFile(archive_comment, "a") as archive:
                archive.comment = b"not from Doctor Store"
            self.assertNotEqual(run_cli([archive_comment]).returncode, 0)

            member_comment = Path(temporary) / "member-comment.zip"
            self._write_zip(member_comment, [event()])
            with zipfile.ZipFile(member_comment, "r") as source:
                payloads = [(info, source.read(info)) for info in source.infolist()]
            with zipfile.ZipFile(member_comment, "w") as output:
                for info, payload in payloads:
                    info.comment = b"not from Doctor Store"
                    output.writestr(info, payload)
            self.assertNotEqual(run_cli([member_comment]).returncode, 0)

    def test_zip_rejects_bad_crc(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "bad-crc.zip"
            self._write_zip(path, [event()])
            with zipfile.ZipFile(path) as archive:
                info = archive.getinfo(EVENTS_NAME)
                offset = (
                    info.header_offset
                    + 30
                    + len(EVENTS_NAME.encode())
                    + len(info.extra)
                )
            data = bytearray(path.read_bytes())
            data[offset] ^= 1
            path.write_bytes(data)
            self.assertNotEqual(run_cli([path]).returncode, 0)

    def test_zip_rejects_trailing_bytes(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "trailing.zip"
            self._write_zip(path, [event()])
            path.write_bytes(path.read_bytes() + b"trailing")
            self.assertNotEqual(run_cli([path]).returncode, 0)

    def test_zip_rejects_oversize_archive_before_parsing(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "oversize.zip"
            with path.open("wb") as output:
                output.seek(32 * 1024 * 1024)
                output.write(b"x")
            result = run_cli([path])
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, "")
            self.assertTrue(result.stderr.startswith("error: "))


if __name__ == "__main__":
    unittest.main()
