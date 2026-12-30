"""地區 target 使用各自的筆跡檔與 IDS，且保留原生來源。"""
from pathlib import Path
import json
import runpy
import subprocess

import pytest


WORK = Path(__file__).resolve().parents[1] / "workloads/decoder"
PIPELINE = runpy.run_path(str(WORK / "engine_pipeline.py"))


@pytest.fixture(scope="module")
def generator(tmp_path_factory):
    return PIPELINE["build"](PIPELINE["ENGINE"] / "gen.cpp", tmp_path_factory.mktemp("bin"),
                             PIPELINE["clean_environment"]())


@pytest.mark.parametrize("target,graphics,code", [
    ("simplified", "graphics-bddc96d.txt", "tdt"),
    ("japanese", "animcjk-5bcfade/graphicsJa.txt", "dtu"),
])
def test_region(generator, tmp_path, target, graphics, code):
    data, inputs = tmp_path / "data", tmp_path / "inputs"
    data.mkdir()
    inputs.mkdir()
    (tmp_path / "out").mkdir()
    (data / "scope.tsv").write_bytes("section\ttext\nSIMPLIFIED\t林\nJAPANESE\t林\n".encode())
    (data / "roots.tsv").write_bytes(
        "root\tkey\tending\trole\n木\tt\tn\t-\n日\td\to\t-\n月\tu\te\t-\n".encode())
    (data / "components.tsv").write_bytes(b"component\tparts\n")
    (inputs / "ids.txt").write_bytes("U+6797\t林\t⿰木木\t⿲木日木[G]\t⿲日木月[J]\n".encode())
    (inputs / "Unihan_IRGSources.txt").write_bytes(b"U+6797\tkTotalStrokes\t8\n")
    (inputs / graphics).parent.mkdir(exist_ok=True)
    (inputs / graphics).write_bytes('{"character":"一","medians":[[[0,0],[100,0]]]}\n'.encode())
    subprocess.run([*generator, "--target", target, "--inputs", inputs, "--data", data,
                    "--out", "out"], cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    rows, sources = tmp_path / "out/rows.tsv", tmp_path / "out/sources.tsv"
    key = f"{target.upper()}\t{code}\t林"
    assert rows.read_text(encoding="utf-8").splitlines()[1:] == [key]
    assert sources.read_text(encoding="utf-8").splitlines()[1:] == [
        f"{key}\t{target.upper()}\t林\tprimary\tnative\tfull.structure"]

    # 同一個共用單根，在兩地可由各自的部件取代。
    (data / "components-G.tsv").write_bytes("component\tparts\n木\t月日\n".encode())
    (data / "components-J.tsv").write_bytes("component\tparts\n木\t日月\n".encode())
    subprocess.run([*generator, "--target", target, "--inputs", inputs, "--data", data,
                    "--out", "out"], cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    code = "uddd" if target == "simplified" else "dduu"
    assert rows.read_text(encoding="utf-8").splitlines()[1:] == [f"{target.upper()}\t{code}\t林"]
    assert f"component.{ord('木')}" in sources.read_text(encoding="utf-8")

    (data / "roots-G.tsv").write_bytes("root\tkey\tending\n日\ta\tp\n".encode())
    (data / "roots-J.tsv").write_bytes("root\tkey\tending\n日\tb\tl\n".encode())
    (data / "scope.tsv").write_bytes("section\ttext\nSIMPLIFIED\t日\nJAPANESE\t日\n".encode())
    subprocess.run([*generator, "--target", target, "--inputs", inputs, "--data", data,
                    "--out", "out"], cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    code = "ap" if target == "simplified" else "bl"
    assert rows.read_text(encoding="utf-8").splitlines()[1:] == [f"{target.upper()}\t{code}\t日"]


@pytest.mark.parametrize("ids,reverse,expected", [
    ("⿰木木[J]\t⿰木日[T]", False, "tdo"),
    ("⿰木木[J]\t⿰木日[T]", True, "ttn"),
    ("⿰木木[J]\t⿰木日[T]\t⿰木月[G]", False, "ttn"),
    ("⿰木月[J]\t⿰木日[T]", False, "tue"),
])
def test_local_stroke_evidence(generator, tmp_path, ids, reverse, expected):
    (tmp_path / "scope.tsv").write_bytes("section\ttext\nJAPANESE\t林\n".encode())
    (tmp_path / "roots.tsv").write_bytes(
        "root\tkey\tending\trole\n木\tt\tn\t-\n日\td\to\t-\n月\tu\te\t-\n".encode())
    (tmp_path / "components.tsv").write_bytes(b"component\tparts\n")
    (tmp_path / "ids.txt").write_bytes(f"U+6797\t林\t{ids}\n".encode())
    (tmp_path / "Unihan_IRGSources.txt").write_bytes(b"U+6797\tkTotalStrokes\t2\n")
    graphics = tmp_path / "animcjk-5bcfade/graphicsJa.txt"
    graphics.parent.mkdir()
    horizontal = [[0, 100], [100, 100]]
    vertical = [[-50 if reverse else 200, y] for y in (100, 0)]
    paths = {"木": [horizontal], "日": [vertical], "月": [vertical], "林": [horizontal, vertical]}
    graphics.write_bytes("".join(json.dumps({"character": c, "medians": lines}, ensure_ascii=False) + "\n"
                                 for c, lines in paths.items()).encode())
    subprocess.run([*generator, "--target", "japanese", "--inputs", ".", "--data", ".", "--out", "out"],
                   cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    assert (tmp_path / "out/rows.tsv").read_text(encoding="utf-8").splitlines()[1:] == [
        f"JAPANESE\t{expected}\t林"]
