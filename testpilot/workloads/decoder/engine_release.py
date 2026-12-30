"""驗證獨立產表的五欄、來源、欠帳及 A2 雜湊。"""
from hashlib import sha256
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys


HERE = Path(__file__).resolve().parent
A2_SHA256 = "3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a"
PIPELINE = runpy.run_path(str(HERE / "engine_pipeline.py"))
GRAPHICS = {name: digest for name, digest in PIPELINE["PRODUCT_HASHES"].items()
            if name not in PIPELINE["PUBLIC_HASHES"]}
CHISE = {
    f"chise-705448f/IDS-UCS-Ext-{block}.txt": digest
    for block, digest in zip("GHIJ", (
        "1f8f8cc7d911ccf86c196ce4de43d7e4ca03689ee83d4e3e380120eac336c64d",
        "e239d31373777a953c755ba99ae7a502a33823bddd0fc9af4e61e3cd8f209e0c",
        "a84694c801290033b7e3f79303c71fcdcae595afc3a47481496dc051832369d0",
        "0910def2870d1e4cb38c4064f060de5efc48bb73fee6d5f7447657fa121fa260",
    ), strict=True)
}


def stage_public(inputs):
    public = Path(os.environ["LIUKAI_BENCH_DATA"]) / "inputs"
    staged = set()
    for name, digest in {**PIPELINE["PRODUCT_HASHES"], **CHISE}.items():
        raw = (public / name).read_bytes()
        if sha256(raw).hexdigest() != digest:
            raise ValueError(f"{name} SHA-256 不符")
        staged.update(PIPELINE["PRODUCT"]["stage_input"](inputs, name, raw))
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
    engine = PIPELINE["ENGINE"]
    env = PIPELINE["clean_environment"]()
    workspace = tmp / "generation"
    data, inputs, out, bin_dir = workspace / "data", workspace / "inputs", workspace / "out", tmp / "bin"
    for directory in (data, inputs, out, bin_dir):
        directory.mkdir(parents=True)
    staged = {f"data/{name}" for name in PIPELINE["PRODUCT"]["stage_rules"](engine / "data", data)}
    staged.update(f"inputs/{name}" for name in stage_public(inputs))
    gen = PIPELINE["build"](engine / "gen.cpp", bin_dir, env)
    order = PIPELINE["build"](engine / "order.cpp", bin_dir, env)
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
    subprocess.run([sys.executable, "-B", "-I", "-S", "-X", "utf8", compiler, "overflow",
                    "out/overflow-dictionary.tsv", "out/overflow.a2"], cwd=workspace, env=env, check=True)
    contract = PIPELINE["build"](HERE / "product_layers.cpp", bin_dir, env)
    with (output / "product-layers.txt").open("w", encoding="utf-8") as log:
        subprocess.run([*contract, out / "dictionary.a2", out / "overflow.a2"],
                       cwd=workspace, env=env, check=True, stdout=log)
    digests = {name: sha256((out / name).read_bytes()).hexdigest()
               for name in (*generated, "dictionary.tsv", "dictionary.a2", "overflow-dictionary.tsv", "overflow.a2")}
    manifest = {"sha256": digests, "expected_a2_sha256": A2_SHA256, "order_error": order_error}
    (output / "generation.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                                            encoding="utf-8", newline="\n")
    report = PIPELINE["compare"]("release", out / "rows.tsv", out / "sources.tsv", output,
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
