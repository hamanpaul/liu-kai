"""Analyze fixed spans JSON or a performance ZIP; inclusive phases are not added."""

import argparse
from collections import defaultdict
import hashlib
import json
from operator import itemgetter
from pathlib import Path
import re
import zipfile
import zlib


LONG_MAX = (1 << 63) - 1
LONG = range(LONG_MAX + 1)
POSITIVE = range(1, LONG_MAX + 1)
PHASES = (
    "dispatch", "queue_after_dispatch", "owned_post_queue", "engine_handle",
    "lookup", "candidate_build", "candidate_update", "candidate_draw", "ic_read",
    "ic_write", "commit_return", "action_return", "table_load", "focus_transition",
)
RESULTS = ("ok", "failed", "cancelled", "coalesced", "missing", "not_applicable")
RESOURCE_VALUES = ("cpuMs", "pssKb", "gcCount", "gcTimeMs")
LOSSES = ("dropped", "droppedEpisodes", "contendedDropped")

# 以下欄位表的規則寫法見 check()。
RESOURCE = {
    "sequence": POSITIVE,
    **dict.fromkeys(("intervalStartNs", "intervalEndNs", "readStartNs", "readEndNs", "missingMask", "gapPolls"), LONG),
    **dict.fromkeys(RESOURCE_VALUES, (LONG,)),
}
DOCUMENT = {
    "format": "liukai-android-performance",
    "schemaVersion": range(1, 2),
    "clockDomain": "elapsedRealtimeNanos",
    "mode": "doctor_on|benchmark_on|benchmark_off",
    "build": {
        "version": "[0-9A-Za-z][0-9A-Za-z.+_-]{0,127}",
        "sourceCommit": "[0-9a-f]{7,40}",
        "sourceOrigin": "development-synthetic|gradle-property|distribution-git-head",
    },
    "samples": [{
        "sequence": POSITIVE,
        "actionSequence": POSITIVE,
        "doctorLink": ({"producerId": POSITIVE, "sessionId": POSITIVE, "epoch": LONG, "operationId": POSITIVE},),
        "phase": "|".join(PHASES),
        "startNs": LONG,
        "durationNs": (LONG,),
        "result": "|".join(RESULTS),
    }],
    "dropped": LONG,
}
CONTEXT = {
    "format": "liukai-android-performance-context",
    "schemaVersion": range(1, 3),
    "storeRunId": "[0-9a-f]{32}",
    "generation": POSITIVE,
    "kind": "batch|slow_episode",
    "spanFile": str,
    **dict.fromkeys(("createdUtcMs", *LOSSES), LONG),
    "episode": ({
        **dict.fromkeys(("startNs", "endNs", "droppedSamples", "droppedTriggers"), LONG),
        "truncated": bool,
        "triggers": [{"sequence": POSITIVE, "severe": bool}],
    },),
}
MANIFEST = {
    "format": "liukai-android-performance-export",
    "schemaVersion": range(1, 2),
    "files": [{"name": str, "sizeBytes": LONG, "sha256": str}],
    "summary": dict.fromkeys(("sampleCount", "episodeCount", *LOSSES, "rawBytes", "fileCount"), LONG),
}
MAX_DOCUMENT_BYTES = 262_144
MAX_TOTAL_BYTES = 8_388_608
MAX_RAW_FILES = 128
MAX_MANIFEST_BYTES = 65_536
# Allow fixed ZIP headers/deflate overhead, but bound the central-directory read too.
MAX_ARCHIVE_BYTES = MAX_TOTAL_BYTES + MAX_MANIFEST_BYTES + MAX_RAW_FILES * 512
SEQUENCE = itemgetter("sequence")
STREAM = itemgetter("producerId", "sessionId", "epoch")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check(value, rule):
    """依規則驗證 JSON 值，不符即拒絕。

    dict＝欄位恰好相符的物件、list＝每項都符合同一規則的陣列、tuple＝可為 null、
    range＝整數範圍、字串＝須完整符合的樣式、型別＝型別完全相同（bool 不算整數）。
    """
    if isinstance(rule, tuple):
        return value is None or check(value, *rule)
    if isinstance(rule, dict):
        valid = (isinstance(value, dict) and value.keys() == rule.keys()
                 and all(check(value[key], rule[key]) for key in rule))
    elif isinstance(rule, list):
        valid = isinstance(value, list) and all(check(item, *rule) for item in value)
    elif isinstance(rule, range):
        valid = type(value) is int and value in rule
    elif isinstance(rule, str):
        valid = isinstance(value, str) and re.fullmatch(rule, value)
    else:
        valid = type(value) is rule
    # Do not echo an unknown key: it may itself contain editor content.
    require(valid, "JSON does not match its fixed fields and value ranges")
    return True


def _unique_object(pairs):
    value = dict(pairs)
    require(len(value) == len(pairs), "duplicate JSON field")
    return value


def _reject_constant(_value):
    raise ValueError("non-finite JSON number")


def json_object(raw):
    value = json.loads(raw.decode("utf-8"), object_pairs_hook=_unique_object, parse_constant=_reject_constant)
    require(isinstance(value, dict), "JSON document must be an object")
    return value


def read_member(archive, name, limit):
    # ZipInfo sizes are untrusted: an unlimited read can inflate before trimming.
    with archive.open(name) as source:
        raw = source.read(limit + 1)
    require(len(raw) <= limit and len(raw) == archive.getinfo(name).file_size,
            "ZIP member size does not match the fixed limit or declaration")
    return raw


def group_by(records, key):
    groups = defaultdict(list)
    for record in records:
        groups[key(record)].append(record)
    return groups


def sequence_gaps(streams, start="sequence", end="sequence"):
    """各來源的紀錄序號須嚴格遞增、時間區間不可倒退或重疊；傳回中間缺少的筆數。"""
    gaps = 0
    for records in streams:
        for previous, record in zip(records, records[1:]):
            step = record["sequence"] - previous["sequence"]
            require(step > 0 and record[start] >= previous[end], "records are duplicated, reordered or overlapping")
            gaps += step - 1
    return gaps


def distribution(values):
    ordered = sorted(values)
    # Integer nearest-rank arithmetic also stays exact for large values.
    return {name: ordered[(len(ordered) * percent + 99) // 100 - 1] if ordered else None
            for name, percent in (("p50", 50), ("p95", 95), ("p99", 99), ("max", 100))}


def pick(record, *fields):
    return {field: record[field] for field in fields}


def _statistics(samples):
    results = [span["result"] for span in samples]
    durations = [span["durationNs"] for span in samples if span["result"] in ("ok", "failed")]
    return {"count": len(samples), "eligibleCount": len(durations),
            "results": {result: results.count(result) for result in RESULTS}, **distribution(durations)}


def analyze(document: dict) -> dict:
    """Validate one mode's document and return exact per-phase ns distributions.

    count includes every status; eligibleCount includes only timed ok/failed spans.
    sequenceGaps describes retained-record gaps, independently of declared dropped.
    """
    check(document, DOCUMENT)
    mode, build, samples = document["mode"], document["build"], document["samples"]
    require(build["sourceOrigin"] != "development-synthetic" or build["sourceCommit"] == "0000000",
            "development-synthetic build must use the synthetic source commit")
    for span in samples:
        result, duration = span["result"], span["durationNs"]
        require(mode == "benchmark_on" or (span["doctorLink"] is None) == (mode == "benchmark_off"),
                "doctorLink is required in doctor_on mode and must be null in benchmark_off mode")
        require((result == "cancelled" or (duration is None) == (result not in ("ok", "failed")))
                and span["startNs"] + (duration or 0) <= LONG_MAX, "span duration does not match its result or range")
    streams = group_by(samples, lambda span: span["doctorLink"] and STREAM(span["doctorLink"]))
    phases = group_by(samples, itemgetter("phase"))
    return {
        **pick(document, "format", "schemaVersion", "clockDomain", "mode"), "build": dict(build), "unit": "ns",
        **pick(_statistics(samples), "count", "eligibleCount", "results"),
        "dropped": document["dropped"], "sequenceGaps": sequence_gaps(streams.values()),
        "phases": {phase: _statistics(phases[phase]) for phase in PHASES},
    }


def _check_context(context, spans):
    check(context, CONTEXT if context.get("schemaVersion") == 1 else {**CONTEXT, "resources": [RESOURCE]})
    resources, episode = context.get("resources", []), context["episode"]
    if episode is None:
        kind, triggers, dropped, max_samples, max_resources = "batch", [], context["dropped"], 256, 16
    else:
        kind, triggers, dropped, max_samples, max_resources = (
            "slow_episode", episode["triggers"], episode["droppedSamples"], 1024, 0)
        require(episode["startNs"] <= episode["endNs"]
                and (episode["truncated"] or not dropped + episode["droppedTriggers"]),
                "episode window or omitted count is invalid")
    require(context["kind"] == kind and spans["dropped"] == dropped and len(spans["samples"]) <= max_samples
            and len(resources) <= max_resources and len(triggers) <= 64
            and context["contendedDropped"] <= context["dropped"],
            "context does not match its companion or retained limits")
    sequence_gaps([triggers])
    sequence_gaps([resources], "intervalStartNs", "intervalEndNs")
    for value in resources:
        mask = sum((value[field] is None) << bit for bit, field in enumerate(RESOURCE_VALUES))
        require(value["intervalStartNs"] <= value["readStartNs"] <= value["readEndNs"] == value["intervalEndNs"]
                and value["missingMask"] == mask, "resource interval order or missingMask is invalid")


def _resource_summary(values):
    # These are process intervals, never an exclusive cost of a key or action.
    values.sort(key=SEQUENCE)
    result = {
        "scope": "process", "intervalUnit": "ns", "count": len(values),
        "gapPolls": sum(value["gapPolls"] for value in values),
        "sequenceGaps": sequence_gaps([values], "intervalStartNs", "intervalEndNs"),
        "samples": values,
    }
    for field in RESOURCE_VALUES:
        known = [value[field] for value in values if value[field] is not None]
        # PSS is a point sample. CPU/GC are already same-lease counter deltas.
        statistics = distribution(known) if field == "pssKb" else {"total": sum(known) if known else None}
        result[field] = {"knownCount": len(known), "missingCount": len(values) - len(known), **statistics}
    return result


def _run_key(context):
    spans = context["spans"]
    return (context["storeRunId"], context["generation"], spans["mode"],
            *itemgetter("version", "sourceCommit", "sourceOrigin")(spans["build"]))


def _run_report(contexts):
    batches = [context for context in contexts if context["kind"] == "batch"]
    versions = [context["schemaVersion"] for context in batches]
    samples = [span for context in batches for span in context["spans"]["samples"]]
    return {
        **pick(contexts[0], "storeRunId", "generation"),
        "batchContextV1Count": versions.count(1), "batchContextV2Count": versions.count(2),
        "spans": analyze({**contexts[0]["spans"], "samples": sorted(samples, key=SEQUENCE),
                          "dropped": max(map(itemgetter("dropped"), contexts))}),
        "resources": _resource_summary([value for context in batches for value in context.get("resources", [])]),
        "episodes": [{**pick(context, "spanFile", "createdUtcMs", "episode"), "spans": analyze(context["spans"])}
                     for context in contexts if context["episode"]],
    }


def _analyze_archive(archive):
    infos = archive.infolist()
    sizes = {info.filename: info.file_size for info in infos}
    require("manifest.json" in sizes and len(sizes) == len(infos) <= MAX_RAW_FILES + 1
            and all(info.orig_filename == info.filename and not info.flag_bits & 1
                    and info.compress_type in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED) for info in infos),
            "ZIP must have one manifest, bounded unique names and a supported encoding")
    manifest_bytes = sizes.pop("manifest.json")
    names = sorted(sizes)
    raw_bytes = sum(sizes.values())
    require(all(re.fullmatch(r"input-performance-[0-9a-f]{32}-(spans|context)\.json", name) for name in names),
            "ZIP contains a non-performance member")
    require(manifest_bytes <= MAX_MANIFEST_BYTES and raw_bytes <= MAX_TOTAL_BYTES
            and all(size <= MAX_DOCUMENT_BYTES for size in sizes.values()),
            "ZIP expanded bytes exceed the fixed limits")
    manifest = json_object(read_member(archive, "manifest.json", MAX_MANIFEST_BYTES))
    check(manifest, MANIFEST)
    raw_files = {name: read_member(archive, name, MAX_DOCUMENT_BYTES) for name in names}
    require(sorted(map(itemgetter("name", "sizeBytes", "sha256"), manifest["files"]))
            == [(name, len(raw), hashlib.sha256(raw).hexdigest()) for name, raw in raw_files.items()],
            "manifest must list every raw file exactly once with its size and hash")

    contexts = []
    # 排序後每份 context 緊接著同名的 spans；落單的檔案會配到 None 或別人的檔名。
    for context_name, span_name in zip(names[::2], [*names[1::2], None]):
        require(span_name == context_name.replace("-context", "-spans"), "ZIP is missing a companion document")
        context, spans = json_object(raw_files[context_name]), json_object(raw_files[span_name])
        analyze(spans)
        _check_context(context, spans)
        require(context["spanFile"] == span_name, "context names another companion document")
        contexts.append({**context, "spans": spans, "rawBytes": sizes[context_name] + sizes[span_name]})
    for members in group_by(contexts, itemgetter("kind")).values():
        require(len(members) * 2 <= MAX_RAW_FILES // 2
                and sum(map(itemgetter("rawBytes"), members)) <= MAX_TOTAL_BYTES // 2,
                "ZIP exceeds the reserved quota for its document kind")

    runs = [_run_report(members) for _, members in sorted(group_by(contexts, _run_key).items())]
    stores = group_by(contexts, itemgetter("storeRunId", "generation")).values()
    summary = {
        "sampleCount": sum(run["spans"]["count"] for run in runs),
        "episodeCount": sum(len(run["episodes"]) for run in runs),
        **{field: sum(max(map(itemgetter(field), store)) for store in stores) for field in LOSSES},
        "rawBytes": raw_bytes, "fileCount": len(names),
    }
    require(summary == manifest["summary"], "manifest summary does not match the retained documents")
    return {"format": "liukai-android-performance-export-analysis", "schemaVersion": 1, "summary": summary,
            "runs": runs}


def analyze_zip(path) -> dict:
    """Validate the Store's bounded ZIP and summarize runs without episode copies.

    No extraction, recursive file discovery, wall-time ordering, or per-key resource
    attribution. Context v1 has no resource observations; missing is never zero.
    """
    try:
        require(path.stat().st_size <= MAX_ARCHIVE_BYTES, "ZIP archive bytes exceed the fixed limit")
        with zipfile.ZipFile(path) as archive:
            return _analyze_archive(archive)
    except (zipfile.BadZipFile, UnicodeError, RuntimeError, EOFError, zlib.error) as error:
        raise ValueError("invalid performance ZIP input") from error


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="fixed-format spans JSON or performance .zip file")
    path = parser.parse_args().input
    zipped = path.suffix.lower() == ".zip"
    try:
        summary = analyze_zip(path) if zipped else analyze(json_object(path.read_bytes()))
    except (OSError, UnicodeError):
        raise SystemExit("error: cannot read performance ZIP input" if zipped else
                         "error: cannot read UTF-8 performance JSON input")
    except (ValueError, RecursionError):
        raise SystemExit(f"error: invalid performance {'ZIP' if zipped else 'JSON'} input")
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main()
