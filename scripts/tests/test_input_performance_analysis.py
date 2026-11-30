import copy
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import subprocess
import struct
import sys
import tempfile
import unittest
from unittest import mock
import warnings
import zipfile
import zlib


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/analyze-input-performance.py"
FIXTURE = ROOT / "shared/testdata/performance/synthetic-spans.json"
LONG_MAX = (1 << 63) - 1
PHASES = (
    "dispatch", "queue_after_dispatch", "owned_post_queue", "engine_handle",
    "lookup", "candidate_build", "candidate_update", "candidate_draw", "ic_read",
    "ic_write", "commit_return", "action_return", "table_load", "focus_transition",
)
RESULTS = ("ok", "failed", "cancelled", "coalesced", "missing", "not_applicable")


def document(samples=None, mode="benchmark_off"):
    return {
        "format": "liukai-android-performance",
        "schemaVersion": 1,
        "clockDomain": "elapsedRealtimeNanos",
        "mode": mode,
        "build": {
            "version": "0.0.0", "sourceCommit": "0000000",
            "sourceOrigin": "development-synthetic",
        },
        "samples": [] if samples is None else samples,
        "dropped": 0,
    }


def sample(sequence=1, **changes):
    value = {
        "sequence": sequence, "actionSequence": 1, "doctorLink": None,
        "phase": "lookup", "startNs": 100, "durationNs": 10, "result": "ok",
    }
    value.update(changes)
    return value


def link(producer=1, session=1, epoch=0, operation=1):
    return {
        "producerId": producer, "sessionId": session,
        "epoch": epoch, "operationId": operation,
    }


def analyze(value):
    spec = importlib.util.spec_from_file_location("input_performance", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.analyze(value)


def analyze_zip(path):
    spec = importlib.util.spec_from_file_location("input_performance", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.analyze_zip(path)


def resource(sequence=1, **changes):
    value = {
        "sequence": sequence, "intervalStartNs": 0, "intervalEndNs": 1_000_000_000,
        "readStartNs": 999_999_990, "readEndNs": 1_000_000_000,
        "cpuMs": 25, "pssKb": 4096, "gcCount": None, "gcTimeMs": None,
        "missingMask": 12, "gapPolls": 0,
    }
    value.update(changes)
    return value


def pair(number=1, spans=None, resources=None, version=2, **changes):
    base = f"input-performance-{number:032x}"
    value = document([sample()] if spans is None else spans)
    context = {
        "format": "liukai-android-performance-context", "schemaVersion": version,
        "createdUtcMs": 1000, "storeRunId": "a" * 32, "generation": 1,
        "kind": "batch", "spanFile": base + "-spans.json", "dropped": 0,
        "droppedEpisodes": 0, "contendedDropped": 0, "episode": None,
    }
    if version == 2:
        context["resources"] = [] if resources is None else resources
    context.update(changes)
    value["dropped"] = (context["episode"]["droppedSamples"]
                        if context["kind"] == "slow_episode" else context["dropped"])
    return base, value, context


def episode(**changes):
    value = {
        "startNs": 0, "endNs": 1000, "triggers": [{"sequence": 1, "severe": False}],
        "truncated": False, "droppedSamples": 0, "droppedTriggers": 0,
    }
    value.update(changes)
    return value


def export_entries(pairs):
    entries = {}
    losses = {}
    for base, spans, context in pairs:
        entries[base + "-spans.json"] = json.dumps(spans).encode("utf-8")
        entries[base + "-context.json"] = json.dumps(context).encode("utf-8")
        group = (context.get("storeRunId", ""), context.get("generation", 0))
        before = losses.setdefault(group, [0, 0, 0])
        for i, field in enumerate(("dropped", "droppedEpisodes", "contendedDropped")):
            before[i] = max(before[i], context.get(field, 0))
    summary = {
        "sampleCount": sum(len(s["samples"]) for _, s, c in pairs if c.get("kind") == "batch"),
        "episodeCount": sum(c.get("kind") == "slow_episode" for _, _, c in pairs),
        "dropped": sum(v[0] for v in losses.values()),
        "droppedEpisodes": sum(v[1] for v in losses.values()),
        "contendedDropped": sum(v[2] for v in losses.values()),
        "rawBytes": sum(map(len, entries.values())), "fileCount": len(entries),
    }
    manifest = {
        "format": "liukai-android-performance-export", "schemaVersion": 1,
        "files": [{"name": name, "sizeBytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()}
                  for name, raw in sorted(entries.items())], "summary": summary,
    }
    entries["manifest.json"] = json.dumps(manifest).encode("utf-8")
    return entries


def zip_bytes(entries, compression=zipfile.ZIP_DEFLATED):
    stream = io.BytesIO()
    with zipfile.ZipFile(stream, "w", compression=compression) as archive:
        for name, raw in entries.items() if isinstance(entries, dict) else entries:
            archive.writestr(name, raw)
    return stream.getvalue()


def padded_entries(pairs, size):
    entries = export_entries(pairs)
    manifest = json.loads(entries.pop("manifest.json"))
    for name, raw in entries.items():
        entries[name] = raw + b" " * (size - len(raw))
    for file in manifest["files"]:
        raw = entries[file["name"]]
        file.update(sizeBytes=len(raw), sha256=hashlib.sha256(raw).hexdigest())
    manifest["summary"]["rawBytes"] = sum(map(len, entries.values()))
    entries["manifest.json"] = json.dumps(manifest).encode()
    return entries


def forged_size_zip(entries, name, payload):
    # Keep the bomb safely at 1 MiB while forging both sizes/CRC for its first byte.
    ordered = {name: payload, **{key: raw for key, raw in entries.items() if key != name}}
    raw = bytearray(zip_bytes(ordered))
    central = raw.index(b"PK\x01\x02")
    crc = zlib.crc32(payload[:1])
    struct.pack_into("<I", raw, 22, 1)
    struct.pack_into("<I", raw, 14, crc)
    struct.pack_into("<I", raw, central + 24, 1)
    struct.pack_into("<I", raw, central + 16, crc)
    return raw


class InputPerformanceExportTests(unittest.TestCase):
    def analyze_entries(self, entries, compression=zipfile.ZIP_DEFLATED):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "synthetic.zip"
            path.write_bytes(zip_bytes(entries, compression))
            return analyze_zip(path)

    def assert_entries_rejected(self, entries, compression=zipfile.ZIP_DEFLATED):
        with self.assertRaises(ValueError):
            self.analyze_entries(entries, compression)

    def test_empty_export_and_legacy_v1_context_have_explicit_no_resource_data(self):
        empty = self.analyze_entries(export_entries([]))
        self.assertEqual(empty["format"], "liukai-android-performance-export-analysis")
        self.assertEqual(empty["schemaVersion"], 1)
        self.assertEqual(empty["runs"], [])
        self.assertEqual(empty["summary"]["fileCount"], 0)
        run = self.analyze_entries(export_entries([pair(version=1)]))["runs"][0]
        self.assertEqual(run["batchContextV1Count"], 1)
        self.assertEqual(run["batchContextV2Count"], 0)
        self.assertEqual(run["resources"]["samples"], [])
        self.assertEqual(run["resources"]["cpuMs"], {"knownCount": 0, "missingCount": 0, "total": None})
        self.assertIsNone(run["resources"]["pssKb"]["max"])

    def test_batch_aggregation_sorts_sequences_not_random_names_or_utc(self):
        early = pair(9, spans=[sample(20, durationNs=5)], version=1, createdUtcMs=2000, dropped=2)
        later = pair(1, spans=[sample(23, durationNs=19)], createdUtcMs=1000, dropped=7,
                     droppedEpisodes=3, contendedDropped=2)
        result = self.analyze_entries(export_entries([later, early]))
        run = result["runs"][0]
        self.assertEqual(run["spans"]["count"], 2)
        self.assertEqual(run["spans"]["sequenceGaps"], 2)
        self.assertEqual(run["spans"]["dropped"], 7)
        self.assertEqual(run["spans"]["phases"]["lookup"]["p50"], 5)
        self.assertEqual(run["batchContextV1Count"], 1)
        self.assertEqual(run["batchContextV2Count"], 1)
        self.assertEqual(result["summary"]["dropped"], 7)
        self.assertEqual(result["summary"]["droppedEpisodes"], 3)
        self.assertEqual(result["summary"]["contendedDropped"], 2)

    def test_episode_copies_are_separate_and_not_counted_as_normal_or_resource_samples(self):
        ordinary = pair(resources=[resource()], dropped=3)
        slow = pair(2, kind="slow_episode", episode=episode(truncated=True, droppedSamples=2), dropped=3)
        result = self.analyze_entries(export_entries([ordinary, slow]))
        run = result["runs"][0]
        self.assertEqual(result["summary"]["sampleCount"], 1)
        self.assertEqual(result["summary"]["episodeCount"], 1)
        self.assertEqual(run["spans"]["count"], 1)
        self.assertEqual(run["resources"]["count"], 1)
        self.assertEqual(len(run["episodes"]), 1)
        self.assertEqual(run["episodes"][0]["episode"], slow[2]["episode"])
        self.assertEqual(run["episodes"][0]["spans"]["dropped"], 2)

    def test_runs_separate_modes_builds_and_generation_without_cross_run_gaps(self):
        pairs = [pair(1, spans=[sample(90)]), pair(2, spans=[sample(300)], generation=2),
                 pair(3, spans=[sample(50)], storeRunId="b" * 32), pair(4, spans=[sample(10)]),
                 pair(5, spans=[sample(40, doctorLink=link())])]
        pairs[3][1]["mode"] = "benchmark_on"
        pairs[4][1]["mode"] = "doctor_on"
        pairs[4][1]["build"].update(sourceCommit="abcdef0", sourceOrigin="gradle-property")
        result = self.analyze_entries(export_entries(pairs))
        self.assertEqual(len(result["runs"]), 5)
        self.assertTrue(all(run["spans"]["count"] == 1 and run["spans"]["sequenceGaps"] == 0
                            for run in result["runs"]))
        self.assertEqual({run["spans"]["mode"] for run in result["runs"]},
                         {"benchmark_off", "benchmark_on", "doctor_on"})

    def test_resource_only_batch_has_no_fabricated_keys_and_keeps_intervals_nulls_gaps(self):
        readings = [resource(8, cpuMs=0, gcCount=2, gcTimeMs=4, missingMask=0),
                    resource(10, intervalStartNs=3_000_000_000, intervalEndNs=7_000_000_000,
                             readStartNs=6_999_999_990, readEndNs=7_000_000_000,
                             cpuMs=None, pssKb=8192, gcCount=None, gcTimeMs=0,
                             missingMask=5, gapPolls=3)]
        run = self.analyze_entries(export_entries([pair(spans=[], resources=readings)]))["runs"][0]
        self.assertEqual(run["spans"]["count"], 0)
        stats = run["resources"]
        self.assertEqual(stats["samples"], readings)
        self.assertEqual(stats["count"], 2)
        self.assertEqual(stats["gapPolls"], 3)
        self.assertEqual(stats["sequenceGaps"], 1)
        self.assertEqual(stats["cpuMs"], {"knownCount": 1, "missingCount": 1, "total": 0})
        self.assertEqual(stats["gcCount"], {"knownCount": 1, "missingCount": 1, "total": 2})
        self.assertEqual(stats["gcTimeMs"], {"knownCount": 2, "missingCount": 0, "total": 4})
        self.assertEqual(stats["pssKb"], {"knownCount": 2, "missingCount": 0,
                         "p50": 4096, "p95": 8192, "p99": 8192, "max": 8192})
        self.assertNotIn("total", stats["pssKb"])

    def test_resource_order_is_reconstructed_across_batches_and_overlaps_duplicates_rejected(self):
        first = resource(1)
        second = resource(2, intervalStartNs=1_000_000_000, intervalEndNs=2_000_000_000,
                          readStartNs=1_999_999_990, readEndNs=2_000_000_000)
        a, b = pair(8, spans=[], resources=[first]), pair(1, spans=[], resources=[second])
        self.assertEqual(self.analyze_entries(export_entries([b, a]))["runs"][0]["resources"]["samples"],
                         [first, second])
        for changed in (resource(1), resource(2, intervalStartNs=0)):
            with self.subTest(changed=changed):
                self.assert_entries_rejected(export_entries([a, pair(2, spans=[], resources=[changed])]))

    def test_resources_require_exact_fields_mask_long_values_and_actual_time_order(self):
        invalids = []
        for field in resource():
            missing = resource()
            del missing[field]
            invalids.append(missing)
        invalids.append(resource(private_editor_content="secret text"))
        for field in resource():
            for invalid in (True, -1, LONG_MAX + 1, 1.0, "1"):
                invalids.append(resource(**{field: invalid}))
        invalids += [resource(sequence=0), resource(missingMask=0), resource(missingMask=16),
                     resource(readStartNs=1_000_000_001), resource(readEndNs=999_999_999),
                     resource(intervalStartNs=1_000_000_001), resource(intervalEndNs=0),
                     resource(cpuMs=None, missingMask=12)]
        for reading in invalids:
            with self.subTest(reading=reading):
                self.assert_entries_rejected(export_entries([pair(resources=[reading])]))
        maximum = resource(sequence=LONG_MAX, intervalStartNs=LONG_MAX, intervalEndNs=LONG_MAX,
                           readStartNs=LONG_MAX, readEndNs=LONG_MAX, cpuMs=LONG_MAX,
                           pssKb=None, gcCount=LONG_MAX, gcTimeMs=LONG_MAX, missingMask=2,
                           gapPolls=LONG_MAX)
        stats = self.analyze_entries(export_entries([pair(spans=[], resources=[maximum])]))["runs"][0]["resources"]
        self.assertEqual(stats["cpuMs"]["total"], LONG_MAX)
        self.assertEqual(stats["pssKb"]["knownCount"], 0)
        self.assertIsNone(stats["pssKb"]["max"])

    def test_context_versions_fixed_fields_and_batch_companion_consistency(self):
        valid = pair()
        for field in valid[2]:
            p = copy.deepcopy(valid)
            del p[2][field]
            with self.subTest(missing=field):
                self.assert_entries_rejected(export_entries([p]))
        for changes in ({"schemaVersion": True}, {"schemaVersion": 3}, {"format": "other"},
                        {"createdUtcMs": -1}, {"createdUtcMs": True}, {"generation": 0},
                        {"storeRunId": "A" * 32}, {"storeRunId": "a" * 31},
                        {"kind": "unknown"}, {"spanFile": "elsewhere-spans.json"},
                        {"contendedDropped": 1}, {"dropped": True}, {"droppedEpisodes": -1},
                        {"episode": episode()}, {"resources": {}}, {"secret text": 1}):
            with self.subTest(changes=changes):
                p = copy.deepcopy(valid)
                p[2].update(changes)
                self.assert_entries_rejected(export_entries([p]))
        p = pair(version=1)
        p[2]["resources"] = []
        self.assert_entries_rejected(export_entries([p]))
        p = pair()
        p[1]["dropped"] = 1
        self.assert_entries_rejected(export_entries([p]))

    def test_episode_validation_preserves_omission_and_does_not_attach_resources(self):
        for ep in (None, episode(endNs=-1), episode(startNs=2000), episode(truncated=1),
                   episode(droppedSamples=1), episode(droppedTriggers=1),
                   episode(triggers=[{"sequence": 1, "severe": 1}]),
                   episode(triggers=[{"sequence": 1, "severe": False}] * 2),
                   episode(triggers=[{"sequence": 1, "severe": False, "extra": 0}]),
                   episode(secret="text")):
            with self.subTest(ep=ep):
                p = pair(kind="slow_episode", episode=episode())
                p[2]["episode"] = ep
                self.assert_entries_rejected(export_entries([p]))
        self.assert_entries_rejected(export_entries([
            pair(kind="slow_episode", episode=episode(), resources=[resource()])]))
        p = pair(kind="slow_episode", episode=episode(truncated=True, droppedSamples=1))
        p[1]["dropped"] = 0
        self.assert_entries_rejected(export_entries([p]))

    def test_zip_caps_resources_triggers_documents_and_total_bytes(self):
        self.assert_entries_rejected(export_entries([pair(resources=[resource()] * 17)]))
        self.assert_entries_rejected(export_entries([pair(spans=[sample(i) for i in range(1, 258)])]))
        self.assert_entries_rejected(export_entries([pair(kind="slow_episode", episode=episode(),
            spans=[sample(i) for i in range(1, 1026)])]))
        self.assert_entries_rejected(export_entries([pair(kind="slow_episode", episode=episode(
            triggers=[{"sequence": i, "severe": False} for i in range(1, 66)]))]))
        entries = export_entries([pair(i) for i in range(1, 66)])
        self.assert_entries_rejected(entries)
        entries = export_entries([pair()])
        name = next(iter(entries))
        entries[name] = b" " * (262_144 + 1)
        self.assert_entries_rejected(entries)
        entries = export_entries([])
        entries["manifest.json"] = b" " * (65_536 + 1)
        self.assert_entries_rejected(entries)

    def test_store_kind_quotas_and_expanded_byte_boundaries(self):
        batches = [pair(i, spans=[sample(i)]) for i in range(1, 33)]
        slow = [pair(i, kind="slow_episode", episode=episode()) for i in range(33, 65)]
        # Exactly 128 raw files / 8 MiB, half reserved for each kind, is valid.
        boundary = self.analyze_entries(padded_entries(batches + slow, 65_536))
        self.assertEqual(boundary["summary"]["rawBytes"], 8_388_608)
        self.assertEqual(boundary["summary"]["fileCount"], 128)
        with self.assertRaisesRegex(ValueError, "expanded bytes"):
            self.analyze_entries(padded_entries(batches + slow, 65_537))
        self.assert_entries_rejected(export_entries(batches + [pair(65, spans=[sample(65)])]))
        self.assert_entries_rejected(padded_entries(batches, 65_537))
        self.assert_entries_rejected(export_entries(slow + [pair(65, kind="slow_episode", episode=episode())]))

    def test_archive_size_is_bounded_before_reading_its_central_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "oversized.zip"
            # zipfile accepts a concatenated prefix; Store never emits this payload.
            path.write_bytes(b" " * 8_519_681 + zip_bytes(export_entries([])))
            with self.assertRaisesRegex(ValueError, "archive bytes"):
                analyze_zip(path)

    def test_encrypted_flags_and_crc_damage_are_rejected_without_extracting(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "synthetic.zip"
            raw = bytearray(zip_bytes(export_entries([]), zipfile.ZIP_STORED))
            central = raw.index(b"PK\x01\x02")
            raw[6] |= 1
            raw[central + 8] |= 1
            path.write_bytes(raw)
            with self.assertRaises(ValueError):
                analyze_zip(path)
            raw = bytearray(zip_bytes(export_entries([]), zipfile.ZIP_STORED))
            # Local-header fixed bytes + name length: corrupt the JSON's first byte.
            offset = 30 + len("manifest.json")
            raw[offset] ^= 1
            path.write_bytes(raw)
            with self.assertRaises(ValueError):
                analyze_zip(path)

    def assert_forged_decompression_bounded(self, entries, name, cap):
        payload = b"{" + b"a" * (1_048_576 - 1)
        raw = forged_size_zip(entries, name, payload)
        events = []
        original = zipfile.zlib.decompressobj

        class Meter:
            def __init__(self, inner):
                self.inner = inner

            def __getattr__(self, key):
                return getattr(self.inner, key)

            def decompress(self, data, max_length=0):
                output = self.inner.decompress(data, max_length)
                events.append((len(output), max_length))
                return output

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "forged.zip"
            path.write_bytes(raw)
            self.assertLess(path.stat().st_size, 4096)
            with mock.patch.object(zipfile.zlib, "decompressobj", side_effect=lambda *args: Meter(original(*args))):
                with self.assertRaises(ValueError):
                    analyze_zip(path)
        self.assertTrue(events, "the real deflated payload must be exercised")
        self.assertLessEqual(max(event[0] for event in events), cap + 1,
                             "forged header size must not permit oversized decompression allocation")
        self.assertTrue(all(0 < event[1] <= cap + 1 for event in events),
                        "each native decompressor call must have a finite member limit")

    def test_forged_manifest_size_cannot_allocate_the_full_compressed_payload(self):
        self.assert_forged_decompression_bounded({}, "manifest.json", 65_536)

    def test_forged_document_size_cannot_allocate_the_full_compressed_payload(self):
        entries = export_entries([pair()])
        name = next(key for key in entries if key.endswith("-spans.json"))
        manifest = json.loads(entries["manifest.json"])
        file = next(file for file in manifest["files"] if file["name"] == name)
        manifest["summary"]["rawBytes"] -= file["sizeBytes"] - 1
        file.update(sizeBytes=1, sha256=hashlib.sha256(b"{").hexdigest())
        entries["manifest.json"] = json.dumps(manifest).encode()
        self.assert_forged_decompression_bounded(entries, name, 262_144)

    def test_manifest_exact_fields_file_hashes_sizes_and_summary_are_verified(self):
        base = export_entries([pair()])
        original = json.loads(base["manifest.json"])
        mutations = []
        for field in original:
            m = copy.deepcopy(original)
            del m[field]
            mutations.append(m)
        for changes in ({"format": "doctor-export"}, {"schemaVersion": True},
                        {"schemaVersion": 2}, {"files": {}}, {"extra": 0}):
            mutations.append({**original, **changes})
        for field in original["summary"]:
            for invalid in (True, -1, LONG_MAX + 1, original["summary"][field] + 1):
                m = copy.deepcopy(original)
                m["summary"][field] = invalid
                mutations.append(m)
        for changes in ({"sizeBytes": True}, {"sizeBytes": 1}, {"sha256": "0" * 64},
                        {"sha256": "A" * 64}, {"extra": 0}, {"name": "../secret text"}):
            m = copy.deepcopy(original)
            m["files"][0].update(changes)
            mutations.append(m)
        m = copy.deepcopy(original)
        m["files"].append(copy.deepcopy(m["files"][0]))
        mutations.append(m)
        for manifest in mutations:
            with self.subTest(manifest=manifest):
                self.assert_entries_rejected({**base, "manifest.json": json.dumps(manifest).encode()})

    def test_zip_rejects_unlisted_missing_duplicate_unsafe_and_unsupported_members(self):
        base = export_entries([pair()])
        self.assert_entries_rejected({k: v for k, v in base.items() if k != "manifest.json"})
        self.assert_entries_rejected({**base, "secret text": b"{}"})
        for name in ("../private editor content", "/absolute", "nested/", "input-performance-" + "a" * 32 + "-spans.json.tmp"):
            with self.subTest(name=name):
                self.assert_entries_rejected({**base, name: b"{}"})
        self.assert_entries_rejected({k: v for k, v in base.items() if not k.endswith("-context.json")})
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)
            self.assert_entries_rejected(list(base.items()) + [("manifest.json", base["manifest.json"])])
        self.assert_entries_rejected(base, zipfile.ZIP_BZIP2)
        # The Store's ZIP_STORED and ZIP_DEFLATED exports are both accepted.
        self.assertEqual(self.analyze_entries(base, zipfile.ZIP_STORED)["summary"]["sampleCount"], 1)

    def test_zip_json_duplicates_nonfinite_unknown_span_and_invalid_utf8_fail_privately(self):
        for raw in (b'{"format": "x", "format": "x"}', b'{"x":NaN}', b'\xff'):
            with self.subTest(raw=raw):
                self.assert_entries_rejected({**export_entries([]), "manifest.json": raw})
        for changes in ({"private editor content": "secret text"}, {"schemaVersion": 2}):
            p = pair()
            p[1].update(changes)
            self.assert_entries_rejected(export_entries([p]))
        p = pair(spans=[sample(doctorLink=link())])
        self.assert_entries_rejected(export_entries([p]))

    def test_duplicate_batch_records_reject_and_resource_totals_keep_exact_integer_arithmetic(self):
        self.assert_entries_rejected(export_entries([pair(1), pair(2)]))
        a = resource(1, cpuMs=LONG_MAX)
        b = resource(2, intervalStartNs=1_000_000_000, intervalEndNs=2_000_000_000,
                     readStartNs=1_999_999_990, readEndNs=2_000_000_000, cpuMs=1)
        stats = self.analyze_entries(export_entries([pair(spans=[], resources=[a, b])]))["runs"][0]["resources"]
        self.assertEqual(stats["cpuMs"]["total"], LONG_MAX + 1)

    def test_zip_cli_is_deterministic_json_only_and_invalid_archives_fail_without_content(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "synthetic.ZIP"
            path.write_bytes(zip_bytes(export_entries([pair(spans=[], resources=[resource()])])))
            command = [sys.executable, "-X", "utf8", str(SCRIPT), str(path)]
            first = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
            self.assertEqual(first.returncode, 0, first.stderr)
            self.assertEqual(first.stderr, "")
            self.assertEqual(json.loads(first.stdout), analyze_zip(path))
            again = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
            self.assertEqual(first.stdout, again.stdout)
            for raw in (b"not a zip secret text", zip_bytes({"private editor content": b"secret text"})):
                path.write_bytes(raw)
                bad = subprocess.run(command, capture_output=True, text=True, encoding="utf-8")
                self.assertNotEqual(bad.returncode, 0)
                self.assertEqual(bad.stdout, "")
                for forbidden in ("Traceback", "secret text", "private editor content"):
                    self.assertNotIn(forbidden, bad.stderr)


class InputPerformanceAnalysisTests(unittest.TestCase):
    def assert_rejected(self, value):
        with self.assertRaises(ValueError):
            analyze(value)

    def test_script_exists(self):
        self.assertTrue(SCRIPT.is_file(), "offline input performance analyzer is missing")

    def test_empty_document_has_fixed_phases_null_quantiles_and_zero_counts(self):
        summary = analyze(document())
        self.assertEqual(set(summary), {
            "format", "schemaVersion", "clockDomain", "mode", "build", "unit",
            "count", "eligibleCount", "results", "dropped", "sequenceGaps", "phases",
        })
        self.assertEqual(summary["format"], "liukai-android-performance")
        self.assertEqual(summary["schemaVersion"], 1)
        self.assertEqual(summary["clockDomain"], "elapsedRealtimeNanos")
        self.assertEqual(summary["mode"], "benchmark_off")
        self.assertEqual(summary["build"], document()["build"])
        self.assertEqual(summary["unit"], "ns")
        self.assertEqual(summary["count"], 0)
        self.assertEqual(summary["eligibleCount"], 0)
        self.assertEqual(summary["dropped"], 0)
        self.assertEqual(summary["sequenceGaps"], 0)
        self.assertEqual(summary["results"], dict.fromkeys(RESULTS, 0))
        self.assertEqual(tuple(summary["phases"]), PHASES)
        for phase in summary["phases"].values():
            self.assertEqual(phase, {
                "count": 0, "eligibleCount": 0, "results": dict.fromkeys(RESULTS, 0),
                "p50": None, "p95": None, "p99": None, "max": None,
            })

    def test_nearest_rank_quantiles_and_exact_long_max(self):
        spans = [sample(i, durationNs=i) for i in range(1, 101)]
        spans.append(sample(101, startNs=0, durationNs=LONG_MAX))
        phase = analyze(document(spans))["phases"]["lookup"]
        self.assertEqual(phase["count"], 101)
        self.assertEqual(phase["eligibleCount"], 101)
        self.assertEqual([phase[k] for k in ("p50", "p95", "p99", "max")],
                         [51, 96, 100, LONG_MAX])

    def test_small_group_nearest_rank_includes_zero_duration(self):
        spans = [sample(1, durationNs=0), sample(2, durationNs=9), sample(3, durationNs=2)]
        phase = analyze(document(spans))["phases"]["lookup"]
        self.assertEqual([phase[k] for k in ("p50", "p95", "p99", "max")], [2, 9, 9, 9])

    def test_results_are_counted_and_only_ok_failed_enter_distribution(self):
        spans = [sample(1, durationNs=8), sample(2, result="failed", durationNs=12),
                 sample(3, result="cancelled", durationNs=999),
                 sample(4, result="cancelled", durationNs=None)]
        spans.extend(sample(i, result=result, durationNs=None)
                     for i, result in enumerate(RESULTS[3:], 5))
        summary = analyze(document(spans))
        self.assertEqual(summary["count"], 7)
        self.assertEqual(summary["eligibleCount"], 2)
        expected = {"ok": 1, "failed": 1, "cancelled": 2,
                    "coalesced": 1, "missing": 1, "not_applicable": 1}
        self.assertEqual(summary["results"], expected)
        phase = summary["phases"]["lookup"]
        self.assertEqual(phase["results"], expected)
        self.assertEqual(phase["eligibleCount"], 2)
        self.assertEqual([phase[k] for k in ("p50", "p95", "p99", "max")], [8, 12, 12, 12])

    def test_nested_spans_and_repeated_lookup_are_not_added_or_deduplicated(self):
        summary = analyze(document([
            sample(1, startNs=140, durationNs=10),
            sample(2, startNs=130, durationNs=30),
            sample(3, phase="engine_handle", startNs=100, durationNs=100),
            sample(4, phase="action_return", startNs=90, durationNs=120),
        ]))
        self.assertEqual(summary["count"], 4)
        self.assertEqual(summary["phases"]["lookup"]["count"], 2)
        self.assertEqual(summary["phases"]["lookup"]["max"], 30)
        self.assertEqual(summary["phases"]["action_return"]["max"], 120)
        self.assertNotIn("totalDurationNs", summary)

    def test_all_phase_names_and_modes_are_accepted(self):
        spans = [sample(i, phase=phase, actionSequence=i) for i, phase in enumerate(PHASES, 1)]
        for mode in ("benchmark_off", "benchmark_on", "doctor_on"):
            with self.subTest(mode=mode):
                value = document(copy.deepcopy(spans), mode)
                if mode == "doctor_on":
                    for span in value["samples"]:
                        span["doctorLink"] = link(operation=span["actionSequence"])
                summary = analyze(value)
                self.assertEqual(summary["mode"], mode)
                self.assertTrue(all(p["count"] == 1 for p in summary["phases"].values()))

    def test_sequence_gaps_only_between_adjacent_records_in_each_group(self):
        spans = [sample(20, doctorLink=link()),
                 sample(70, doctorLink=link(producer=2)),
                 sample(2, doctorLink=link(session=2)),
                 sample(8, doctorLink=link(epoch=1)),
                 sample(23, doctorLink=link(operation=2)),
                 sample(72, doctorLink=link(producer=2, operation=3)),
                 sample(3, doctorLink=link(session=2, operation=4)),
                 sample(9, doctorLink=link(epoch=1, operation=5))]
        value = document(spans, "doctor_on")
        value["dropped"] = 17
        summary = analyze(value)
        self.assertEqual(summary["sequenceGaps"], 3)
        self.assertEqual(summary["dropped"], 17)
        self.assertEqual(summary["count"], 8)

    def test_benchmark_on_null_link_uses_its_own_document_group(self):
        value = document([sample(8), sample(500, doctorLink=link()), sample(11)], "benchmark_on")
        self.assertEqual(analyze(value)["sequenceGaps"], 2)
        self.assertEqual(analyze(document([sample(8), sample(11)]))["sequenceGaps"], 2)
        self.assertEqual(analyze(document([sample(90)]))["sequenceGaps"], 0)

    def test_duplicate_or_reversed_sequences_in_same_group_are_rejected(self):
        for second in (1, 3):
            with self.subTest(second=second):
                self.assert_rejected(document([sample(3), sample(second)]))
        self.assert_rejected(document([
            sample(4, doctorLink=link()), sample(99, doctorLink=link(producer=2)),
            sample(4, doctorLink=link(operation=2)),
        ], "benchmark_on"))

    def test_doctor_requires_link_benchmark_on_accepts_real_or_null_and_off_accepts_null(self):
        self.assert_rejected(document([sample()], "doctor_on"))
        self.assertEqual(analyze(document([sample(doctorLink=link())], "doctor_on"))["count"], 1)
        for mode in ("benchmark_on", "benchmark_off"):
            with self.subTest(mode=mode):
                self.assertEqual(analyze(document([sample()], mode))["count"], 1)
        self.assertEqual(analyze(document([sample(doctorLink=link())], "benchmark_on"))["count"], 1)

    def test_benchmark_off_rejects_links_and_cannot_split_sequence_into_link_groups(self):
        for spans in (
            [sample(doctorLink=link())],
            [sample(1, doctorLink=link()), sample(1, doctorLink=link(producer=2))],
            [sample(2), sample(1, doctorLink=link())],
        ):
            with self.subTest(spans=spans):
                self.assert_rejected(document(spans, "benchmark_off"))

    def test_integer_fields_reject_bool_float_strings_negative_and_overflow(self):
        fields = ("sequence", "actionSequence", "startNs", "durationNs")
        for field in fields:
            for invalid in (True, False, 1.0, "1", -1, LONG_MAX + 1):
                with self.subTest(field=field, invalid=invalid):
                    self.assert_rejected(document([sample(**{field: invalid})]))
        for field in ("sequence", "actionSequence"):
            with self.subTest(field=field):
                self.assert_rejected(document([sample(**{field: 0})]))
        for invalid in (True, False, -1, 1.0, "1", LONG_MAX + 1, None):
            with self.subTest(dropped=invalid):
                value = document()
                value["dropped"] = invalid
                self.assert_rejected(value)

    def test_link_requires_exact_numeric_ids_and_long_bounds(self):
        for field in ("producerId", "sessionId", "epoch", "operationId"):
            for invalid in (True, False, None, "1", 1.0, -1, LONG_MAX + 1):
                with self.subTest(field=field, invalid=invalid):
                    ids = link()
                    ids[field] = invalid
                    self.assert_rejected(document([sample(doctorLink=ids)], "benchmark_on"))
            if field != "epoch":
                ids = link()
                ids[field] = 0
                self.assert_rejected(document([sample(doctorLink=ids)], "benchmark_on"))
        self.assertEqual(analyze(document([sample(
            sequence=LONG_MAX, actionSequence=LONG_MAX, startNs=LONG_MAX, durationNs=0,
            doctorLink=link(LONG_MAX, LONG_MAX, LONG_MAX, LONG_MAX),
        )], "benchmark_on"))["count"], 1)

    def test_end_overflow_is_rejected_even_for_cancelled_spans(self):
        for result in ("ok", "failed", "cancelled"):
            with self.subTest(result=result):
                self.assert_rejected(document([sample(startNs=LONG_MAX, durationNs=1, result=result)]))
        self.assertEqual(analyze(document([sample(startNs=LONG_MAX, durationNs=0)]))["count"], 1)

    def test_duration_null_rules_preserve_missing_data(self):
        for result in ("ok", "failed"):
            with self.subTest(result=result):
                self.assert_rejected(document([sample(result=result, durationNs=None)]))
        for result in ("coalesced", "missing", "not_applicable"):
            for invalid in (0, 1, True):
                with self.subTest(result=result, invalid=invalid):
                    self.assert_rejected(document([sample(result=result, durationNs=invalid)]))

    def test_fixed_top_level_values_and_types_are_required(self):
        for field, invalids in {
            "format": (None, "doctor-v1", [], {}),
            "schemaVersion": (True, False, 1.0, "1", 0, 2, None),
            "clockDomain": ("uptimeMillis", "monotonic", None, [], {}),
            "mode": ("off", "doctor_off", ["benchmark_on", "benchmark_off"], None, {}),
            "samples": ({}, (), "", None),
        }.items():
            for invalid in invalids:
                with self.subTest(field=field, invalid=invalid):
                    value = document()
                    value[field] = invalid
                    self.assert_rejected(value)
        for invalid in (None, [], "", 1, True):
            with self.subTest(document=invalid):
                self.assert_rejected(invalid)
        for invalid in (None, [], "", 1, True):
            with self.subTest(sample=invalid):
                self.assert_rejected(document([invalid]))
        for invalid in ([], "", 1, True):
            with self.subTest(link=invalid):
                self.assert_rejected(document([sample(doctorLink=invalid)], "benchmark_on"))

    def test_unknown_phase_result_or_per_sample_clock_and_mode_are_rejected(self):
        for field, invalid in (("phase", "host_draw"), ("phase", []),
                               ("result", "success"), ("result", []),
                               ("clockDomain", "uptimeMillis"), ("mode", "benchmark_on")):
            with self.subTest(field=field):
                self.assert_rejected(document([sample(**{field: invalid})]))

    def test_unknown_and_missing_fields_at_every_object_boundary_are_rejected(self):
        base = document([sample(doctorLink=link())], "benchmark_on")
        self.assertEqual(analyze(base)["count"], 1)
        for path in ((), ("build",), ("samples", 0), ("samples", 0, "doctorLink")):
            target = base
            for key in path:
                target = target[key]
            for field in target:
                with self.subTest(path=path, missing=field):
                    value = copy.deepcopy(base)
                    changed = value
                    for key in path:
                        changed = changed[key]
                    del changed[field]
                    self.assert_rejected(value)
            with self.subTest(path=path, unknown=True):
                value = copy.deepcopy(base)
                changed = value
                for key in path:
                    changed = changed[key]
                changed["private editor content"] = "secret text"
                with self.assertRaises(ValueError) as caught:
                    analyze(value)
                self.assertNotIn("private editor content", str(caught.exception))
                self.assertNotIn("secret text", str(caught.exception))

    def test_build_metadata_matches_existing_version_and_explicit_origin_rules(self):
        valid_versions = ("0.0.0", "0.4.1-fix.2", "1+build_9", "a" * 128)
        for version in valid_versions:
            value = document()
            value["build"]["version"] = version
            self.assertEqual(analyze(value)["build"], value["build"])
        for origin in ("gradle-property", "distribution-git-head"):
            for commit in ("abcdef0", "1234567890abcdef" * 2 + "12345678"):
                value = document()
                value["build"].update(sourceOrigin=origin, sourceCommit=commit)
                self.assertEqual(analyze(value)["build"], value["build"])
        for field, invalids in {
            "version": ("", ".0.1.0", "0.1.0/", "a" * 129, "0.1.0\n", None, 1),
            "sourceCommit": ("abcdef", "a" * 41, "ABCDEF0", "not-hex", "abcdef0\n", None, 1),
            "sourceOrigin": ("git", "", None, 1, []),
        }.items():
            for invalid in invalids:
                with self.subTest(field=field, invalid=invalid):
                    value = document()
                    value["build"][field] = invalid
                    self.assert_rejected(value)
        value = document()
        value["build"]["sourceCommit"] = "abcdef0"
        self.assert_rejected(value)
        for invalid in (None, [], "", True):
            value = document()
            value["build"] = invalid
            self.assert_rejected(value)

    def test_analysis_does_not_mutate_or_alias_input_build(self):
        value = document([sample()])
        original = copy.deepcopy(value)
        summary = analyze(value)
        self.assertEqual(value, original)
        summary["build"]["version"] = "changed"
        self.assertEqual(value, original)

    def test_synthetic_fixture_reports_spans_without_claiming_a_product_build(self):
        value = json.loads(FIXTURE.read_text(encoding="utf-8"))
        self.assertEqual(value["build"], document()["build"])
        self.assertEqual(value["mode"], "benchmark_off")
        self.assertTrue(all(span["doctorLink"] is None for span in value["samples"]))
        summary = analyze(value)
        self.assertEqual(summary["count"], 8)
        self.assertEqual(summary["eligibleCount"], 4)
        self.assertEqual(summary["sequenceGaps"], 1)
        self.assertEqual(summary["dropped"], 2)
        self.assertEqual(summary["phases"]["lookup"]["max"], 30)
        self.assertEqual(summary["phases"]["action_return"]["max"], 120)


class InputPerformanceCliTests(unittest.TestCase):
    def run_cli(self, *args):
        return subprocess.run([sys.executable, "-X", "utf8", str(SCRIPT), *map(str, args)],
                              capture_output=True, text=True, encoding="utf-8", check=False)

    def test_cli_success_is_reproducible_json_only(self):
        first = self.run_cli(FIXTURE)
        second = self.run_cli(FIXTURE)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(first.stderr, "")
        self.assertEqual(first.stdout, second.stdout)
        self.assertEqual(json.loads(first.stdout), analyze(json.loads(FIXTURE.read_text(encoding="utf-8"))))

    def test_cli_bad_json_unknown_content_duplicates_nonfinite_or_wrong_type_fail_privately(self):
        cases = [
            '{"private editor content": "secret text",',
            json.dumps({**document(), "private editor content": "secret text"}),
            json.dumps(document()).replace('"schemaVersion": 1', '"schemaVersion": 1, "schemaVersion": 1'),
            json.dumps(document()).replace('"build": {', '"build": {"version": "hidden",'),
            json.dumps(document([sample()])).replace('"durationNs": 10', '"durationNs": NaN'),
            json.dumps(document([sample()])).replace('"durationNs": 10', '"durationNs": Infinity'),
            json.dumps(document([sample(doctorLink=link())], "benchmark_off")),
            json.dumps(document([
                sample(1, doctorLink=link()), sample(1, doctorLink=link(producer=2)),
            ], "benchmark_off")),
            "[]",
        ]
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input.json"
            for raw in cases:
                with self.subTest(raw=raw):
                    path.write_text(raw, encoding="utf-8")
                    result = self.run_cli(path)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertEqual(result.stdout, "")
                    self.assertTrue(result.stderr)
                    self.assertNotIn("Traceback", result.stderr)
                    self.assertNotIn("private editor content", result.stderr)
                    self.assertNotIn("secret text", result.stderr)
                    self.assertNotIn("hidden", result.stderr)

    def test_cli_missing_file_bad_utf8_and_wrong_arguments_fail_cleanly(self):
        with tempfile.TemporaryDirectory() as directory:
            missing = Path(directory) / "missing.json"
            malformed = Path(directory) / "bad-utf8.json"
            malformed.write_bytes(b"\xff")
            for args in ((missing,), (malformed,), (), (FIXTURE, FIXTURE)):
                with self.subTest(args=args):
                    result = self.run_cli(*args)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertEqual(result.stdout, "")
                    self.assertTrue(result.stderr)
                    self.assertNotIn("Traceback", result.stderr)


if __name__ == "__main__":
    unittest.main()
