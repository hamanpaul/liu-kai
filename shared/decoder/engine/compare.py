"""比對固定字表、生成結果與來源，並輸出管線自驗所需的差異。"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from hashlib import sha256
from itertools import zip_longest
import json
import os
from pathlib import Path
import re
import sys
import unicodedata


REFERENCE_SHA256 = "e2457a8f88fbca1f529d8350f25cdd9d1ef2542d287c7c09f76d60d943f73261"
SECTIONS = ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
SECTION_INDEX = {section: index for index, section in enumerate(SECTIONS)}
TARGETS = ("pipeline", "nonhan", "full-rules", "traditional", "simplified", "tw-simplified", "japanese", "release")
TARGET_SECTION = dict(zip(TARGETS[3:7], SECTIONS))
KINDS = {"primary", "alternate", "shortcut", "kana", "bopomofo", "literal"}
ORIGIN_SECTIONS = {"converted": "TRADITIONAL", "self": "SIMPLIFIED"}
ROWS = "section\tcode\ttext"
DICT = ROWS + "\tfreq\torder"
SOURCES = ROWS + "\tinput_section\tinput_form\tkind\torigin\trule_id"
CODE = re.compile(r"[',.\[\]a-z]{1,4}")
RULE = re.compile(r"[A-Za-z0-9._-]+")
INTEGER = re.compile(r"[0-9]+")


def fields(raw, header, label):
    lines = raw.decode("utf-8").split("\n")
    if lines[0] != header:
        raise ValueError(f"{label} 欄名不符")
    if lines[-1] == "":
        lines.pop()
    width = header.count("\t") + 1
    for number, line in enumerate(lines[1:], 2):
        columns = tuple(line.split("\t"))
        if len(columns) != width or "\r" in line:
            raise ValueError(f"{label} 第 {number} 列格式錯誤")
        yield number, columns


def is_scalar(text):
    return len(text) == 1 and text not in "\0\t\n\r"


def valid_key(key):
    section, code, text = key
    return section in SECTION_INDEX and CODE.fullmatch(code) and is_scalar(text)


def read_rows(raw, label, *, ordered=False):
    keys = set()
    entries = []
    for number, entry in fields(raw, DICT if ordered else ROWS, label):
        key = entry[:3]
        if not valid_key(key) or key in keys:
            raise ValueError(f"{label} 第 {number} 列的輸出鍵無效或重複")
        keys.add(key)
        if ordered:
            freq, order = entry[3:]
            if not INTEGER.fullmatch(freq) or not INTEGER.fullmatch(order) or int(freq) > 127:
                raise ValueError(f"{label} 第 {number} 列的權重或順序無效")
            entry = (*key, int(freq), int(order))
        entries.append(entry)
    return entries


def read_sources(raw, generated):
    seen = set()
    by_key = defaultdict(list)
    primary = {}
    for number, entry in fields(raw, SOURCES, "來源"):
        key = entry[:3]
        section, code, text = key
        input_section, input_form, kind, origin, rule = entry[3:]
        if entry in seen or key not in generated:
            raise ValueError(f"來源第 {number} 列重複或沒有對應輸出")
        if kind not in KINDS or not RULE.fullmatch(rule) or not is_scalar(input_form):
            raise ValueError(f"來源第 {number} 列的類別、規則或輸入字形無效")
        if kind in {"shortcut", "literal"} and (
            not rule.startswith(kind + ".") or len(rule) == len(kind) + 1
        ):
            raise ValueError(f"來源第 {number} 列缺少樣式或原因")
        if origin == "native":
            correct_origin = (input_section, input_form) == (section, text)
        else:
            correct_origin = section == "TW_SIMPLIFIED" and ORIGIN_SECTIONS.get(origin) == input_section
        if not correct_origin:
            raise ValueError(f"來源第 {number} 列的來源模式或字形不符")
        if kind == "primary" and primary.setdefault((input_section, input_form), code) != code:
            raise ValueError(f"來源第 {number} 列有相同輸入字形的第二個主碼")
        seen.add(entry)
        by_key[key].append((kind, origin))
    return by_key


def glyph_class(text):
    scalar = ord(text)
    name = unicodedata.name(text, "")
    if (name.startswith(("CJK UNIFIED IDEOGRAPH-", "CJK COMPATIBILITY IDEOGRAPH-"))
            or 0x20000 <= scalar <= 0x2A6DF or 0x2EBF0 <= scalar <= 0x2EE5D
            or 0x31350 <= scalar <= 0x33479):
        return "han"
    if (0x3041 <= scalar <= 0x3096 or 0x309D <= scalar <= 0x309F or 0x30A1 <= scalar <= 0x30FF
            or 0x31F0 <= scalar <= 0x31FF or 0x32D0 <= scalar <= 0x32FE
            or 0x1AFF0 <= scalar <= 0x1B16F):
        return "kana"
    if 0x3105 <= scalar <= 0x312F or 0x31A0 <= scalar <= 0x31BF:
        return "bopomofo"
    return "symbol"


def target_keys(reference, target):
    if target in TARGET_SECTION:
        return {key for key in reference if key[0] == TARGET_SECTION[target]}
    if target == "full-rules":
        return {key for key in reference if key[0] == "TRADITIONAL" and glyph_class(key[2]) == "han"}
    if target == "nonhan":
        return {key for key in reference if glyph_class(key[2]) != "han"}
    return reference


def source_counts(keys, sources):
    kinds, origins = Counter(), Counter()
    for key in keys:
        derivations = sources.get(key, ())
        kinds.update({kind for kind, _ in derivations})
        origins.update({origin for _, origin in derivations})
    return dict(kinds), dict(origins)


def full_rules_metrics(expected, matched, sources):
    denominator = len({key[2] for key in expected})
    primary, full = set(), set()
    for key in matched:
        kinds = {kind for kind, _ in sources.get(key, ())}
        if "primary" in kinds:
            primary.add(key[2])
        if kinds & {"primary", "alternate"}:
            full.add(key[2])
    return {"denominator": denominator, "primary_matched": len(primary), "any_full_matched": len(full),
            "primary_ratio": len(primary) / denominator if denominator else 0.0,
            "any_full_ratio": len(full) / denominator if denominator else 0.0}


def compare(reference, generated, sources, target, ordered=None):
    expected = target_keys({row[:3] for row in reference}, target)
    missing, extra = expected - generated, generated - expected
    matched = expected & generated
    sets = {"reference": expected, "generated": generated, "matched": matched, "missing": missing,
            "extra": extra, "missing_source": generated - sources.keys()}
    section_counts = {}
    for section in SECTIONS:
        subset = {name: {key for key in keys if key[0] == section} for name, keys in sets.items()}
        counts = {name: len(keys) for name, keys in subset.items()}
        counts["missing_by_class"] = dict(Counter(
            glyph_class(key[2]) if target == "nonhan" else "unclassified" for key in subset["missing"]
        ))
        for name in ("matched", "extra"):
            counts[f"{name}_by_kind"], counts[f"{name}_by_origin"] = source_counts(subset[name], sources)
        section_counts[section] = counts
    report = {"target": target, "totals": {name: len(keys) for name, keys in sets.items()},
              "sections": section_counts}
    if ordered is not None:
        report["row_mismatch"] = sum(a != b for a, b in zip_longest(reference, ordered))
        if target == "release":
            for section in SECTIONS:
                reference_section = (row for row in reference if row[0] == section)
                ordered_section = (row for row in ordered if row[0] == section)
                section_counts[section]["row_mismatch"] = sum(
                    a != b for a, b in zip_longest(reference_section, ordered_section)
                )
    if target == "full-rules":
        report["full_rules"] = full_rules_metrics(expected, matched, sources)
    if target == "nonhan":
        debt = Counter(glyph_class(key[2]) for key in missing | extra)
        report.update({f"{kind}_debt": debt[kind] for kind in ("kana", "bopomofo", "symbol")})
        report["unexpected_han"] = debt["han"]
    return report, missing, extra


def write_keys(path, keys):
    sequence = sorted(keys, key=lambda key: (SECTION_INDEX[key[0]], key[1], key[2]))
    path.write_text(ROWS + "\n" + "".join("\t".join(key) + "\n" for key in sequence),
                    encoding="utf-8", newline="\n")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=TARGETS, required=True)
    for flag in ("rows", "sources", "out"):
        parser.add_argument(f"--{flag}", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--bridge", type=Path)
    mode.add_argument("--ordered", type=Path)
    args = parser.parse_args(argv)
    try:
        reference_name = os.environ.get("LIUKAI_REFERENCE_TSV")
        if not reference_name:
            raise ValueError("缺少 LIUKAI_REFERENCE_TSV")
        reference_file = Path(reference_name)
        raw = reference_file.read_bytes()
        if sha256(raw).hexdigest() != REFERENCE_SHA256:
            raise ValueError("固定字表 SHA-256 不符")
        reference = read_rows(raw, "固定字表", ordered=True)
        generated = set(read_rows(args.rows.read_bytes(), "生成列"))
        sources = read_sources(args.sources.read_bytes(), generated)
        ordered = None
        if args.ordered is not None:
            ordered = read_rows(args.ordered.read_bytes(), "排序結果", ordered=True)
        report, missing, extra = compare(reference, generated, sources, args.target, ordered)

        inputs = {path.resolve() for path in (reference_file, args.rows, args.sources, args.ordered)
                  if path is not None}
        outputs = [args.out / name for name in ("report.json", "missing.tsv", "extra.tsv")]
        if args.bridge is not None:
            if args.out.resolve() == args.bridge.resolve():
                raise ValueError("補差與報告必須使用獨立目錄")
            outputs.append(args.bridge / "rows.tsv")
        if inputs.intersection(path.resolve() for path in outputs):
            raise ValueError("輸出不得覆寫輸入")
        args.out.mkdir(parents=True, exist_ok=True)
        write_keys(args.out / "missing.tsv", missing)
        write_keys(args.out / "extra.tsv", extra)
        if args.bridge is not None:
            args.bridge.mkdir(parents=True, exist_ok=True)
            write_keys(args.bridge / "rows.tsv", (generated - extra) | missing)
        (args.out / "report.json").write_text(
            json.dumps(report, ensure_ascii=False, sort_keys=True, indent=2) + "\n",
            encoding="utf-8", newline="\n",
        )
    except (OSError, ValueError) as error:
        print(f"compare：{error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
