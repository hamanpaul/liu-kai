"""核對簡中自形碼，與日文共用地區全碼及簡碼的隔離生成與比對流程。"""
from hashlib import sha256
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
from zipfile import ZipFile


HANS = "graphics-bddc96d.txt"
HANT = "animcjk-5bcfade/graphicsZhHant.txt"
GRAPHICS = runpy.run_path(str(Path(__file__).with_name("engine_release.py")))["GRAPHICS"]
DONOR_STROKES = {name: GRAPHICS[name] for name in (HANS, HANT)}


def stage_hashed_inputs(inputs, hashes):
    public = Path(os.environ["LIUKAI_BENCH_DATA"]) / "inputs"
    for name, expected in hashes.items():
        payload = (public / name).read_bytes()
        if sha256(payload).hexdigest() != expected:
            raise ValueError(f"{name} SHA-256 不符")
        dest = inputs / name
        dest.parent.mkdir(exist_ok=True)
        dest.write_bytes(payload)


def stage_region(pipeline, data, inputs, graphics, digest):
    origin = pipeline["ENGINE"] / "data"
    # stage_data 已涵蓋 shortcuts.tsv。地區與打繁出簡另帶入讀法及其適用清單。
    pipeline["stage_data"](origin, data)
    rules = {p.name: p for p in origin.iterdir()
             if p.name in {"mappings.tsv", "readings.tsv", "variant-links.tsv", "recoveries.tsv"}}
    for name, path in rules.items():
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"生成資料不是一般檔案：{name}")
        shutil.copyfile(path, data / name)
    hashes = dict(pipeline["PUBLIC_HASHES"])
    if "mappings.tsv" in rules:
        # 啟用對應字讀法時，三區均可提供讀法。
        hashes.update(GRAPHICS if {"variant-links.tsv", "recoveries.tsv"} & rules.keys() else DONOR_STROKES)
    elif "readings.tsv" in rules:
        raise ValueError("readings.tsv 需要 mappings.tsv")
    # Windows checkout 可能改成 CRLF。只在隔離副本還原收字表的 LF。
    scope = data / "scope.tsv"
    scope.write_bytes(scope.read_bytes().replace(b"\r\n", b"\n"))
    hashes[graphics] = digest
    stage_hashed_inputs(inputs, hashes)
    with ZipFile(inputs / "Unihan.zip") as archive:
        for name in ("Unihan_IRGSources.txt", "Unihan_OtherMappings.txt", "Unihan_Variants.txt"):
            archive.extract(name, inputs)
        if "recoveries.tsv" in rules:
            archive.extract("Unihan_Readings.txt", inputs)


def run_region(tmp, output, target, graphics, digest, *, reference):
    pipeline = runpy.run_path(str(Path(__file__).with_name("engine_pipeline.py")))
    engine = pipeline["ENGINE"]
    env = pipeline["clean_environment"]()
    build_dir = tmp / "bin"
    workspace = tmp / "generation"
    data, inputs = workspace / "data", workspace / "inputs"
    for folder in (build_dir, data, inputs, workspace / "out"):
        folder.mkdir(parents=True)
    stage_region(pipeline, data, inputs, graphics, digest)
    scope = data / "scope.tsv"
    command = pipeline["build"](engine / "gen.cpp", build_dir, env)
    subprocess.run([*command, "--target", target, "--inputs", "inputs", "--data", "data",
                    "--out", "out"], cwd=workspace, env=env, check=True)
    rows = workspace / "out/rows.tsv"
    sources = workspace / "out/sources.tsv"
    report = pipeline["compare"](target, rows, sources, output, reference=reference, cwd=tmp, env=env)
    # 只用已固定的生成列和 compare 的差集計算字級命中，保留整表驗收門檻。
    compare = runpy.run_path(str(engine / "compare.py"))

    def records(path, header):
        return (fields for _, fields in compare["fields"](path.read_bytes(), header, path.name))

    extra = set(records(output / "extra.tsv", compare["ROWS"]))
    han = {text for section, text in records(scope, "section\ttext")
           if section == target.upper() and compare["glyph_class"](text) == "han"}
    hits = {text for section, code, text, _, _, kind, _, _ in records(sources, compare["SOURCES"])
            if kind == "primary" and (section, code, text) not in extra and text in han}
    (output / "full.json").write_text(json.dumps({"denominator": len(han), "primary_matched": len(hits)}),
                                      encoding="utf-8")
    return {f"{target}_debt": report["totals"]["missing"],
            "unexcluded_extra": report["totals"]["extra"], "reference_free": 1}


def run(tmp, output, *, reference):
    return run_region(tmp, output, "simplified", HANS, DONOR_STROKES[HANS], reference=reference)
