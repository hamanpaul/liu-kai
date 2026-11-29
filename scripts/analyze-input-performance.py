"""Analyze fixed spans JSON or a performance ZIP; inclusive phases are not added."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
import zipfile
import zlib


LONG_MAX = (1 << 63) - 1
PHASES = (
    "dispatch", "queue_after_dispatch", "owned_post_queue", "engine_handle",
    "lookup", "candidate_build", "candidate_update", "candidate_draw", "ic_read",
    "ic_write", "commit_return", "action_return", "table_load", "focus_transition",
)
RESULTS = ("ok", "failed", "cancelled", "coalesced", "missing", "not_applicable")
DOCUMENT_FIELDS = {
    "format", "schemaVersion", "clockDomain", "mode", "build", "samples", "dropped",
}
BUILD_FIELDS = {"version", "sourceCommit", "sourceOrigin"}
SAMPLE_FIELDS = {
    "sequence", "actionSequence", "doctorLink", "phase", "startNs", "durationNs", "result",
}
LINK_FIELDS = {"producerId", "sessionId", "epoch", "operationId"}
CONTEXT_FIELDS = {
    "format", "schemaVersion", "createdUtcMs", "storeRunId", "generation", "kind",
    "spanFile", "dropped", "droppedEpisodes", "contendedDropped", "episode",
}
EPISODE_FIELDS = {"startNs", "endNs", "triggers", "truncated", "droppedSamples", "droppedTriggers"}
RESOURCE_VALUES = ("cpuMs", "pssKb", "gcCount", "gcTimeMs")
RESOURCE_FIELDS = {
    "sequence", "intervalStartNs", "intervalEndNs", "readStartNs", "readEndNs",
    *RESOURCE_VALUES, "missingMask", "gapPolls",
}
SUMMARY_FIELDS = {
    "sampleCount", "episodeCount", "dropped", "droppedEpisodes", "contendedDropped",
    "rawBytes", "fileCount",
}
FILE_NAME = re.compile(r"(input-performance-[0-9a-f]{32})-(spans|context)\.json")
MAX_DOCUMENT_BYTES = 262_144
MAX_TOTAL_BYTES = 8_388_608
MAX_RAW_FILES = 128
MAX_MANIFEST_BYTES = 65_536
# Allow fixed ZIP headers/deflate overhead, but bound the central-directory read too.
MAX_ARCHIVE_BYTES = MAX_TOTAL_BYTES + MAX_MANIFEST_BYTES + MAX_RAW_FILES * 512


def _object(value, fields, path):
    if not isinstance(value, dict) or value.keys() != fields:
        # Do not echo an unknown key: it may itself contain editor content.
        raise ValueError(f"{path} must contain exactly the fixed fields")


def _integer(value, minimum, path):
    if type(value) is not int or not minimum <= value <= LONG_MAX:
        raise ValueError(f"{path} must be an integer in {minimum}..{LONG_MAX}")


def _build(value):
    _object(value, BUILD_FIELDS, "build")
    version = value["version"]
    if not isinstance(version, str) or not re.fullmatch(r"[0-9A-Za-z][0-9A-Za-z.+_-]{0,127}", version):
        raise ValueError("build.version is invalid")
    commit = value["sourceCommit"]
    if not isinstance(commit, str) or not re.fullmatch(r"[0-9a-f]{7,40}", commit):
        raise ValueError("build.sourceCommit must be 7..40 lowercase hexadecimal characters")
    origin = value["sourceOrigin"]
    if origin not in ("development-synthetic", "gradle-property", "distribution-git-head"):
        raise ValueError("build.sourceOrigin is invalid")
    if origin == "development-synthetic" and commit != "0000000":
        raise ValueError("development-synthetic build must use the synthetic source commit")


def _distribution(values):
    ordered = sorted(values)
    # Integer nearest-rank arithmetic also stays exact for large values.
    return {
        **{f"p{p}": ordered[(len(ordered) * p + 99) // 100 - 1] if ordered else None
           for p in (50, 95, 99)},
        "max": ordered[-1] if ordered else None,
    }


def analyze(document: dict) -> dict:
    """Validate one mode's document and return exact per-phase ns distributions.

    count includes every status; eligibleCount includes only timed ok/failed spans.
    sequenceGaps describes retained-record gaps, independently of declared dropped.
    """
    _object(document, DOCUMENT_FIELDS, "document")
    if document["format"] != "liukai-android-performance":
        raise ValueError("format is invalid")
    if type(document["schemaVersion"]) is not int or document["schemaVersion"] != 1:
        raise ValueError("schemaVersion must be 1")
    if document["clockDomain"] != "elapsedRealtimeNanos":
        raise ValueError("clockDomain must be elapsedRealtimeNanos")
    mode = document["mode"]
    if mode not in ("doctor_on", "benchmark_on", "benchmark_off"):
        raise ValueError("mode is invalid")
    _build(document["build"])
    _integer(document["dropped"], 0, "dropped")
    if not isinstance(document["samples"], list):
        raise ValueError("samples must be an array")

    phases = {
        phase: {"count": 0, "eligibleCount": 0, "results": dict.fromkeys(RESULTS, 0)}
        for phase in PHASES
    }
    durations = {phase: [] for phase in PHASES}
    results = dict.fromkeys(RESULTS, 0)
    last_sequences = {}
    gaps = 0
    eligible_count = 0

    for index, span in enumerate(document["samples"]):
        path = f"samples[{index}]"
        _object(span, SAMPLE_FIELDS, path)
        _integer(span["sequence"], 1, f"{path}.sequence")
        _integer(span["actionSequence"], 1, f"{path}.actionSequence")
        ids = span["doctorLink"]
        if ids is None:
            if mode == "doctor_on":
                raise ValueError(f"{path}.doctorLink is required in doctor_on mode")
            group = None
        else:
            if mode == "benchmark_off":
                raise ValueError(f"{path}.doctorLink must be null in benchmark_off mode")
            _object(ids, LINK_FIELDS, f"{path}.doctorLink")
            for field in ("producerId", "sessionId", "epoch", "operationId"):
                _integer(ids[field], 0 if field == "epoch" else 1, f"{path}.doctorLink.{field}")
            group = (ids["producerId"], ids["sessionId"], ids["epoch"])
        sequence = span["sequence"]
        previous = last_sequences.get(group)
        if previous is not None:
            if sequence <= previous:
                raise ValueError(f"{path}.sequence must strictly increase within its group")
            gaps += sequence - previous - 1
        last_sequences[group] = sequence

        phase = span["phase"]
        result = span["result"]
        if phase not in PHASES:
            raise ValueError(f"{path}.phase is invalid")
        if result not in RESULTS:
            raise ValueError(f"{path}.result is invalid")
        start = span["startNs"]
        duration = span["durationNs"]
        _integer(start, 0, f"{path}.startNs")
        if result in ("coalesced", "missing", "not_applicable"):
            if duration is not None:
                raise ValueError(f"{path}.durationNs must be null for an unmeasured result")
        elif duration is None:
            if result != "cancelled":
                raise ValueError(f"{path}.durationNs is required for ok/failed spans")
        else:
            _integer(duration, 0, f"{path}.durationNs")
            if start + duration > LONG_MAX:
                raise ValueError(f"{path} end time exceeds signed Long")

        stats = phases[phase]
        stats["count"] += 1
        stats["results"][result] += 1
        results[result] += 1
        if result in ("ok", "failed"):
            durations[phase].append(duration)
            stats["eligibleCount"] += 1
            eligible_count += 1

    for phase, stats in phases.items():
        stats.update(_distribution(durations[phase]))

    return {
        "format": document["format"], "schemaVersion": 1,
        "clockDomain": document["clockDomain"], "mode": mode,
        "build": dict(document["build"]), "unit": "ns",
        "count": len(document["samples"]), "eligibleCount": eligible_count,
        "results": results, "dropped": document["dropped"],
        "sequenceGaps": gaps, "phases": phases,
    }


def _unique_object(pairs):
    value = {}
    for key, item in pairs:
        if key in value:
            raise ValueError("duplicate JSON field")
        value[key] = item
    return value


def _reject_constant(value):
    raise ValueError("non-finite JSON number")


def _json_bytes(raw):
    return json.loads(raw.decode("utf-8"), object_pairs_hook=_unique_object, parse_constant=_reject_constant)


def _member_bytes(archive, name, limit):
    # ZipInfo sizes are untrusted: an unlimited read can inflate before trimming.
    with archive.open(name) as source:
        raw = source.read(limit + 1)
    if len(raw) > limit or len(raw) != archive.getinfo(name).file_size:
        raise ValueError("ZIP member size does not match the fixed limit or declaration")
    return raw


def _resources(values):
    if not isinstance(values, list) or len(values) > 16:
        raise ValueError("resources must be an array of at most 16 samples")
    previous_sequence = previous_end = 0
    for value in values:
        _object(value, RESOURCE_FIELDS, "resource")
        for field in ("sequence", "intervalStartNs", "intervalEndNs", "readStartNs", "readEndNs", "gapPolls", "missingMask"):
            _integer(value[field], 1 if field == "sequence" else 0, f"resource.{field}")
        if not (value["sequence"] > previous_sequence and value["intervalStartNs"] >= previous_end
                and value["intervalStartNs"] <= value["readStartNs"] <= value["readEndNs"] == value["intervalEndNs"]):
            raise ValueError("resource sequence or interval order is invalid")
        mask = 0
        for bit, field in enumerate(RESOURCE_VALUES):
            if value[field] is None:
                mask |= 1 << bit
            else:
                _integer(value[field], 0, f"resource.{field}")
        if value["missingMask"] != mask:
            raise ValueError("resource missingMask must describe exactly the null values")
        previous_sequence, previous_end = value["sequence"], value["intervalEndNs"]


def _context(value, span_name, spans):
    if not isinstance(value, dict):
        raise ValueError("context must be an object")
    version = value.get("schemaVersion")
    _integer(version, 1, "context.schemaVersion")
    if version not in (1, 2):
        raise ValueError("context.schemaVersion must be 1 or 2")
    _object(value, CONTEXT_FIELDS | ({"resources"} if version == 2 else set()), "context")
    if value["format"] != "liukai-android-performance-context":
        raise ValueError("context format is invalid")
    if not isinstance(value["storeRunId"], str) or not re.fullmatch(r"[0-9a-f]{32}", value["storeRunId"]):
        raise ValueError("context storeRunId is invalid")
    for field in ("createdUtcMs", "generation", "dropped", "droppedEpisodes", "contendedDropped"):
        _integer(value[field], 1 if field == "generation" else 0, f"context.{field}")
    if value["spanFile"] != span_name or value["contendedDropped"] > value["dropped"]:
        raise ValueError("context companion or dropped count is invalid")
    resources = value.get("resources", [])
    _resources(resources)
    if value["kind"] == "batch":
        if value["episode"] is not None or len(spans["samples"]) > 256 or spans["dropped"] != value["dropped"]:
            raise ValueError("batch companion is inconsistent")
    elif value["kind"] == "slow_episode":
        if resources:
            raise ValueError("slow episode cannot contain current resource readings")
        ep = value["episode"]
        _object(ep, EPISODE_FIELDS, "episode")
        for field in ("startNs", "endNs", "droppedSamples", "droppedTriggers"):
            _integer(ep[field], 0, f"episode.{field}")
        if (ep["startNs"] > ep["endNs"] or type(ep["truncated"]) is not bool
                or ((ep["droppedSamples"] or ep["droppedTriggers"]) and not ep["truncated"])
                or spans["dropped"] != ep["droppedSamples"]):
            raise ValueError("episode window or omitted count is invalid")
        triggers = ep["triggers"]
        if not isinstance(triggers, list) or len(triggers) > 64:
            raise ValueError("episode triggers must be an array of at most 64 entries")
        previous = 0
        for trigger in triggers:
            _object(trigger, {"sequence", "severe"}, "trigger")
            _integer(trigger["sequence"], 1, "trigger.sequence")
            if trigger["sequence"] <= previous or type(trigger["severe"]) is not bool:
                raise ValueError("trigger order or severe flag is invalid")
            previous = trigger["sequence"]
    else:
        raise ValueError("context kind is invalid")
    if len(spans["samples"]) > 1024:
        raise ValueError("span document exceeds the retained sample limit")


def _resource_summary(values):
    # These are process intervals, never an exclusive cost of a key or action.
    values = sorted(values, key=lambda v: v["sequence"])
    previous_sequence = previous_end = None
    gaps = 0
    for value in values:
        if previous_sequence is not None:
            if value["sequence"] <= previous_sequence or value["intervalStartNs"] < previous_end:
                raise ValueError("resource batches duplicate or overlap within a run")
            gaps += value["sequence"] - previous_sequence - 1
        previous_sequence, previous_end = value["sequence"], value["intervalEndNs"]
    result = {
        "scope": "process", "intervalUnit": "ns", "count": len(values),
        "gapPolls": sum(v["gapPolls"] for v in values), "sequenceGaps": gaps,
        "samples": [dict(v) for v in values],
    }
    for field in RESOURCE_VALUES:
        known = [v[field] for v in values if v[field] is not None]
        result[field] = {"knownCount": len(known), "missingCount": len(values) - len(known)}
        # PSS is a point sample. CPU/GC are already same-lease counter deltas.
        result[field].update(_distribution(known) if field == "pssKb" else
                             {"total": sum(known) if known else None})
    return result


def _export_report(pairs, raw_bytes, file_count):
    losses = {}
    runs = {}
    sample_count = episode_count = 0
    for span_name, spans, context in pairs:
        identity = (context["storeRunId"], context["generation"])
        loss = losses.setdefault(identity, dict.fromkeys(("dropped", "droppedEpisodes", "contendedDropped"), 0))
        for field in loss:
            loss[field] = max(loss[field], context[field])
        build = spans["build"]
        key = (*identity, spans["mode"], build["version"], build["sourceCommit"], build["sourceOrigin"])
        if key not in runs:
            runs[key] = {
                "storeRunId": identity[0], "generation": identity[1],
                "batchContextV1Count": 0, "batchContextV2Count": 0,
                "spans": {**spans, "samples": [], "dropped": 0}, "resources": [], "episodes": [],
            }
        run = runs[key]
        run["spans"]["dropped"] = max(run["spans"]["dropped"], context["dropped"])
        if context["kind"] == "batch":
            sample_count += len(spans["samples"])
            run["spans"]["samples"].extend(spans["samples"])
            run[f"batchContextV{context['schemaVersion']}Count"] += 1
            run["resources"].extend(context.get("resources", []))
        else:
            episode_count += 1
            run["episodes"].append({
                "spanFile": span_name, "createdUtcMs": context["createdUtcMs"],
                "episode": context["episode"], "spans": analyze(spans),
            })
    summary = {
        "sampleCount": sample_count, "episodeCount": episode_count,
        **{field: sum(loss[field] for loss in losses.values())
           for field in ("dropped", "droppedEpisodes", "contendedDropped")},
        "rawBytes": raw_bytes, "fileCount": file_count,
    }
    for field, value in summary.items():
        _integer(value, 0, f"summary.{field}")
    ordered_runs = []
    for key in sorted(runs):
        run = runs[key]
        run["spans"]["samples"].sort(key=lambda s: s["sequence"])
        run["spans"] = analyze(run["spans"])
        run["resources"] = _resource_summary(run["resources"])
        run["episodes"].sort(key=lambda e: e["spanFile"])
        ordered_runs.append(run)
    return {
        "format": "liukai-android-performance-export-analysis", "schemaVersion": 1,
        "summary": summary, "runs": ordered_runs,
    }


def analyze_zip(path) -> dict:
    """Validate the Store's bounded ZIP and summarize runs without episode copies.

    No extraction, recursive file discovery, wall-time ordering, or per-key resource
    attribution. Context v1 has no resource observations; missing is never zero.
    """
    try:
        if Path(path).stat().st_size > MAX_ARCHIVE_BYTES:
            raise ValueError("ZIP archive bytes exceed the fixed limit")
        with zipfile.ZipFile(path) as archive:
            infos = archive.infolist()
            names = [info.filename for info in infos]
            if len(infos) > MAX_RAW_FILES + 1 or len(set(names)) != len(names) or "manifest.json" not in names:
                raise ValueError("ZIP must have one manifest and a bounded unique file list")
            raw_bytes = 0
            for info in infos:
                if (info.orig_filename != info.filename or info.flag_bits & 1
                        or info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED)):
                    raise ValueError("ZIP member encoding is unsupported")
                limit = MAX_MANIFEST_BYTES if info.filename == "manifest.json" else MAX_DOCUMENT_BYTES
                if info.filename != "manifest.json":
                    if not FILE_NAME.fullmatch(info.filename):
                        raise ValueError("ZIP contains a non-performance member")
                    raw_bytes += info.file_size
                if not 0 <= info.file_size <= limit or raw_bytes > MAX_TOTAL_BYTES:
                    raise ValueError("ZIP expanded bytes exceed the fixed limits")
            manifest = _json_bytes(_member_bytes(archive, "manifest.json", MAX_MANIFEST_BYTES))
            _object(manifest, {"format", "schemaVersion", "files", "summary"}, "manifest")
            if (manifest["format"] != "liukai-android-performance-export"
                    or type(manifest["schemaVersion"]) is not int or manifest["schemaVersion"] != 1):
                raise ValueError("manifest format or schemaVersion is invalid")
            _object(manifest["summary"], SUMMARY_FIELDS, "manifest.summary")
            for field, value in manifest["summary"].items():
                _integer(value, 0, f"manifest.summary.{field}")
            files = manifest["files"]
            if not isinstance(files, list) or len(files) > MAX_RAW_FILES:
                raise ValueError("manifest files must be a bounded array")
            documents = {}
            for file in files:
                _object(file, {"name", "sizeBytes", "sha256"}, "manifest file")
                name, digest = file["name"], file["sha256"]
                if not isinstance(name, str) or not FILE_NAME.fullmatch(name) or name in documents or name not in names:
                    raise ValueError("manifest file list is inconsistent")
                _integer(file["sizeBytes"], 0, "manifest file sizeBytes")
                if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest):
                    raise ValueError("manifest file hash is invalid")
                raw = _member_bytes(archive, name, MAX_DOCUMENT_BYTES)
                if len(raw) != file["sizeBytes"] or hashlib.sha256(raw).hexdigest() != digest:
                    raise ValueError("manifest file size or hash does not match")
                documents[name] = _json_bytes(raw)
            if set(documents) != set(names) - {"manifest.json"}:
                raise ValueError("manifest must list every raw file exactly once")
            pairs = []
            kind_files = {"batch": 0, "slow_episode": 0}
            kind_bytes = dict.fromkeys(kind_files, 0)
            for name in sorted(documents):
                match = FILE_NAME.fullmatch(name)
                companion = match[1] + ("-context.json" if match[2] == "spans" else "-spans.json")
                if companion not in documents:
                    raise ValueError("ZIP is missing a companion document")
                if match[2] == "spans":
                    spans, context = documents[name], documents[companion]
                    analyze(spans)
                    _context(context, name, spans)
                    kind = context["kind"]
                    kind_files[kind] += 2
                    kind_bytes[kind] += archive.getinfo(name).file_size + archive.getinfo(companion).file_size
                    if kind_files[kind] > MAX_RAW_FILES // 2 or kind_bytes[kind] > MAX_TOTAL_BYTES // 2:
                        raise ValueError("ZIP exceeds the reserved quota for its document kind")
                    pairs.append((name, spans, context))
            report = _export_report(pairs, raw_bytes, len(documents))
            if report["summary"] != manifest["summary"]:
                raise ValueError("manifest summary does not match the retained documents")
            return report
    except (zipfile.BadZipFile, UnicodeError, RuntimeError, NotImplementedError, EOFError, zlib.error) as error:
        raise ValueError("invalid performance ZIP input") from error


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="fixed-format spans JSON or performance .zip file")
    args = parser.parse_args(argv)
    try:
        if args.input.suffix.lower() == ".zip":
            summary = analyze_zip(args.input)
        else:
            with args.input.open(encoding="utf-8") as source:
                document = json.load(source, object_pairs_hook=_unique_object, parse_constant=_reject_constant)
            summary = analyze(document)
    except (OSError, UnicodeError):
        print("error: cannot read performance ZIP input" if args.input.suffix.lower() == ".zip" else
              "error: cannot read UTF-8 performance JSON input", file=sys.stderr)
        return 1
    except (ValueError, RecursionError):
        print("error: invalid performance ZIP input" if args.input.suffix.lower() == ".zip" else
              "error: invalid performance JSON input", file=sys.stderr)
        return 1
    print(json.dumps(summary, ensure_ascii=True, indent=2, allow_nan=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
