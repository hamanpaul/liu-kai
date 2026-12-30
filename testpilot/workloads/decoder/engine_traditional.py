"""Keep S3 full-code metrics independent of S4 shortcuts and exceptions."""
from collections import Counter, defaultdict
from hashlib import sha256
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
from zipfile import ZipFile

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


def traditional_rows(tmp, pipeline, env):
    engine = pipeline["ENGINE"]
    allowed = {"mappings.tsv", "readings.tsv", "literal.tsv", "exclude.tsv", "shortcuts.tsv",
               "components-reviewed.tsv", "roots-T.tsv", "variant-links.tsv", "recoveries.tsv"}
    lists = {p.name: p for p in (engine / "data").iterdir() if p.name in allowed}
    if "mappings.tsv" not in lists:
        if "readings.tsv" in lists:
            raise ValueError("readings.tsv requires mappings.tsv")
        return None

    tests = tmp / "shortcut-tests"
    tests.mkdir()
    probe = pipeline["build"](engine / "tests/shortcuts.cpp", tmp, env)
    subprocess.run(probe, cwd=tests, env=env, check=True)

    # Reuse the verified inputs and binary, keeping S4 lists out of the S3 run.
    inputs = tmp / "inputs"
    if {"variant-links.tsv", "recoveries.tsv"} & lists.keys():
        region = runpy.run_path(str(HERE / "engine_simplified.py"))
        region["stage_hashed_inputs"](inputs, {name: digest for name, digest in region["GRAPHICS"].items()
                                               if name != region["HANT"]})
        regional = {f"{kind}-{mode}.tsv" for kind in ("roots", "components") for mode in ("G", "J", "GJ")}
        lists.update((p.name, p) for p in (engine / "data").iterdir() if p.name in regional)
    with ZipFile(inputs / "Unihan.zip") as archive:
        for name in ("Unihan_OtherMappings.txt", "Unihan_Variants.txt"):
            archive.extract(name, inputs)
        if "recoveries.tsv" in lists:
            archive.extract("Unihan_Readings.txt", inputs)
    work = tmp / "traditional"
    data = work / "data"
    data.mkdir(parents=True)
    for name in ("scope.tsv", "roots.tsv", "components.tsv"):
        shutil.copyfile(tmp / "engine/data" / name, data / name)
    for name, source in lists.items():
        if source.is_symlink() or not source.is_file():
            raise ValueError(f"invalid generation data: {name}")
        shutil.copyfile(source, data / name)
    gen = tmp / ("gen.exe" if os.name == "nt" else "gen")
    subprocess.run([gen, "--target", "traditional", "--inputs", "../inputs",
                    "--data", "data", "--out", "result"], cwd=work, env=env, check=True)
    return work / "result/rows.tsv", work / "result/sources.tsv"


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
    traditional = traditional_rows(tmp, pipeline, env)

    def compare(target, rows, sources, destination):
        report = pipeline["compare"](target, rows, sources, destination, reference=reference, cwd=tmp, env=env)
        if report["totals"]["missing_source"]:
            raise ValueError(f"missing {target} provenance")
        return report

    full = compare("full-rules", rows, sources, output)
    classify(output, rows, gaps, full["totals"])
    report = compare("traditional", *traditional, output / "traditional") if traditional else full
    return {
        **full["full_rules"],
        "traditional_debt": report["totals"]["missing"],
        "unclassified_debt": report["sections"]["TRADITIONAL"]["missing_by_class"].get("unclassified", 0),
        "unexcluded_extra": report["totals"]["extra"],
        "reference_free": 1,
    }
