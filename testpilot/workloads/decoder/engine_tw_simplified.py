"""隔離生成打繁出簡字碼，再與固定字表比對。"""
from pathlib import Path
import runpy
import subprocess


HERE = Path(__file__).resolve().parent


def run(tmp, output, *, reference):
    pipeline = runpy.run_path(str(HERE / "engine_pipeline.py"))
    region = runpy.run_path(str(HERE / "engine_simplified.py"))
    env = pipeline["clean_environment"]()
    workspace = tmp / "generation"
    data, inputs, build_dir = workspace / "data", workspace / "inputs", tmp / "bin"
    for folder in (data, inputs, workspace / "out", build_dir):
        folder.mkdir(parents=True)

    # Both stroke inventories are required even without the optional mappings.
    hashes = {**pipeline["PUBLIC_HASHES"], **region["DONOR_STROKES"]}
    graphics = region["HANS"]
    region["stage_region"]({**pipeline, "PUBLIC_HASHES": hashes}, data, inputs, graphics, hashes[graphics])
    command = pipeline["build"](pipeline["ENGINE"] / "gen.cpp", build_dir, env)
    subprocess.run([*command, "--target", "tw-simplified", "--data", "data",
                    "--inputs", "inputs", "--out", "out"], cwd=workspace, env=env, check=True)
    rows, sources = workspace / "out/rows.tsv", workspace / "out/sources.tsv"
    report = pipeline["compare"]("tw-simplified", rows, sources, output, reference=reference, cwd=tmp, env=env)
    totals = report["totals"]
    if totals["missing_source"]:
        raise ValueError("打繁出簡有候選缺少來源")
    return {"tw_simplified_debt": totals["missing"], "unexcluded_extra": totals["extra"], "reference_free": 1}
