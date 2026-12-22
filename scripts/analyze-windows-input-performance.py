"""Analyze Windows Doctor JSONL/ZIP and optional numeric performance samples."""

import argparse
import importlib
import json
from operator import itemgetter
from pathlib import Path
import struct
import sys
import zipfile

# JSON、欄位表、分組與百分位數的規則和 Android 端共用。
shared = importlib.import_module("analyze-input-performance")
LONG, POSITIVE, LONG_MAX = shared.LONG, shared.POSITIVE, shared.LONG_MAX
STREAM_FIELDS = ("producerId", "sessionId", "epoch")
OPERATION_FIELDS = (*STREAM_FIELDS, "operationId")
check, pick, require, stream_key = shared.check, shared.pick, shared.require, shared.STREAM

MAX_INPUT_BYTES = 32 * 1024 * 1024
SLOW_WINDOW_NS = 250_000_000
DEFAULT_SLOW_THRESHOLD_US = 10_000
MAX_SLOW_WINDOWS = 128
MAX_SLOW_WINDOW_ASSOCIATIONS = 16_384

MANIFEST_ENTRY = "doctor/manifest-v1.json"
MARK_ENTRY = "doctor/mark-v1.json"
EVENTS_ENTRY = "doctor/events-v1.jsonl"
PERFORMANCE_ENTRY = "doctor/performance-v1.jsonl"

EVENT_CODE_NAMES = {
    **dict(enumerate((
        "created", "activateBegin", "activateEnd", "keySinkAdvice", "focus", "testDown", "keyDown",
        "editRequest", "editApplied", "deactivate", "extendedInterfaceQuery", "shiftTestUp", "shiftUp",
        "engineAction", "candidateUpdate", "candidatePublish", "settingsReload", "dictionaryLoad",
    ), 1)),
    64: "touch",
    65: "health",
}
RESULT_NAMES = ("None", "Ok", "Rejected", "Unavailable", "Failed")
RESTRICTED_EVENT_CODES = {1, 2, 3, 5, 10, 65}
RESOURCE_METRICS = {"cpuDelta100ns": 1, "privateBytes": 2, "workingSetBytes": 4}
INT32_LIMIT = 1 << 31
BUILD_FIELDS = {
    "schemaVersion": range(1, 2),
    "version": "[0-9A-Za-z][0-9A-Za-z.+_-]{0,127}",
    "sourceCommit": "[0-9A-Fa-f]{7,40}",
}
EVENT_FIELDS = {
    **BUILD_FIELDS,
    **dict.fromkeys(("producerId", "sessionId"), POSITIVE),
    **dict.fromkeys(("epoch", "operationId", "sequence", "monotonicNs", "wallUtcMs", "durationUs"), LONG),
    "timezoneOffsetMinutes": range(-12 * 60, 14 * 60 + 1),
    "eventCode": range(66),
    "callbackSource": range(4),
    **dict.fromkeys(("scope", "mode"), range(3)),
    "phase": range(7),
    "resultCode": range(len(RESULT_NAMES)),
    **dict.fromkeys(("focus", "handled"), bool),
}
TOUCH_FIELDS = {"gestureToken": LONG, "pointerCount": range(INT32_LIMIT), "pressed": bool}
OPTIONAL_EVENT_FIELDS = {
    **TOUCH_FIELDS,
    **dict.fromkeys(("dropCount", "gapFromSequence"), LONG),
    "platformResultCode": range(-INT32_LIMIT, INT32_LIMIT),
}
PERFORMANCE_FIELDS = {
    "schemaVersion": range(1, 2),
    **dict.fromkeys(("producerId", "sessionId", "sequence"), POSITIVE),
    **dict.fromkeys(("epoch", "monotonicStartNs", "monotonicEndNs", "wallUtcMs", *RESOURCE_METRICS), LONG),
    "missingMask": range(8),
}
MANIFEST_FIELDS = {
    **BUILD_FIELDS,
    **dict.fromkeys(("epoch", "createdAtMs", "expiresAtMs", "recordCount", "oldestRetainedMs",
                     "newestRetainedMs", "ignoredLines", "sequenceGap"), LONG),
}
MARK_FIELDS = {
    "schemaVersion": range(1, 2),
    **dict.fromkeys(("epoch", "actionTimeMs", "selectedIssueTimeMs", "beforeMs", "afterMs"), LONG),
}
MISSING_MEANING = (
    "event count with a gapFromSequence coordinate; the coordinate is not "
    "a missing-record quantity and its extent is otherwise unknown"
)
BOUNDARIES = (
    "sequenceGapBefore", "sequenceGapAfter", "focusChange", "scopeChange", "declaredGap", "drop",
    "windowClippedAtZero", "missingWindowCoverageBefore", "missingWindowCoverageAfter",
)


def _jsonl(raw, archived):
    if not archived:
        raw = raw.replace(b"\r\n", b"\n")
    require(b"\r" not in raw and (not archived or raw[-1:] in b"\n"), "JSONL is truncated or not LF")
    return [shared.json_object(line) for line in raw.removesuffix(b"\n").split(b"\n")] if raw else []


def _end_ns(event):
    return event["monotonicNs"] + event["durationUs"] * 1000


def _check_event(event):
    optional = event.keys() & OPTIONAL_EVENT_FIELDS.keys()
    check(event, {**EVENT_FIELDS, **pick(OPTIONAL_EVENT_FIELDS, *optional)})
    code = event["eventCode"]
    require(code in EVENT_CODE_NAMES and _end_ns(event) <= LONG_MAX, "event code or duration end is invalid")
    if event["scope"] == 1:
        require(optional & TOUCH_FIELDS.keys() == (TOUCH_FIELDS.keys() if code == 64 else set()),
                "only Touch events carry touch fields, and they need all of them")
        return
    require(code in RESTRICTED_EVENT_CODES and event["operationId"] == event["callbackSource"] == 0
            and event["phase"] == (5 if code == 65 else 6) and optional <= {"platformResultCode"},
            "non-ordinary input event is restricted")


def _check_performance(sample):
    check(sample, PERFORMANCE_FIELDS)
    require(sample["monotonicStartNs"] < sample["monotonicEndNs"], "performance interval must have positive length")
    require(not any(sample[field] and sample["missingMask"] & bit for field, bit in RESOURCE_METRICS.items()),
            "masked resource values must use the zero placeholder")


def _check_archive(manifest, mark, events, resources):
    check(manifest, MANIFEST_FIELDS)
    check(mark, MARK_FIELDS)
    issue_ms = mark["selectedIssueTimeMs"]
    window_end_ms = issue_ms + mark["afterMs"]
    times = [event["wallUtcMs"] for event in events]
    require(manifest["createdAtMs"] <= manifest["expiresAtMs"], "ZIP manifest expiry precedes creation")
    require([manifest["recordCount"], manifest["oldestRetainedMs"], manifest["newestRetainedMs"]]
            == [len(times), min(times, default=0), max(times, default=0)], "ZIP manifest does not match events")
    require(window_end_ms <= LONG_MAX and all(issue_ms - mark["beforeMs"] <= time <= window_end_ms for time in times),
            "ZIP mark window overflows or excludes an event")
    require(all(record["epoch"] == manifest["epoch"] for record in (mark, *events, *resources)),
            "ZIP epochs do not match")


def _operations(events):
    operations = shared.group_by((event for event in events if event["operationId"]), itemgetter(*OPERATION_FIELDS))
    return [{
        **dict(zip(OPERATION_FIELDS, key)),
        "eventCount": len(members),
        "phaseNames": [EVENT_CODE_NAMES[code] for code in sorted({event["eventCode"] for event in members})],
    } for key, members in sorted(operations.items())]


def _event_counts(events):
    results = [event["resultCode"] for event in events]
    return ({name: results.count(code) for code, name in enumerate(RESULT_NAMES)},
            sum("gapFromSequence" in event for event in events), sum(event.get("dropCount", 0) for event in events))


def _phase_summary(code, events):
    results, missing, drop = _event_counts(events)
    operations = _operations(events)
    correlated = sum(map(itemgetter("eventCount"), operations))
    return {
        "eventCode": code,
        "N": len(events),
        **shared.distribution(event["durationUs"] for event in events),
        "results": results,
        "missing": missing,
        "missingMeaning": MISSING_MEANING,
        "drop": drop,
        "operationIdCorrelation": {
            "correlatedEventCount": correlated,
            "uncorrelatedEventCount": len(events) - correlated,
            "operations": operations,
        },
    }


def _resource_summary(samples, streams, provided):
    metrics = {}
    for field, bit in RESOURCE_METRICS.items():
        known = sorted(sample[field] for sample in samples if not sample["missingMask"] & bit)
        metrics[field] = {
            "N": len(known),
            "missingCount": len(samples) - len(known),
            **shared.distribution(known),
            "knownValues": known,
        }
    metrics["cpuDelta100ns"]["meaning"] = "single-producer interval delta in 100ns units; not whole-system percent"
    measured = any(metric["N"] for metric in metrics.values())
    if measured:
        reason = "measured from performance.jsonl"
    elif samples:
        reason = "performance.jsonl is present but all resource metrics are missing"
    elif provided:
        reason = "performance.jsonl is present but contains no resource samples"
    else:
        reason = "resource context not measured: performance.jsonl is absent"
    return {
        "measured": measured,
        "provided": provided,
        "reason": reason,
        "sampleCount": len(samples),
        "streamCount": len(streams),
        "sequenceGaps": shared.sequence_gaps(streams.values(), "monotonicStartNs", "monotonicEndNs"),
        "intervalUnit": "ns",
        "missingMaskBits": {"cpu": 1, "private": 2, "workingSet": 4},
        "metrics": metrics,
    }


def _public_event(event):
    return {
        **pick(event, *OPERATION_FIELDS, "sequence", "eventCode"),
        "phaseName": EVENT_CODE_NAMES[event["eventCode"]],
        **pick(event, "monotonicNs", "durationUs", "focus", "scope", "resultCode"),
    }


def _public_resource(sample):
    return {
        **pick(sample, *STREAM_FIELDS, "sequence", "monotonicStartNs", "monotonicEndNs", "missingMask"),
        **{field: None if sample["missingMask"] & bit else sample[field] for field, bit in RESOURCE_METRICS.items()},
    }


def _boundaries(event, previous=None, sequence_gap="sequenceGapBefore"):
    """事件本身宣告的遺失，加上與同一來源前一筆事件之間的斷點。"""
    found = {"declaredGap": "gapFromSequence" in event, "drop": event.get("dropCount")}
    if previous:
        found[sequence_gap] = event["sequence"] > previous["sequence"] + 1
        found["focusChange"] = event["focus"] != previous["focus"]
        found["scopeChange"] = event["scope"] != previous["scope"]
    return {name for name, present in found.items() if present}


def _slow_window(group, position, samples):
    anchor = group[position]
    start_ns = max(0, anchor["monotonicNs"] - SLOW_WINDOW_NS)
    end_ns = _end_ns(anchor) + SLOW_WINDOW_NS
    require(end_ns <= LONG_MAX, "slow window end exceeds signed 64-bit nanoseconds")
    boundaries = {name for name, found in (
        ("windowClippedAtZero", anchor["monotonicNs"] < SLOW_WINDOW_NS),
        ("missingWindowCoverageBefore", group[0]["monotonicNs"] > start_ns),
        ("missingWindowCoverageAfter", _end_ns(group[-1]) < end_ns),
    ) if found}

    events = [anchor]
    safe_start_ns = start_ns
    backwards = group[position::-1]
    for event, previous in zip(backwards, [*backwards[1:], None]):
        # 錨點本身已宣告遺失時，不再歸因於它與前一筆之間的斷點。
        found = event is anchor and _boundaries(event) or _boundaries(event, previous)
        if found:
            if event["monotonicNs"] >= start_ns:
                boundaries |= found
                safe_start_ns = event["monotonicNs"]
            break
        if previous and _end_ns(previous) >= start_ns:
            events.append(previous)
    events.reverse()

    safe_end_ns = end_ns
    blocked = False
    for previous, event in zip(group[position:], group[position + 1:]):
        found = _boundaries(event, previous, "sequenceGapAfter")
        if found:
            blocked = True
            boundaries |= found
            # 只換焦點或範圍時，可信到新事件開始；紀錄有遺失時，只可信到前一筆結束。
            lossless = found <= {"focusChange", "scopeChange"}
            safe_end_ns = min(safe_end_ns, event["monotonicNs"] if lossless else _end_ns(previous))
        if event["monotonicNs"] > end_ns:
            break
        if not blocked:
            events.append(event)

    overlapping = [sample for sample in samples
                   if sample["monotonicEndNs"] > start_ns and sample["monotonicStartNs"] < end_ns]
    resources = [_public_resource(sample) for sample in overlapping
                 if sample["monotonicStartNs"] >= safe_start_ns and sample["monotonicEndNs"] <= safe_end_ns]
    return {
        "anchor": _public_event(anchor),
        "windowStartNs": start_ns,
        "windowEndNs": end_ns,
        "complete": not boundaries,
        "boundaries": sorted(boundaries, key=BOUNDARIES.index),
        "events": list(map(_public_event, events)),
        "resources": resources,
        "excludedCrossBoundaryResourceSamples": len(overlapping) - len(resources),
    }


def _slow_event_windows(event_groups, resource_groups, threshold_us):
    anchors = sorted(
        (event["monotonicNs"], stream, position)
        for stream, group in event_groups.items()
        for position, event in enumerate(group)
        if event["durationUs"] >= threshold_us
    )
    require(len(anchors) <= MAX_SLOW_WINDOWS, "slow window count exceeds the fixed expansion limit")
    windows = []
    associations = 0
    for _, stream, position in anchors:
        window = _slow_window(event_groups[stream], position, resource_groups.get(stream, []))
        associations += len(window["events"]) + len(window["resources"])
        require(associations <= MAX_SLOW_WINDOW_ASSOCIATIONS, "slow windows exceed the fixed expansion limit")
        windows.append(window)
    return windows


def _analyze(event_bytes, performance_bytes, slow_threshold_us, manifest=None, mark=None):
    archived = manifest is not None
    events = _jsonl(event_bytes, archived)
    resources = _jsonl(performance_bytes or b"", archived)
    for event in events:
        _check_event(event)
    for sample in resources:
        _check_performance(sample)
    if archived:
        _check_archive(manifest, mark, events, resources)
    event_groups = shared.group_by(events, stream_key)
    resource_groups = shared.group_by(resources, stream_key)
    event_gaps = shared.sequence_gaps(event_groups.values(), "monotonicNs", "monotonicNs")
    results, declared_gaps, drop = _event_counts(events)
    phases = shared.group_by(events, itemgetter("eventCode"))
    return {
        "format": "liukai-windows-input-performance-analysis",
        "schemaVersion": 1,
        "inputKind": "doctorZip" if archived else "rawJsonl",
        "durationUnit": "us",
        "events": {
            "N": len(events),
            "streamCount": len(event_groups),
            "sequenceGaps": event_gaps,
            "declaredGapCount": declared_gaps,
            "knownMissingCount": event_gaps,
            "unknownDeclaredGapExtent": declared_gaps > 0,
            "missingMeaning": MISSING_MEANING,
            "dropCount": drop,
            "results": results,
            "zipManifest": manifest,
            "zipMark": mark,
        },
        "phases": {name: _phase_summary(code, phases[code]) for code, name in EVENT_CODE_NAMES.items()},
        "operations": _operations(events),
        "slowThresholdUs": slow_threshold_us,
        "slowWindowMs": 250,
        "slowEvents": _slow_event_windows(event_groups, resource_groups, slow_threshold_us),
        "resources": _resource_summary(resources, resource_groups, performance_bytes is not None),
        "measurement": {"textReadable": "notMeasured", "paint": "notMeasured"},
        "measurementNotes": {
            "nestedDurations": "Do not add nested phase distributions or percentiles.",
            "lookup": (
                "EngineAction is measured only at its own event boundary; "
                "KeyDown minus another percentile is not lookup time."
            ),
            "slowWindow": (
                "Windows join only a contiguous producer/session/epoch/focus/"
                "scope sequence and mark gaps instead of crossing them."
            ),
            "visuals": "text-readable and paint latency are not measured by this offline Doctor summary.",
        },
    }


def _read_bounded(path):
    size = path.stat().st_size
    require(size <= MAX_INPUT_BYTES, "input exceeds the fixed limit")
    with path.open("rb") as source:
        raw = source.read(MAX_INPUT_BYTES + 1)
    require(len(raw) == size, "input changed while reading")
    return raw


def _analyze_zip(path, slow_threshold_us):
    raw = _read_bounded(path)
    signature, disk, central_disk, disk_count, count, central_size, central_offset, comment_size = struct.unpack(
        "<4s4H2LH", raw[-22:])
    require(signature == b"PK\x05\x06" and disk == central_disk == comment_size == 0 and disk_count == count
            and central_offset + central_size == len(raw) - 22, "ZIP end record does not match the fixed Store layout")
    with zipfile.ZipFile(path) as archive:
        infos = archive.infolist()
        names = sorted(info.filename for info in infos)
        required = [EVENTS_ENTRY, MANIFEST_ENTRY, MARK_ENTRY]
        require(names in (required, [*required, PERFORMANCE_ENTRY]), "ZIP names do not match the fixed whitelist")
        require(not archive.comment and not any(
            info.orig_filename != info.filename or info.flag_bits & 9 or info.compress_type != zipfile.ZIP_STORED
            or info.comment for info in infos), "ZIP encoding or comment is unsupported")
        require(sum(info.file_size for info in infos) <= MAX_INPUT_BYTES, "ZIP expanded bytes exceed the fixed limit")
        members = {name: shared.read_member(archive, name, MAX_INPUT_BYTES) for name in names}
    return _analyze(members[EVENTS_ENTRY], members.get(PERFORMANCE_ENTRY), slow_threshold_us,
                    shared.json_object(members[MANIFEST_ENTRY]), shared.json_object(members[MARK_ENTRY]))


def _analyze_paths(events_path, performance_path, slow_threshold_us):
    if events_path.suffix.lower() == ".zip":
        require(performance_path is None, "a performance path cannot accompany a ZIP input")
        return _analyze_zip(events_path, slow_threshold_us)
    return _analyze(_read_bounded(events_path), performance_path and _read_bounded(performance_path), slow_threshold_us)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("events", type=Path, help="existing Doctor events-v1.jsonl or Doctor export ZIP")
    parser.add_argument("--performance", type=Path, help="explicit raw numeric performance.jsonl companion")
    parser.add_argument(
        "--slow-threshold-us", type=int, default=DEFAULT_SLOW_THRESHOLD_US,
        help=f"duration threshold for +/-250ms event windows (default {DEFAULT_SLOW_THRESHOLD_US})")
    args = parser.parse_args()
    if args.slow_threshold_us not in LONG:
        print("error: slow threshold must be a non-negative 64-bit integer", file=sys.stderr)
        raise SystemExit(2)
    try:
        report = _analyze_paths(args.events, args.performance, args.slow_threshold_us)
    except (OSError, ValueError, RuntimeError, EOFError, struct.error, zipfile.BadZipFile):
        raise SystemExit("error: invalid Windows Doctor performance input")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
