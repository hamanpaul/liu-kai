#!/usr/bin/env python3

import argparse
from collections import defaultdict
import csv
import hashlib
import io
import json
from operator import itemgetter
from pathlib import Path
import sys


INPUT_RELATIVE_PATHS = {
    "canonical": Path("core/src/main/resources/readings.tsv"),
    "windows_copy": Path("windows/assets/readings.tsv"),
    "candidates": Path("windows/assets/phonetic-candidates.tsv"),
    "dictionary": Path("windows/assets/dictionary.tsv"),
    "decisions": Path("docs/data/readings-decisions.tsv"),
}
INPUT_ROLES = tuple(INPUT_RELATIVE_PATHS)
CLASSIFICATIONS = (
    "primary_match",
    "listed_secondary",
    "bopomofo_literal",
    "unresolved_relation",
    "unexpected_missing_character",
    "explicit_empty",
)
REVIEWED_STATUSES = ("consistent", "intentional_difference")
DECISION_STATUSES = (*REVIEWED_STATUSES, "confirmed_error", "unresolved")
DECISION_FIELDS = ("char", "reading", "status", "source", "reason")
RELATION = itemgetter("char", "reading")


class Source:
    """一份輸入檔：原始位元組、解碼後的文字，以及記在共用清單上的診斷。"""

    def __init__(self, role, path, diagnostics):
        self.role = role
        self.diagnostics = diagnostics
        self.raw = self.text = None
        try:
            self.raw = Path(path).read_bytes()
            self.text = self.raw.decode("utf-8").removeprefix("\ufeff")
        except OSError:
            self.report("read_error", None, "could not read the input file")
        except UnicodeDecodeError as error:
            self.report("invalid_utf8", self.raw[:error.start].count(b"\n") + 1, "input is not valid UTF-8")

    def report(self, code, line, message):
        self.diagnostics.append({"code": code, "source": self.role, "line": line, "message": message})

    def rows(self, reader_type, invalid_message):
        """逐列傳回（行號, 內容）；沒有文字時不傳回任何列。"""
        reader = reader_type(io.StringIO(self.text, newline=""), delimiter="\t", quoting=csv.QUOTE_NONE)
        try:
            for row in reader:
                yield reader.line_num, row
        except csv.Error:
            self.report("missing_required_field", reader.line_num, invalid_message)

    def table(self, *header):
        """核對標題列後逐列傳回欄位；欄數不符的列只記診斷。"""
        if self.text is None:
            return
        if io.StringIO(self.text, newline="").readline().rstrip("\r\n") != "\t".join(header):
            self.report("missing_required_field", 1, "TSV header does not contain exactly the required fields")
            return
        # DictReader.line_num 略過空白列或遇到壞列時不前進；診斷行號一律沿用這個值。
        for line, row in self.rows(csv.DictReader, "TSV input contains an invalid row"):
            if None in row or None in row.values():
                self.report("missing_required_field", line, "TSV row does not match the required fields")
            else:
                yield line, list(row.values())


def _parse_readings(source):
    readings = {}
    rows = [(line, fields) for line, fields in source.rows(csv.reader, "readings input contains an invalid TSV row")
            if fields not in ([], [""]) and not fields[0].startswith("#")]
    for line, fields in rows:
        char, joined, *_ = *fields, ""
        values = joined.split(" ")
        if len(fields) not in (2, 3) or not char:
            source.report("missing_required_field", line,
                          "readings row requires char and readings fields, with optional grade")
        elif len(char) != 1 or char.isspace():
            source.report("invalid_character", line, "readings character must be one non-whitespace Unicode scalar")
        elif "" in values:
            source.report("empty_readings", line, "readings field must contain non-empty space-separated readings")
        elif char in readings:
            source.report("duplicate_character", line, "character is listed more than once")
        else:
            readings[char] = values
            if len(set(values)) != len(values):
                source.report("duplicate_relation", line, "character repeats the same reading")
    if not rows and source.text is not None:
        source.report("empty_readings", 1, "readings input contains no character rows")
    return readings


def _parse_candidates(source):
    """讀音 → {候選字: 行號}。"""
    groups = defaultdict(dict)
    for line, (reading, text) in source.table("reading", "text"):
        if not reading:
            source.report("missing_required_field", line, "candidate row requires a reading")
        elif text in groups[reading]:
            source.report("duplicate_relation", line, "candidate reading/text relation is duplicated")
        else:
            groups[reading][text] = line
    for texts in groups.values():
        if "" in texts and len(texts) > 1:
            source.report("mixed_empty_group", min(texts.values()),
                          "a candidate reading cannot combine an explicit empty group with text")
    if not groups:
        source.report("empty_candidates", 1, "candidate input contains no data rows")
    return groups


def _parse_dictionary(source):
    traditional_texts = set()
    for line, row in source.table("section", "code", "text", "freq", "order"):
        if "" in row:
            source.report("missing_required_field", line, "dictionary row contains an empty required field")
        elif row[0] == "TRADITIONAL":
            traditional_texts.add(row[2])
    if not traditional_texts:
        source.report("empty_dictionary", 1, "dictionary input contains no TRADITIONAL text")
    return traditional_texts


def _parse_decisions(source, current_pairs):
    decisions = []
    seen = set()
    for line, row in source.table(*DECISION_FIELDS):
        decisions.append(row)
        char, reading, status, evidence, _ = row
        if not (char and reading and status):
            source.report("missing_required_field", line, "decision requires char, reading, and status")
        if not evidence.strip():
            source.report("empty_decision_source", line, "decision source must be non-empty")
        if status and status not in DECISION_STATUSES:
            source.report("invalid_decision_status", line, "decision status is not supported")
        if char and reading:
            if (char, reading) in seen:
                source.report("duplicate_decision", line, "decision char/reading pair is duplicated")
            if (char, reading) not in current_pairs:
                source.report("orphan_decision", line, "decision does not match a canonical or candidate relation")
            seen.add((char, reading))
    return [dict(zip(DECISION_FIELDS, row)) for row in sorted(decisions)]


def _classify_relation(text, reading, canonical):
    if not text:
        return "explicit_empty"
    if text in canonical:
        if reading not in canonical[text]:
            return "unresolved_relation"
        return "primary_match" if reading == canonical[text][0] else "listed_secondary"
    if text == reading and text in map(chr, range(0x3105, 0x312A)):
        return "bopomofo_literal"
    return "unexpected_missing_character"


def audit_readings(**paths):
    """參數為 INPUT_RELATIVE_PATHS 的每個角色及其檔案路徑。"""
    diagnostics = []
    sources = {role: Source(role, paths[role], diagnostics) for role in INPUT_ROLES}
    canonical, windows_copy, candidates, dictionary, decisions = sources.values()
    if None not in (canonical.raw, windows_copy.raw) and canonical.raw != windows_copy.raw:
        windows_copy.report("copy_byte_mismatch", None, "Windows readings copy is not byte-identical to canonical")

    canonical_readings = _parse_readings(canonical)
    _parse_readings(windows_copy)
    traditional_texts = _parse_dictionary(dictionary)
    relations = []
    for reading, texts in sorted(_parse_candidates(candidates).items()):
        for text, line in sorted(texts.items()):
            classification = _classify_relation(text, reading, canonical_readings)
            if classification == "unexpected_missing_character":
                candidates.report(classification, line,
                                  "candidate text has no readings entry and is not a valid bopomofo literal")
            relations.append({
                "char": text,
                "reading": reading,
                "classification": classification,
                "in_dictionary": text in traditional_texts,
            })

    canonical_pairs = {(char, reading) for char, values in canonical_readings.items() for reading in values}
    decision_rows = _parse_decisions(decisions, canonical_pairs.union(map(RELATION, relations)))
    unresolved = {RELATION(row) for row in relations if row["classification"] == "unresolved_relation"}
    classifications = [row["classification"] for row in relations]
    diagnostics.sort(key=lambda item: (INPUT_ROLES.index(item["source"]), item["line"] or -1,
                                       item["code"], item["message"]))
    return {
        "schema_version": 1,
        "inputs": {role: {"sha256": None if source.raw is None else hashlib.sha256(source.raw).hexdigest()}
                   for role, source in sources.items()},
        "invariants": {"passed": not diagnostics, "diagnostics": diagnostics},
        "classification_counts": {name: classifications.count(name) for name in CLASSIFICATIONS},
        "relations": relations,
        "dictionary_projection": {
            "section": "TRADITIONAL",
            "candidate_texts": sorted({row["char"] for row in relations if row["in_dictionary"]}),
        },
        "decisions": decision_rows,
        "unresolved_relations": len(unresolved),
        # 沒有任何診斷時，每筆裁決都有效且不重複；只剩是否都已定案、是否涵蓋所有未決關聯。
        "pronunciation_review_complete": (
            not diagnostics
            and all(row["status"] in REVIEWED_STATUSES for row in decision_rows)
            and unresolved.issubset(map(RELATION, decision_rows))
        ),
    }


def _fail(message):
    print(message, file=sys.stderr)
    raise SystemExit(2)


def main():
    parser = argparse.ArgumentParser(description="Audit liu-kai readings assets without changing their contents.")
    parser.add_argument("--repo", required=True, help="repository root")
    parser.add_argument("--report", required=True, help="deterministic JSON report path")
    parser.add_argument("--check", action="store_true", help="return non-zero when an audit invariant fails")
    args = parser.parse_args()

    inputs = {role: Path(args.repo) / relative for role, relative in INPUT_RELATIVE_PATHS.items()}
    report_path = Path(args.report)
    try:
        report_collides = any(
            report_path.resolve() == path.resolve()
            or report_path.exists() and path.exists() and report_path.samefile(path)
            for path in inputs.values())
    except OSError:
        _fail("could not resolve report path safely")
    if report_collides:
        _fail("report path must not resolve to an audit input")

    report = audit_readings(**inputs)
    try:
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_bytes((json.dumps(report, ensure_ascii=False, sort_keys=True, indent=2) + "\n").encode())
    except OSError:
        _fail("could not write audit report")

    passed = report["invariants"]["passed"]
    print(f"invariants={'PASS' if passed else 'FAIL'}; "
          f"unresolved_relations={report['unresolved_relations']}; "
          f"pronunciation_review_complete={str(report['pronunciation_review_complete']).lower()}")
    raise SystemExit(args.check and not passed)


if __name__ == "__main__":
    main()
