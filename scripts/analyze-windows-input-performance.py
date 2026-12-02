"""Analyze Windows Doctor JSONL/ZIP and optional numeric performance samples."""

import argparse
import json
from pathlib import Path
import re
import sys
import zipfile
import zlib


LONG_MAX = (1 << 63) - 1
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
    1: "created",
    2: "activateBegin",
    3: "activateEnd",
    4: "keySinkAdvice",
    5: "focus",
    6: "testDown",
    7: "keyDown",
    8: "editRequest",
    9: "editApplied",
    10: "deactivate",
    11: "extendedInterfaceQuery",
    12: "shiftTestUp",
    13: "shiftUp",
    14: "engineAction",
    15: "candidateUpdate",
    16: "candidatePublish",
    17: "settingsReload",
    18: "dictionaryLoad",
    64: "touch",
    65: "health",
}
RESULT_NAMES = {
    0: "None",
    1: "Ok",
    2: "Rejected",
    3: "Unavailable",
    4: "Failed",
}
RESTRICTED_EVENT_CODES = {1, 2, 3, 5, 10, 65}
EVENT_REQUIRED_FIELDS = {
    "schemaVersion",
    "version",
    "sourceCommit",
    "producerId",
    "sessionId",
    "epoch",
    "operationId",
    "sequence",
    "monotonicNs",
    "wallUtcMs",
    "timezoneOffsetMinutes",
    "eventCode",
    "callbackSource",
    "scope",
    "mode",
    "phase",
    "focus",
    "handled",
    "resultCode",
    "durationUs",
}
EVENT_OPTIONAL_FIELDS = {
    "gestureToken",
    "pointerCount",
    "pressed",
    "dropCount",
    "gapFromSequence",
    "platformResultCode",
}
PERFORMANCE_FIELDS = {
    "schemaVersion",
    "producerId",
    "sessionId",
    "epoch",
    "sequence",
    "monotonicStartNs",
    "monotonicEndNs",
    "wallUtcMs",
    "cpuDelta100ns",
    "privateBytes",
    "workingSetBytes",
    "missingMask",
}
MANIFEST_FIELDS = {
    "schemaVersion",
    "version",
    "sourceCommit",
    "epoch",
    "createdAtMs",
    "expiresAtMs",
    "recordCount",
    "oldestRetainedMs",
    "newestRetainedMs",
    "ignoredLines",
    "sequenceGap",
}
MARK_FIELDS = {
    "schemaVersion",
    "epoch",
    "actionTimeMs",
    "selectedIssueTimeMs",
    "beforeMs",
    "afterMs",
}
RESOURCE_METRICS = {
    "cpuDelta100ns": 1 << 0,
    "privateBytes": 1 << 1,
    "workingSetBytes": 1 << 2,
}
MISSING_MEANING = (
    "event count with a gapFromSequence coordinate; the coordinate is not "
    "a missing-record quantity and its extent is otherwise unknown"
)


def _unique_object(pairs):
    value = {}
    for key, item in pairs:
        if key in value:
            raise ValueError("duplicate JSON field")
        value[key] = item
    return value


def _reject_constant(_value):
    raise ValueError("non-finite JSON number")


def _load_json(raw, label):
    try:
        value = json.loads(
            raw.decode("utf-8"),
            object_pairs_hook=_unique_object,
            parse_constant=_reject_constant,
        )
    except (UnicodeError, json.JSONDecodeError) as error:
        raise ValueError(f"{label} is not strict UTF-8 JSON") from error
    return value


def _object(value, required, optional, label):
    if not isinstance(value, dict):
        raise ValueError(f"{label} must be an object")
    if not required <= value.keys() or value.keys() - required - optional:
        raise ValueError(f"{label} fields do not match its fixed schema")


def _integer(value, minimum, label, maximum=LONG_MAX):
    if type(value) is not int or not minimum <= value <= maximum:
        raise ValueError(f"{label} integer is out of range")
    return value


def _build_fields(value):
    version = value["version"]
    commit = value["sourceCommit"]
    if (
        not isinstance(version, str)
        or not re.fullmatch(r"[0-9A-Za-z][0-9A-Za-z.+_-]{0,127}", version)
    ):
        raise ValueError("build version is invalid")
    if (
        not isinstance(commit, str)
        or not re.fullmatch(r"[0-9A-Fa-f]{7,40}", commit)
    ):
        raise ValueError("build sourceCommit is invalid")


def _jsonl(raw, label, validator, archive_strict=False):
    if len(raw) > MAX_INPUT_BYTES:
        raise ValueError(f"{label} exceeds the fixed limit")
    try:
        text = raw.decode("utf-8")
    except UnicodeError as error:
        raise ValueError(f"{label} is not UTF-8") from error
    if not text:
        return []
    if archive_strict and (not text.endswith("\n") or "\r" in text):
        raise ValueError(f"{label} is truncated or not LF JSONL")
    if not archive_strict:
        text = text.replace("\r\n", "\n")
        if "\r" in text:
            raise ValueError(f"{label} contains a bare carriage return")
    final_newline = text.endswith("\n")
    content = text[:-1] if final_newline else text
    if not content:
        raise ValueError(f"{label} contains no records")
    values = []
    for index, line in enumerate(content.split("\n"), 1):
        if not line:
            raise ValueError(f"{label} contains an empty line")
        try:
            value = json.loads(
                line,
                object_pairs_hook=_unique_object,
                parse_constant=_reject_constant,
            )
        except (json.JSONDecodeError, ValueError) as error:
            raise ValueError(f"{label} line is invalid JSON") from error
        validator(value, index)
        values.append(value)
    return values


def _validate_event(value, index):
    label = f"event[{index}]"
    _object(value, EVENT_REQUIRED_FIELDS, EVENT_OPTIONAL_FIELDS, label)
    if type(value["schemaVersion"]) is not int or value["schemaVersion"] != 1:
        raise ValueError("event schemaVersion must be 1")
    _build_fields(value)
    _integer(value["producerId"], 1, f"{label}.producerId")
    _integer(value["sessionId"], 1, f"{label}.sessionId")
    for field in ("epoch", "operationId", "sequence", "monotonicNs", "wallUtcMs"):
        _integer(value[field], 0, f"{label}.{field}")
    _integer(
        value["timezoneOffsetMinutes"],
        -12 * 60,
        f"{label}.timezoneOffsetMinutes",
        14 * 60,
    )
    event_code = _integer(value["eventCode"], 0, f"{label}.eventCode", 65)
    if event_code not in EVENT_CODE_NAMES:
        raise ValueError("eventCode is unknown")
    for field, maximum in (
        ("callbackSource", 3),
        ("scope", 2),
        ("mode", 2),
        ("phase", 6),
        ("resultCode", 4),
    ):
        _integer(value[field], 0, f"{label}.{field}", maximum)
    for field in ("focus", "handled"):
        if type(value[field]) is not bool:
            raise ValueError(f"{label}.{field} must be boolean")
    duration = _integer(value["durationUs"], 0, f"{label}.durationUs")
    if value["monotonicNs"] > LONG_MAX - duration * 1000:
        raise ValueError("event duration end overflows signed 64-bit nanoseconds")

    for field in ("gestureToken", "pointerCount", "dropCount", "gapFromSequence"):
        if field in value:
            _integer(value[field], 0, f"{label}.{field}")
    if "pointerCount" in value:
        _integer(value["pointerCount"], 0, f"{label}.pointerCount", (1 << 31) - 1)
    if "platformResultCode" in value:
        _integer(
            value["platformResultCode"],
            -(1 << 31),
            f"{label}.platformResultCode",
            (1 << 31) - 1,
        )
    if "pressed" in value and type(value["pressed"]) is not bool:
        raise ValueError(f"{label}.pressed must be boolean")

    touch = {"gestureToken", "pointerCount", "pressed"}
    present_touch = touch & value.keys()
    if value["scope"] == 1:
        if event_code == 64 and present_touch != touch:
            raise ValueError("Touch events require all touch fields")
        if event_code != 64 and present_touch:
            raise ValueError("non-Touch events cannot contain touch fields")
        return

    if event_code not in RESTRICTED_EVENT_CODES:
        raise ValueError("non-ordinary input event is restricted")
    expected_phase = 5 if event_code == 65 else 6
    if (
        value["operationId"] != 0
        or value["callbackSource"] != 0
        or value["phase"] != expected_phase
    ):
        raise ValueError("restricted event correlation is invalid")
    if present_touch or "dropCount" in value or "gapFromSequence" in value:
        raise ValueError("restricted event count fields are invalid")


def _validate_performance(value, index):
    label = f"performance[{index}]"
    _object(value, PERFORMANCE_FIELDS, set(), label)
    if type(value["schemaVersion"]) is not int or value["schemaVersion"] != 1:
        raise ValueError("performance schemaVersion must be 1")
    _integer(value["producerId"], 1, f"{label}.producerId")
    _integer(value["sessionId"], 1, f"{label}.sessionId")
    _integer(value["epoch"], 0, f"{label}.epoch")
    _integer(value["sequence"], 1, f"{label}.sequence")
    start = _integer(
        value["monotonicStartNs"], 0, f"{label}.monotonicStartNs"
    )
    end = _integer(value["monotonicEndNs"], 0, f"{label}.monotonicEndNs")
    if end <= start:
        raise ValueError("performance interval must have positive length")
    for field in ("wallUtcMs", "cpuDelta100ns", "privateBytes", "workingSetBytes"):
        _integer(value[field], 0, f"{label}.{field}")
    mask = _integer(value["missingMask"], 0, f"{label}.missingMask", 7)
    for field, bit in RESOURCE_METRICS.items():
        if mask & bit and value[field] != 0:
            raise ValueError("masked resource values must use the zero placeholder")


def _stream_key(record):
    return record["producerId"], record["sessionId"], record["epoch"]


def _event_streams(events):
    groups = {}
    sequence_gaps = 0
    for event in events:
        key = _stream_key(event)
        group = groups.setdefault(key, [])
        if group:
            previous = group[-1]
            if event["sequence"] <= previous["sequence"]:
                raise ValueError("event sequence is not strictly increasing")
            sequence_gaps += event["sequence"] - previous["sequence"] - 1
            if event["monotonicNs"] < previous["monotonicNs"]:
                raise ValueError("event monotonic clock moves backwards")
        group.append(event)
    return groups, sequence_gaps


def _performance_streams(samples):
    groups = {}
    sequence_gaps = 0
    for sample in samples:
        key = _stream_key(sample)
        group = groups.setdefault(key, [])
        if group:
            previous = group[-1]
            if sample["sequence"] <= previous["sequence"]:
                raise ValueError("performance sequence is not strictly increasing")
            sequence_gaps += sample["sequence"] - previous["sequence"] - 1
            if sample["monotonicStartNs"] < previous["monotonicEndNs"]:
                raise ValueError("performance intervals overlap or move backwards")
        group.append(sample)
    return groups, sequence_gaps


def _distribution(values):
    ordered = sorted(values)
    if not ordered:
        return {"p50": None, "p95": None, "p99": None, "max": None}
    return {
        **{
            f"p{percentile}": ordered[
                (len(ordered) * percentile + 99) // 100 - 1
            ]
            for percentile in (50, 95, 99)
        },
        "max": ordered[-1],
    }


def _public_event(event):
    return {
        "producerId": event["producerId"],
        "sessionId": event["sessionId"],
        "epoch": event["epoch"],
        "operationId": event["operationId"],
        "sequence": event["sequence"],
        "eventCode": event["eventCode"],
        "phaseName": EVENT_CODE_NAMES[event["eventCode"]],
        "monotonicNs": event["monotonicNs"],
        "durationUs": event["durationUs"],
        "focus": event["focus"],
        "scope": event["scope"],
        "resultCode": event["resultCode"],
    }


def _operation_record(key, events):
    return {
        "producerId": key[0],
        "sessionId": key[1],
        "epoch": key[2],
        "operationId": key[3],
        "eventCount": len(events),
        "phaseNames": [
            EVENT_CODE_NAMES[code]
            for code in EVENT_CODE_NAMES
            if any(event["eventCode"] == code for event in events)
        ],
    }


def _declared_gap_count(events):
    return sum("gapFromSequence" in event for event in events)


def _phase_summary(events):
    phases = {}
    for code, name in EVENT_CODE_NAMES.items():
        selected = [event for event in events if event["eventCode"] == code]
        results = dict.fromkeys(RESULT_NAMES.values(), 0)
        for event in selected:
            results[RESULT_NAMES[event["resultCode"]]] += 1
        operations = {}
        for event in selected:
            if event["operationId"] != 0:
                operations.setdefault(
                    (*_stream_key(event), event["operationId"]), []
                ).append(event)
        phases[name] = {
            "eventCode": code,
            "N": len(selected),
            **_distribution([event["durationUs"] for event in selected]),
            "results": results,
            "missing": _declared_gap_count(selected),
            "missingMeaning": MISSING_MEANING,
            "drop": sum(event.get("dropCount", 0) for event in selected),
            "operationIdCorrelation": {
                "correlatedEventCount": sum(map(len, operations.values())),
                "uncorrelatedEventCount": len(selected)
                - sum(map(len, operations.values())),
                "operations": [
                    _operation_record(key, operations[key])
                    for key in sorted(operations)
                ],
            },
        }
    return phases


def _resource_summary(samples, groups, sequence_gaps, provided):
    metrics = {}
    for field, bit in RESOURCE_METRICS.items():
        known = sorted(
            sample[field] for sample in samples if not sample["missingMask"] & bit
        )
        metrics[field] = {
            "N": len(known),
            "missingCount": len(samples) - len(known),
            **_distribution(known),
            "knownValues": known,
        }
    metrics["cpuDelta100ns"]["meaning"] = (
        "single-producer interval delta in 100ns units; not whole-system percent"
    )
    measured = any(metric["N"] for metric in metrics.values())
    if measured:
        reason = "measured from performance.jsonl"
    elif provided:
        reason = (
            "performance.jsonl is present but all resource metrics are missing"
            if samples
            else "performance.jsonl is present but contains no resource samples"
        )
    else:
        reason = "resource context not measured: performance.jsonl is absent"
    return {
        "measured": measured,
        "provided": provided,
        "reason": reason,
        "sampleCount": len(samples),
        "streamCount": len(groups),
        "sequenceGaps": sequence_gaps,
        "intervalUnit": "ns",
        "missingMaskBits": {
            "cpu": 1,
            "private": 2,
            "workingSet": 4,
        },
        "metrics": metrics,
    }


def _event_loss_boundaries(event):
    boundaries = []
    if "gapFromSequence" in event:
        boundaries.append("declaredGap")
    if event.get("dropCount", 0):
        boundaries.append("drop")
    return boundaries


def _window_boundaries(first, second, side):
    boundaries = []
    if second["sequence"] > first["sequence"] + 1:
        boundaries.append(
            "sequenceGapBefore" if side == "before" else "sequenceGapAfter"
        )
    if first["focus"] != second["focus"]:
        boundaries.append("focusChange")
    if first["scope"] != second["scope"]:
        boundaries.append("scopeChange")
    boundaries.extend(_event_loss_boundaries(second))
    return boundaries


def _public_resource(sample):
    return {
        "producerId": sample["producerId"],
        "sessionId": sample["sessionId"],
        "epoch": sample["epoch"],
        "sequence": sample["sequence"],
        "monotonicStartNs": sample["monotonicStartNs"],
        "monotonicEndNs": sample["monotonicEndNs"],
        "missingMask": sample["missingMask"],
        "cpuDelta100ns": (
            None
            if sample["missingMask"] & RESOURCE_METRICS["cpuDelta100ns"]
            else sample["cpuDelta100ns"]
        ),
        "privateBytes": (
            None
            if sample["missingMask"] & RESOURCE_METRICS["privateBytes"]
            else sample["privateBytes"]
        ),
        "workingSetBytes": (
            None
            if sample["missingMask"] & RESOURCE_METRICS["workingSetBytes"]
            else sample["workingSetBytes"]
        ),
    }


def _slow_event_windows(event_groups, resource_groups, threshold_us):
    anchors = sorted(
        (
            (event, group, position)
            for group in event_groups.values()
            for position, event in enumerate(group)
            if event["durationUs"] >= threshold_us
        ),
        key=lambda item: (
            item[0]["monotonicNs"],
            item[0]["producerId"],
            item[0]["sessionId"],
            item[0]["epoch"],
            item[0]["sequence"],
        ),
    )
    if len(anchors) > MAX_SLOW_WINDOWS:
        raise ValueError("slow window count exceeds the fixed expansion limit")
    windows = []
    association_count = 0
    boundary_order = {
        "sequenceGapBefore": 0,
        "sequenceGapAfter": 1,
        "focusChange": 2,
        "scopeChange": 3,
        "declaredGap": 4,
        "drop": 5,
        "windowClippedAtZero": 6,
        "missingWindowCoverageBefore": 7,
        "missingWindowCoverageAfter": 8,
    }
    for anchor, group, position in anchors:
        anchor_end = anchor["monotonicNs"] + anchor["durationUs"] * 1000
        start_ns = max(0, anchor["monotonicNs"] - SLOW_WINDOW_NS)
        end_ns = anchor_end + SLOW_WINDOW_NS
        if end_ns > LONG_MAX:
            raise ValueError("slow window end exceeds signed 64-bit nanoseconds")
        boundaries = set()
        anchor_loss = _event_loss_boundaries(anchor)
        boundaries.update(anchor_loss)
        if anchor["monotonicNs"] < SLOW_WINDOW_NS:
            boundaries.add("windowClippedAtZero")
        included = {position}
        boundary_before_ns = start_ns
        if anchor_loss:
            boundary_before_ns = anchor["monotonicNs"]
        else:
            for index in range(position - 1, -1, -1):
                previous = group[index]
                previous_end = (
                    previous["monotonicNs"] + previous["durationUs"] * 1000
                )
                following = group[index + 1]
                edge_boundaries = _window_boundaries(
                    previous, following, "before"
                )
                if edge_boundaries:
                    if following["monotonicNs"] >= start_ns:
                        boundaries.update(edge_boundaries)
                        boundary_before_ns = max(
                            boundary_before_ns,
                            following["monotonicNs"],
                        )
                    break
                if index == 0 and previous["monotonicNs"] >= start_ns:
                    first_loss = _event_loss_boundaries(previous)
                    if first_loss:
                        boundaries.update(first_loss)
                        boundary_before_ns = max(
                            boundary_before_ns,
                            previous["monotonicNs"],
                        )
                        included.add(index)
                        association_count += 1
                        if (
                            association_count
                            > MAX_SLOW_WINDOW_ASSOCIATIONS
                        ):
                            raise ValueError(
                                "slow window events exceed the "
                                "fixed expansion limit"
                            )
                        break
                if previous_end < start_ns:
                    continue
                included.add(index)
                association_count += 1
                if association_count > MAX_SLOW_WINDOW_ASSOCIATIONS:
                    raise ValueError(
                        "slow window events exceed the fixed expansion limit"
                    )

        boundary_after_ns = end_ns
        blocked = False
        previous = anchor
        for index in range(position + 1, len(group)):
            current = group[index]
            edge_boundaries = _window_boundaries(previous, current, "after")
            boundaries.update(edge_boundaries)
            if edge_boundaries:
                blocked = True
                previous_end = (
                    previous["monotonicNs"]
                    + previous["durationUs"] * 1000
                )
                hard_loss = (
                    "sequenceGapAfter" in edge_boundaries
                    or "declaredGap" in edge_boundaries
                    or "drop" in edge_boundaries
                )
                boundary_after_ns = min(
                    boundary_after_ns,
                    previous_end if hard_loss else current["monotonicNs"],
                )
            if current["monotonicNs"] > end_ns:
                break
            if not blocked:
                included.add(index)
                association_count += 1
                if association_count > MAX_SLOW_WINDOW_ASSOCIATIONS:
                    raise ValueError(
                        "slow window events exceed the fixed expansion limit"
                    )
            previous = current

        ordered = [group[index] for index in sorted(included)]
        association_count += 1
        if association_count > MAX_SLOW_WINDOW_ASSOCIATIONS:
            raise ValueError(
                "slow window events exceed the fixed expansion limit"
            )
        first_event = group[0]
        last_event = group[-1]
        last_end = last_event["monotonicNs"] + last_event["durationUs"] * 1000
        if first_event["monotonicNs"] > start_ns:
            boundaries.add("missingWindowCoverageBefore")
        if last_end < end_ns:
            boundaries.add("missingWindowCoverageAfter")

        safe_start = boundary_before_ns
        safe_end = boundary_after_ns
        resource_values = []
        resource_excluded = 0
        for sample in resource_groups.get(_stream_key(anchor), []):
            overlaps = (
                sample["monotonicEndNs"] > start_ns
                and sample["monotonicStartNs"] < end_ns
            )
            if not overlaps:
                continue
            if (
                sample["monotonicStartNs"] < safe_start
                or sample["monotonicEndNs"] > safe_end
            ):
                resource_excluded += 1
                continue
            resource_values.append(_public_resource(sample))
            association_count += 1
            if association_count > MAX_SLOW_WINDOW_ASSOCIATIONS:
                raise ValueError(
                    "slow window resources exceed the fixed expansion limit"
                )

        windows.append(
            {
                "anchor": _public_event(anchor),
                "windowStartNs": start_ns,
                "windowEndNs": end_ns,
                "complete": not boundaries,
                "boundaries": sorted(
                    boundaries, key=lambda item: boundary_order[item]
                ),
                "events": [_public_event(event) for event in ordered],
                "resources": resource_values,
                "excludedCrossBoundaryResourceSamples": resource_excluded,
            }
        )
    return windows


def _operation_summaries(events):
    operations = {}
    for event in events:
        if event["operationId"] == 0:
            continue
        key = (*_stream_key(event), event["operationId"])
        operations.setdefault(key, []).append(event)
    return [
        _operation_record(key, operations[key])
        for key in sorted(operations)
    ]


def _analyze_bytes(
    event_bytes,
    performance_bytes,
    slow_threshold_us,
    input_kind,
    manifest=None,
    mark=None,
):
    archive_strict = input_kind == "doctorZip"
    events = _jsonl(
        event_bytes,
        "events JSONL",
        _validate_event,
        archive_strict,
    )
    provided = performance_bytes is not None
    resources = (
        _jsonl(
            performance_bytes,
            "performance JSONL",
            _validate_performance,
            archive_strict,
        )
        if provided
        else []
    )
    event_groups, event_gaps = _event_streams(events)
    resource_groups, resource_gaps = _performance_streams(resources)
    declared_gap_count = _declared_gap_count(events)
    phases = _phase_summary(events)
    result_counts = dict.fromkeys(RESULT_NAMES.values(), 0)
    for event in events:
        result_counts[RESULT_NAMES[event["resultCode"]]] += 1

    if manifest is not None:
        if manifest["recordCount"] != len(events):
            raise ValueError("ZIP manifest recordCount does not match events")
        times = [event["wallUtcMs"] for event in events]
        oldest = min(times) if times else 0
        newest = max(times) if times else 0
        if (
            manifest["oldestRetainedMs"] != oldest
            or manifest["newestRetainedMs"] != newest
        ):
            raise ValueError("ZIP manifest retained range does not match events")
        if mark is None or mark["epoch"] != manifest["epoch"]:
            raise ValueError("ZIP mark and manifest epochs do not match")
        if mark["selectedIssueTimeMs"] > LONG_MAX - mark["afterMs"]:
            raise ValueError("ZIP mark window overflows signed 64-bit milliseconds")
        window_begin = max(
            0,
            mark["selectedIssueTimeMs"] - mark["beforeMs"],
        )
        window_end = mark["selectedIssueTimeMs"] + mark["afterMs"]
        for event in events:
            if event["epoch"] != manifest["epoch"]:
                raise ValueError("ZIP event epoch differs from its manifest")
            if not window_begin <= event["wallUtcMs"] <= window_end:
                raise ValueError("ZIP event lies outside its mark window")
        if any(sample["epoch"] != manifest["epoch"] for sample in resources):
            raise ValueError("ZIP performance epoch differs from its manifest")

    return {
        "format": "liukai-windows-input-performance-analysis",
        "schemaVersion": 1,
        "inputKind": input_kind,
        "durationUnit": "us",
        "events": {
            "N": len(events),
            "streamCount": len(event_groups),
            "sequenceGaps": event_gaps,
            "declaredGapCount": declared_gap_count,
            "knownMissingCount": event_gaps,
            "unknownDeclaredGapExtent": declared_gap_count > 0,
            "missingMeaning": MISSING_MEANING,
            "dropCount": sum(event.get("dropCount", 0) for event in events),
            "results": result_counts,
            "zipManifest": manifest,
            "zipMark": mark,
        },
        "phases": phases,
        "operations": _operation_summaries(events),
        "slowThresholdUs": slow_threshold_us,
        "slowWindowMs": 250,
        "slowEvents": _slow_event_windows(
            event_groups, resource_groups, slow_threshold_us
        ),
        "resources": _resource_summary(
            resources, resource_groups, resource_gaps, provided
        ),
        "measurement": {
            "textReadable": "notMeasured",
            "paint": "notMeasured",
        },
        "measurementNotes": {
            "nestedDurations": (
                "Do not add nested phase distributions or percentiles."
            ),
            "lookup": (
                "EngineAction is measured only at its own event boundary; "
                "KeyDown minus another percentile is not lookup time."
            ),
            "slowWindow": (
                "Windows join only a contiguous producer/session/epoch/focus/"
                "scope sequence and mark gaps instead of crossing them."
            ),
            "visuals": (
                "text-readable and paint latency are not measured by this "
                "offline Doctor summary."
            ),
        },
    }


def _read_bounded(path, label):
    size = path.stat().st_size
    if size > MAX_INPUT_BYTES:
        raise ValueError(f"{label} exceeds the fixed limit")
    with path.open("rb") as source:
        raw = source.read(MAX_INPUT_BYTES + 1)
    if len(raw) != size or len(raw) > MAX_INPUT_BYTES:
        raise ValueError(f"{label} changed or exceeds the fixed limit")
    return raw


def _validate_manifest(value):
    _object(value, MANIFEST_FIELDS, set(), "ZIP manifest")
    if type(value["schemaVersion"]) is not int or value["schemaVersion"] != 1:
        raise ValueError("ZIP manifest schemaVersion must be 1")
    _build_fields(value)
    for field in (
        "epoch",
        "createdAtMs",
        "expiresAtMs",
        "oldestRetainedMs",
        "newestRetainedMs",
    ):
        _integer(value[field], 0, f"ZIP manifest {field}")
    for field in ("recordCount", "ignoredLines", "sequenceGap"):
        _integer(value[field], 0, f"ZIP manifest {field}")
    if value["expiresAtMs"] < value["createdAtMs"]:
        raise ValueError("ZIP manifest expiry precedes creation")
    if (
        value["recordCount"] == 0
        and (
            value["oldestRetainedMs"] != 0
            or value["newestRetainedMs"] != 0
        )
    ):
        raise ValueError("empty ZIP manifest has a retained range")
    if value["newestRetainedMs"] < value["oldestRetainedMs"]:
        raise ValueError("ZIP manifest retained range is reversed")


def _validate_mark(value):
    _object(value, MARK_FIELDS, set(), "ZIP mark")
    if type(value["schemaVersion"]) is not int or value["schemaVersion"] != 1:
        raise ValueError("ZIP mark schemaVersion must be 1")
    for field in MARK_FIELDS - {"schemaVersion"}:
        _integer(value[field], 0, f"ZIP mark {field}")


def _read_member(archive, info):
    if info.file_size > MAX_INPUT_BYTES:
        raise ValueError("ZIP member exceeds the fixed limit")
    with archive.open(info) as source:
        raw = source.read(MAX_INPUT_BYTES + 1)
    if len(raw) != info.file_size or len(raw) > MAX_INPUT_BYTES:
        raise ValueError("ZIP member size changed or exceeds the fixed limit")
    return raw


def _validate_zip_end(path, size):
    if size < 22:
        raise ValueError("ZIP is too short")
    with path.open("rb") as source:
        source.seek(size - 22)
        end = source.read(22)
    if len(end) != 22 or end[:4] != b"PK\x05\x06":
        raise ValueError("ZIP end record is not at end-of-file")
    disk = int.from_bytes(end[4:6], "little")
    central_disk = int.from_bytes(end[6:8], "little")
    disk_count = int.from_bytes(end[8:10], "little")
    count = int.from_bytes(end[10:12], "little")
    central_size = int.from_bytes(end[12:16], "little")
    central_offset = int.from_bytes(end[16:20], "little")
    comment_size = int.from_bytes(end[20:22], "little")
    if (
        disk != 0
        or central_disk != 0
        or disk_count != count
        or comment_size != 0
        or central_offset + central_size != size - 22
    ):
        raise ValueError("ZIP end record does not match the fixed Store layout")


def analyze_zip(path, slow_threshold_us=DEFAULT_SLOW_THRESHOLD_US):
    path = Path(path)
    size = path.stat().st_size
    if size > MAX_INPUT_BYTES:
        raise ValueError("ZIP archive exceeds the fixed limit")
    _validate_zip_end(path, size)
    try:
        with zipfile.ZipFile(path) as archive:
            infos = archive.infolist()
            names = [info.filename for info in infos]
            required = {MANIFEST_ENTRY, MARK_ENTRY, EVENTS_ENTRY}
            if archive.comment:
                raise ValueError("ZIP archive comment is unsupported")
            if (
                len(infos) not in (3, 4)
                or len(set(names)) != len(names)
                or not required <= set(names)
                or set(names) - required - {PERFORMANCE_ENTRY}
            ):
                raise ValueError("ZIP names do not match the fixed whitelist")
            total = 0
            for info in infos:
                if (
                    info.orig_filename != info.filename
                    or info.flag_bits & 1
                    or info.flag_bits & 8
                    or info.compress_type != zipfile.ZIP_STORED
                    or info.comment
                    or info.file_size < 0
                    or info.compress_size < 0
                ):
                    raise ValueError("ZIP member encoding is unsupported")
                total += info.file_size
                if total > MAX_INPUT_BYTES:
                    raise ValueError("ZIP expanded bytes exceed the fixed limit")
            by_name = {info.filename: info for info in infos}
            manifest = _load_json(
                _read_member(archive, by_name[MANIFEST_ENTRY]),
                "ZIP manifest",
            )
            mark = _load_json(
                _read_member(archive, by_name[MARK_ENTRY]),
                "ZIP mark",
            )
            _validate_manifest(manifest)
            _validate_mark(mark)
            event_bytes = _read_member(archive, by_name[EVENTS_ENTRY])
            performance_bytes = (
                _read_member(archive, by_name[PERFORMANCE_ENTRY])
                if PERFORMANCE_ENTRY in by_name
                else None
            )
            return _analyze_bytes(
                event_bytes,
                performance_bytes,
                slow_threshold_us,
                "doctorZip",
                manifest,
                mark,
            )
    except (
        zipfile.BadZipFile,
        zipfile.LargeZipFile,
        UnicodeError,
        RuntimeError,
        NotImplementedError,
        EOFError,
        zlib.error,
    ) as error:
        raise ValueError("ZIP is corrupt or unsupported") from error


def analyze_paths(
    events_path,
    performance_path=None,
    slow_threshold_us=DEFAULT_SLOW_THRESHOLD_US,
):
    events_path = Path(events_path)
    performance_path = Path(performance_path) if performance_path else None
    if events_path.suffix.lower() == ".zip":
        if performance_path is not None:
            raise ValueError("a performance path cannot accompany a ZIP input")
        return analyze_zip(events_path, slow_threshold_us)
    event_bytes = _read_bounded(events_path, "event JSONL")
    performance_bytes = (
        _read_bounded(performance_path, "performance JSONL")
        if performance_path is not None
        else None
    )
    return _analyze_bytes(
        event_bytes,
        performance_bytes,
        slow_threshold_us,
        "rawJsonl",
    )


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "events",
        type=Path,
        help="existing Doctor events-v1.jsonl or Doctor export ZIP",
    )
    parser.add_argument(
        "--performance",
        type=Path,
        help="explicit raw numeric performance.jsonl companion",
    )
    parser.add_argument(
        "--slow-threshold-us",
        type=int,
        default=DEFAULT_SLOW_THRESHOLD_US,
        help=f"duration threshold for +/-250ms event windows (default {DEFAULT_SLOW_THRESHOLD_US})",
    )
    args = parser.parse_args(argv)
    if not 0 <= args.slow_threshold_us <= LONG_MAX:
        print(
            "error: slow threshold must be a non-negative 64-bit integer",
            file=sys.stderr,
        )
        return 2
    try:
        report = analyze_paths(
            args.events,
            args.performance,
            args.slow_threshold_us,
        )
    except (OSError, ValueError, RecursionError):
        print("error: invalid Windows Doctor performance input", file=sys.stderr)
        return 1
    print(json.dumps(report, ensure_ascii=True, indent=2, allow_nan=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
