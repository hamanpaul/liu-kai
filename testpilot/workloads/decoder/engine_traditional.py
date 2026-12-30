"""S3 compares the same frozen, provenance-checked rows as engine-full-rules."""
from collections import Counter, defaultdict
from hashlib import sha256
import json
from pathlib import Path
import runpy
import subprocess

HERE = Path(__file__).resolve().parent


def frozen_rows(tmp, output):
    full = runpy.run_path(str(HERE / "engine_full_rules.py"))
    metrics = full["run"](tmp, output)
    manifest = json.loads((output / "lessons.json").read_bytes())
    if not metrics["reference_free"] or manifest["scope"] != "product":
        raise ValueError("expected an isolated full-rules build with production scope")
    rows = tmp / "result/rows.tsv"
    sources = tmp / "result/sources.tsv"
    for path in (rows, sources):
        if sha256(path.read_bytes()).hexdigest() != manifest[path.stem + "_sha256"]:
            raise ValueError("full-rules output changed after generation")
    return rows, sources


def classify(output, rows, gaps, totals):
    """Triage only compare's two difference lists. Code length is not evidence."""
    def entries(path):
        lines = path.read_text(encoding="utf-8").splitlines()
        for line in lines[1:]:
            yield line.split("\t")

    generated = defaultdict(set)
    for _, code, form in entries(rows):
        generated[form].add(code)
    usage = Counter(part for parts in gaps.values() for part in set(parts))
    reasons = {key: {"count": 0, "examples": []} for key in (
        "缺規則", "缺部件", "單字專用部件", "資料缺或異體", "多產出")}
    table = ["section\tcode\ttext\treason\tevidence"]
    for kind in ("missing", "extra"):
        before = len(table)
        for section, code, form in entries(output / f"{kind}.tsv"):
            if kind == "extra":
                reason, evidence = "多產出", "compare.extra"
            elif generated[form]:
                reason, evidence = "缺規則", "已產碼 " + ",".join(sorted(generated[form]))
            elif form in gaps:
                part = max(gaps[form], key=usage.get)
                reason = "缺部件" if usage[part] >= 2 else "單字專用部件"
                evidence = f"IDS 未解末端 {part}，出現於 {usage[part]} 字"
            else:
                reason, evidence = "資料缺或異體", "未產碼且無可辨識的未解具名部件"
            item = reasons[reason]
            item["count"] += 1
            examples = item["examples"]
            if len(examples) < 3 and all(example["text"] != form for example in examples):
                examples.append({"text": form, "code": code, "evidence": evidence})
            table.append("\t".join((section, code, form, reason, evidence)))
        if len(table) - before != totals[kind]:
            raise ValueError(f"compare {kind} count mismatch")
    (output / "debt-reasons.tsv").write_text("\n".join(table) + "\n", encoding="utf-8", newline="\n")
    (output / "debt-reasons.json").write_text(
        json.dumps(reasons, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def run(tmp, output, *, reference):
    rows, sources = frozen_rows(tmp, output)
    pipeline = runpy.run_path(str(HERE / "engine_pipeline.py"))
    env = pipeline["clean_environment"]()
    probe = pipeline["build"](pipeline["ENGINE"] / "tests/component_gaps.cpp", tmp, env)
    parts = subprocess.check_output(probe, cwd=tmp, env=env, encoding="utf-8")
    gaps = dict(line.split("\t") for line in parts.splitlines())
    report = pipeline["compare"]("full-rules", rows, sources, output, reference=reference,
                                 cwd=tmp, env=env)
    totals = report["totals"]
    if totals["missing_source"]:
        raise ValueError("missing full-rules provenance")
    classify(output, rows, gaps, totals)
    return {
        **report["full_rules"],
        "traditional_debt": totals["missing"],
        "unclassified_debt": report["sections"]["TRADITIONAL"]["missing_by_class"].get("unclassified", 0),
        "unexcluded_extra": totals["extra"],
        "reference_free": 1,
    }
