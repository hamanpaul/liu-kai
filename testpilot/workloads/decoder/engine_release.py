"""驗證獨立產表的五欄、來源、欠帳及 A2 雜湊。"""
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


HERE = Path(__file__).resolve().parent
A2_SHA256 = "3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a"
GRAPHICS = {
    "animcjk-5bcfade/graphicsZhHant.txt": "0ef2ff93d3b9724b6bb12d2d8c805bf075e911bd0c11e69b774339808e02c7c8",
    "graphics-bddc96d.txt": "a28c478b5178e98f67f510b2d52fde08a69dc664654ef43498253b9b764d46ee",
    "animcjk-5bcfade/graphicsJa.txt": "60d53220b3b09935c912a8cf1b7d3ba256af0803b7b0abb3b1bb1ba5f1c3e795",
}
CHISE = {
    f"chise-705448f/IDS-UCS-Ext-{block}.txt": digest
    for block, digest in zip("GHIJ", (
        "1f8f8cc7d911ccf86c196ce4de43d7e4ca03689ee83d4e3e380120eac336c64d",
        "e239d31373777a953c755ba99ae7a502a33823bddd0fc9af4e61e3cd8f209e0c",
        "a84694c801290033b7e3f79303c71fcdcae595afc3a47481496dc051832369d0",
        "0910def2870d1e4cb38c4064f060de5efc48bb73fee6d5f7447657fa121fa260",
    ), strict=True)
}


def stage_public(pipeline, inputs):
    public = Path(os.environ["LIUKAI_BENCH_DATA"]) / "inputs"
    staged = set()
    for name, digest in {**pipeline["PUBLIC_HASHES"], **GRAPHICS, **CHISE}.items():
        raw = (public / name).read_bytes()
        if sha256(raw).hexdigest() != digest:
            raise ValueError(f"{name} SHA-256 不符")
        if name == "Unihan.zip":
            members = (*pipeline["UNIHAN_FILES"], "Unihan_IRGSources.txt")
            with ZipFile(BytesIO(raw)) as archive:
                for member in members:
                    (inputs / member).write_bytes(archive.read(member))
            staged.update(members)
        else:
            path = inputs / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(raw)
            staged.add(name)
    return staged


def stage_rules(pipeline, origin, data):
    staged = pipeline["stage_data"](origin, data)
    for name in ("mappings.tsv", "order.tsv", "readings.tsv", "variant-links.tsv", "recoveries.tsv"):
        source = origin / name
        if name in {"readings.tsv", "variant-links.tsv", "recoveries.tsv"} and not source.is_symlink() and not source.exists():
            continue
        if not source.is_file() or source.is_symlink():
            raise ValueError(f"缺少一般資料檔 {name}")
        shutil.copyfile(source, data / name)
        staged.add(name)
    for name in ("scope.tsv", "order.tsv"):
        path = data / name
        path.write_bytes(path.read_bytes().replace(b"\r\n", b"\n"))
    return staged


def verify_workspace(workspace, expected):
    paths = {path.relative_to(workspace).as_posix(): path for path in workspace.rglob("*")}
    directories = {"data", "inputs", "out", "inputs/animcjk-5bcfade", "inputs/chise-705448f"}
    if (set(paths) != expected | directories
            or any(path.is_symlink() for path in paths.values())
            or {name for name, path in paths.items() if path.is_file()} != expected
            or {name for name, path in paths.items() if path.is_dir()} != directories):
        raise ValueError("獨立產表目錄含意外資料")


def order_rows(command, workspace, env):
    arguments = [*command, "--rows", "out/rows.tsv", "--inputs", "inputs", "--out", "out/dictionary.tsv",
                 "--overflow-rows", "out/overflow-rows.tsv", "--overflow-out", "out/overflow-dictionary.tsv"]
    result = subprocess.run([*arguments, "--rules", "data/order.tsv"], cwd=workspace, env=env,
                            capture_output=True, encoding="utf-8", errors="replace")
    if result.returncode == 0:
        return None
    # 在待簽清單尚缺候選時，完整名次與位置覆寫可能無法套用。
    # 另用純通用排序量出真實差異，報告保留正式排序的失敗。
    (workspace / "out/dictionary.tsv").unlink(missing_ok=True)
    (workspace / "out/overflow-dictionary.tsv").unlink(missing_ok=True)
    (workspace / "out/no-overrides.tsv").write_bytes(
        b"section\tcode\top\ttext\trank\tcount\tvalue\n"
    )
    subprocess.run([*arguments, "--rules", "out/no-overrides.tsv"], cwd=workspace, env=env, check=True)
    return result.stderr.strip()


def run(tmp, output, *, reference):
    pipeline = runpy.run_path(str(HERE / "engine_pipeline.py"))
    engine = pipeline["ENGINE"]
    env = pipeline["clean_environment"]()
    workspace = tmp / "generation"
    data, inputs, out, bin_dir = workspace / "data", workspace / "inputs", workspace / "out", tmp / "bin"
    for directory in (data, inputs, out, bin_dir):
        directory.mkdir(parents=True)
    staged = {f"data/{name}" for name in stage_rules(pipeline, engine / "data", data)}
    staged.update(f"inputs/{name}" for name in stage_public(pipeline, inputs))
    gen = pipeline["build"](engine / "gen.cpp", bin_dir, env)
    order = pipeline["build"](engine / "order.cpp", bin_dir, env)
    verify_workspace(workspace, staged)
    subprocess.run([*gen, "--target", "release", "--data", "data", "--inputs", "inputs", "--out", "out",
                    "--extensions", "out/extensions.tsv"], cwd=workspace, env=env, check=True)
    extensions = ("extensions.tsv", "extensions-confidence.tsv")
    generated = ("rows.tsv", "sources.tsv", "overflow-rows.tsv", "overflow-sources.tsv", *extensions)
    verify_workspace(workspace, staged | {f"out/{name}" for name in generated})
    order_error = order_rows(order, workspace, env)
    compiler = engine.parent / "compile_index.py"
    subprocess.run([sys.executable, "-B", "-I", "-S", "-X", "utf8", compiler,
                    "out/dictionary.tsv", "out/dictionary.a2"], cwd=workspace, env=env, check=True)
    digests = {name: sha256((out / name).read_bytes()).hexdigest()
               for name in (*generated, "dictionary.tsv", "dictionary.a2", "overflow-dictionary.tsv")}
    manifest = {"sha256": digests, "expected_a2_sha256": A2_SHA256, "order_error": order_error}
    (output / "generation.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                                            encoding="utf-8", newline="\n")
    report = pipeline["compare"]("release", out / "rows.tsv", out / "sources.tsv", output,
                                 reference=reference, cwd=tmp, env=env,
                                 flags=("--ordered", out / "dictionary.tsv"))
    if any(sha256((out / name).read_bytes()).hexdigest() != digest for name, digest in digests.items()):
        raise ValueError("比對後的生成檔 SHA-256 不符")
    a2_match = digests["dictionary.a2"] == A2_SHA256
    if order_error is not None and a2_match:
        raise ValueError("正式排序失敗")
    for name in extensions:
        shutil.copyfile(out / name, output / name)
    totals = report["totals"]
    return {"row_mismatch": report["row_mismatch"], "a2_hash_match": int(a2_match),
            "reference_free": 1, "missing_sources": totals["missing_source"],
            "unresolved": totals["missing"], "unexcluded_extra": totals["extra"]}
