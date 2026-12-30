"""核對管線自驗的五欄列序及產表隔離。"""
from hashlib import sha256
from io import BytesIO
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZipFile


ENGINE = Path(__file__).resolve().parents[3] / "shared/decoder/engine"
REFERENCE = "LIUKAI_REFERENCE_TSV"
PUBLIC_HASHES = {
    "Unihan.zip": "f7a48b2b545acfaa77b2d607ae28747404ce02baefee16396c5d2d7a8ef34b5e",
    "ids.txt": "bfc70a8c09f9f5616ebf0543bd6681e67314e9f7ae2307e5ae8c6f15bdc5c6a6",
}
UNIHAN_FILES = ("Unihan_OtherMappings.txt", "Unihan_Readings.txt", "Unihan_Variants.txt")
GEN_DATA = {"scope.tsv", "shortcuts.tsv", "exclude.tsv", "literal.tsv"}
COMPARE = [sys.executable, "-B", "-I", "-S", "-X", "utf8", ENGINE / "compare.py"]


def clean_environment():
    return {name: value for name, value in os.environ.items() if not name.upper().startswith("LIUKAI_")}


def build(source, build_dir, env):
    name = source.stem + (".exe" if os.name == "nt" else "")
    binary = build_dir / name
    subprocess.run([env.get("CXX", "g++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-pedantic-errors", source, "-o", binary],
                   cwd=build_dir, env=env, check=True)
    return [binary]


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


def stage_data(origin, destination):
    names = set()
    if not (origin / "scope.tsv").is_file():
        raise ValueError("缺少收字範圍")
    for path in origin.iterdir():
        if path.name in GEN_DATA or (path.suffix == ".tsv" and path.name.startswith(("roots", "components"))):
            if not path.is_file() or path.is_symlink():
                raise ValueError(f"生成資料不是一般檔案：{path.name}")
            shutil.copyfile(path, destination / path.name)
            names.add(path.name)
    return names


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
