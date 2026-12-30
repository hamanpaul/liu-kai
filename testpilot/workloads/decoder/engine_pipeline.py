"""核對管線自驗的五欄列序及產表隔離。"""
from hashlib import sha256
from io import BytesIO
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
from zipfile import ZipFile


ENGINE = Path(__file__).resolve().parents[3] / "shared/decoder/engine"
REFERENCE = "LIUKAI_REFERENCE_TSV"
PRODUCT = runpy.run_path(str(ENGINE / "build_product_index.py"))
PRODUCT_HASHES = {name: pin["sha256"] for name, pin in
                  json.loads(PRODUCT["PUBLIC_INPUTS"].read_text(encoding="utf-8")).items()}
PUBLIC_HASHES = {name: PRODUCT_HASHES[name] for name in ("Unihan.zip", "ids.txt")}
UNIHAN_FILES = PRODUCT["UNIHAN_FILES"]
clean_environment = PRODUCT["clean_environment"]
build = PRODUCT["build"]
stage_data = PRODUCT["stage_data"]
COMPARE = [sys.executable, "-B", "-I", "-S", "-X", "utf8", ENGINE / "compare.py"]


def stage_public(destination):
    public = Path(os.environ["LIUKAI_BENCH_DATA"]) / "inputs"
    pinned = {}
    for name, digest in PUBLIC_HASHES.items():
        raw = (public / name).read_bytes()
        if sha256(raw).hexdigest() != digest:
            raise ValueError(f"{name} SHA-256 不符")
        pinned[name] = raw
    (destination / "ids.txt").write_bytes(pinned["ids.txt"])
    with ZipFile(BytesIO(pinned["Unihan.zip"])) as archive:
        for name in UNIHAN_FILES:
            (destination / name).write_bytes(archive.read(name))
    return {"ids.txt", *UNIHAN_FILES}


def generate(command, workspace, target, env, *, data_names, input_names=()):
    data = workspace / "data"
    out = workspace / "out"
    inputs = workspace / "inputs"
    allowed = {data: set(data_names), out: set()}
    arguments = ["--target", target, "--data", data, "--out", out]
    if input_names:
        allowed[inputs] = set(input_names)
        arguments += ["--inputs", inputs]
    if REFERENCE in env or set(workspace.iterdir()) != set(allowed):
        raise ValueError("生成環境未隔離")
    for folder, expected in allowed.items():
        if folder.is_symlink() or {path.name for path in folder.iterdir()} != expected:
            raise ValueError("生成目錄含意外資料")
        if any(not path.is_file() or path.is_symlink() for path in folder.iterdir()):
            raise ValueError("生成目錄含非一般檔案")
    result = subprocess.run([*command, *arguments], cwd=workspace, env=env, capture_output=True,
                            encoding="utf-8", errors="replace")
    if result.returncode != 0:
        raise ValueError(f"gen {target} 回傳 {result.returncode}：{result.stderr.strip()}")
    rows, sources = out / "rows.tsv", out / "sources.tsv"
    if any(not path.is_file() or path.is_symlink() for path in (rows, sources)):
        raise ValueError("gen 未寫出生成列及來源")
    return rows, sources


def compare(target, rows, sources, output, *, reference, cwd, env, flags=()):
    reference_env = {**env, REFERENCE: str(reference.resolve(strict=True))}
    subprocess.run([*COMPARE, "--target", target, "--rows", rows, "--sources", sources, "--out", output, *flags],
                   cwd=cwd, env=reference_env, check=True)
    return json.loads((output / "report.json").read_bytes())


def run(tmp, output, *, reference):
    env = clean_environment()
    workspace = tmp / "generation"
    build_dir = tmp / "bin"
    for folder in (workspace / "data", workspace / "inputs", workspace / "out", build_dir):
        folder.mkdir(parents=True)
    input_names = stage_public(workspace / "inputs")
    data_names = stage_data(ENGINE / "data", workspace / "data")
    gen_command = build(ENGINE / "gen.cpp", build_dir, env)
    rows, sources = generate(gen_command, workspace, "pipeline", env, data_names=data_names, input_names=input_names)

    bridge = tmp / "bridge"
    compare("pipeline", rows, sources, tmp / "bridge-report", reference=reference, cwd=tmp, env=env,
            flags=("--bridge", bridge))
    order = build(ENGINE / "order.cpp", build_dir, env)
    ordered = tmp / "dictionary.tsv"
    rules = tmp / "order.tsv"
    shutil.copyfile(ENGINE / "data/order.tsv", rules)
    subprocess.run([*order, "--rows", bridge / "rows.tsv", "--rules", rules,
                    "--inputs", workspace / "inputs", "--out", ordered], cwd=tmp, env=env, check=True)
    report = compare("pipeline", rows, sources, output, reference=reference, cwd=tmp, env=env,
                     flags=("--ordered", ordered))
    return {"row_mismatch": report["row_mismatch"], "reference_free": 1}
