"""核對假名、注音及符號的欠帳。"""
from pathlib import Path
import runpy
import shutil


def run(tmp, output, *, reference):
    pipeline = runpy.run_path(str(Path(__file__).with_name("engine_pipeline.py")))
    engine = pipeline["ENGINE"]
    env = pipeline["clean_environment"]()
    workspace = tmp / "generation"
    data = workspace / "data"
    build_dir = tmp / "bin"
    for folder in (data, workspace / "out", build_dir):
        folder.mkdir(parents=True)
    data_names = {"scope.tsv"}
    for name in ("literal.tsv", "exclude.tsv"):
        if (engine / "data" / name).is_file():
            data_names.add(name)
    for name in data_names:
        source = engine / "data" / name
        if source.is_symlink():
            raise ValueError(f"生成資料不得為連結：{name}")
        shutil.copyfile(source, data / name)
    command = pipeline["build"](engine / "gen.cpp", build_dir, env)
    rows, sources = pipeline["generate"](command, workspace, "nonhan", env, data_names=data_names)
    report = pipeline["compare"]("nonhan", rows, sources, output, reference=reference, cwd=tmp, env=env)
    if report["unexpected_han"]:
        raise ValueError("非漢字目標產出漢字")
    return {**{name: report[name] for name in ("kana_debt", "bopomofo_debt", "symbol_debt")}, "reference_free": 1}
