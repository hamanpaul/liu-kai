"""S3 compares the same frozen, provenance-checked rows as engine-full-rules."""
from hashlib import sha256
import json
from pathlib import Path
import runpy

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


def run(tmp, output, *, reference):
    rows, sources = frozen_rows(tmp, output)
    pipeline = runpy.run_path(str(HERE / "engine_pipeline.py"))
    report = pipeline["compare"]("full-rules", rows, sources, output, reference=reference,
                                 cwd=tmp, env=pipeline["clean_environment"]())
    totals = report["totals"]
    if totals["missing_source"]:
        raise ValueError("missing full-rules provenance")
    return {
        **report["full_rules"],
        "traditional_debt": totals["missing"],
        "unclassified_debt": report["sections"]["TRADITIONAL"]["missing_by_class"].get("unclassified", 0),
        "unexcluded_extra": totals["extra"],
        "reference_free": 1,
    }
