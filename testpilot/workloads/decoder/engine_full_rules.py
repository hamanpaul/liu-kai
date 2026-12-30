"""Exercise the 13 rule switches and the frozen public lesson examples in isolation."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import zipfile

HERE = Path(__file__).resolve().parent
DECODER = HERE.parents[2] / "shared/decoder"
LESSON_SHA = "a7ecbe254740469670959b7b799ea7a4f8862d7dacfa4ae1c7add9281e3c3a7c"
INPUTS = {
    "ids.txt": "bfc70a8c09f9f5616ebf0543bd6681e67314e9f7ae2307e5ae8c6f15bdc5c6a6",
    "Unihan.zip": "f7a48b2b545acfaa77b2d607ae28747404ce02baefee16396c5d2d7a8ef34b5e",
    "animcjk-5bcfade/graphicsZhHant.txt": "0ef2ff93d3b9724b6bb12d2d8c805bf075e911bd0c11e69b774339808e02c7c8",
}


def lessons():
    names = runpy.run_path(str(HERE / "rules.py"))["LESSONS"].values()
    contract = runpy.run_path(str(HERE / "structure_contract.py"))
    pairs = {c: code for name in names for c, code in contract[name].items()}
    raw = "".join(f"{c}\t{code}\n" for c, code in sorted(pairs.items()))
    if len(pairs) != 147 or hashlib.sha256(raw.encode()).hexdigest() != LESSON_SHA:
        raise ValueError("public lesson set differs from 1699d01")
    return pairs


def stage(tmp):
    public = Path(os.environ["LIUKAI_BENCH_DATA"]) / "inputs"
    for name, expected in INPUTS.items():
        payload = (public / name).read_bytes()
        if hashlib.sha256(payload).hexdigest() != expected:
            raise ValueError(f"unrecognized public input {name}")
        dest = tmp / "inputs" / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(payload)
    with zipfile.ZipFile(tmp / "inputs/Unihan.zip") as db:
        db.extract("Unihan_IRGSources.txt", tmp / "inputs")
    engine = DECODER / "engine"
    for name in ("formula.hpp", "terminal.hpp", "primary.hpp"):
        shutil.copyfile(DECODER / name, tmp / name)
    for path in [engine / "gen.cpp", *engine.glob("*.hpp"), *engine.glob("tests/*.hpp"),
                 engine / "tests/main_modules.cpp", *engine.glob("data/roots*.tsv"),
                 *engine.glob("data/roots*.inc"), *engine.glob("data/components*.tsv"),
                 *engine.glob("data/scope.tsv")]:
        dest = tmp / path.relative_to(DECODER)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)


def run(tmp, output):
    examples = lessons()
    stage(tmp)
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    flags = [env.get("CXX", "g++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror"]
    passed_modules = set()
    passed, failures = [], []
    report = {"lessons_sha256": LESSON_SHA}

    def measure():
        for source, binary in (("engine/tests/main_modules.cpp", "modules"), ("engine/gen.cpp", "gen")):
            result = subprocess.run([*flags, source, "-o", binary], cwd=tmp, env=env, capture_output=True)
            if result.returncode:
                report["compiler_error"] = result.stderr.decode("utf-8", "replace")[:3000]
                report["failed_source"] = source
                return
        suffix = ".exe" if os.name == "nt" else ""
        probe = subprocess.run([tmp / ("modules" + suffix)], cwd=tmp, env=env, check=True, capture_output=True)
        ids = [int(line) for line in probe.stdout.splitlines()]
        if len(ids) != len(set(ids)) or not set(ids) <= set(range(1, 14)):
            raise ValueError("invalid module probe")
        passed_modules.update(ids)
        subprocess.run([tmp / ("gen" + suffix), "--target", "full-rules", "--inputs", "inputs",
                        "--data", "engine/data", "--out", "result"], cwd=tmp, env=env, check=True)
        rows = (tmp / "result/rows.tsv").read_bytes()
        sources = (tmp / "result/sources.tsv").read_bytes()
        report["rows_sha256"] = hashlib.sha256(rows).hexdigest()
        report["sources_sha256"] = hashlib.sha256(sources).hexdigest()
        keys = set(rows.decode().splitlines()[1:])
        verified = set()
        for row in sources.decode().splitlines()[1:]:
            section, code, text, mode, form, kind, origin, rule = row.split("\t")
            key = "\t".join((section, code, text))
            if (section != "TRADITIONAL" or section != mode or text != form or not rule or
                    origin != "native" or kind not in ("primary", "alternate") or key not in keys):
                raise ValueError("invalid lesson provenance")
            verified.add(key)
        if keys != verified:
            raise ValueError("missing lesson provenance")
        for form, code in examples.items():
            (passed if f"TRADITIONAL\t{code}\t{form}" in keys else failures).append(form)

    measure()
    report.update(modules=sorted(passed_modules), failed_examples=failures)
    (output / "lessons.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return {"rule_modules": len(passed_modules), "examples_tested": len(passed) + len(failures),
            "examples_passed": len(passed), "examples_failed": len(failures),
            "reference_free": int("LIUKAI_REFERENCE_TSV" not in env and "rows_sha256" in report)}
